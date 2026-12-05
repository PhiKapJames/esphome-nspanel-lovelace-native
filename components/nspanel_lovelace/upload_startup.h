#pragma once

#include <cstddef>
#include <cstdint>

namespace esphome {
namespace nspanel_lovelace {

// Detects a real Nextion boot frame in a serial byte stream. Recognizes the
// two frames the component already parses (process_data_):
//   - startup: 0x00 0x00 0x00 0xFF 0xFF 0xFF
//   - ready:   0x88 0xFF 0xFF 0xFF
// Does not match ASCII text. The caller feeds bytes as they arrive.
class UploadStartupCollector {
 public:
  void add(uint8_t byte) {
    // Shift window; we only need the last 6 bytes.
    for (size_t i = 0; i + 1 < sizeof(this_.window_); ++i) this_.window_[i] = this_.window_[i + 1];
    this_.window_[sizeof(this_.window_) - 1] = byte;
    if (this_.len_ < sizeof(this_.window_)) this_.len_++;
    if (this_.len_ >= 4) {
      const uint8_t *r = this_.window_ + (sizeof(this_.window_) - 4);
      if (r[0] == 0x88 && r[1] == 0xFF && r[2] == 0xFF && r[3] == 0xFF) this_.found_ = true;
    }
    if (this_.len_ >= 6) {
      const uint8_t *s = this_.window_;
      if (s[0] == 0x00 && s[1] == 0x00 && s[2] == 0x00 && s[3] == 0xFF && s[4] == 0xFF && s[5] == 0xFF)
        this_.found_ = true;
    }
  }

  bool found() const { return this_.found_; }

 private:
  struct {
    uint8_t window_[6]{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t len_{0};
    bool found_{false};
  } this_{};
};
}  // namespace nspanel_lovelace
}  // namespace esphome
