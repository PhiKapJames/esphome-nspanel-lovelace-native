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
  bool reply_boundary_closed_flag{false};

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
  bool reply_boundary_closed() const { return reply_boundary_closed_flag; }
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
  uart.reply_boundary_closed_flag = true;
  assert(t.display_begin(9000) == DisplayBeginStatus::READY);
  assert(uart.set_baud_calls == 1);
}

static void test_bare_ack_within_explicitly_closed_window() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  uart.reply_boundary_closed_flag = true; // explicit boundary, no FF required
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {0x01};
  assert(t.display_send(0, payload, 1));
  uart.reply_boundary_closed_flag = false;
  push(uart, {0x05});
  uint8_t b;
  assert(t.read_byte(b) && b == 0x05);
  assert(!t.reply_complete()); // payload complete but boundary not closed
  uart.reply_boundary_closed_flag = true;
  assert(t.reply_complete());
}

static void test_delayed_handshake_suffix_fails_closed() {
  FakeUart uart;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  uart.now = 50;
  push(uart, {0x05}); // ACK arrives, boundary not closed yet
  uart.reply_boundary_closed_flag = false;
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  // delayed unexpected non-FF suffix before boundary close
  push(uart, {0x01});
  assert(t.display_begin(4096) == DisplayBeginStatus::FAILED);
}

static void test_resume_payload_preserves_ff_bytes() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05}); uart.reply_boundary_closed_flag = true;
  assert(t.display_begin(9000) == DisplayBeginStatus::READY);
  const uint8_t data[1] = {0xAA};
  assert(t.display_send(0, data, 1));
  uart.reply_boundary_closed_flag = false;
  push(uart, {0x08, 0xFF, 0x00, 0xFF, 0x00});
  uint8_t b, got[5] = {};
  int n = 0;
  while (t.read_byte(b)) { got[n++] = b; assert(n <= 5); }
  assert(n == 5);
  assert(got[1] == 0xFF && got[2] == 0x00 && got[3] == 0xFF && got[4] == 0x00);
  uart.reply_boundary_closed_flag = true;
  assert(t.reply_complete());
}

static void test_malformed_final_boundary_fails_closed() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05}); uart.reply_boundary_closed_flag = true;
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t data[1] = {1};
  assert(t.display_send(0, data, 1));
  uart.reply_boundary_closed_flag = false;
  push(uart, {0x05}); // final ACK payload
  uint8_t b;
  assert(t.read_byte(b) && b == 0x05);
  // malformed non-FF extra before explicit close
  push(uart, {0x00});
  assert(!t.read_byte(b));
  assert(!t.reply_complete());
  uart.reply_boundary_closed_flag = true;
  assert(!t.reply_complete()); // invalid, not just unclosed
  assert(!t.begin_startup_window());
}

static void test_raw_read_budget_one_byte_per_call() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05}); uart.reply_boundary_closed_flag = true;
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {0x01};
  assert(t.display_send(0, payload, 1));
  uart.reply_boundary_closed_flag = false;
  push(uart, {0x08, 0x10, 0x00, 0x00, 0x00, 0x05});
  uint8_t b;
  assert(t.read_byte(b) && b == 0x08);
  assert(t.read_byte(b) && b == 0x10);
  assert(t.read_byte(b) && b == 0x00);
  assert(t.read_byte(b) && b == 0x00);
  assert(!t.reply_complete());
  assert(t.read_byte(b) && b == 0x00); // completes fixed payload
  assert(!t.reply_complete()); // boundary not explicitly closed
  assert(uart.rx.size() == 1); // extra byte not consumed
}

// Composed transport for session+real UART transport test.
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
  void display_abort() { display.display_abort(); }
  bool reply_complete() const { return display.reply_complete(); }
  bool begin_startup_window() { return display.begin_startup_window(); }
  bool read_byte(uint8_t &b) { return display.read_byte(b); }
};

static UploadResult ok_result(uint32_t total, uint32_t len, const std::string &etag, uint8_t fill = 0xAA) {
  UploadResult r; r.ok = true; r.total = total; r.length = len; r.etag = etag; r.data.assign(len, fill); return r;
}

static void test_session_with_real_uart_transport_fragmented_startup() {
  FakeUart uart;
  uart.baud = 115200;
  ComposedTransport t(uart, 921600);
  HardenedUploadSession<ComposedTransport> s(t);

  assert(s.begin("https://x/fw.tft", 4096, 5000));
  assert(uart.tx.empty());
  t.take_status = TakeStatus::READY;
  t.take_result = ok_result(4096, 4096, "\"v1\"");
  s.step(); // stage -> handshake pending
  assert(s.state() == HardenedUploadSessionState::WAITING_HANDSHAKE);
  uart.now = 50;
  push(uart, {0x05});
  uart.reply_boundary_closed_flag = true;
  s.step(); // handshake ready + send first block
  assert(s.state() == HardenedUploadSessionState::SENDING);

  // final ACK payload, boundary closed explicitly
  uart.reply_boundary_closed_flag = false;
  push(uart, {0x05});
  s.step(); // reads payload, boundary not closed yet
  assert(s.state() == HardenedUploadSessionState::SENDING);
  uart.reply_boundary_closed_flag = true;
  s.step(); // boundary closed -> advance to total -> WAITING_STARTUP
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

int main() {
  test_handshake_command_and_baud_switch();
  test_bare_ack_within_explicitly_closed_window();
  test_delayed_handshake_suffix_fails_closed();
  test_resume_payload_preserves_ff_bytes();
  test_malformed_final_boundary_fails_closed();
  test_raw_read_budget_one_byte_per_call();
  test_session_with_real_uart_transport_fragmented_startup();
  std::puts("ok");
  return 0;
}
