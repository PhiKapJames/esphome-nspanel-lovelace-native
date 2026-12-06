// Standalone hardened upload worker handoff. Exercises the single-slot
// submit/claim/publish state machine with a fake monotonic clock, a fake
// mutex/task boundary and an injected fetch. No production uploader caller.
#include "upload_worker.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <sys/wait.h>
#include <unistd.h>
#include <string>

using namespace esphome::nspanel_lovelace;

namespace {
struct Fake {
  uint64_t clock{0};
  bool held{false};
  bool mutex_ready{false};
  int mutex_inits{0};
  int mutex_deinits{0};
  bool mutex_ok{true};
  bool task_ok{true};
  int task_creates{0};
  bool fetch_ok{true};
  bool fetch_advance{false};
  uint64_t fetch_to{0};
  uint32_t fetch_len{0};
  uint32_t fetch_total{5000};
  std::string fetch_etag{"\"v1\""};
  uint8_t fill{0};
};

UploadRequest make_req(uint64_t timeout) {
  UploadRequest r;
  r.url = "https://example.test/file";
  r.timeout = timeout;
  r.end = 4095;  // a full 4096-byte block
  return r;
}
}  // namespace

template <int N> struct FakeHooks {
  inline static Fake g{};
  static bool mutex_init() {
    ++g.mutex_inits;
    if (!g.mutex_ok) return false;
    g.mutex_ready = true;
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
  static void notify_wait(std::optional<uint64_t>) {}
  static bool create_task(void (*)(void *), void *) { ++g.task_creates; return g.task_ok; }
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

template <int N> struct TaskHooks : FakeHooks<20 + N> {
  using Base = FakeHooks<20 + N>;
  inline static void (*entry)(void *) = nullptr;
  inline static void *arg = nullptr;
  inline static bool pending = false;
  inline static int waits = 0;
  inline static int clocks = 0;
  inline static UploadWorker<TaskHooks<N>> *worker = nullptr;

  static bool create_task(void (*fn)(void *), void *value) { entry = fn; arg = value; return true; }
  static void notify() { pending = true; }
  static uint64_t now() {
    ++clocks;
    if (N == 1 && clocks == 4) Base::g.clock = 10;
    return Base::g.clock;
  }
  static void notify_wait(uint64_t ticks) {
    notify_wait(ticks == 0 ? std::optional<uint64_t>{} : std::optional<uint64_t>{ticks});
  }
  static void notify_wait(std::optional<uint64_t> ticks) {
    ++waits;
    if (waits == 1) {
      assert(!ticks && pending);  // notification survives submission before task starts
      pending = false;
      return;
    }
    if (N != 1 && waits == 2) {
      assert(ticks && *ticks == (N == 2 ? 10 : UINT64_MAX));
      Base::g.clock = *ticks;
      return;  // timed wait expires; the worker must reap before waiting again
    }
    UploadResult result;
    assert(!ticks && worker->try_take(result) == TakeStatus::NONE);
    std::_Exit(0);
  }
};

template <int N> void test_task_wait(uint64_t timeout) {
  using H = TaskHooks<N>;
  static UploadWorker<H> worker;
  H::worker = &worker;
  H::g.fetch_len = 4096;
  assert(start_worker(worker));
  assert(worker.try_submit(make_req(timeout)) == SubmitStatus::ACCEPTED);
  const pid_t child = fork();
  assert(child >= 0);
  if (child == 0) {
    alarm(5);
    H::entry(H::arg);
    std::_Exit(1);
  }
  int status = 0;
  assert(waitpid(child, &status, 0) == child);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

int main() {
  test_task_wait<1>(10);
  test_task_wait<2>(10);
  test_task_wait<3>(UINT64_MAX);
  // Failed startup leaves the policy available for a later successful start.
  {
    auto &state = FakeHooks<9>::g;
    static UploadWorker<FakeHooks<9>> worker;
    state.mutex_ok = false;
    assert(!start_worker(worker));
    assert(!worker.available() && state.mutex_inits == 1 && state.mutex_deinits == 0 && state.task_creates == 0);
    state.mutex_ok = true;
    state.task_ok = false;
    assert(!start_worker(worker));
    assert(!worker.available() && state.mutex_inits == 2 && state.mutex_deinits == 1 && state.task_creates == 1);
    state.task_ok = true;
    assert(start_worker(worker));
    assert(worker.available() && state.mutex_inits == 3 && state.mutex_deinits == 1 && state.task_creates == 2);
  }
  // Red test: submit A at 100 for 10 ticks; the fetch advances the clock to 110;
  // B is rejected while A still owns resources with no result; after cleanup
  // (publish, which drops A's now-expired result) B is accepted.
  auto &g = FakeHooks<0>::g;
  g.clock = 100;
  static UploadWorker<FakeHooks<0>> w;
  assert(start_worker(w));
  assert(w.available());
  assert(!start_worker(w));
  UploadWorker<FakeHooks<0>> conflict;
  assert(!start_worker(conflict));
  assert(!conflict.available());
  assert(g.mutex_inits == 1 && g.mutex_deinits == 0 && g.task_creates == 1 && g.mutex_ready);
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
  {
    auto &g = FakeHooks<1>::g;
    g.clock = 100;
    g.fetch_len = 4096;
    g.fill = 'y';
    static UploadWorker<FakeHooks<1>> s;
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

  }

  // Expired unread result is replaced: a submit past the deadline reaps it.
  {
    auto &g = FakeHooks<2>::g;
    g.clock = 100;
    g.fetch_len = 4096;
    g.fill = 'z';
    static UploadWorker<FakeHooks<2>> e;
    assert(start_worker(e));
    assert(e.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);
    assert(e.try_claim(req));
    assert(e.run_fetch());
    e.publish();  // RESULT with deadline 110
    g.clock = 105;
    assert(e.try_submit(make_req(10)) == SubmitStatus::REJECTED);  // live unread result still holds the slot
    g.clock = 110;
    assert(e.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);  // reaps the expired unread result

  }

  // An expired unread result is also reported as EXPIRED with no bytes on take.
  {
    auto &g = FakeHooks<3>::g;
    g.clock = 200;
    g.fetch_len = 4096;
    g.fill = 'z';
    static UploadWorker<FakeHooks<3>> x;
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

  }

  // A claim after the deadline skips the already-expired unclaimed request.
  {
    auto &g = FakeHooks<4>::g;
    g.clock = 300;
    static UploadWorker<FakeHooks<4>> k;
    assert(start_worker(k));
    assert(k.try_submit(make_req(5)) == SubmitStatus::ACCEPTED);  // deadline 305
    g.clock = 305;
    assert(!k.try_claim(req));  // expired unclaimed -> skipped
    assert(k.try_submit(make_req(5)) == SubmitStatus::ACCEPTED);  // slot free again

  }

  // Mutex contention: try_submit/try_take use zero lock wait and report BUSY.
  {
    auto &g = FakeHooks<5>::g;
    g.clock = 100;
    static UploadWorker<FakeHooks<5>> m;
    assert(start_worker(m));
    g.held = true;  // another holder owns the mutex
    assert(m.try_submit(make_req(10)) == SubmitStatus::BUSY);
    UploadResult busy;
    assert(m.try_take(busy) == TakeStatus::BUSY);
    g.held = false;
    assert(m.try_submit(make_req(10)) == SubmitStatus::ACCEPTED);  // lock released

  }

  // Task creation failure: the mutex is rolled back and availability withheld.
  {
    auto &g = FakeHooks<6>::g;
    g.task_ok = false;
    UploadWorker<FakeHooks<6>> tf;
    assert(!start_worker(tf));
    assert(!tf.available());
    assert(g.mutex_inits == 1 && g.mutex_deinits == 1);  // rollback
    assert(tf.try_submit(make_req(10)) == SubmitStatus::REJECTED);

  }

  // Failure payload isolation: a failed fetch publishes an empty result carrying
  // none of the previous success's bytes.
  {
    auto &g = FakeHooks<7>::g;
    g.clock = 100;
    g.fetch_len = 4096;
    g.fill = 'a';
    static UploadWorker<FakeHooks<7>> f;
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

  }

  // Reject untrusted fetch metadata before copying staged bytes.
  auto check_fetch = [&](UploadRequest request, uint32_t length, uint32_t total,
                         const std::string &etag, bool valid) {
    auto &g = FakeHooks<10>::g;
    static UploadWorker<FakeHooks<10>> worker;
    static const bool started = start_worker(worker);
    assert(started);
    g.fetch_len = length;
    g.fetch_total = total;
    g.fetch_etag = etag;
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
  {
    auto &g = FakeHooks<8>::g;
    g.clock = 100;
    static UploadWorker<FakeHooks<8>> o;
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

  }

  puts("ok    upload worker handoff");
}
