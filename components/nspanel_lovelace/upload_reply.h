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

// Incremental collector for bounded UART candidate windows. The caller feeds raw
// bytes and supplies the candidate boundary; this does not infer timing or strip
// 0xFF. It preserves payload bytes and fails closed on wrong/extra/incomplete input.
class UploadReplyCollector {
 public:
  void reset() {
    this->length_ = 0;
    this->invalid_ = false;
  }

  void add(uint8_t byte) {
    if (this->invalid_) return;
    if (this->length_ == 0) {
      this->bytes_[this->length_++] = byte;
      if (byte != 0x05 && byte != 0x08) this->invalid_ = true;
      return;
    }
    const uint8_t expected = this->bytes_[0] == 0x05 ? 1 : 5;
    if (this->length_ >= expected) {
      this->invalid_ = true;
      return;
    }
    this->bytes_[this->length_++] = byte;
  }

  UploadReply classify(uint32_t start, uint32_t sent, uint32_t total, uint32_t remaining_resumes) const {
    if (this->invalid_ || this->length_ == 0) return {UploadReplyStatus::INVALID, 0};
    const uint8_t expected = this->bytes_[0] == 0x05 ? 1 : 5;
    if (this->length_ != expected) return {UploadReplyStatus::INVALID, 0};
    return classify_upload_reply(this->bytes_, this->length_, start, sent, total, remaining_resumes);
  }

 private:
  uint8_t bytes_[5]{};
  uint8_t length_{0};
  bool invalid_{false};
};

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED
