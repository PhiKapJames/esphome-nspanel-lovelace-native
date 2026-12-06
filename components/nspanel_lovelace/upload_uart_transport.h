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
//   bool read_byte(uint8_t &b);
//   void write_array(const uint8_t *data, size_t len);
//   void write_str(const char *str);
//   void flush();
//   uint32_t get_baud_rate() const;
//   void set_baud_rate(uint32_t baud);  // applies baud and load_settings()
//   bool reply_boundary_closed() const;  // explicit frame boundary (evidence-backed by real wiring)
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
      if (this->ack_seen_ && this->uart_.reply_boundary_closed()) {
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
    // Previous reply must be fully closed with no boundary violation.
    if (this->rx_state_ == RxState::INVALID || this->handshake_invalid_) {
      this->state_ = State::FAILED;
      return false;
    }
    if (this->rx_state_ == RxState::PAYLOAD || this->rx_state_ == RxState::BOUNDARY) {
      // Reply not explicitly closed yet.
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

  bool reply_complete() const {
    if (this->rx_state_ == RxState::DONE) return true;
    if (this->rx_state_ == RxState::BOUNDARY) return this->uart_.reply_boundary_closed();
    return false;
  }

  // Nonblocking read: returns fixed opcode payload bytes only.
  // Payload length is opcode-defined (0x05=1, 0x08=5). All payload bytes are
  // preserved (including 0xFF). After payload, boundary bytes are validated
  // (only optional FF terminators, bounded) and never delivered as payload or
  // as startup. Non-FF/excess boundary bytes fail closed. UART empty is not
  // treated as frame end; explicit seam boundary closes the reply.
  bool read_byte(uint8_t &b) {
    if (this->rx_state_ == RxState::INVALID || this->rx_state_ == RxState::DONE) return false;
    if (this->rx_state_ == RxState::STARTUP) return this->uart_.read_byte(b);

    if (this->rx_state_ == RxState::BOUNDARY) {
      if (this->uart_.reply_boundary_closed()) {
        this->rx_state_ = RxState::DONE;
        return false;
      }
      uint8_t raw;
      if (!this->uart_.read_byte(raw)) {
        if (this->uart_.reply_boundary_closed()) this->rx_state_ = RxState::DONE;
        return false;
      }
      if (raw == 0xFF && this->terminator_ff_ < 3) {
        this->terminator_ff_++;
        if (this->uart_.reply_boundary_closed()) this->rx_state_ = RxState::DONE;
        return false;  // consumed terminator, not payload
      }
      // Unexpected non-FF or excess terminator: fail closed (not silently discarded).
      this->rx_state_ = RxState::INVALID;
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
      if (this->uart_.reply_boundary_closed()) this->rx_state_ = RxState::DONE;
    }
    return true;
  }

  // Explicitly open startup receive phase after final reply boundary is closed.
  // Startup bytes are then delivered raw (including FF) for session startup collector.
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
    this->terminator_ff_ = 0;
    this->rx_state_ = RxState::IDLE;
  }

  void drain_handshake_rx_() {
    for (uint8_t i = 0; i < 16; i++) {
      if (this->uart_.now_ms() >= this->deadline_) return;
      uint8_t b;
      if (!this->uart_.read_byte(b)) {
        return;
      }
      if (!this->ack_seen_) {
        if (b == 0x05) {
          this->ack_seen_ = true;
          // Do not clear state or declare READY here; boundary still explicit.
          if (this->uart_.reply_boundary_closed()) return;
        }
        // ignore non-ack noise while waiting
        continue;
      }
      // ACK seen: only optional FF terminators allowed before boundary close.
      if (b == 0xFF && this->terminator_ff_ < 3) {
        this->terminator_ff_++;
        if (this->uart_.reply_boundary_closed()) return;
        continue;
      }
      this->handshake_invalid_ = true;
      return;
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
  uint8_t terminator_ff_{0};
  RxState rx_state_{RxState::IDLE};
};

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED
