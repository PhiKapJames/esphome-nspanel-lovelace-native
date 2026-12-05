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

void push(FakeUart &u, std::initializer_list<uint8_t> bytes) { for (uint8_t b : bytes) u.rx.push_back(b); }

static void test_handshake_command_and_baud_switch() {
  FakeUart uart;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  assert(uart.tx.empty());
  auto s = t.display_begin(9000);
  assert(s == DisplayBeginStatus::PENDING);
  assert(uart.tx_text.find("whmi-wris 9000,921600,1") != std::string::npos);
  assert(uart.tx_text.find("whmi-wri ") == std::string::npos); // wrong verb must not appear
  assert(uart.flush_calls == 1);
  assert(uart.set_baud_calls == 0);
  uart.now = 49;
  assert(t.display_begin(9000) == DisplayBeginStatus::PENDING);
  uart.now = 50;
  push(uart, {0x05});
  assert(t.display_begin(9000) == DisplayBeginStatus::READY);
  assert(uart.set_baud_calls == 1);
  assert(uart.last_set_baud == 921600);
}

static void test_handshake_deadline_rejects_late_ack() {
  FakeUart uart;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600, /*handshake_timeout_ms=*/100);
  assert(t.display_begin(4096) == DisplayBeginStatus::PENDING);
  uart.now = 100;  // deadline reached
  push(uart, {0x05});  // late ack must not be accepted
  assert(t.display_begin(4096) == DisplayBeginStatus::FAILED);
  assert(uart.set_baud_calls == 0);
}

static void test_resume_payload_preserves_ff_bytes() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  assert(t.display_begin(9000) == DisplayBeginStatus::READY);
  const uint8_t payload[2] = {0xAA, 0xBB};
  assert(t.display_send(0, payload, 2));

  // 0x08 + LE offset 0x00FF00FF (contains FF bytes inside payload)
  push(uart, {0x08, 0xFF, 0x00, 0xFF, 0x00});
  uint8_t b;
  uint8_t got[5] = {};
  int n = 0;
  while (t.read_byte(b)) { got[n++] = b; assert(n <= 5); }
  assert(n == 5);
  assert(got[0] == 0x08);
  assert(got[1] == 0xFF);
  assert(got[2] == 0x00);
  assert(got[3] == 0xFF);
  assert(got[4] == 0x00);
  assert(t.reply_complete());
}

static void test_resume_payload_ff_run() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  assert(t.display_begin(9000) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {1};
  assert(t.display_send(0, payload, 1));
  // offset 0xFFFFFF00 includes a run of FF bytes inside payload
  push(uart, {0x08, 0x00, 0xFF, 0xFF, 0xFF});
  uint8_t b;
  uint8_t got[5] = {};
  int n = 0;
  while (t.read_byte(b)) { got[n++] = b; assert(n <= 5); }
  assert(n == 5);
  assert(got[0] == 0x08);
  assert(got[1] == 0x00);
  assert(got[2] == 0xFF);
  assert(got[3] == 0xFF);
  assert(got[4] == 0xFF);
  assert(t.reply_complete());
}

static void test_fragmented_ack_and_resume() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {0xCC};
  assert(t.display_send(0, payload, 1));
  // fragmented ack arrives one byte now
  push(uart, {0x05});
  uint8_t b;
  assert(t.read_byte(b) && b == 0x05);
  assert(t.reply_complete());
  assert(!t.read_byte(b));
}

static void test_split_ack_suffix_drained_before_next_send() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {0x01};
  assert(t.display_send(0, payload, 1));
  push(uart, {0x05});
  uint8_t b;
  assert(t.read_byte(b) && b == 0x05);
  assert(t.reply_complete());
  // suffix arrives after payload complete (split across reads)
  push(uart, {0xFF, 0xFF, 0xFF});
  // next send must drain optional FF terminators; must not poison next reply
  const uint8_t payload2[1] = {0x02};
  assert(t.display_send(0, payload2, 1));
  push(uart, {0x05});
  assert(t.read_byte(b) && b == 0x05);
  assert(t.reply_complete());
}

static void test_malformed_non_ff_suffix_fails_closed() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {0x01};
  assert(t.display_send(0, payload, 1));
  push(uart, {0x05});
  uint8_t b;
  assert(t.read_byte(b) && b == 0x05);
  assert(t.reply_complete());
  // malformed extra non-FF byte after complete payload => boundary violation
  push(uart, {0x00});
  const uint8_t payload2[1] = {0x02};
  assert(!t.display_send(0, payload2, 1));
}

static void test_raw_read_budget_one_byte_per_call() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  const uint8_t payload[1] = {0x01};
  assert(t.display_send(0, payload, 1));
  // Many bytes available, but read_byte must consume at most one per call.
  push(uart, {0x08, 0x10, 0x00, 0x00, 0x00, 0x05, 0x05});
  uint8_t b;
  assert(t.read_byte(b) && b == 0x08);
  assert(!t.reply_complete());
  assert(t.read_byte(b) && b == 0x10);
  assert(t.read_byte(b) && b == 0x00);
  assert(t.read_byte(b) && b == 0x00);
  assert(!t.reply_complete());
  assert(t.read_byte(b) && b == 0x00);  // 5th payload byte completes
  assert(t.reply_complete());
  // extra bytes remain unread (bounded)
  assert(!t.read_byte(b));
  assert(uart.rx.size() == 2);  // trailing 0x05,0x05 not consumed
}

static void test_handshake_no_baud_change_when_same() {
  FakeUart uart;
  uart.baud = 921600;
  HardenedUploadUartTransport<FakeUart> t(uart, 921600);
  push(uart, {0x05});
  assert(t.display_begin(4096) == DisplayBeginStatus::READY);
  assert(uart.flush_calls == 0);
  assert(uart.set_baud_calls == 0);
}

}  // namespace

int main() {
  test_handshake_command_and_baud_switch();
  test_handshake_deadline_rejects_late_ack();
  test_resume_payload_preserves_ff_bytes();
  test_resume_payload_ff_run();
  test_fragmented_ack_and_resume();
  test_split_ack_suffix_drained_before_next_send();
  test_malformed_non_ff_suffix_fails_closed();
  test_raw_read_budget_one_byte_per_call();
  test_handshake_no_baud_change_when_same();
  std::puts("ok");
  return 0;
}
