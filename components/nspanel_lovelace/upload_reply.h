#pragma once
#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)

#include <cstddef>
#include <cstdint>

namespace esphome {
namespace nspanel_lovelace {

enum class UploadReplyStatus { ADVANCE, RESUME, INVALID };
struct UploadReply {
  UploadReplyStatus status;
  uint32_t offset;
};

inline UploadReply classify_upload_reply(const uint8_t *reply, size_t length, uint32_t start, uint32_t sent,
                                         uint32_t total, uint32_t remaining_resumes) {
  if (reply == nullptr || start >= total || sent == 0 || sent > total - start)
    return {UploadReplyStatus::INVALID, 0};
  if (length == 1 && reply[0] == 0x05) return {UploadReplyStatus::ADVANCE, start + sent};
  if (length != 5 || reply[0] != 0x08) return {UploadReplyStatus::INVALID, 0};
  uint32_t offset = 0;
  for (unsigned i = 0; i < 4; ++i) offset |= static_cast<uint32_t>(reply[i + 1]) << (8 * i);
  if (offset == 0) return {UploadReplyStatus::ADVANCE, start + sent};
  if (offset >= total || remaining_resumes == 0) return {UploadReplyStatus::INVALID, 0};
  return {UploadReplyStatus::RESUME, offset};
}

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED
