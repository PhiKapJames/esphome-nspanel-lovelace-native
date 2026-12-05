// Standalone hardened upload worker handoff. Exercises the single-slot
// submit/claim/publish state machine with a fake monotonic clock, a fake
// mutex/task boundary and an injected fetch. No production uploader caller.
#include "upload_worker.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>

using namespace esphome::nspanel_lovelace;

namespace {
struct Fake {
  uint64_t clock{0};
  bool held{false};
  bool mutex_ready{false};
  int mutex_inits{0};
  int mutex_deinits{0};
  bool task_ok{true};
  bool fetch_ok{true};
  bool fetch_advance{false};
  uint64_t fetch_to{0};
  uint32_t fetch_len{0};
  uint32_t fetch_total{5000};
  std::string fetch_etag{"\"v1\""};
  uint8_t fill{0};
};
Fake g;

UploadRequest make_req(uint64_t timeout) {
  UploadRequest r;
  r.url = "https://example.test/file";
  r.timeout = timeout;
  r.end = 4095;  // a full 4096-byte block
  return r;
}
}  // namespace

struct FakeHooks {
  static bool mutex_init() {
    g.mutex_ready = true;
    ++g.mutex_inits;
    return true;
  }
  static void mutex_deinit() {
    g.mutex_ready = false;
    ++g.mutex_deinits;
  }
  static bool mutex_try_lock() {
    if (g.held || !g.mutex_ready) return false;
    g.held = true;
    return true;
  }
  static void mutex_lock() { g.held = true; }
  static void mutex_unlock() { g.held = false; }
  static uint64_t now() { return g.clock; }
  static void notify() {}
  static void notify_wait(uint64_t) {}
  static bool create_task(void (*)(void *), void *) { return g.task_ok; }
  static bool fetch(const UploadRequest &, uint8_t *buf, size_t cap, uint32_t &total, uint32_t &length,
                    std::string &etag) {
    if (g.fetch_advance) g.clock = g.fetch_to;
    length = g.fetch_len;
    total = g.fetch_total;
    etag = g.fetch_etag;
    for (uint32_t i = 0; i < length && i < cap; ++i) buf[i] = g.fill;
    return g.fetch_ok;
  }
};

