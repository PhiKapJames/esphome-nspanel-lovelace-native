// Host-driven loop/transport seam for hardened upload binding. No UART/HTTP.
#include "upload_binding.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

using namespace esphome::nspanel_lovelace;

namespace {

struct FakeTransport {
  uint64_t now_ms_value{0};
  uint64_t now_ms() const { return now_ms_value; }
  SubmitStatus submit_status{SubmitStatus::ACCEPTED};
  TakeStatus take_status{TakeStatus::NONE};
  UploadResult take_result{};
  UploadRequest last_request{};
  int submit_calls{0};
  int take_calls{0};
  bool begin_ok{true};
  int begin_calls{0};
  uint32_t begin_total{0};
  int send_calls{0};
  int abort_calls{0};
  bool reply_window_complete{false};
  std::deque<uint8_t> bytes;

  SubmitStatus submit(const UploadRequest &req) { ++submit_calls; last_request = req; return submit_status; }
  TakeStatus take(UploadResult &out) { ++take_calls; if (take_status == TakeStatus::READY) out = take_result; return take_status; }
  bool display_begin(uint32_t total) { ++begin_calls; begin_total = total; return begin_ok; }
  bool display_send(uint32_t, const uint8_t *, uint32_t) { ++send_calls; return true; }
  void display_abort() { ++abort_calls; }
  bool reply_complete() const { return reply_window_complete; }
  bool read_byte(uint8_t &b) {
    if (bytes.empty()) return false;
    b = bytes.front();
    bytes.pop_front();
    return true;
  }
};

UploadResult ok_result(uint32_t total, uint32_t len, const std::string &etag) {
  UploadResult r;
  r.ok = true;
  r.total = total;
  r.length = len;
  r.etag = etag;
  r.data.assign(len, 0xAA);
  return r;
}

void push(FakeTransport &t, std::initializer_list<uint8_t> bytes) {
  for (uint8_t b : bytes) t.bytes.push_back(b);
}

static void test_loop_driven_binding_completes() {
  FakeTransport t;
  HardenedUploadBinding<FakeTransport> b(t);
  assert(!b.active());
  assert(b.begin("https://x/fw.tft", 4096, 5000));
  assert(b.active());
  assert(b.state() == HardenedUploadSessionState::STAGING);
  assert(t.begin_calls == 0);  // no UART/display mutation before staged block 0

  // loop ticks while worker busy
  t.take_status = TakeStatus::NONE;
  b.tick();
  assert(b.active());
  assert(t.begin_calls == 0);

  // block 0 staged -> display begins and first block sent
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(4096, 4096, "\"v1\"");
  b.tick();
  assert(b.active());
  assert(b.state() == HardenedUploadSessionState::SENDING);
  assert(t.begin_calls == 1);
  assert(t.send_calls == 1);

  // reply boundary + startup marker across scheduler ticks
  t.reply_window_complete = true;
  push(t, {0x05});
  b.tick();
  assert(b.state() == HardenedUploadSessionState::WAITING_STARTUP);
  t.reply_window_complete = false;
  push(t, {0x88, 0xFF, 0xFF, 0xFF});
  b.tick();
  assert(!b.active());
  assert(b.confirmed());
  assert(t.abort_calls == 0);
}

static void test_loop_driven_binding_fails_closed() {
  FakeTransport t;
  t.submit_status = SubmitStatus::REJECTED;
  HardenedUploadBinding<FakeTransport> b(t);
  assert(!b.begin("https://x/fw.tft", 4096, 5000));
  assert(!b.active());
  assert(b.state() == HardenedUploadSessionState::FAILED);
  assert(t.begin_calls == 0);
  assert(t.send_calls == 0);
  assert(t.abort_calls == 0);
}

}  // namespace

int main() {
  test_loop_driven_binding_completes();
  test_loop_driven_binding_fails_closed();
  puts("ok    upload binding");
}
