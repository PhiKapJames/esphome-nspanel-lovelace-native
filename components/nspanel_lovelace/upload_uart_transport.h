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
//   0xFF bytes are drained as terminators and at most one further non-FF byte
//   is held as coalesced startup data. A fourth 0xFF already queued at that
//   point is invalid; one arriving later reads as the next reply's leading FF.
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
      if (!this->pre_upload_baud_saved_) {
        this->pre_upload_baud_ = this->uart_.get_baud_rate();
        this->pre_upload_baud_saved_ = true;
      }
      // Legacy settles 250 ms after wake before addressing the display.
      if (this->wake_settle_pending_) {
        if (now < this->wake_settle_at_) return DisplayBeginStatus::PENDING;
        this->wake_settle_pending_ = false;
      }
      if (this->handshake_timeout_ms_ == 0) {
        this->state_ = State::FAILED;
        return DisplayBeginStatus::FAILED;
      }
      // Bounded stale-RX drain: a stale 0x05 must not fake the handshake.
      for (uint8_t i = 0; i < 64; i++) {
        uint8_t stale;
        if (!this->uart_.read_byte(stale)) break;
      }
      this->total_ = total;
      this->reset_rx_();
      char cmd[64];
      std::snprintf(cmd, sizeof(cmd), "whmi-wris %" PRIu32 ",%" PRIu32 ",1", total, this->update_baud_rate_);
      this->uart_.write_str(cmd);
      const uint8_t term[3] = {0xFF, 0xFF, 0xFF};
      this->uart_.write_array(term, 3);
      this->handshake_sent_ = true;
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

  void display_wake() {
    const uint8_t term[3] = {0xFF, 0xFF, 0xFF};
    this->uart_.write_str("sleep=0");
    this->uart_.write_array(term, 3);
    this->uart_.write_str("dim=100");
    this->uart_.write_array(term, 3);
    this->uart_.flush();
    this->wake_settle_pending_ = true;
    this->wake_settle_at_ = this->uart_.now_ms() + 250;
  }

  bool display_send(uint32_t /*offset*/, const uint8_t *data, uint32_t len) {
    if (this->state_ != State::READY || data == nullptr || len == 0) return false;
    if (this->rx_state_ == RxState::INVALID) {
      this->state_ = State::FAILED;
      return false;
    }
    // A held startup byte must be consumed by the startup window first.
    if (this->startup_byte_held_) {
      this->rx_state_ = RxState::INVALID;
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

  bool failed() const { return this->rx_state_ == RxState::INVALID; }

  bool reply_complete() const {
    return this->rx_state_ == RxState::DONE;
  }

  // Nonblocking read: returns fixed opcode payload bytes only.
  bool read_byte(uint8_t &b) {
    if (this->rx_state_ == RxState::INVALID || this->rx_state_ == RxState::DONE) return false;
    if (this->rx_state_ == RxState::STARTUP) {
      if (this->startup_byte_held_) {
        b = this->held_startup_byte_;
        this->startup_byte_held_ = false;
        return true;
      }
      return this->uart_.read_byte(b);
    }

    if (this->rx_state_ == RxState::BOUNDARY) {
      this->drain_boundary_();
      return false;
    }

    if (this->rx_state_ != RxState::PAYLOAD) return false;
    uint8_t raw;
    if (!this->uart_.read_byte(raw)) return false;

    if (this->payload_expected_ == 0) {
      // Tolerate up to three leading 0xFF bytes (optional terminators that
      // arrived late) before the opcode. A fourth or any other unexpected byte
      // is invalid.
      if (raw == 0xFF && this->leading_ff_ < 3) {
        this->leading_ff_++;
        return false;
      }
      this->leading_ff_ = 0;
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
      this->drain_boundary_();
    }
    return true;
  }

  // Explicitly open startup receive phase after final reply boundary is closed.
  // The display restarts at its normal baud, so leave the upload baud first.
  bool begin_startup_window() {
    if (this->state_ != State::READY) return false;
    if (this->rx_state_ != RxState::DONE) return false;
    this->restore_pre_upload_baud();
    this->rx_state_ = RxState::STARTUP;
    return true;
  }

  // Restores the baud recorded before the handshake, exactly once, on both the
  // success and failure paths. Returns true when a recorded baud existed (even
  // if the UART was already at it), so the caller can distinguish "nothing was
  // recorded" from "no change was needed".
  bool restore_pre_upload_baud() {
    if (!this->pre_upload_baud_saved_) return false;
    this->pre_upload_baud_saved_ = false;
    if (this->uart_.get_baud_rate() != this->pre_upload_baud_) {
      this->uart_.flush();
      this->uart_.set_baud_rate(this->pre_upload_baud_);
    }
    return true;
  }

  // True once the whmi-wris handshake command has actually been written.
  bool handshake_sent() const { return this->handshake_sent_; }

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
    this->leading_ff_ = 0;
    this->startup_byte_held_ = false;
    this->held_startup_byte_ = 0;
    this->rx_state_ = RxState::IDLE;
  }

  void drain_handshake_rx_() {
    for (uint8_t i = 0; i < 16; i++) {
      if (this->uart_.now_ms() >= this->deadline_) return;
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
    // Consume up to three optional 0xFF terminators. Completion does not depend
    // on UART emptiness or terminator arrival. One non-FF byte that follows
    // (startup data arriving before the window opens) is held for the startup
    // window. A fourth 0xFF already queued at this point is invalid; one that
    // arrives later is accepted as the next reply's leading terminator.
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
      // Non-FF after payload: hold for the startup window.
      this->held_startup_byte_ = raw;
      this->startup_byte_held_ = true;
      this->rx_state_ = RxState::DONE;
      return;
    }
    // Three terminators consumed: only a queued fourth 0xFF is invalid here.
    uint8_t raw;
    if (this->uart_.read_byte(raw)) {
      if (raw == 0xFF) {
        this->rx_state_ = RxState::INVALID;
        return;
      }
      this->held_startup_byte_ = raw;
      this->startup_byte_held_ = true;
    }
    this->rx_state_ = RxState::DONE;
  }

  Uart &uart_;
  uint32_t update_baud_rate_;
  uint64_t handshake_timeout_ms_;
  State state_{State::IDLE};
  uint32_t total_{0};
  uint64_t deadline_{0};
  uint64_t baud_switch_at_{0};
  uint32_t pre_upload_baud_{0};
  bool pre_upload_baud_saved_{false};
  bool handshake_sent_{false};
  bool wake_settle_pending_{false};
  uint64_t wake_settle_at_{0};
  uint8_t payload_len_{0};
  uint8_t payload_expected_{0};
  uint8_t payload_first_{0};
  bool ack_seen_{false};
  bool handshake_invalid_{false};
  bool handshake_done_{false};
  uint8_t terminator_ff_{0};
  uint8_t leading_ff_{0};
  bool startup_byte_held_{false};
  uint8_t held_startup_byte_{0};
  RxState rx_state_{RxState::IDLE};
};

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED