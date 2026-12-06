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
  int begin_pending_steps{0};  // >0: return PENDING this many times, then READY/FAILED by begin_ok
  int begin_calls{0};
  uint32_t begin_total{0};
  bool handshake_written{false};
  bool handshake_sent() const { return handshake_written; }
  int send_calls{0};
  uint32_t last_send_offset{0};
  uint32_t last_send_len{0};
  std::vector<uint8_t> last_sent;
  int abort_calls{0};
  // reply/startup byte stream
  bool reply_window_complete{false};
  bool startup_window_ok{true};
  int begin_startup_window_calls{0};
  std::deque<uint8_t> bytes;
  int read_calls{0};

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
  DisplayBeginStatus display_begin(uint32_t total) {
    ++begin_calls;
    begin_total = total;
    // No wake settle in this mock: the first call writes the handshake.
    handshake_written = true;
    if (begin_pending_steps > 0) {
      --begin_pending_steps;
      return DisplayBeginStatus::PENDING;
    }
    return begin_ok ? DisplayBeginStatus::READY : DisplayBeginStatus::FAILED;
  }
  bool display_send(uint32_t offset, const uint8_t *data, uint32_t len) {
    ++send_calls;
    last_send_offset = offset;
    last_send_len = len;
    last_sent.assign(data, data + len);
    return true;
  }
  void display_wake() {}
  bool failed() const { return false; }
  void display_abort() { ++abort_calls; }
  bool reply_complete() const { return reply_window_complete; }
  bool begin_startup_window() { ++begin_startup_window_calls; return startup_window_ok; }
  bool read_byte(uint8_t &b) {
    ++read_calls;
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
  t.reply_window_complete = true;
  push(t, {0x05});
  t.take_status = TakeStatus::NONE;
  s.step();
  assert(s.state() == HardenedUploadSessionState::STAGING_NEXT);
  assert(t.submit_calls == 2);
  assert(t.last_request.start == 4096);
  assert(t.last_request.end == 8191);
  assert(t.last_request.expected_total == 9000);
  assert(t.last_request.pin == "\"v1\"");
  t.reply_window_complete = false;

  // stage and send second block
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"", 0xBB);
  s.step();
  assert(t.send_calls == 2);
  assert(t.last_send_offset == 4096);
  assert(t.last_send_len == 4096);

  // ACK second block -> final range
  t.reply_window_complete = true;
  t.bytes.clear();
  push(t, {0x05});
  t.take_status = TakeStatus::NONE;
  s.step();
  assert(t.submit_calls == 3);
  assert(t.last_request.start == 8192);
  assert(t.last_request.end == 8999);
  t.reply_window_complete = false;
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 808, "\"v1\"", 0xCC);
  s.step();
  assert(t.send_calls == 3);
  assert(t.last_send_offset == 8192);
  assert(t.last_send_len == 808);

  // Final ACK then startup confirmation
  t.reply_window_complete = true;
  t.bytes.clear();
  push(t, {0x05});
  s.step();
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  assert(!s.confirmed());
  t.reply_window_complete = false;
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
  t.reply_window_complete = true;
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
  t.reply_window_complete = true;
  push(t, {0x08, 100, 0, 0, 0});
  t.take_status = TakeStatus::NONE;
  s.step();
  assert(s.state() == HardenedUploadSessionState::STAGING_NEXT);
  assert(t.last_request.start == 100);
  assert(t.last_request.end == 4195);
  assert(t.last_request.expected_total == 9000);
  assert(t.last_request.pin == "\"v1\"");
  t.reply_window_complete = false;
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"", 0xDD);
  s.step();
  assert(t.last_send_offset == 100);
  assert(t.last_send_len == 4096);

  // exhaust resume budget: second nonzero resume should fail
  t.reply_window_complete = true;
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
  t.reply_window_complete = true;
  push(t, {0x05});
  s.step();  // final advance -> waiting startup
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  t.reply_window_complete = false;
  // no startup bytes, time passes beyond startup deadline
  t.now_ms_value = 2000;
  s.step();
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(!s.confirmed());
  assert(t.abort_calls == 1);
}

