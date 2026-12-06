#pragma once
#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)

#include "upload_worker.h"

namespace esphome {
namespace nspanel_lovelace {

enum class StagingStatus { IDLE, PENDING, STAGED, FAILED };

// Calls to this helper and its worker must have one serialized consumer.
class UploadStaging {
 public:
  template <typename Submit>
  bool start(const std::string &url, uint64_t now, uint64_t timeout, Submit &&submit) {
    if (pending_ || timeout == 0 || timeout > UINT64_MAX - now) return false;
    UploadRequest req;
    req.url = url;
    req.end = kUploadBlockMax - 1;
    req.timeout = timeout;
    if (submit(req) != SubmitStatus::ACCEPTED) return false;
    pending_ = true;
    deadline_ = now + timeout;
    return true;
  }

  template <typename Take> StagingStatus poll(uint64_t now, Take &&take, UploadResult &out) {
    if (!pending_) return StagingStatus::IDLE;
    if (now >= deadline_) {
      pending_ = false;
      return StagingStatus::FAILED;
    }
    UploadResult result;
    const auto status = take(result);
    if (status == TakeStatus::BUSY || status == TakeStatus::NONE) return StagingStatus::PENDING;
    pending_ = false;
    if (status != TakeStatus::READY || !result.ok) return StagingStatus::FAILED;
    out = std::move(result);
    return StagingStatus::STAGED;
  }

 private:
  bool pending_{false};
  uint64_t deadline_{0};
};

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED
