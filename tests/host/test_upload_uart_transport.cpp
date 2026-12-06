#include "upload_uart_transport.h"
#include "upload_session.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

using namespace esphome::nspanel_lovelace;

namespace {

static UploadResult ok_result(uint32_t total, uint32_t len, const std::string &etag, uint8_t fill = 0xAA) {
  UploadResult r; r.ok = true; r.total = total; r.length = len; r.etag = etag; r.data.assign(len, fill); return r;
}

struct FakeUart {
  uint64_t now{0};
  uint32_t baud{115200};
  int flush_calls{0};
  int set_baud_calls{0};
  uint32_t last_set_baud{0};
  std::deque<uint8_t> rx;
  std::vector<uint8_t> tx;
  std::string tx_text;

  uint64_t now_ms() const { return now; }
  bool read_byte(uint8_t &b) {
    if (rx.empty()) return false;
    b = rx.front();
    rx.pop_front();
    return true;
  }
  void write_array(const uint8_t *data, size_t len) {
    tx.insert(tx.end(), data, data + len);
    tx_text.append(reinterpret_cast<const char *>(data), len);
  }
  void write_str(const char *str) {
    size_t n = strlen(str);
    tx.insert(tx.end(), reinterpret_cast<const uint8_t *>(str), reinterpret_cast<const uint8_t *>(str) + n);
    tx_text.append(str, n);
  }
  void flush() { ++flush_calls; }
  uint32_t get_baud_rate() const { return baud; }
  void set_baud_rate(uint32_t b) { ++set_baud_calls; last_set_baud = b; baud = b; }
};

void push(FakeUart &u, std::initializer_list<uint8_t> bytes) { for (uint8_t b : bytes) u.rx.push_back(b); }

static void test_handshake_command_and_baud_switch() {
  FakeUart uart;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(9000) == DisplayBeginStatus::PENDING);
  assert(uart.tx_text.find("whmi-wris 9000,921600,1") != std::string::npos);
  assert(uart.tx_text.find("whmi-wri ") == std::string::npos);
  assert(uart.flush_calls == 1);
  assert(uart.set_baud_calls == 0);
  uart.now = 50;
  push(uart, {0x05});
  assert(t.display_begin(9000) == DisplayBeginStatus::READY);
  assert(uart.set_baud_calls == 1);
}

static void test_bare_ack_fixed_length() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {0x01};
  assert(t.display_send(0, payload, 1));
  push(uart, {0x05});
  uint8_t b;
  assert(t.read_byte(b) && b == 0x05);
  uint8_t extra;
  assert(!t.read_byte(extra)); // boundary drain: no optional bytes -> DONE
  assert(t.reply_complete());
}

static void test_ack_with_ff_suffix() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  push(uart, {0x05, 0xFF, 0xFF});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {0x01};
  assert(t.display_send(0, payload, 1));
  push(uart, {0x05, 0xFF, 0xFF, 0xFF});
  uint8_t b;
  assert(t.read_byte(b) && b == 0x05);
  uint8_t extra;
  assert(!t.read_byte(extra)); // drains optional FFs
  assert(t.reply_complete());
  assert(!t.read_byte(extra)); // DONE
}

static void test_non_ff_extra_byte_invalid() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  push(uart, {0x05}); // handshake
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t data[1] = {1};
  assert(t.display_send(0, data, 1));
  push(uart, {0x05, 0xFF, 0xFF, 0xFF, 0xFF}); // final ACK + 4 FF terminators -> invalid
  uint8_t b;
  assert(t.read_byte(b) && b == 0x05);
  uint8_t extra;
  assert(!t.read_byte(extra));
  assert(!t.reply_complete());
  assert(!t.begin_startup_window());
}

static void test_resume_payload_preserves_ff_bytes() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(9000) == DisplayBeginStatus::PENDING);
  push(uart, {0x05});
  assert(t.display_begin(9000) == DisplayBeginStatus::READY);
  const uint8_t data[1] = {0xAA};
  assert(t.display_send(0, data, 1));
  push(uart, {0x08, 0xFF, 0x00, 0xFF, 0x00});
  uint8_t b, got[5] = {};
  int n = 0;
  while (t.read_byte(b)) { got[n++] = b; assert(n <= 5); }
  assert(n == 5);
  assert(got[1] == 0xFF && got[2] == 0x00 && got[3] == 0xFF && got[4] == 0x00);
  uint8_t extra;
  assert(!t.read_byte(extra)); // boundary drain -> DONE
  assert(t.reply_complete());
}