static void test_startup_window_outlives_overall_deadline() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t, /*deadline_ms=*/1000, /*startup_deadline_ms=*/500);
  assert(s.begin("https://x/fw.tft", 4096, 1000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(4096, 4096, "\"v1\"");
  s.step();  // stage + send
  t.reply_window_complete = true;
  t.now_ms_value = 900;  // overall deadline nearly exhausted
  push(t, {0x05});
  s.step();  // final advance -> startup window ends at 1400
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  t.reply_window_complete = false;
  t.now_ms_value = 1100;  // past the overall deadline, inside the startup window
  s.step();
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  push(t, {0x88, 0xFF, 0xFF, 0xFF});
  s.step();
  assert(s.state() == HardenedUploadSessionState::CONFIRMED);
  assert(t.abort_calls == 0);
}

static void test_extended_startup_window_still_expires() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t, /*deadline_ms=*/1000, /*startup_deadline_ms=*/500);
  assert(s.begin("https://x/fw.tft", 4096, 1000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(4096, 4096, "\"v1\"");
  s.step();  // stage + send
  t.reply_window_complete = true;
  t.now_ms_value = 900;  // overall deadline nearly exhausted
  push(t, {0x05});
  s.step();  // final advance -> startup window extended to 1400
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  t.reply_window_complete = false;
  t.now_ms_value = 1399;  // past the original deadline, inside the extension
  s.step();
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  t.now_ms_value = 1400;
  s.step();
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(t.abort_calls == 1);
}

static void test_split_resume_embedded_ack_while_window_open() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"");
  s.step();
  t.reply_window_complete = false;
  push(t, {0x08, 0x00});
  s.step();
  assert(s.state() == HardenedUploadSessionState::SENDING);
  assert(t.submit_calls == 1);
  push(t, {0x05, 0x00, 0x00});  // resume offset 0x00000500, contains embedded ACK byte
  s.step();
  assert(s.state() == HardenedUploadSessionState::SENDING);
  t.reply_window_complete = true;
  t.take_status = TakeStatus::NONE;
  s.step();
  assert(s.state() == HardenedUploadSessionState::STAGING_NEXT);
  assert(t.submit_calls == 2);
  assert(t.last_request.start == 0x00000500U);
  assert(t.last_request.expected_total == 9000);
  assert(t.last_request.pin == "\"v1\"");
}

static void test_temporary_no_data_while_window_open() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"");
  s.step();
  t.reply_window_complete = false;
  s.step();
  assert(s.state() == HardenedUploadSessionState::SENDING);
  assert(t.abort_calls == 0);
  push(t, {0x05});
  s.step();
  assert(s.state() == HardenedUploadSessionState::SENDING);
  t.reply_window_complete = true;
  t.take_status = TakeStatus::NONE;
  s.step();
  assert(s.state() == HardenedUploadSessionState::STAGING_NEXT);
}

static void test_truncated_at_true_close_fails_closed() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"");
  s.step();
  t.reply_window_complete = false;
  push(t, {0x08, 0x01});
  s.step();
  assert(s.state() == HardenedUploadSessionState::SENDING);
  t.reply_window_complete = true;
  s.step();
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(t.abort_calls == 1);
}

static void test_empty_at_true_close_fails_closed() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"");
  s.step();
  t.reply_window_complete = true;  // boundary closes with no bytes
  s.step();
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(t.abort_calls == 1);
}

static void test_overlong_and_noisy_input_fail_closed() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"");
  s.step();
  t.reply_window_complete = true;
  for (int i = 0; i < 200; ++i) t.bytes.push_back(0xFF);
  s.step();
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(t.abort_calls == 1);
  assert(t.read_calls < 500);
}

static void test_followup_mismatch_never_sent() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"");
  s.step();
  t.reply_window_complete = true;
  push(t, {0x05});
  t.take_status = TakeStatus::NONE;
  s.step();
  assert(s.state() == HardenedUploadSessionState::STAGING_NEXT);
  t.reply_window_complete = false;
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9001, 4096, "\"v1\"");
  s.step();
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(t.send_calls == 1);
  assert(t.abort_calls == 1);

  FakeTransport t2;
  HardenedUploadSession<FakeTransport> s2(t2);
  assert(s2.begin("https://x/fw.tft", 9000, 5000));
  t2.take_status = TakeStatus::READY;
  t2.take_result = ok_result(9000, 4096, "\"v1\"");
  s2.step();
  t2.reply_window_complete = true;
  push(t2, {0x05});
  t2.take_status = TakeStatus::NONE;
  s2.step();
  t2.reply_window_complete = false;
  t2.take_status = TakeStatus::READY;
  t2.take_result = ok_result(9000, 4096, "\"v1\"");
  t2.take_result.data.assign(10, 0xAA);
  s2.step();
  assert(s2.state() == HardenedUploadSessionState::FAILED);
  assert(t2.send_calls == 1);
  assert(t2.abort_calls == 1);
}

static void test_first_malformed_buffer_no_display_mutation() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "");
  s.step();
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(t.begin_calls == 0);
  assert(t.send_calls == 0);
  assert(t.abort_calls == 0);

  FakeTransport t2;
  HardenedUploadSession<FakeTransport> s2(t2);
  assert(s2.begin("https://x/fw.tft", 9000, 5000));
  t2.take_status = TakeStatus::READY;
  t2.take_result = ok_result(9000, 4096, "\"v1\"");
  t2.take_result.data.assign(100, 0xAA);
  s2.step();
  assert(s2.state() == HardenedUploadSessionState::FAILED);
  assert(t2.begin_calls == 0);
  assert(t2.send_calls == 0);
}

