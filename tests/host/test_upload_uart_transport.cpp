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
  bool available() { return !rx.empty(); }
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

void push(FakeUart &u, std::initializer_list<uint8_t> bytes) {
  for (uint8_t b : bytes) u.rx.push_back(b);
}

static void test_handshake_baud_change_pending_then_ready() {
  FakeUart uart;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  // no mutation before begin
  assert(uart.tx.empty());
  assert(uart.flush_calls == 0);
  assert(uart.set_baud_calls == 0);

  auto s = t.display_begin(9000);
  assert(s == DisplayBeginStatus::PENDING);
  assert(uart.tx_text.find("whmi-wri 9000,921600,1") != std::string::npos);
  assert(uart.tx.size() == std::string("whmi-wri 9000,921600,1").size() + 3);
  assert(uart.flush_calls == 1);  // baud differs
  assert(uart.set_baud_calls == 0);  // not yet (50ms settle)

  uart.now = 49;
  assert(t.display_begin(9000) == DisplayBeginStatus::PENDING);
  assert(uart.set_baud_calls == 0);

  uart.now = 50;
  push(uart, {0x05});
  assert(t.display_begin(9000) == DisplayBeginStatus::READY);
  assert(uart.set_baud_calls == 1);
  assert(uart.last_set_baud == 921600);
  assert(uart.baud == 921600);
}

static void test_handshake_no_baud_change_when_same() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  auto s = t.display_begin(4096);
  assert(s == DisplayBeginStatus::READY);
  assert(uart.flush_calls == 0);
  assert(uart.set_baud_calls == 0);
}

static void test_handshake_timeout_fails() {
  FakeUart uart;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600, /*handshake_timeout_ms=*/100);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  uart.now = 50;
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  uart.now = 100;
  assert(t.display_begin(4096) == DisplayBeginStatus::FAILED);
}

static void test_send_and_ack_reply_boundary() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);

  const uint8_t payload[4] = {1, 2, 3, 4};
  assert(t.display_send(0, payload, 4));
  assert(uart.tx_text.find("whmi-wri") != std::string::npos); // command was there
  // last 4 bytes are the payload
  assert(uart.tx[std::string("whmi-wri 4096,921600,1").size() + 3] == 1);

  push(uart, {0x05, 0xFF, 0xFF, 0xFF});
  uint8_t b;
  assert(t.read_byte(b));
  assert(b == 0x05);
  assert(t.reply_complete());
  // FF terminators swallowed
  assert(!t.read_byte(b));
}

static void test_resume_reply_boundary() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  assert(t.display_begin(9000) == DisplayBeginStatus::READY);
  const uint8_t payload[2] = {0xAA, 0xBB};
  assert(t.display_send(0, payload, 2));

  // 0x08 + LE offset 100
  push(uart, {0x08, 100, 0, 0, 0});
  uint8_t b;
  uint8_t got[5] = {};
  int n = 0;
  while (t.read_byte(b)) { got[n++] = b; assert(n <= 5); }
  assert(n == 5);
  assert(got[0] == 0x08);
  assert(got[1] == 100);
  assert(t.reply_complete());
}

static void test_invalid_reply_first_byte_marks_complete() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {0xCC};
  assert(t.display_send(0, payload, 1));
  push(uart, {0x09});
  uint8_t b;
  assert(t.read_byte(b));
  assert(b == 0x09);
  assert(t.reply_complete());
}

static void test_abort_is_local_and_fail_closed() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  t.display_abort();
  const uint8_t payload[1] = {0xCC};
  assert(!t.display_send(0, payload, 1));
  assert(t.display_begin(4096) == DisplayBeginStatus::FAILED);
}

// End-to-end: real UART transport drives the session's display side.
struct ComposedTransport {
  FakeUart &uart;
  HardenedUploadUartTransport<FakeUart> display;
  // worker side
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
  void display_abort() { display.display_abort(); }
  bool reply_complete() const { return display.reply_complete(); }
  bool read_byte(uint8_t &b) { return display.read_byte(b); }
};

static UploadResult ok_result(uint32_t total, uint32_t len, const std::string &etag, uint8_t fill = 0xAA) {
  UploadResult r;
  r.ok = true;
  r.total = total;
  r.length = len;
  r.etag = etag;
  r.data.assign(len, fill);
  return r;
}

static void test_session_with_real_uart_transport() {
  FakeUart uart;
  uart.baud = 115200;  // force baud switch
  ComposedTransport t(uart, 921600);
  HardenedUploadSession<ComposedTransport> s(t);

  assert(s.begin("https://x/fw.tft", 4096, 5000));
  // before staging completes, no UART mutation
  assert(uart.tx.empty());
  assert(uart.flush_calls == 0);

  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(4096, 4096, "\"v1\"");
  s.step();  // staged -> handshake pending (baud switch)
  assert(s.state() == HardenedUploadSessionState::WAITING_HANDSHAKE);
  assert(uart.flush_calls == 1);
  assert(uart.set_baud_calls == 0);
  assert(uart.tx_text.find("whmi-wri 4096,921600,1") != std::string::npos);

  uart.now = 50;
  push(uart, {0x05});  // handshake ack
  s.step();  // handshake ready -> sends first block
  assert(s.state() == HardenedUploadSessionState::SENDING);
  assert(uart.set_baud_calls == 1);
  assert(uart.last_set_baud == 921600);
  // payload was written after command+term
  size_t cmd_len = std::string("whmi-wri 4096,921600,1").size() + 3;
  assert(uart.tx.size() == cmd_len + 4096);

  // chunk ack with terminators then startup frame
  push(uart, {0x05, 0xFF, 0xFF, 0xFF});
  s.step();  // advance to total -> WAITING_STARTUP
  assert(s.state() == HardenedUploadSessionState::WAITING_STARTUP);
  push(uart, {0x88, 0xFF, 0xFF, 0xFF});
  s.step();
  if (s.state() == HardenedUploadSessionState::WAITING_STARTUP) s.step();
  assert(s.state() == HardenedUploadSessionState::CONFIRMED);
  assert(s.confirmed());
}

}  // namespace

int main() {
  test_handshake_baud_change_pending_then_ready();
  test_handshake_no_baud_change_when_same();
  test_handshake_timeout_fails();
  test_send_and_ack_reply_boundary();
  test_resume_reply_boundary();
  test_invalid_reply_first_byte_marks_complete();
  test_abort_is_local_and_fail_closed();
  test_session_with_real_uart_transport();
  std::puts("ok");
  return 0;
}