static void test_raw_read_budget_one_byte_per_call() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {0x01};
  assert(t.display_send(0, payload, 1));
  // Resume frame followed by a coalesced startup byte (held, not lost).
  push(uart, {0x08, 0x10, 0x00, 0x00, 0x00, 0x88});
  uint8_t b;
  assert(t.read_byte(b) && b == 0x08);
  assert(t.read_byte(b) && b == 0x10);
  assert(t.read_byte(b) && b == 0x00);
  assert(t.read_byte(b) && b == 0x00);
  assert(!t.reply_complete());
  assert(t.read_byte(b) && b == 0x00); // completes fixed payload; boundary drain holds coalesced startup byte
  assert(t.reply_complete());
  assert(uart.rx.empty()); // coalesced startup byte consumed into hold
  assert(t.begin_startup_window());
  uint8_t s;
  assert(t.read_byte(s) && s == 0x88);
}

static void test_split_resume_with_embedded_ff() {
  // resume frame split across reads; embedded 0x05/FF must not be misread
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {0x01};
  assert(t.display_send(0, payload, 1));
  // resume offset 0x00000005 (contains 0x05 byte) but fixed length = 5
  push(uart, {0x08, 0x05, 0x00, 0x00, 0x00});
  uint8_t b, got[5] = {};
  int n = 0;
  while (t.read_byte(b)) { got[n++] = b; }
  assert(n == 5);
  assert(got[0] == 0x08 && got[1] == 0x05);
  assert(t.reply_complete()); // boundary drained (no extra bytes) -> DONE
}

static void test_startup_window_restores_pre_upload_baud() {
  FakeUart uart;  // pre-upload baud 115200
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  uart.now = 50;
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  assert(uart.baud == 921600);
  const uint8_t data[1] = {1};
  assert(t.display_send(0, data, 1));
  push(uart, {0x05});
  uint8_t b, extra;
  assert(t.read_byte(b) && b == 0x05);
  assert(!t.read_byte(extra));  // boundary -> DONE
  assert(t.reply_complete());
  const int flushes_before = uart.flush_calls;
  assert(t.begin_startup_window());
  // The display restarts at its normal baud: restore before reading startup bytes.
  assert(uart.baud == 115200);
  assert(uart.last_set_baud == 115200);
  assert(uart.flush_calls == flushes_before + 1);
  assert(!t.begin_startup_window());  // no second restore
  assert(uart.set_baud_calls == 2);    // upload switch + restore
  push(uart, {0x88, 0xFF, 0xFF, 0xFF});
  uint8_t sb;
  for (int i = 0; i < 4; ++i) assert(t.read_startup_byte(sb));
  assert(sb == 0xFF);
}

static void test_failure_restores_recorded_pre_upload_baud_once() {
  FakeUart uart;
  uart.baud = 9600;  // deliberately not the YAML default (115200)
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  assert(uart.tx_text.find("whmi-wris 4096,921600,1") != std::string::npos);
  uart.now = 50;
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  assert(uart.baud == 921600);
  assert(uart.set_baud_calls == 1);  // upload switch only
  const int flushes_before = uart.flush_calls;
  // Failure path: the caller restores the recorded baud, not default_baud_rate_.
  assert(t.restore_pre_upload_baud());
  assert(uart.baud == 9600);
  assert(uart.last_set_baud == 9600);
  assert(uart.set_baud_calls == 2);  // exactly one restore change
  assert(uart.flush_calls == flushes_before + 1);
  assert(!t.restore_pre_upload_baud());  // exactly once
  assert(uart.set_baud_calls == 2);
}

static void test_wake_settle_delay() {
  FakeUart uart;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  t.display_wake();
  assert(uart.tx_text.find("sleep=0") != std::string::npos);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  assert(uart.tx_text.find("whmi-wris") == std::string::npos);
  uart.now = 249;
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  assert(uart.tx_text.find("whmi-wris") == std::string::npos);
  uart.now = 250;
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);  // baud switch pending
  assert(uart.tx_text.find("whmi-wris 4096,921600,1") != std::string::npos);
  uart.now = 300;
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
}

static void test_startup_byte_after_three_terminators() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t data[1] = {1};
  assert(t.display_send(0, data, 1));
  push(uart, {0x05, 0xFF, 0xFF, 0xFF, 0x88});
  uint8_t b;
  assert(t.read_byte(b) && b == 0x05);
  uint8_t extra;
  assert(!t.read_byte(extra));
  assert(t.reply_complete());
  assert(t.begin_startup_window());
  uint8_t sb;
  assert(t.read_byte(sb) && sb == 0x88);  // held byte released in startup phase
}