static void test_startup_noise_backlog_preserves_marker_across_steps() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t, /*deadline_ms=*/1000, /*startup_deadline_ms=*/500);
  assert(s.begin("https://x/fw.tft", 4096, 1000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(4096, 4096, "\"v1\"");
  s.step();  // stage + send
  t.reply_window_complete = true;
  push(t, {0x05});
  s.step();  // final advance -> waiting startup
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  t.reply_window_complete = false;

  for (int i = 0; i < 20; ++i) t.bytes.push_back(0x42);  // noise backlog > read cap
  push(t, {0x88, 0xFF, 0xFF, 0xFF});  // valid marker after backlog

  const int before = t.read_calls;
  s.step();  // consumes at most cap, no abort/confirm
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  assert(!s.confirmed());
  assert(t.abort_calls == 0);
  assert(t.read_calls - before <= 16);
  assert(!t.bytes.empty());  // marker still pending

  s.step();  // continues scanning, finds marker
  assert(s.state() == HardenedUploadSessionState::CONFIRMED);
  assert(s.confirmed());
  assert(t.abort_calls == 0);
}

static void test_startup_marker_split_on_16_byte_cap_with_queued_tail() {
  FakeTransport t;
  HardenedUploadSession<FakeTransport> s(t, /*deadline_ms=*/1000, /*startup_deadline_ms=*/500);
  assert(s.begin("https://x/fw.tft", 4096, 1000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(4096, 4096, "\"v1\"");
  s.step();  // stage + send
  t.reply_window_complete = true;
  push(t, {0x05});
  s.step();  // final advance -> waiting startup
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  t.reply_window_complete = false;

  for (int i = 0; i < 14; ++i) t.bytes.push_back(0x42);  // 14 noise bytes
  push(t, {0x88, 0xFF, 0xFF, 0xFF});  // marker splits across the 16-byte cap
  for (int i = 0; i < 10; ++i) t.bytes.push_back(0x33);  // queued tail >16 total

  const int before = t.read_calls;
  s.step();  // 14 noise + first 2 marker bytes = cap
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  assert(!s.confirmed());
  assert(t.abort_calls == 0);
  assert(t.read_calls - before <= 16);
  assert(t.bytes.size() == 12);  // 2 marker bytes + 10 tail remain

  s.step();  // remaining marker bytes complete the marker
  assert(s.state() == HardenedUploadSessionState::CONFIRMED);
  assert(s.confirmed());
  assert(t.abort_calls == 0);
  assert(t.bytes.size() == 10);  // tail retained, not drained
}


static void test_pending_handshake_keeps_first_block_owned() {
  FakeTransport t;
  t.begin_pending_steps = 2;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"");
  s.step();  // staging -> handshake pending, first block owned
  assert(s.state() == HardenedUploadSessionState::WAITING_HANDSHAKE);
  assert(t.begin_calls == 1);
  assert(t.send_calls == 0);
  assert(t.abort_calls == 0);

  s.step();  // still pending
  assert(s.state() == HardenedUploadSessionState::WAITING_HANDSHAKE);
  assert(t.begin_calls == 2);
  assert(t.send_calls == 0);

  s.step();  // becomes ready, sends owned first block
  assert(s.state() == HardenedUploadSessionState::SENDING);
  assert(t.begin_calls == 3);
  assert(t.send_calls == 1);
  assert(t.last_send_offset == 0);
  assert(t.last_send_len == 4096);
  assert(t.last_sent == t.take_result.data);
}

static void test_pending_handshake_failure_aborts() {
  FakeTransport t;
  t.begin_pending_steps = 1;
  t.begin_ok = false;
  HardenedUploadSession<FakeTransport> s(t);
  assert(s.begin("https://x/fw.tft", 9000, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(9000, 4096, "\"v1\"");
  s.step();
  assert(s.state() == HardenedUploadSessionState::WAITING_HANDSHAKE);
  s.step();  // fails
  assert(s.state() == HardenedUploadSessionState::FAILED);
  assert(t.send_calls == 0);
  assert(t.abort_calls == 1);
}
int main() {
  test_normal_multi_block_completion();
  test_failed_staging_no_side_effects();
  test_invalid_reply_aborts();
  test_expired_block_fails();
  test_bounded_resume();
  test_missing_restart_times_out();
  test_startup_window_outlives_overall_deadline();
  test_extended_startup_window_still_expires();
  test_split_resume_embedded_ack_while_window_open();
  test_temporary_no_data_while_window_open();
  test_truncated_at_true_close_fails_closed();
  test_empty_at_true_close_fails_closed();
  test_overlong_and_noisy_input_fail_closed();
  test_followup_mismatch_never_sent();
  test_first_malformed_buffer_no_display_mutation();
  test_startup_noise_backlog_preserves_marker_across_steps();
  test_startup_marker_split_on_16_byte_cap_with_queued_tail();
  test_pending_handshake_keeps_first_block_owned();
  test_pending_handshake_failure_aborts();
  std::puts("ok");
  return 0;
}
