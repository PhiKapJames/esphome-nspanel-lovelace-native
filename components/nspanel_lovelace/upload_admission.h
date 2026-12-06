#pragma once
#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)

#include <cstdint>
#include <string>
#include <utility>

#include "upload_staging.h"

namespace esphome {
namespace nspanel_lovelace {

// Persistent, serialized block-0 admission session for the hardened uploader.
// Submit and poll are nonblocking; the caller polls once per scheduler/loop step.
// Uses a caller-supplied monotonic uint64_t ms clock (same domain as worker).
class HardenedUploadAdmission {
 public:
  enum class State { IDLE, PENDING, STAGED, FAILED };

  template <typename Submit, typename Now>
  bool submit(const std::string &url, uint64_t timeout_ms, Submit &&submit_fn, Now &&now) {
    this->reset();
    const uint64_t t = now();
    if (!this->staging_.start(url, t, timeout_ms, std::forward<Submit>(submit_fn))) {
      this->state_ = State::IDLE;
      return false;
    }
    this->state_ = State::PENDING;
    return true;
  }

  template <typename Take, typename Now>
  State poll(Take &&take, Now &&now) {
    if (this->state_ != State::PENDING) return this->state_;
    UploadResult out;
    const auto status = this->staging_.poll(now(), std::forward<Take>(take), out);
    if (status == StagingStatus::STAGED) {
      this->result_ = std::move(out);
      this->state_ = State::STAGED;
    } else if (status == StagingStatus::FAILED || status == StagingStatus::IDLE) {
      this->result_ = UploadResult{};
      this->state_ = State::FAILED;
    }
    return this->state_;
  }

  State state() const { return this->state_; }
  const UploadResult &result() const { return this->result_; }

  void reset() {
    this->staging_ = UploadStaging{};
    this->result_ = UploadResult{};
    this->state_ = State::IDLE;
  }

 private:
  UploadStaging staging_{};
  UploadResult result_{};
  State state_{State::IDLE};
};

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED
