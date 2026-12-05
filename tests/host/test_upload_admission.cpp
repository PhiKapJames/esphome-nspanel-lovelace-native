#include "upload_admission.h"

#include <cassert>
#include <cstdio>
#include <cstdint>
#include <optional>
#include <vector>

using namespace esphome::nspanel_lovelace;

namespace {

struct FakeWorker {
  SubmitStatus submit_status{SubmitStatus::ACCEPTED};
  std::vector<TakeStatus> take_statuses;
  UploadResult take_result{};
  size_t take_index{0};
  UploadRequest last_request{};
  int submit_calls{0};
  int take_calls{0};

  SubmitStatus submit(const UploadRequest &req) {
    ++submit_calls;
    last_request = req;
    return submit_status;
  }

  TakeStatus take(UploadResult &out) {
    ++take_calls;
    if (take_index < take_statuses.size()) {
      auto s = take_statuses[take_index++];
      if (s == TakeStatus::READY) out = take_result;
      return s;
    }
    return take_statuses.empty() ? TakeStatus::NONE : take_statuses.back();
  }
};

}  // namespace

int main() {
  // Admission failure: submit rejected => no staged result, no mutation possible.
  {
    FakeWorker w;
    w.submit_status = SubmitStatus::REJECTED;
    uint64_t now = 100;
    int sleeps = 0;
    auto result = upload_stage_first_block(
        "https://example.test/fw.tft", 5000,
        [&](const UploadRequest &r) { return w.submit(r); },
        [&](UploadResult &r) { return w.take(r); },
        [&]() { return now; },
        [&](uint32_t) { ++sleeps; now += 100; });
    assert(!result.ok);
    assert(w.submit_calls == 1);
    assert(w.take_calls == 0);
    assert(w.last_request.url == "https://example.test/fw.tft");
    assert(w.last_request.start == 0);
    assert(w.last_request.end == kUploadBlockMax - 1);
    assert(w.last_request.expected_total == 0);
    assert(w.last_request.pin.empty());
    assert(w.last_request.timeout == 5000);
  }

  // Valid first block staged.
  {
    FakeWorker w;
    w.take_statuses = {TakeStatus::BUSY, TakeStatus::NONE, TakeStatus::READY};
    w.take_result.ok = true;
    w.take_result.data = std::vector<uint8_t>(4096, 0xAB);
    w.take_result.total = 9000;
    w.take_result.length = 4096;
    w.take_result.etag = "\"v1\"";
    uint64_t now = 1000;
    int sleeps = 0;
    auto result = upload_stage_first_block(
        "https://example.test/fw.tft", 5000,
        [&](const UploadRequest &r) { return w.submit(r); },
        [&](UploadResult &r) { return w.take(r); },
        [&]() { return now; },
        [&](uint32_t) { ++sleeps; now += 50; });
    assert(result.ok);
    assert(result.length == 4096);
    assert(result.total == 9000);
    assert(result.etag == "\"v1\"");
    assert(result.data.size() == 4096);
    assert(result.data.front() == 0xAB);
    assert(sleeps == 2);  // slept on BUSY and NONE
  }

  // Timeout / late result: deadline passes while pending => fail, no bytes.
  {
    FakeWorker w;
    w.take_statuses = {TakeStatus::NONE, TakeStatus::NONE, TakeStatus::NONE};
    uint64_t now = 0;
    auto result = upload_stage_first_block(
        "https://example.test/fw.tft", 100,
        [&](const UploadRequest &r) { return w.submit(r); },
        [&](UploadResult &r) { return w.take(r); },
        [&]() { return now; },
        [&](uint32_t) { now += 60; });
    assert(!result.ok);
    assert(result.data.empty());
  }

  // Worker reports READY but result not ok => fail.
  {
    FakeWorker w;
    w.take_statuses = {TakeStatus::READY};
    w.take_result.ok = false;
    uint64_t now = 0;
    auto result = upload_stage_first_block(
        "https://example.test/fw.tft", 100,
        [&](const UploadRequest &r) { return w.submit(r); },
        [&](UploadResult &r) { return w.take(r); },
        [&]() { return now; },
        [&](uint32_t) { now += 1; });
    assert(!result.ok);
  }

  puts("ok    upload admission");
}