int main() {
  // Red test: submit A at 100 for 10 ticks; the fetch advances the clock to 110;
  // B is rejected while A still owns resources with no result; after cleanup
  // (publish, which drops A's now-expired result) B is accepted.
  g = Fake{};
  g.clock = 100;
  UploadWorker<FakeHooks> w;
  assert(start_worker(w));
  assert(w.available());
  assert(w.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);
  UploadRequest req;
  assert(w.try_claim(req));
  g.fetch_len = 4096;
  g.fill = 'x';
  g.fetch_advance = true;
  g.fetch_to = 110;
  assert(w.run_fetch());  // advances the clock to 110 while A owns the slot
  assert(g.clock == 110);
  assert(w.try_submit(make_req(10)) == SubmitStatus::REJECTED);  // A still owns resources, no result
  w.publish();                                                   // expired at 110 -> dropped, slot freed
  assert(w.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);  // B accepted after cleanup

  // Success: fetched bytes transfer exactly once and the second take sees NONE.
  g = Fake{};
  g.clock = 100;
  g.fetch_len = 4096;
  g.fill = 'y';
  UploadWorker<FakeHooks> s;
  assert(start_worker(s));
  assert(s.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);
  assert(s.try_claim(req));
  assert(s.run_fetch());
  s.publish();
  UploadResult res;
  assert(s.try_take(res) == TakeStatus::READY);
  assert(res.ok && res.length == 4096 && res.total == 5000 && res.etag == "\"v1\"");
  assert(res.data.size() == 4096 && res.data.front() == static_cast<uint8_t>('y') &&
         res.data.back() == static_cast<uint8_t>('y'));
  UploadResult again;
  assert(s.try_take(again) == TakeStatus::NONE);  // one-time transfer

  // Expired unread result is replaced: a submit past the deadline reaps it.
  g = Fake{};
  g.clock = 100;
  g.fetch_len = 4096;
  g.fill = 'z';
  UploadWorker<FakeHooks> e;
  assert(start_worker(e));
  assert(e.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);
  assert(e.try_claim(req));
  assert(e.run_fetch());
  e.publish();  // RESULT with deadline 110
  g.clock = 105;
  assert(e.try_submit(make_req(10)) == SubmitStatus::REJECTED);  // live unread result still holds the slot
  g.clock = 110;
  assert(e.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);  // reaps the expired unread result

  // An expired unread result is also reported as EXPIRED with no bytes on take.
  g = Fake{};
  g.clock = 200;
  g.fetch_len = 4096;
  g.fill = 'z';
  UploadWorker<FakeHooks> x;
  assert(start_worker(x));
  assert(x.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);
  assert(x.try_claim(req));
  assert(x.run_fetch());
  x.publish();  // deadline 210
  g.clock = 211;
  UploadResult stale;
  stale.data.assign(8, static_cast<uint8_t>('Q'));  // must not be filled by the worker
  assert(x.try_take(stale) == TakeStatus::EXPIRED);
  assert(stale.data.size() == 8);  // untouched: no bytes handed over

  // A claim after the deadline skips the already-expired unclaimed request.
  g = Fake{};
  g.clock = 300;
  UploadWorker<FakeHooks> k;
  assert(start_worker(k));
  assert(k.try_submit(make_req(5)) == SubmitStatus::ACCEPTED);  // deadline 305
  g.clock = 305;
  assert(!k.try_claim(req));  // expired unclaimed -> skipped
  assert(k.try_submit(make_req(5)) == SubmitStatus::ACCEPTED);  // slot free again

  // Mutex contention: try_submit/try_take use zero lock wait and report BUSY.
  g = Fake{};
  g.clock = 100;
  UploadWorker<FakeHooks> m;
  assert(start_worker(m));
  g.held = true;  // another holder owns the mutex
  assert(m.try_submit(make_req(10)) == SubmitStatus::BUSY);
  UploadResult busy;
  assert(m.try_take(busy) == TakeStatus::BUSY);
  g.held = false;
  assert(m.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);  // lock released

  // Task creation failure: the mutex is rolled back and availability withheld.
  g = Fake{};
  g.task_ok = false;
  UploadWorker<FakeHooks> tf;
  assert(!start_worker(tf));
  assert(!tf.available());
  assert(g.mutex_inits == 1 && g.mutex_deinits == 1);  // rollback
  assert(tf.try_submit(make_req(10)) == SubmitStatus::REJECTED);

  // Failure payload isolation: a failed fetch publishes an empty result carrying
  // none of the previous success's bytes.
  g = Fake{};
  g.clock = 100;
  g.fetch_len = 4096;
  g.fill = 'a';
  UploadWorker<FakeHooks> f;
  assert(start_worker(f));
  assert(f.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);
  assert(f.try_claim(req));
  assert(f.run_fetch());
  f.publish();
  UploadResult good;
  assert(f.try_take(good) == TakeStatus::READY && good.ok && good.data.size() == 4096);
  assert(f.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);  // next block into the same staging
  assert(f.try_claim(req));
  g.fetch_ok = false;
  g.fill = 'b';
  g.fetch_len = 16;  // failed fetch partially overwrites staging
  assert(!f.run_fetch());
  f.publish();
  UploadResult bad;
  assert(f.try_take(bad) == TakeStatus::READY);
  assert(!bad.ok && bad.data.empty() && bad.length == 0);  // no partial or leftover bytes

  // Reject untrusted fetch metadata before copying staged bytes.
  auto check_fetch = [&](UploadRequest request, uint32_t length, uint32_t total,
                         const std::string &etag, bool valid) {
    g = Fake{};
    g.fetch_len = length;
    g.fetch_total = total;
    g.fetch_etag = etag;
    UploadWorker<FakeHooks> worker;
    assert(start_worker(worker));
    assert(worker.try_submit(request) == SubmitStatus::ACCEPTED);
    assert(worker.try_claim(req));
    assert(worker.run_fetch() == valid);
    worker.publish();
    UploadResult result;
    assert(worker.try_take(result) == TakeStatus::READY);
    assert(result.ok == valid);
    if (valid) assert(result.data.size() == length && result.total == total && result.etag == etag);
    else assert(result.data.empty() && result.length == 0 && result.total == 0 && result.etag.empty());
  };
  check_fetch(make_req(10), 4097, 5000, "\"v1\"", false);
  check_fetch(make_req(10), 4095, 5000, "\"v1\"", false);
  check_fetch(make_req(10), 4096, 4095, "\"v1\"", false);
  check_fetch(make_req(10), 4096, 134217729, "\"v1\"", false);
  check_fetch(make_req(10), 4096, 5000, std::string(257, 'e'), false);
  check_fetch(make_req(10), 4096, 5000, "weak", false);
  UploadRequest short_first = make_req(10);
  short_first.end = 4095;
  check_fetch(short_first, 4096, 4096, "\"v1\"", true);
  // The validator's minimum total is 4096, so clipping requires a larger requested end;
  // the worker's 4096-byte request limit makes this impossible for a first block.
  UploadRequest follow = make_req(10);
  follow.start = 4096; follow.end = 4999; follow.expected_total = 5000; follow.pin = "\"v1\"";
  check_fetch(follow, 904, 5000, "\"v1\"", true);
  check_fetch(follow, 903, 5000, "\"v1\"", false);
  check_fetch(follow, 904, 5001, "\"v1\"", false);
  check_fetch(follow, 904, 5000, "\"other\"", false);

  // Oversize / malformed requests are rejected before the slot is used.
  g = Fake{};
  g.clock = 100;
  UploadWorker<FakeHooks> o;
  assert(start_worker(o));
  UploadRequest big_url = make_req(10);
  big_url.url = std::string(kUploadUrlMax + 1, 'u');
  assert(o.try_submit(big_url) == SubmitStatus::REJECTED);
  UploadRequest big_pin = make_req(10);
  big_pin.pin = std::string(kUploadPinMax + 1, 'p');
  assert(o.try_submit(big_pin) == SubmitStatus::REJECTED);
  UploadRequest big_range = make_req(10);
  big_range.end = kUploadBlockMax;  // 4097 bytes
  assert(o.try_submit(big_range) == SubmitStatus::REJECTED);
  UploadRequest zero_timeout = make_req(0);
  assert(o.try_submit(zero_timeout) == SubmitStatus::REJECTED);
  assert(o.try_submit(make_req(UINT64_MAX)) == SubmitStatus::REJECTED);  // deadline would overflow
  assert(o.try_submit(make_req(UINT64_MAX - g.clock)) == SubmitStatus::ACCEPTED);  // maximum deadline

  puts("ok    upload worker handoff");
}
