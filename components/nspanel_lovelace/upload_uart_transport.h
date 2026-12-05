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
      this->total_ = total;
      this->reset_rx_();
      char cmd[64];
      std::snprintf(cmd, sizeof(cmd), "whmi-wri %" PRIu32 ",%" PRIu32 ",1", total, this->update_baud_rate_);
      this->uart_.write_str(cmd);
      const uint8_t term[3] = {0xFF, 0xFF, 0xFF};
      this->uart_.write_array(term, 3);
      this->deadline_ = now + this->handshake_timeout_ms_;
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
      if (now < this->baud_switch_at_) return DisplayBeginStatus::PENDING;
      this->uart_.set_baud_rate(this->update_baud_rate_);
      this->state_ = State::WAIT_ACK;
    }

    if (this->state_ == State::WAIT_ACK) {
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
    this->reset_rx_();
    this->reply_complete_ = false;
    this->uart_.write_array(data, len);
    return true;
  }

  void display_abort() {
    // Bounded local abort only. No reboot/reset as confirmation substitute.
    this->state_ = State::FAILED;
    this->reply_complete_ = false;
  }

  bool reply_complete() const { return this->reply_complete_; }

  // Nonblocking read: returns payload bytes to the session collector and owns
  // Nextion framing (swallows FF terminators). Reply boundary is signaled via
  // reply_complete().
  bool read_byte(uint8_t &b) {
    if (this->has_pending_) {
      b = this->pending_;
      this->has_pending_ = false;
      this->startup_passthrough_ = true;
      return true;
    }
    for (;;) {
      uint8_t raw;
      if (!this->uart_.read_byte(raw)) return false;
      if (this->startup_passthrough_) {
        b = raw;
        return true;
      }
      if (raw == 0xFF) {
        if (this->ff_count_ < 3) this->ff_count_++;
        if (this->ff_count_ >= 3) this->reply_complete_ = true;
        continue;  // swallow reply terminator bytes
      }
      this->ff_count_ = 0;
      if (this->reply_complete_) {
        // Next non-FF byte belongs to startup phase; hold it so the session can
        // classify the completed reply without seeing startup bytes.
        this->pending_ = raw;
        this->has_pending_ = true;
        return false;
      }
      this->observe_payload_(raw);
      b = raw;
      return true;
    }
  }

 private:
  enum class State { IDLE, WAIT_BAUD_SWITCH, WAIT_ACK, READY, FAILED };

  void reset_rx_() {
    this->ff_count_ = 0;
    this->payload_len_ = 0;
    this->payload_first_ = 0;
    this->ack_seen_ = false;
    this->startup_passthrough_ = false;
    this->has_pending_ = false;
    this->pending_ = 0;
  }

  void observe_payload_(uint8_t b) {
    if (this->reply_complete_) return;
    if (this->payload_len_ == 0) {
      this->payload_first_ = b;
      this->payload_len_ = 1;
      if (b == 0x05) {
        this->reply_complete_ = true;
        return;
      }
      if (b != 0x08) {
        // Invalid first byte: mark complete so session classifies/fails closed.
        this->reply_complete_ = true;
        return;
      }
      return;  // 0x08 needs 4 more bytes
    }
    if (this->payload_first_ == 0x08) {
      if (this->payload_len_ < 5) this->payload_len_++;
      if (this->payload_len_ >= 5) this->reply_complete_ = true;
      return;
    }
    this->reply_complete_ = true;
  }

  void drain_handshake_rx_() {
    // Bounded nonblocking scan: consume only currently available bytes.
    for (uint8_t i = 0; i < 16; i++) {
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

  Uart &uart_;
  uint32_t update_baud_rate_;
  uint64_t handshake_timeout_ms_;
  State state_{State::IDLE};
  uint32_t total_{0};
  uint64_t deadline_{0};
  uint64_t baud_switch_at_{0};
  uint8_t ff_count_{0};
  uint8_t payload_len_{0};
  uint8_t payload_first_{0};
  bool ack_seen_{false};
  bool reply_complete_{false};
  bool startup_passthrough_{false};
  bool has_pending_{false};
  uint8_t pending_{0};
};

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED
