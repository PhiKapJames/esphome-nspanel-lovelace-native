#pragma once
#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)

#include <cstdint>
#include <string>

#include "upload_session.h"

namespace esphome {
namespace nspanel_lovelace {

// Loop/scheduler-driven owner for one hardened upload session. The transport
// supplies the monotonic clock and all I/O boundaries; this wrapper only owns
// session lifetime and step progression. It never blocks and never mutates the
// display before the session's own staging rules allow it.
template <typename Transport> class HardenedUploadBinding {
 public:
  explicit HardenedUploadBinding(Transport &transport) : session_(transport) {}

  bool begin(const std::string &url, uint32_t expected_total_hint, uint64_t staging_timeout_ms) {
    this->active_ = this->session_.begin(url, expected_total_hint, staging_timeout_ms);
    return this->active_;
  }

  // Call from the component loop/scheduler. No-op when idle.
  void tick() {
    if (!this->active_) return;
    this->session_.step();
    const auto s = this->session_.state();
    if (s == HardenedUploadSessionState::CONFIRMED || s == HardenedUploadSessionState::FAILED) {
      this->active_ = false;
    }
  }

  bool active() const { return this->active_; }
  HardenedUploadSessionState state() const { return this->session_.state(); }
  bool confirmed() const { return this->session_.confirmed(); }

 private:
  HardenedUploadSession<Transport> session_;
  bool active_{false};
};

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED
