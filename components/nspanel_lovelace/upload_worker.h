#pragma once
// Standalone hardened TFT upload worker handoff (opt-in, not wired into the
// production uploader). Resident worker stack/buffers and session buffers are a
// bounded firmware-lifetime cost. A single request may be in flight at a time: a caller
// submits it, a resident worker claims it exactly once, fetches without holding
// the lock (owning the request and staging buffer exclusively), then publishes a
// result exactly once. Every caller entry point takes the mutex with zero wait
// and samples the monotonic clock under the lock.
//
// The mutex, clock, notification and fetch are supplied by the Hooks policy so
// the state machine is testable on the host with a fake clock, a fake task
// boundary and an injected fetch. The IDF binding is not wired into production.
#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "upload_response.h"

namespace esphome {
namespace nspanel_lovelace {

constexpr size_t kUploadUrlMax = 1024;
constexpr size_t kUploadPinMax = 256;
constexpr size_t kUploadBlockMax = 4096;

// A submitted block request. The worker owns copies of url and pin for the whole
// lifetime of the request; nothing here borrows a caller buffer.
struct UploadRequest {
  std::string url;
  std::string pin;
  uint32_t start{0};
  uint32_t end{0};
  uint32_t expected_total{0};
  uint64_t timeout{0};  // ticks from submit-time until the deadline
};

// A published block result. data owns the fetched bytes; it is empty on failure
// or when the request expired before the bytes could be handed over.
struct UploadResult {
  bool ok{false};
  std::vector<uint8_t> data;
  uint32_t total{0};
  uint32_t length{0};
  std::string etag;
};

enum class SubmitStatus { ACCEPTED, REJECTED, BUSY };
enum class TakeStatus { NONE, READY, EXPIRED, BUSY };

// Hooks policy static members:
//   bool mutex_init(); void mutex_deinit();
//   bool mutex_try_lock(); void mutex_lock(); void mutex_unlock();
//   uint64_t now();                       // non-wrapping monotonic ticks
//   void notify();                        // retained until a wait consumes it
//   void notify_wait(std::optional<uint64_t> ticks); // nullopt = forever, positive = timed
//   bool create_task(void (*)(void *), void *);
//   bool fetch(const UploadRequest &, uint8_t *buf, size_t cap,
//              uint32_t &total, uint32_t &length, std::string &etag);
template <typename Hooks> class UploadWorker;
template <typename Hooks> bool start_worker(UploadWorker<Hooks> &worker);

template <typename Hooks> class UploadWorker {
 public:
  UploadWorker() = default;
  UploadWorker(const UploadWorker &) = delete;
  UploadWorker &operator=(const UploadWorker &) = delete;

  bool available() const { return available_; }

  // Submit a request. Zero lock wait: returns BUSY if the mutex is held. A fresh
  // request is only admitted into a free slot; an already-expired unclaimed
  // request or unread result is reaped first so the slot can be reused.
  SubmitStatus try_submit(const UploadRequest &req) {
    if (!available_) return SubmitStatus::REJECTED;
    if (!Hooks::mutex_try_lock()) return SubmitStatus::BUSY;
    const uint64_t now = Hooks::now();
    if ((slot_ == Slot::REQUESTED || slot_ == Slot::RESULT) && expired_(now)) clear_slot_();
    SubmitStatus status = SubmitStatus::REJECTED;
    if (slot_ == Slot::IDLE && valid_(req) && req.timeout <= UINT64_MAX - now) {
      request_ = req;
      deadline_ = now + request_.timeout;
      slot_ = Slot::REQUESTED;
      Hooks::notify();
      status = SubmitStatus::ACCEPTED;
    }
    Hooks::mutex_unlock();
    return status;
  }

  // Worker side: claim the pending request exactly once. An already-expired
  // unclaimed request is skipped (dropped) rather than fetched. On success the
  // worker owns the slot and resources until publish().
  bool try_claim(UploadRequest &out) {
    Hooks::mutex_lock();
    const uint64_t now = Hooks::now();
    bool claimed = false;
    if (slot_ == Slot::REQUESTED) {
      if (expired_(now)) {
        clear_slot_();
      } else {
        out = request_;
        slot_ = Slot::RUNNING;
        claimed = true;
      }
    }
    Hooks::mutex_unlock();
    return claimed;
  }

  // Worker side, after a successful claim: fetch into the owned staging buffer
  // with no lock held. Returns the fetch result; publish() hands it over.
  bool run_fetch() {
    fetch_total_ = 0;
    fetch_length_ = 0;
    fetch_etag_.clear();
    fetch_ok_ = Hooks::fetch(request_, staging_, kUploadBlockMax, fetch_total_, fetch_length_, fetch_etag_);
    const bool first = request_.start == 0 && request_.expected_total == 0 && request_.pin.empty();
    if (fetch_ok_) {
      const uint64_t end = first && request_.end >= fetch_total_ ? static_cast<uint64_t>(fetch_total_) - 1 : request_.end;
      fetch_ok_ = fetch_total_ >= 4096 && fetch_total_ <= 134217728 && end >= request_.start &&
                  end < fetch_total_ && fetch_length_ <= kUploadBlockMax &&
                  fetch_length_ == end - request_.start + 1 && fetch_etag_.size() <= kUploadPinMax &&
                  upload_strong_etag(fetch_etag_) &&
                  (first || (fetch_total_ == request_.expected_total && fetch_etag_ == request_.pin));
    }
    if (!fetch_ok_) {
      fetch_total_ = 0;
      fetch_length_ = 0;
      std::string{}.swap(fetch_etag_);
    }
    return fetch_ok_;
  }

  // Worker side: publish the fetched payload exactly once, checking the deadline
  // at publication. An expired fetch hands over nothing; a failed fetch publishes
  // an empty (ok=false) result so the caller learns of the failure without ever
  // seeing partial bytes. Publishing releases the running slot; a timeout alone
  // never does.
  void publish() {
    Hooks::mutex_lock();
    if (slot_ == Slot::RUNNING) {
      if (expired_(Hooks::now())) {
        clear_slot_();
      } else {
        result_ = UploadResult{};
        result_.ok = fetch_ok_;
        if (fetch_ok_) {
          result_.data.assign(staging_, staging_ + fetch_length_);
          result_.total = fetch_total_;
          result_.length = fetch_length_;
          result_.etag = fetch_etag_;
        }
        slot_ = Slot::RESULT;
      }
    }
    Hooks::mutex_unlock();
  }

  // Caller side: take a published result. Zero lock wait. The bytes transfer
  // exactly once; a later take sees NONE. An unread result past its deadline is
  // reaped and reported as EXPIRED with no bytes; if the worker reaped it first,
  // take reports NONE instead.
  TakeStatus try_take(UploadResult &out) {
    if (!available_) return TakeStatus::BUSY;
    if (!Hooks::mutex_try_lock()) return TakeStatus::BUSY;
    const uint64_t now = Hooks::now();
    TakeStatus status = TakeStatus::NONE;
    if (slot_ == Slot::RESULT) {
      if (expired_(now)) {
        clear_slot_();
        status = TakeStatus::EXPIRED;
      } else {
        out = std::move(result_);
        clear_slot_();
        status = TakeStatus::READY;
      }
    }
    Hooks::mutex_unlock();
    return status;
  }

  // Worker side: drop an unread result whose deadline has passed so the slot is
  // free again. Called on the resident task's deadline wake.
  void reap_expired_result() {
    Hooks::mutex_lock();
    if (slot_ == Slot::RESULT && expired_(Hooks::now())) clear_slot_();
    Hooks::mutex_unlock();
  }

  // Resident-task wake bound: block forever when idle, wake immediately to
  // process a pending request, or wake at an unread result's deadline to reap it.
  std::optional<uint64_t> next_wait() {
    Hooks::mutex_lock();
    std::optional<uint64_t> wait;
    if (slot_ == Slot::REQUESTED) {
      wait = 0;
    } else if (slot_ == Slot::RESULT) {
      const uint64_t now = Hooks::now();
      wait = expired_(now) ? 0 : deadline_ - now;
    }
    Hooks::mutex_unlock();
    return wait;
  }

 private:
  enum class Slot { IDLE, REQUESTED, RUNNING, RESULT };

  bool expired_(uint64_t now) const { return now >= deadline_; }

  static bool valid_(const UploadRequest &req) {
    return req.timeout > 0 && req.url.size() <= kUploadUrlMax && req.pin.size() <= kUploadPinMax &&
           req.end >= req.start && static_cast<uint64_t>(req.end) - req.start + 1 <= kUploadBlockMax;
  }

  // Caller must hold the mutex.
  void clear_slot_() {
    slot_ = Slot::IDLE;
    request_ = UploadRequest{};
    result_ = UploadResult{};
    deadline_ = 0;
  }

  bool available_{false};
  Slot slot_{Slot::IDLE};
  uint64_t deadline_{0};
  UploadRequest request_{};
  UploadResult result_{};
  uint8_t staging_[kUploadBlockMax]{};
  bool fetch_ok_{false};
  uint32_t fetch_total_{0};
  uint32_t fetch_length_{0};
  std::string fetch_etag_{};

  friend bool start_worker<>(UploadWorker<Hooks> &);

  // Resident task body: block on the dedicated notification first so the worker
  // never touches shared state before the creator finished publishing
  // availability, then process requests and reap expired results.
  static void task_entry(void *arg) {
    UploadWorker<Hooks> *self = static_cast<UploadWorker<Hooks> *>(arg);
    Hooks::notify_wait(std::nullopt);
    for (;;) {
      self->reap_expired_result();
      UploadRequest req;
      if (self->try_claim(req)) {
        self->run_fetch();
        self->publish();
      }
      const auto wait = self->next_wait();
      if (!wait || *wait != 0) Hooks::notify_wait(wait);
    }
  }
};

// Boot-only: calls must be serialized. One successful start owns each Hooks
// resource set for firmware lifetime; the worker must remain alive and unmoved.
// A failed start releases ownership so initialization can be retried.
template <typename Hooks> bool start_worker(UploadWorker<Hooks> &worker) {
  static bool owned = false;
  if (owned) return false;
  owned = true;
  if (!Hooks::mutex_init()) {
    owned = false;
    return false;
  }
  if (!Hooks::create_task(&UploadWorker<Hooks>::task_entry, &worker)) {
    Hooks::mutex_deinit();
    owned = false;
    return false;
  }
  worker.available_ = true;
  return true;
}

}  // namespace nspanel_lovelace
}  // namespace esphome

#endif  // USE_NSPANEL_TFT_UPLOAD && NSPANEL_TFT_UPLOAD_HARDENED