static void test_stale_ack_drained_before_handshake() {
  FakeUart uart;
  uart.baud = 921600;
  push(uart, {0x05});  // stale ack from before this attempt
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  assert(uart.rx.empty());
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
}

static void test_handshake_deadline_and_read_cap() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600, 1000);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  for (int i = 0; i < 20; ++i) push(uart, {0x42});
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  assert(uart.rx.size() == 4);  // 16-byte per-call read cap
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  assert(uart.rx.empty());
  uart.now = 1000;
  assert(t.display_begin(4096) == DisplayBeginStatus::FAILED);  // handshake deadline
}

static void test_startup_after_final_ack() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t data[1] = {1};
  assert(t.display_send(0, data, 1));
  push(uart, {0x05});
  uint8_t b;
  assert(t.read_byte(b) && b == 0x05);
  uint8_t extra;
  assert(!t.read_byte(extra)); // boundary -> DONE
  assert(t.reply_complete());
  assert(t.begin_startup_window());
  push(uart, {0x88, 0xFF, 0xFF, 0xFF});
  uint8_t sb;
  assert(t.read_startup_byte(sb) && sb == 0x88);
}

static void test_session_with_real_uart_transport_fragmented_startup() {
  FakeUart uart;
  uart.baud = 115200;
  struct ComposedTransport {
    FakeUart &uart;
    HardenedUploadUartTransport<FakeUart> display;
    SubmitStatus submit_status{SubmitStatus::ACCEPTED};
    TakeStatus take_status{TakeStatus::NONE};
    UploadResult take_result{};
    UploadRequest last_request{};
    int submit_calls{0};
    int take_calls{0};
    ComposedTransport(FakeUart &u, uint32_t baud) : uart(u), display(u, baud) {}
    uint64_t now_ms() const { return uart.now_ms(); }
    SubmitStatus submit(const UploadRequest &req) { ++submit_calls; last_request = req; return submit_status; }
    TakeStatus take(UploadResult &out) { ++take_calls; if (take_status == TakeStatus::READY) out = take_result; return take_status; }
    DisplayBeginStatus display_begin(uint32_t total) { return display.display_begin(total); }
    bool display_send(uint32_t offset, const uint8_t *data, uint32_t len) { return display.display_send(offset, data, len); }
    void display_wake() { display.display_wake(); }
    void display_abort() { display.display_abort(); }
    bool reply_complete() const { return display.reply_complete(); }
    bool failed() const { return display.failed(); }
    bool begin_startup_window() { return display.begin_startup_window(); }
    bool handshake_sent() const { return display.handshake_sent(); }
    bool read_byte(uint8_t &b) { return display.read_byte(b); }
  };
  ComposedTransport t(uart, 921600);
  HardenedUploadSession<ComposedTransport> s(t);

  assert(s.begin("https://x/fw.tft", 4096, 5000));
  assert(uart.tx.empty());
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(4096, 4096, "\"v1\"");
  s.step(); // stage -> handshake pending
  assert(s.state() == HardenedUploadSessionState::WAITING_HANDSHAKE);
  assert(!s.display_started());  // wake settle pending: nothing written yet
  uart.now = 250;
  s.step();  // wake settle elapsed: address the display
  assert(s.display_started());
  uart.now = 300;
  push(uart, {0x05});
  s.step(); // handshake ready + send first block
  assert(s.state() == HardenedUploadSessionState::SENDING);

  // final ACK payload + boundary drain
  push(uart, {0x05});
  s.step(); // reads payload, boundary drains -> advance to total -> WAITING_STARTUP
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);

  // fragmented startup bytes
  push(uart, {0x88, 0xFF});
  s.step();
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  push(uart, {0xFF, 0xFF});
  s.step();
  assert(s.state() == HardenedUploadSessionState::CONFIRMED);
}

}  // namespace

