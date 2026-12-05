// Host-driven hardened transfer session. Composes admission, worker
// submit/take, reply collector and startup collector behind injected
// display/worker boundaries. No real UART, HTTP or timing.
#include "upload_session.h"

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
  // worker
  SubmitStatus submit_status{SubmitStatus::ACCEPTED};
  TakeStatus take_status{TakeStatus::NONE};
  UploadResult take_result{};
  UploadRequest last_request{};
  int submit_calls{0};
  int take_calls{0};
  // display
  bool begin_ok{true};
  int begin_calls{0};
  uint32_t begin_total{0};
  int send_calls{0};
  uint32_t last_send_offset{0};
  uint32_t last_send_len{0};
  std::vector<uint8_t> last_sent;
  int abort_calls{0};
  // reply/startup byte stream
  bool reply_window{false};
  std::deque<uint8_t> bytes;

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
  bool display_begin(uint32_t total) {
    ++begin_calls;
    begin_total = total;
    return begin_ok;
  }
  bool display_send(uint32_t offset, const uint8_t *data, uint32_t len) {
    ++send_calls;
    last_send_offset = offset;
    last_send_len = len;
    last_sent.assign(data, data + len);
    return true;
  }
  void display_abort() { ++abort_calls; }
  bool reply_ready() const { return reply_window; }
  bool read_byte(uint8_t &b) {
    if (bytes.empty()) return false;
    b = bytes.front();
    bytes.pop_front();
    return true;
  }
};

UploadResult ok_result(uint32_t total, uint32_t len, const std::string &etag, uint8_t fill = 0xAA) {
  UploadResult r;
  r.ok = true;
  r.total = total;
  r.length = len;
  r.etag = etag;
  r.data.assign(len, fill);
  return r;
}

void push(FakeTransport &t, std::initializer_list<uint8_t> bytes) {
  for (uint8_t b : bytes) t.bytes.push_back(b);
}

}  // namespace

static void test_normal_multi_block_completion() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t);
  // accept + stage block 0
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  assert(s.state() == HardenedUploadSessionState::STAGING);
  assert(t.submit_calls == 1);
  assert(t.begin_calls == 0);  // no display side effect before staging
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"");
  s.step();
  assert(s.state() == HardenedUploadSessionState::SENDING);
  assert(t.begin_calls == 1);
  assert(t.begin_total == 9000);
  assert(t.send_calls == 1);
  assert(t.last_send_offset == 0);
  assert(t.last_send_len == 4096);

  // ACK first block -> submit pinned next range
  t.reply_window = true;
  push(t, {0x05});
  t.take_status = TakeStatus::NONE;
  s.step();
  assert(s.state() == HardenedUploadSessionState::STAGING_NEXT);
  assert(t.submit_calls == 2);
  assert(t.last_request.start == 4096);
  assert(t.last_request.end == 8191);
  assert(t.last_request.expected_total == 9000);
  assert(t.last_request.pin == "\"v1\"");
  t.reply_window = false;

  // stage and send second block
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"", 0xBB);
  s.step();
  assert(t.send_calls == 2);
  assert(t.last_send_offset == 4096);
  assert(t.last_send_len == 4096);

  // ACK second block -> final range
  t.reply_window = true;
  t.bytes.clear();
  push(t, {0x05});
  t.take_status = TakeStatus::NONE;
  s.step();
  assert(t.submit_calls == 3);
  assert(t.last_request.start == 8192);
  assert(t.last_request.end == 8999);
  t.reply_window = false;
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 808, "\"v1\"", 0xCC);
  s.step();
  assert(t.send_calls == 3);
  assert(t.last_send_offset == 8192);
  assert(t.last_send_len == 808);

  // Final ACK then startup confirmation
  t.reply_window = true;
  t.bytes.clear();
  push(t, {0x05});
  s.step();
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  assert(!s.confirmed());
  t.reply_window = false;
  push(t, {0x88, 0xFF, 0xFF, 0xFF});
  s.step();
  assert(s.state() == HardenedUploadSessionState::CONFIRMED);
  assert(s.confirmed());
  assert(t.abort_calls == 0);
}

static void test_failed_staging_no_side_effects() {
  FakeTransport t;
  t.submit_status = SubmitStatus::REJECTED;
  HardenedUploadSession<FakeTransport> s(t);
  assert(!s.begin("https://x/fw.tft", 9000, 5000));
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(t.begin_calls == 0);
  assert(t.send_calls == 0);
  assert(t.abort_calls == 0);

  // also failed when staged result is bad
  FakeTransport t2;
  HardenedUploadSession<FakeTransport> s2(t2);
  assert(s2.begin("https://x/fw.tft", 9000, 5000));
  t2.take_status = TakeStatus::READY;
  t2.take_result.ok = false;
  s2.step();
  assert(s2.state() == HardenedUploadSessionState::FAILED);
  assert(t2.begin_calls == 0);
  assert(t2.send_calls == 0);
}

static void test_invalid_reply_aborts() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"");
  s.step();
  assert(s.state() == HardenedUploadSessionState::SENDING);
  t.reply_window = true;
  push(t, {0x09});
  s.step();
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(t.abort_calls == 1);
  assert(!s.confirmed());
}

static void test_expired_block_fails() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::EXPIRED;
  s.step();
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(t.begin_calls == 0);
}

static void test_bounded_resume() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"");
  s.step();
  // resume to offset 100
  t.reply_window = true;
  push(t, {0x08, 100, 0, 0, 0});
  t.take_status = TakeStatus::NONE;
  s.step();
  assert(s.state() == HardenedUploadSessionState::STAGING_NEXT);
  assert(t.last_request.start == 100);
  assert(t.last_request.end == 4195);
  assert(t.last_request.expected_total == 9000);
  assert(t.last_request.pin == "\"v1\"");
  t.reply_window = false;
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"", 0xDD);
  s.step();
  assert(t.last_send_offset == 100);
  assert(t.last_send_len == 4096);

  // exhaust resume budget: second nonzero resume should fail
  t.reply_window = true;
  t.bytes.clear();
  push(t, {0x08, 200, 0, 0, 0});
  t.take_status = TakeStatus::NONE;
  s.step();
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(t.abort_calls == 1);
}

static void test_missing_restart_times_out() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t, /*deadline_ms=*/1000, /*startup_deadline_ms=*/500);
  assert(s.begin("https://x/fw.tft", 4096, 1000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(4096, 4096, "\"v1\"");
  s.step();  // stage + send
  t.reply_window = true;
  push(t, {0x05});
  s.step();  // final advance -> waiting startup
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  t.reply_window = false;
  // no startup bytes, time passes beyond startup deadline
  t.now_ms_value = 2000;
  s.step();
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(!s.confirmed());
  assert(t.abort_calls == 1);
}

int main() {
  test_normal_multi_block_completion();
  test_failed_staging_no_side_effects();
  test_invalid_reply_aborts();
  test_expired_block_fails();
  test_bounded_resume();
  test_missing_restart_times_out();
  puts("ok    upload session");
}
