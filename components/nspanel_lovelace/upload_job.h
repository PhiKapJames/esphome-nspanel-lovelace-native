#pragma once

#include <cstdint>

namespace esphome::nspanel_lovelace {

// Calls must be serialized; ticks are non-wrapping monotonic uint64_t values.
// For each successful start, the owner must call exactly one of start_failed
// (only if no worker can complete) or worker_finished (after worker cleanup).
// A timed-out running worker retains its reservation until worker_finished;
// neither stale nor duplicate completion may be applied to a later reservation.
class UploadJob {
 public:
  bool start(uint64_t now, uint64_t timeout) {
    if (state_ == State::READY && expired_(now)) state_ = State::IDLE;
    if (state_ != State::IDLE || timeout == 0) return false;
    started_ = now;
    timeout_ = timeout;
    state_ = State::RUNNING;
    return true;
  }

  void start_failed() {
    if (state_ == State::RUNNING) state_ = State::IDLE;
  }

  // Called only after the worker has finished and released its resources.
  void worker_finished(uint64_t now) {
    if (state_ == State::RUNNING) state_ = expired_(now) ? State::IDLE : State::READY;
  }

  bool consume(uint64_t now) {
    if (state_ != State::READY) return false;
    const bool valid = !expired_(now);
    state_ = State::IDLE;
    return valid;
  }

 private:
  enum class State { IDLE, RUNNING, READY };
  bool expired_(uint64_t now) const { return now - started_ >= timeout_; }
  State state_{State::IDLE};
  uint64_t started_{0};
  uint64_t timeout_{0};
};

}  // namespace esphome::nspanel_lovelace
