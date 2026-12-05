#include "upload_staging.h"

#include <cassert>
#include <cstdio>
#include <optional>

using namespace esphome::nspanel_lovelace;

struct Hooks {
  inline static uint64_t clock = 100;
  static bool mutex_init() { return true; }
  static void mutex_deinit() {}
  static bool mutex_try_lock() { return true; }
  static void mutex_lock() {}
  static void mutex_unlock() {}
  static uint64_t now() { return clock; }
  static void notify() {}
  static void notify_wait(std::optional<uint64_t>) {}
  static bool create_task(void (*)(void *), void *) { return true; }
  static bool fetch(const UploadRequest &req, uint8_t *data, size_t, uint32_t &total, uint32_t &length,
                    std::string &etag) {
    assert(req.url == "B" && req.pin.empty() && req.start == 0 && req.end == 4095 &&
           req.expected_total == 0 && req.timeout == 10);
    total = 5000; length = 4096; etag = "\"B\"";
    for (size_t i = 0; i < length; ++i) data[i] = 'B';
    return true;
  }
};

int main() {
  UploadWorker<Hooks> worker;
  assert(start_worker(worker));
  UploadStaging staging;
  int takes = 0;
  auto submit = [&](const UploadRequest &req) { return worker.try_submit(req); };
  auto take = [&](UploadResult &result) { ++takes; return worker.try_take(result); };
  UploadResult out;
  out.data = {'x'}; out.total = 7; out.etag = "keep";
  assert(staging.poll(100, take, out) == StagingStatus::IDLE && takes == 0);
  assert(!staging.start("A", 100, 0, submit));
  assert(!staging.start("A", UINT64_MAX, 1, submit));
  assert(staging.start("A", 100, 10, submit));
  assert(!staging.start("B", 100, 10, submit));
  UploadRequest request;
  assert(worker.try_claim(request) && request.url == "A");
  Hooks::clock = 110;
  assert(staging.poll(110, take, out) == StagingStatus::FAILED && takes == 0);
  assert(out.data == std::vector<uint8_t>{'x'} && out.total == 7 && out.etag == "keep");
  assert(!staging.start("B", 110, 10, submit));
  assert(staging.poll(110, take, out) == StagingStatus::IDLE && takes == 0);
  worker.publish();
  assert(staging.start("B", 110, 10, submit));
  assert(staging.poll(110, take, out) == StagingStatus::PENDING);
  assert(worker.try_claim(request) && worker.run_fetch());
  worker.publish();
  assert(staging.poll(111, take, out) == StagingStatus::STAGED);
  assert(out.ok && out.data.size() == 4096 && out.data.front() == 'B' && out.data.back() == 'B');
  assert(out.total == 5000 && out.length == 4096 && out.etag == "\"B\"");
  assert(staging.poll(111, take, out) == StagingStatus::IDLE && takes == 2);

  auto accepted = [](const UploadRequest &) { return SubmitStatus::ACCEPTED; };
  for (auto status : {TakeStatus::BUSY, TakeStatus::NONE}) {
    assert(staging.start("C", 200, 10, accepted));
    auto transient = [status](UploadResult &r) { r.data = {'z'}; return status; };
    assert(staging.poll(201, transient, out) == StagingStatus::PENDING);
    assert(staging.poll(210, transient, out) == StagingStatus::FAILED);
    assert(out.data.front() == 'B');
  }
  for (auto status : {TakeStatus::EXPIRED, TakeStatus::READY}) {
    assert(staging.start("C", 200, 10, accepted));
    auto failure = [status](UploadResult &r) { r.data = {'z'}; return status; };
    assert(staging.poll(201, failure, out) == StagingStatus::FAILED);
    assert(out.data.front() == 'B');
  }
  auto busy = [](const UploadRequest &) { return SubmitStatus::BUSY; };
  assert(!staging.start("C", 200, 10, busy));
  assert(staging.poll(200, take, out) == StagingStatus::IDLE);
  puts("ok    upload staging");
}
