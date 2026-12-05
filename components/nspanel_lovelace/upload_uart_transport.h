#pragma once
#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)

#include <cinttypes>
#include <cstdint>
#include <cstdio>

#include "upload_session.h"  // DisplayBeginStatus

namespace esphome {
namespace nspanel_lovelace {

// Bounded UART display transport for the hardened TFT upload session.
// Uart seam (exact production connector shape, host-fakeable):
//   uint64_t now_ms() const;
//   bool available();
//   bool read_byte(uint8_t &b);
//   void write_array(const uint8_t *data, size_t len);
//   void write_str(const char *str);
//   void flush();
//   uint32_t get_baud_rate() const;
//   void set_baud_rate(uint32_t baud);  // applies baud and load_settings()
// No blocking waits, no reboot/reset, no UART mutation before display_begin().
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
      // Handshake is started only after the session staged a validated block.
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
        this->baud_switch_at_ = now + 50;  // matches production 50ms settle
        this->state_ = State::WAIT_BAUD_SWITCH;
        return DisplayBeginStatus::PENDING;
      }
      this->state_ = State::WAIT_ACK;
      // fall through to poll ACK without blocking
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
      if (this->ack_seen_) {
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
    // Drain optional FF terminators left by previous reply. Non-FF bytes are a
    // boundary violation (fail closed) so a split suffix cannot poison this block.
    if (!this->drain_reply_boundary_()) {
      this->state_ = State::FAILED;
      return false;
    }
    this->reset_rx_();
    this->uart_.write_array(data, len);
    return true;
  }

  void display_abort() {
    // Bounded local abort only. No reboot/reset as confirmation substitute.
    this->state_ = State::FAILED;
    this->reply_complete_ = false;
    this->boundary_invalid_ = false;
  }

  bool reply_complete() const { return this->reply_complete_; }

  // Nonblocking read: returns fixed opcode payload bytes to the session collector.
  // Payload length is determined by opcode (0x05=1, 0x08=5). All payload bytes are
  // preserved as-is (including 0xFF). After payload completion, optional trailing
  // FF terminators are not consumed here (left for bounded drain before next send);
  // reply_complete() is signaled at payload length. Reads are bounded to one UART
  // byte per call.
  bool read_byte(uint8_t &b) {
    if (this->reply_complete_ || this->boundary_invalid_) return false;
    uint8_t raw;
    if (!this->uart_.read_byte(raw)) return false;

    if (this->payload_expected_ == 0) {
      this->payload_first_ = raw;
      this->payload_len_ = 1;
      if (raw == 0x05) {
        this->payload_expected_ = 1;
      } else if (raw == 0x08) {
        this->payload_expected_ = 5;
      } else {
        this->boundary_invalid_ = true;
        this->reply_complete_ = true;
        b = raw;
        return true;
      }
    } else {
      if (this->payload_len_ < this->payload_expected_) this->payload_len_++;
    }

    b = raw;
    if (this->payload_expected_ > 0 && this->payload_len_ >= this->payload_expected_) {
      this->reply_complete_ = true;
    }
    return true;
  }

 private:
  enum class State { IDLE, WAIT_BAUD_SWITCH, WAIT_ACK, READY, FAILED };

  void reset_rx_() {
    this->payload_len_ = 0;
    this->payload_expected_ = 0;
    this->payload_first_ = 0;
    this->ack_seen_ = false;
    this->reply_complete_ = false;
    this->boundary_invalid_ = false;
    this->terminator_ff_ = 0;
  }

  void drain_handshake_rx_() {
    // Bounded nonblocking scan: consume only currently available bytes.
    for (uint8_t i = 0; i < 16; i++) {
      if (this->uart_.now_ms() >= this->deadline_) return;
      uint8_t b;
      if (!this->uart_.read_byte(b)) return;
      if (b == 0x05) {
        this->ack_seen_ = true;
        // Consume trailing FF terminators if immediately available (bounded).
        for (uint8_t j = 0; j < 3; j++) {
          uint8_t t;
          if (!this->uart_.read_byte(t)) break;
          if (t != 0xFF) break;  // unexpected trailing byte; stop bounded drain
        }
        return;
      }
      // Ignore non-ack bytes (noise/FF padding) while waiting for explicit ack.
    }
  }

  bool drain_reply_boundary_() {
    // Explicit boundary: after fixed payload, allow only optional FF terminators.
    // No non-FF suffix/startup bytes are accepted here (fail closed).
    if (this->boundary_invalid_) return false;
    if (!this->reply_complete_) return true;  // no previous reply to drain
    for (uint8_t i = this->terminator_ff_; i < 3; i++) {
      uint8_t b;
      if (!this->uart_.read_byte(b)) {
        this->terminator_ff_ = i;
        return true;  // no more bytes now; boundary not violated
      }
      if (b != 0xFF) {
        this->boundary_invalid_ = true;
        return false;
      }
      this->terminator_ff_ = static_cast<uint8_t>(i + 1);
    }
    uint8_t extra;
    if (this->uart_.read_byte(extra)) {
      this->boundary_invalid_ = true;
      return false;
    }
    return true;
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
  bool reply_complete_{false};
  bool boundary_invalid_{false};
  uint8_t terminator_ff_{0};
};

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED
