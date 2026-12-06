#pragma once
#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)

#include <cinttypes>
#include <cstdint>
#include <cstdio>

#include "upload_session.h"  // DisplayBeginStatus

#include "upload_worker_idf.h"

namespace esphome {
namespace nspanel_lovelace {

// Bounded UART display transport for the hardened TFT upload session.
// Uart seam (exact production connector shape, host-fakeable):
//   uint64_t now_ms() const;
//   bool read_byte(uint8_t &b);
//   void write_array(const uint8_t *data, size_t len);
//   void write_str(const char *str);
//   void flush();
//   uint32_t get_baud_rate() const;
//   void set_baud_rate(uint32_t baud);  // applies baud and load_settings()
// No blocking waits, no reboot/reset, no UART mutation before display_begin().
//
// Reply framing is fixed by payload length (evidence from a real NSPanel):
//   0x05 -> 1 byte, 0x08 -> 5 bytes. No external boundary signal and no
//   UART-empty/timing inference is used. After a payload, up to three optional
//   0xFF bytes may be drained as terminators; any extra/non-FF byte is invalid.
template<typename Uart>
class HardenedUploadUartTransport {
 public:
  HardenedUploadUartTransport(Uart &uart, uint32_t update_baud_rate, uint64_t handshake_timeout_ms = 5000)
      : uart_(uart), update_baud_rate_(update_baud_rate), handshake_timeout_ms_(handshake_timeout_ms) {}

  DisplayBeginStatus display_begin(uint32_t total) {
    if (this->state_ == State::READY) return DisplayBeginStatus::READY;
    if (this->state_ == State::FAILED) return DisplayBeginStatus::FAILED;
    const uint64_t now = this->uart_.now_ms();

    if (this->state_ == State::IDLE) {
      if (this->handshake_timeout_ms_ == 0) {
        this->state_ = State::FAILED;
        return DisplayBeginStatus::FAILED;
      }
      this->total_ = total;
      this->reset_rx_();
      char cmd[64];
      std::snprintf(cmd, sizeof(cmd), "whmi-wris %" PRIu32 ",%" PRIu32 ",1", total, this->update_baud_rate_);
      this->uart_.write_str(cmd);
      const uint8_t term[3] = {0xFF, 0xFF, 0xFF};
      this->uart_.write_array(term, 3);
      this->deadline_ = now + this->handshake_timeout_ms_;
      if (now >= this->deadline_) {
        this->state_ = State::FAILED;
        return DisplayBeginStatus::FAILED;
      }
      if (this->uart_.get_baud_rate() != this->update_baud_rate_) {
        this->uart_.flush();
        this->baud_switch_at_ = now + 50;
        this->state_ = State::WAIT_BAUD_SWITCH;
        return DisplayBeginStatus::PENDING;
      }
      this->state_ = State::WAIT_ACK;
    }

    if (this->state_ == State::WAIT_BAUD_SWITCH) {
      if (now >= this->deadline_) {
        this->state_ = State::FAILED;
        return DisplayBeginStatus::FAILED;
      }
      if (now < this->baud_switch_at_) return DisplayBeginStatus::PENDING;
      if (now >= this->deadline_) {
        this->state_ = State::FAILED;
        return DisplayBeginStatus::FAILED;
      }
      this->uart_.set_baud_rate(this->update_baud_rate_);
      this->state_ = State::WAIT_ACK;
    }

    if (this->state_ == State::WAIT_ACK) {
      if (now >= this->deadline_) {
        this->state_ = State::FAILED;
        return DisplayBeginStatus::FAILED;
      }
      this->drain_handshake_rx_();
      if (this->handshake_invalid_) {
        this->state_ = State::FAILED;
        return DisplayBeginStatus::FAILED;
      }
      if (this->ack_seen_ && this->handshake_done_) {
        this->state_ = State::READY;
        this->reset_rx_();
        return DisplayBeginStatus::READY;
      }
      if (now >= this->deadline_) {
        this->state_ = State::FAILED;
        return DisplayBeginStatus::FAILED;
      }
      return DisplayBeginStatus::PENDING;
    }

    this->state_ = State::FAILED;
    return DisplayBeginStatus::FAILED;
  }

  bool display_send(uint32_t /*offset*/, const uint8_t *data, uint32_t len) {
    if (this->state_ != State::READY || data == nullptr || len == 0) return false;
    if (this->rx_state_ == RxState::INVALID) {
      this->state_ = State::FAILED;
      return false;
    }
    this->reset_rx_();
    this->rx_state_ = RxState::PAYLOAD;
    this->uart_.write_array(data, len);
    return true;
  }

  void display_abort() {
    this->state_ = State::FAILED;
    this->rx_state_ = RxState::INVALID;
  }