static void test_session_coalesced_startup_ready_frame() {
  FakeUart uart;
  uart.baud = 115200;
  struct ComposedTransport {
    FakeUart &uart;
    HardenedUploadUartTransport<FakeUart> display;
    SubmitStatus submit_status{SubmitStatus::ACCEPTED};
    TakeStatus take_status{TakeStatus::NONE};
    UploadResult take_result{};
    UploadRequest last_request{};
    int submit_calls{0};
    int take_calls{0};
    ComposedTransport(FakeUart &u, uint32_t baud) : uart(u), display(u, baud) {}
    uint64_t now_ms() const { return uart.now_ms(); }
    SubmitStatus submit(const UploadRequest &req) { ++submit_calls; last_request = req; return submit_status; }
    TakeStatus take(UploadResult &out) { ++take_calls; if (take_status == TakeStatus::READY) out = take_result; return take_status; }
    DisplayBeginStatus display_begin(uint32_t total) { return display.display_begin(total); }
    void display_wake() { display.display_wake(); }
    bool display_send(uint32_t offset, const uint8_t *data, uint32_t len) { return display.display_send(offset, data, len); }
    void display_abort() { display.display_abort(); }
    bool reply_complete() const { return display.reply_complete(); }
    bool failed() const { return display.failed(); }
    bool begin_startup_window() { return display.begin_startup_window(); }
    bool handshake_sent() const { return display.handshake_sent(); }
    bool read_byte(uint8_t &b) { return display.read_byte(b); }
  };
  ComposedTransport t(uart, 921600);
  HardenedUploadSession<ComposedTransport> s(t);

  assert(s.begin("https://x/fw.tft", 4096, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(4096, 4096, "\"v1\"");
  s.step();
  assert(s.state() == HardenedUploadSessionState::WAITING_HANDSHAKE);
  uart.now = 250;
  s.step();  // wake settle elapsed: address the display
  uart.now = 300;
  push(uart, {0x05});
  s.step();
  assert(s.state() == HardenedUploadSessionState::SENDING);

  // final ACK with coalesced startup bytes arrives before the next step
  push(uart, {0x05, 0x88, 0xFF, 0xFF, 0xFF});
  s.step();
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  s.step();
  assert(s.state() == HardenedUploadSessionState::CONFIRMED);
}

static void test_session_coalesced_startup_boot_frame() {
  FakeUart uart;
  uart.baud = 115200;
  struct ComposedTransport {
    FakeUart &uart;
    HardenedUploadUartTransport<FakeUart> display;
    SubmitStatus submit_status{SubmitStatus::ACCEPTED};
    TakeStatus take_status{TakeStatus::NONE};
    UploadResult take_result{};
    UploadRequest last_request{};
    int submit_calls{0};
    int take_calls{0};
    ComposedTransport(FakeUart &u, uint32_t baud) : uart(u), display(u, baud) {}
    uint64_t now_ms() const { return uart.now_ms(); }
    SubmitStatus submit(const UploadRequest &req) { ++submit_calls; last_request = req; return submit_status; }
    TakeStatus take(UploadResult &out) { ++take_calls; if (take_status == TakeStatus::READY) out = take_result; return take_status; }
    DisplayBeginStatus display_begin(uint32_t total) { return display.display_begin(total); }
    void display_wake() { display.display_wake(); }
    bool display_send(uint32_t offset, const uint8_t *data, uint32_t len) { return display.display_send(offset, data, len); }
    void display_abort() { display.display_abort(); }
    bool reply_complete() const { return display.reply_complete(); }
    bool failed() const { return display.failed(); }
    bool begin_startup_window() { return display.begin_startup_window(); }
    bool handshake_sent() const { return display.handshake_sent(); }
    bool read_byte(uint8_t &b) { return display.read_byte(b); }
  };
  ComposedTransport t(uart, 921600);
  HardenedUploadSession<ComposedTransport> s(t);

  assert(s.begin("https://x/fw.tft", 4096, 5000));
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(4096, 4096, "\"v1\"");
  s.step();
  assert(s.state() == HardenedUploadSessionState::WAITING_HANDSHAKE);
  uart.now = 250;
  s.step();  // wake settle elapsed: address the display
  uart.now = 300;
  push(uart, {0x05});
  s.step();
  assert(s.state() == HardenedUploadSessionState::SENDING);

  push(uart, {0x05, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF});
  s.step();
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  s.step();
  assert(s.state() == HardenedUploadSessionState::CONFIRMED);
}

int main() {
  test_handshake_command_and_baud_switch();
  test_bare_ack_fixed_length();
  test_ack_with_ff_suffix();
  test_non_ff_extra_byte_invalid();
  test_resume_payload_preserves_ff_bytes();
  test_raw_read_budget_one_byte_per_call();
  test_split_resume_with_embedded_ff();
  test_startup_after_final_ack();
  test_startup_window_restores_pre_upload_baud();
  test_failure_restores_recorded_pre_upload_baud_once();
  test_wake_settle_delay();
  test_startup_byte_after_three_terminators();
  test_stale_ack_drained_before_handshake();
  test_handshake_deadline_and_read_cap();
  test_session_with_real_uart_transport_fragmented_startup();
  test_session_coalesced_startup_ready_frame();
  test_session_coalesced_startup_boot_frame();
  std::puts("ok");
  return 0;
}
