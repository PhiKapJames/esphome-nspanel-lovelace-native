#pragma once
#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)

#include <cstdint>
#include <string>
#include <utility>

#include "upload_staging.h"

namespace esphome {
namespace nspanel_lovelace {

// Stages TFT block 0 through the hardened worker/staging seam.
// No display/baud/queue mutation, no HTTP on the caller thread.
// Polling uses fresh clock samples; a late/expired result is never returned as staged.
template <typename Submit, typename Take, typename Now, typename Sleep>
UploadResult upload_stage_first_block(const std::string &url, uint64_t timeout_ms, Submit &&submit, Take &&take,
                                      Now &&now, Sleep &&sleep) {
  UploadStaging staging;
  const uint64_t start = now();
  if (!staging.start(url, start, timeout_ms, std::forward<Submit>(submit))) return UploadResult{};
  UploadResult out;
  for (;;) {
    const auto status = staging.poll(now(), std::forward<Take>(take), out);
    if (status == StagingStatus::STAGED) return out;
    if (status == StagingStatus::FAILED || status == StagingStatus::IDLE) return UploadResult{};
    sleep(static_cast<uint32_t>(10));
  }
}

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED
