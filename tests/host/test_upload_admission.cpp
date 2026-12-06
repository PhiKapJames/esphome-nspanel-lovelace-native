#include "upload_admission.h"

#include <cassert>
#include <cstdio>
#include <cstdint>

using namespace esphome::nspanel_lovelace;

namespace {

struct FakeWorker {
  SubmitStatus submit_status{SubmitStatus::ACCEPTED};
  TakeStatus take_status{TakeStatus::NONE};
  UploadResult take_result{};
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
    if (take_status == TakeStatus::READY) out = take_result;
    return take_status;
  }
};

}  // namespace

int main() {
  // Submit is nonblocking and records block-0 request; no take before accepted submission.
  {
    FakeWorker w;
    HardenedUploadAdmission a;
    uint64_t now = 100;
    assert(a.submit("https://example.test/fw.tft", 5000,
                    [&](const UploadRequest &r) { return w.submit(r); },
                    [&]() { return now; }));
    assert(a.state() == HardenedUploadAdmission::State::PENDING);
    assert(w.submit_calls == 1);
    assert(w.take_calls == 0);
    assert(w.last_request.url == "https://example.test/fw.tft");
    assert(w.last_request.start == 0);
    assert(w.last_request.end == kUploadBlockMax - 1);
    assert(w.last_request.expected_total == 0);
    assert(w.last_request.pin.empty());
    assert(w.last_request.timeout == 5000);
  }

  // Admission failure: submit rejected => no pending session, no polling/take.
  {
    FakeWorker w;
    w.submit_status = SubmitStatus::REJECTED;
    HardenedUploadAdmission a;
    uint64_t now = 100;
    assert(!a.submit("https://example.test/fw.tft", 5000,
                     [&](const UploadRequest &r) { return w.submit(r); },
                     [&]() { return now; }));
    assert(a.state() == HardenedUploadAdmission::State::IDLE);
    assert(w.submit_calls == 1);
    assert(w.take_calls == 0);
    auto s = a.poll([&](UploadResult &r) { return w.take(r); }, [&]() { return now; });
    assert(s == HardenedUploadAdmission::State::IDLE);
    assert(w.take_calls == 0);  // exclusive polling only after accepted submission
  }

  // Scheduler-shaped polling: one poll per step, no blocking loop.
  {
    FakeWorker w;
    w.take_status = TakeStatus::BUSY;
    HardenedUploadAdmission a;
    uint64_t now = 1000;
    assert(a.submit("https://example.test/fw.tft", 5000,
                    [&](const UploadRequest &r) { return w.submit(r); },
                    [&]() { return now; }));
    now += 10;
    assert(a.poll([&](UploadResult &r) { return w.take(r); }, [&]() { return now; }) ==
           HardenedUploadAdmission::State::PENDING);
    w.take_status = TakeStatus::NONE;
    now += 10;
    assert(a.poll([&](UploadResult &r) { return w.take(r); }, [&]() { return now; }) ==
           HardenedUploadAdmission::State::PENDING);
    w.take_status = TakeStatus::READY;
    w.take_result.ok = true;
    w.take_result.data = std::vector<uint8_t>(4096, 0xAB);
    w.take_result.total = 9000;
    w.take_result.length = 4096;
    w.take_result.etag = "\"v1\"";
    now += 10;
    assert(a.poll([&](UploadResult &r) { return w.take(r); }, [&]() { return now; }) ==
           HardenedUploadAdmission::State::STAGED);
    assert(a.result().ok);
    assert(a.result().total == 9000);
    assert(a.result().length == 4096);
    assert(a.result().etag == "\"v1\"");
    assert(a.result().data.size() == 4096);
    assert(a.result().data.front() == 0xAB);
    // No further polling after terminal state.
    int takes_before = w.take_calls;
    assert(a.poll([&](UploadResult &r) { return w.take(r); }, [&]() { return now; }) ==
           HardenedUploadAdmission::State::STAGED);
    assert(w.take_calls == takes_before);
  }

  // Deadline uses nonwrapping monotonic uint64_t ms clock (32-bit millis wrap must not miss deadline).
  {
    FakeWorker w;
    w.take_status = TakeStatus::NONE;
    HardenedUploadAdmission a;
    uint64_t now = 0x00000000FFFFF000ULL;  // near 32-bit wrap
    assert(a.submit("https://example.test/fw.tft", 5000,
                    [&](const UploadRequest &r) { return w.submit(r); },
                    [&]() { return now; }));
    now += 0x2000;  // wraps 32-bit range: 0x100001000, but monotonic uint64_t is +8192ms
    assert(a.poll([&](UploadResult &r) { return w.take(r); }, [&]() { return now; }) ==
           HardenedUploadAdmission::State::FAILED);
    assert(!a.result().ok);
    assert(a.result().data.empty());
  }

  // Worker READY but result not ok => fail closed.
  {
    FakeWorker w;
    w.take_status = TakeStatus::READY;
    w.take_result.ok = false;
    HardenedUploadAdmission a;
    uint64_t now = 0;
    assert(a.submit("https://example.test/fw.tft", 100,
                    [&](const UploadRequest &r) { return w.submit(r); },
                    [&]() { return now; }));
    assert(a.poll([&](UploadResult &r) { return w.take(r); }, [&]() { return now; }) ==
           HardenedUploadAdmission::State::FAILED);
    assert(!a.result().ok);
  }

  // Late/expired take result => failed, no bytes exposed.
  {
    FakeWorker w;
    w.take_status = TakeStatus::EXPIRED;
    HardenedUploadAdmission a;
    uint64_t now = 0;
    assert(a.submit("https://example.test/fw.tft", 100,
                    [&](const UploadRequest &r) { return w.submit(r); },
                    [&]() { return now; }));
    assert(a.poll([&](UploadResult &r) { return w.take(r); }, [&]() { return now; }) ==
           HardenedUploadAdmission::State::FAILED);
    assert(a.result().data.empty());
  }

  puts("ok    upload admission");
}