  uint64_t now_ms() const { return this->uart_.now_ms(); }

  SubmitStatus submit(const UploadRequest &req) { return upload_worker_try_submit(req); }
  TakeStatus take(UploadResult &out) { return upload_worker_try_take(out); }

  bool reply_complete() const {
    return this->rx_state_ == RxState::DONE;
  }

  // Nonblocking read: returns fixed opcode payload bytes only.
  bool read_byte(uint8_t &b) {
    if (this->rx_state_ == RxState::INVALID || this->rx_state_ == RxState::DONE) return false;
    if (this->rx_state_ == RxState::STARTUP) return this->uart_.read_byte(b);

    if (this->rx_state_ == RxState::BOUNDARY) {
      this->drain_boundary_();
      return false;
    }

    if (this->rx_state_ != RxState::PAYLOAD) return false;
    uint8_t raw;
    if (!this->uart_.read_byte(raw)) return false;

    if (this->payload_expected_ == 0) {
      this->payload_first_ = raw;
      this->payload_len_ = 1;
      if (raw == 0x05) this->payload_expected_ = 1;
      else if (raw == 0x08) this->payload_expected_ = 5;
      else {
        this->rx_state_ = RxState::INVALID;
        b = raw;
        return true;
      }
    } else {
      if (this->payload_len_ < this->payload_expected_) this->payload_len_++;
    }

    b = raw;
    if (this->payload_expected_ > 0 && this->payload_len_ >= this->payload_expected_) {
      this->rx_state_ = RxState::BOUNDARY;
    }
    return true;
  }

  // Explicitly open startup receive phase after final reply boundary is closed.
  bool begin_startup_window() {
    if (this->state_ != State::READY) return false;
    if (this->rx_state_ != RxState::DONE) return false;
    this->rx_state_ = RxState::STARTUP;
    return true;
  }

  // Read raw startup byte only in explicit startup phase.
  bool read_startup_byte(uint8_t &b) {
    if (this->rx_state_ != RxState::STARTUP) return false;
    return this->uart_.read_byte(b);
  }

 private:
  enum class State { IDLE, WAIT_BAUD_SWITCH, WAIT_ACK, READY, FAILED };
  enum class RxState { IDLE, PAYLOAD, BOUNDARY, DONE, STARTUP, INVALID };

  void reset_rx_() {
    this->payload_len_ = 0;
    this->payload_expected_ = 0;
    this->payload_first_ = 0;
    this->ack_seen_ = false;
    this->handshake_invalid_ = false;
    this->handshake_done_ = false;
    this->terminator_ff_ = 0;
    this->rx_state_ = RxState::IDLE;
  }

  void drain_handshake_rx_() {
    for (;;) {
      uint8_t raw;
      if (!this->uart_.read_byte(raw)) {
        if (this->ack_seen_ && !this->handshake_invalid_) this->handshake_done_ = true;
        return;
      }
      if (!this->ack_seen_) {
        if (raw == 0x05) {
          this->ack_seen_ = true;
          this->terminator_ff_ = 0;
        }
        // ignore non-ack noise while waiting
        continue;
      }
      // ACK seen: drain optional FF terminators only.
      if (raw == 0xFF && this->terminator_ff_ < 3) {
        this->terminator_ff_++;
        continue;
      }
      this->handshake_invalid_ = true;
      return;
    }
  }

  void drain_boundary_() {
    // Consume up to three optional 0xFF terminators. Anything else (including a
    // fourth 0xFF) is invalid. Completion does not depend on UART emptiness,
    // but available terminators are drained eagerly.
    while (this->terminator_ff_ < 3) {
      uint8_t raw;
      if (!this->uart_.read_byte(raw)) {
        this->rx_state_ = RxState::DONE;
        return;
      }
      if (raw == 0xFF) {
        this->terminator_ff_++;
        continue;
      }
      this->rx_state_ = RxState::INVALID;
      return;
    }
    // Three terminators consumed; a further byte is invalid.
    uint8_t raw;
    if (this->uart_.read_byte(raw)) {
      this->rx_state_ = RxState::INVALID;
    } else {
      this->rx_state_ = RxState::DONE;
    }
  }

  Uart &uart_;
  uint32_t update_baud_rate_;
  uint64_t handshake_timeout_ms_;
  State state_{State::IDLE};
  uint32_t total_{0};
  uint64_t deadline_{0};
  uint64_t baud_switch_at_{0};
  uint8_t payload_len_{0};
  uint8_t payload_expected_{0};
  uint8_t payload_first_{0};
  bool ack_seen_{false};
  bool handshake_invalid_{false};
  bool handshake_done_{false};
  uint8_t terminator_ff_{0};
  RxState rx_state_{RxState::IDLE};
};

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED