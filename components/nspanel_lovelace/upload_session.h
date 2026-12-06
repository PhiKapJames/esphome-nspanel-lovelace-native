#pragma once
#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "upload_admission.h"
#include "upload_reply.h"
#include "upload_startup.h"

namespace esphome {
namespace nspanel_lovelace {

enum class HardenedUploadSessionState {
  IDLE,
  STAGING,        // block 0 submitted, waiting for worker result
  WAITING_HANDSHAKE, // first block staged; display handshake pending across ticks
  SENDING,        // block sent, collecting reply fragments until explicit boundary
  STAGING_NEXT,   // next pinned range submitted, waiting for worker result
  WAITING_STARTUP,
  CONFIRMED,
  FAILED,
};

enum class DisplayBeginStatus { READY, PENDING, FAILED };

// Step-driven hardened upload session. Transport provides:
//   uint64_t now_ms();
//   SubmitStatus submit(const UploadRequest &);
//   TakeStatus take(UploadResult &);
//   DisplayBeginStatus display_begin(uint32_t total);  // nonblocking; may return PENDING
//   bool handshake_sent() const;         // the whmi-wris command was written
//   bool display_send(uint32_t offset, const uint8_t *data, uint32_t len);
//   void display_abort();
//   bool reply_complete() const;          // explicit reply-window-complete boundary
//   bool read_byte(uint8_t &b);           // nonblocking; current-phase bytes only
// One serialized owner. No blocking. One monotonic ms time source.
template <typename Transport> class HardenedUploadSession {
 public:
  explicit HardenedUploadSession(Transport &t, uint64_t overall_deadline_ms = 300000,
                                 uint64_t startup_deadline_ms = 180000, uint32_t max_resumes = 1)
      : t_(t), overall_deadline_ms_(overall_deadline_ms), startup_deadline_ms_(startup_deadline_ms),
        max_resumes_(max_resumes) {}

  bool begin(const std::string &url, uint32_t /*expected_total_hint*/, uint64_t staging_timeout_ms) {
    this->reset_();
    this->url_ = url;
    this->deadline_ = this->t_.now_ms() + this->overall_deadline_ms_;
    const uint64_t timeout = staging_timeout_ms == 0 ? this->overall_deadline_ms_ : staging_timeout_ms;
    if (!this->admission_.submit(url, timeout,
                                 [&](const UploadRequest &r) { return this->t_.submit(r); },
                                 [&]() { return this->t_.now_ms(); })) {
      this->fail_(false);
      return false;
    }
    this->pending_deadline_ = this->t_.now_ms() + timeout;
    this->state_ = HardenedUploadSessionState::STAGING;
    return true;
  }

  void step() {
    if (this->state_ == HardenedUploadSessionState::IDLE ||
        this->state_ == HardenedUploadSessionState::CONFIRMED ||
        this->state_ == HardenedUploadSessionState::FAILED) {
      return;
    }
    const uint64_t now = this->t_.now_ms();
    if (this->past_deadline_(now)) {
      this->fail_(this->display_started_);
      return;
    }

    switch (this->state_) {
      case HardenedUploadSessionState::STAGING:
        this->step_staging_(now, true);
        break;
      case HardenedUploadSessionState::WAITING_HANDSHAKE:
        this->step_handshake_(now);
        break;
      case HardenedUploadSessionState::SENDING:
        this->step_sending_();
        break;
      case HardenedUploadSessionState::STAGING_NEXT:
        this->step_staging_(now, false);
        break;
      case HardenedUploadSessionState::WAITING_STARTUP:
        this->step_startup_(now);
        break;
      default:
        break;
    }
  }

  HardenedUploadSessionState state() const { return this->state_; }
  bool confirmed() const { return this->state_ == HardenedUploadSessionState::CONFIRMED; }
  bool display_started() const { return this->display_started_; }

 private:
  static constexpr uint8_t kReadCap = 16;

  bool past_deadline_(uint64_t now) const {
    return now >= this->deadline_ || now >= this->pending_deadline_;
  }

  void reset_() {
    this->state_ = HardenedUploadSessionState::IDLE;
    this->url_.clear();
    this->etag_.clear();
    this->total_ = 0;
    this->sent_offset_ = 0;
    this->sent_len_ = 0;
    this->deadline_ = 0;
    this->pending_deadline_ = UINT64_MAX;
    this->startup_deadline_ = 0;
    this->display_started_ = false;
    this->resumes_used_ = 0;
    this->pending_data_.clear();
    this->pending_offset_ = 0;
    this->pending_len_ = 0;
    this->collector_.reset();
    this->startup_ = UploadStartupCollector{};
    this->admission_.reset();
  }

  void fail_(bool abort_display) {
    if (abort_display) this->t_.display_abort();
    this->state_ = HardenedUploadSessionState::FAILED;
  }

  bool drain_reply_bytes_(bool &more_available) {
    more_available = false;
    for (uint8_t i = 0; i < kReadCap; i++) {
      uint8_t b;
      if (!this->t_.read_byte(b)) return true;
      this->collector_.add(b);
    }
    uint8_t extra;
    more_available = this->t_.read_byte(extra);
    if (more_available) {
      // Work cap left unread bytes; fail closed (candidate may be malformed/overlong).
      this->collector_.add(extra);
    }
    return !more_available;
  }

  bool drain_startup_bytes_(bool &found) {
    found = false;
    for (uint8_t i = 0; i < kReadCap; i++) {
      uint8_t b;
      if (!this->t_.read_byte(b)) return true;
      this->startup_.add(b);
      if (this->startup_.found()) {
        found = true;
        return true;
      }
    }
    // Cap reached: preserve parser state and continue scanning on next step.
    return true;
  }

  void step_staging_(uint64_t now, bool first) {
    UploadResult out;
    if (first) {
      const auto s = this->admission_.poll([&](UploadResult &r) { return this->t_.take(r); },
                                           [&]() { return this->t_.now_ms(); });
      if (s == HardenedUploadAdmission::State::PENDING) return;
      if (s != HardenedUploadAdmission::State::STAGED) {
        this->fail_(false);
        return;
      }
      out = this->admission_.result();
    } else {
      (void) now;
      const auto status = this->t_.take(out);
      if (status == TakeStatus::BUSY || status == TakeStatus::NONE) return;
      if (status != TakeStatus::READY || !out.ok) {
        this->fail_(this->display_started_);
        return;
      }
    }
    if (first) {
      if (out.total < 4096 || out.length == 0 || out.length > out.total || out.etag.empty() ||
          out.data.size() < out.length) {
        this->fail_(false);
        return;
      }
      this->total_ = out.total;
      this->etag_ = out.etag;
      this->pending_offset_ = 0;
      this->pending_len_ = out.length;
      this->pending_data_.assign(out.data.begin(), out.data.begin() + out.length);
      this->t_.display_wake();
      const auto begin = this->t_.display_begin(this->total_);
      if (begin == DisplayBeginStatus::FAILED) {
        this->fail_(false);
        return;
      }
      // PENDING can mean the wake settle has not elapsed yet, before anything
      // is written; only an actually written handshake counts as addressed.
      this->display_started_ = this->t_.handshake_sent();
      if (begin == DisplayBeginStatus::PENDING) {
        this->pending_deadline_ = this->deadline_;
        this->state_ = HardenedUploadSessionState::WAITING_HANDSHAKE;
        return;
      }
    } else {
      // pinned follow-up: total/etag must match, range must match what we asked for
      if (out.total != this->total_ || out.etag != this->etag_ || out.length != this->sent_len_ ||
          this->sent_offset_ >= this->total_ || this->sent_len_ == 0 ||
          this->sent_len_ > this->total_ - this->sent_offset_ || out.data.size() < out.length) {
        this->fail_(this->display_started_);
        return;
      }
      this->pending_offset_ = this->sent_offset_;
      this->pending_len_ = this->sent_len_;
      this->pending_data_.assign(out.data.begin(), out.data.begin() + this->sent_len_);
    }
    if (this->pending_offset_ >= this->total_ || this->pending_len_ == 0 ||
        this->pending_len_ > this->total_ - this->pending_offset_) {
      this->fail_(this->display_started_);
      return;
    }
    if (this->pending_data_.size() < this->pending_len_) {
      this->fail_(this->display_started_);
      return;
    }
    this->sent_offset_ = this->pending_offset_;
    this->sent_len_ = this->pending_len_;
    if (!this->t_.display_send(this->sent_offset_, this->pending_data_.data(), this->sent_len_)) {
      this->fail_(this->display_started_);
      return;
    }
    this->collector_.reset();
    // keep sent_offset_/sent_len_ as the actual sent range for reply classification
    this->pending_deadline_ = this->deadline_;
    this->state_ = HardenedUploadSessionState::SENDING;
  }

  void step_handshake_(uint64_t /*now*/) {
    const auto begin = this->t_.display_begin(this->total_);
    if (begin == DisplayBeginStatus::FAILED) {
      this->fail_(this->display_started_);
      return;
    }
    this->display_started_ = this->t_.handshake_sent();
    if (begin == DisplayBeginStatus::PENDING) return;
    // READY: send the already-staged first block (owned until ready)
    if (this->pending_offset_ >= this->total_ || this->pending_len_ == 0 ||
        this->pending_len_ > this->total_ - this->pending_offset_ ||
        this->pending_data_.size() < this->pending_len_) {
      this->fail_(this->display_started_);
      return;
    }
    this->sent_offset_ = this->pending_offset_;
    this->sent_len_ = this->pending_len_;
    if (!this->t_.display_send(this->sent_offset_, this->pending_data_.data(), this->sent_len_)) {
      this->fail_(this->display_started_);
      return;
    }
    this->collector_.reset();
    this->pending_deadline_ = this->deadline_;
    this->state_ = HardenedUploadSessionState::SENDING;
  }

  void step_sending_() {
    bool more_available = false;
    const bool drained = this->drain_reply_bytes_(more_available);
    if (!drained) {
      // Cap left unread bytes; malformed/overlong candidate.
      this->fail_(true);
      return;
    }
    if (this->t_.failed()) {
      this->fail_(true);
      return;
    }
    if (!this->t_.reply_complete()) {
      return;  // collect fragments while window is open
    }
    // True boundary: drain_reply_bytes_ already read everything available
    // (it fails closed when the cap leaves bytes unread), so classify now.
    const auto reply = this->collector_.classify(this->sent_offset_, this->sent_len_, this->total_, this->max_resumes_ - this->resumes_used_);
    if (reply.status == UploadReplyStatus::INVALID) {
      this->fail_(true);
      return;
    }
    if (reply.offset == this->total_) {
      // final advance: only now wait for startup confirmation
      if (!this->t_.begin_startup_window()) {
        this->fail_(true);
        return;
      }
      this->startup_ = UploadStartupCollector{};
      this->startup_deadline_ = this->t_.now_ms() + this->startup_deadline_ms_;
      // The startup window is its own budget: a nearly exhausted overall
      // deadline must not truncate it.
      if (this->deadline_ < this->startup_deadline_) this->deadline_ = this->startup_deadline_;
      this->pending_deadline_ = this->startup_deadline_;
      this->state_ = HardenedUploadSessionState::WAITING_STARTUP;
      return;
    }
    // advance or resume to next offset
    if (reply.status == UploadReplyStatus::RESUME) {
      if (this->resumes_used_ >= this->max_resumes_) {
        this->fail_(true);
        return;
      }
      this->resumes_used_++;
    }
    this->submit_next_(reply.offset);
  }

  void submit_next_(uint32_t offset) {
    if (offset >= this->total_) {
      this->fail_(true);
      return;
    }
    const uint32_t remaining = this->total_ - offset;
    const uint32_t len = remaining > kUploadBlockMax ? static_cast<uint32_t>(kUploadBlockMax) : remaining;
    UploadRequest req;
    req.url = this->url_;
    req.pin = this->etag_;
    req.start = offset;
    req.end = offset + len - 1;
    req.expected_total = this->total_;
    uint64_t now = this->t_.now_ms();
    if (this->deadline_ <= now) {
      this->fail_(true);
      return;
    }
    req.timeout = this->deadline_ - now;
    if (req.timeout == 0 || this->t_.submit(req) != SubmitStatus::ACCEPTED) {
      this->fail_(true);
      return;
    }
    this->sent_offset_ = offset;
    this->sent_len_ = len;
    this->pending_deadline_ = this->deadline_;
    this->state_ = HardenedUploadSessionState::STAGING_NEXT;
  }

  void step_startup_(uint64_t now) {
    bool found = false;
    const bool drained = this->drain_startup_bytes_(found);
    if (!drained) {
      this->fail_(true);
      return;
    }
    if (found) {
      this->state_ = HardenedUploadSessionState::CONFIRMED;
      this->pending_deadline_ = UINT64_MAX;
      return;
    }
    if (now >= this->startup_deadline_) {
      this->fail_(true);
    }
  }

  Transport &t_;
  uint64_t overall_deadline_ms_;
  uint64_t startup_deadline_ms_;
  uint32_t max_resumes_;
  HardenedUploadSessionState state_{HardenedUploadSessionState::IDLE};
  std::string url_;
  std::string etag_;
  uint32_t total_{0};
  uint32_t sent_offset_{0};
  uint32_t sent_len_{0};
  uint64_t deadline_{0};
  uint64_t pending_deadline_{UINT64_MAX};
  uint64_t startup_deadline_{0};
  bool display_started_{false};
  uint32_t resumes_used_{0};
  std::vector<uint8_t> pending_data_;
  uint32_t pending_offset_{0};
  uint32_t pending_len_{0};
  UploadReplyCollector collector_{};
  UploadStartupCollector startup_{};
  HardenedUploadAdmission admission_{};
};

}  // namespace nspanel_lovelace
}  // namespace esphome
#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED
