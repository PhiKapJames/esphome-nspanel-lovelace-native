#define HOST_REAL_QUEUE
#include "panel_fixture.h"

using namespace esphome;
using namespace esphome::nspanel_lovelace;

struct QueuePanel : Panel {
  size_t queued() const { return command_queue_.size(); }
  bool optional(const std::string &value) { command_buffer_ = value; return send_buffered_command_(true); }
};

int main() {
  QueuePanel p;
  for (int i = 0; i < 32; ++i) check(p.send_display_command("required" + std::to_string(i)), "required admission");
  check(!p.send_display_command("required32"), "required overflow reports failure");
  check(p.queued() == 32, "33rd required frame does not overflow queue");
  host_millis = 0;
  p.loop();
  check(p.tx.empty(), "cooldown prevents immediate transmission");
  for (int i = 0; i < 32; ++i) {
    host_millis += 100;
    p.loop();
  }
  std::vector<uint8_t> expected;
  for (int i = 0; i < 32; ++i) {
    auto frame = Panel::encode("required" + std::to_string(i));
    expected.insert(expected.end(), frame.begin(), frame.end());
  }
  check(p.tx == expected, "admitted required frames drain FIFO with original framing");
  QueuePanel q;
  for (int i = 0; i < 31; ++i) q.send_display_command("required" + std::to_string(i));
  q.send_display_command("entityUpd~first-paint");
  q.send_display_command("statusUpdate~refresh");
  for (int i = 0; i < 32; ++i) { host_millis += 100; q.loop(); }
  auto first_paint = Panel::encode("entityUpd~first-paint");
  check(std::search(q.tx.begin(), q.tx.end(), first_paint.begin(), first_paint.end()) != q.tx.end(),
        "required first paint is not evicted based on its wire prefix");
  QueuePanel r;
  check(r.optional("statusUpdate~old"), "status refresh admitted");
  for (int i = 0; i < 31; ++i) r.send_display_command("required" + std::to_string(i));
  check(!r.optional("weatherUpdate~new"), "optional refresh rejected when full");
  check(r.send_display_command("entityUpdateDetail~alarm"), "required alarm content evicts optional refresh");
  for (int i = 0; i < 32; ++i) { host_millis += 100; r.loop(); }
  auto alarm = Panel::encode("entityUpdateDetail~alarm");
  check(std::search(r.tx.begin(), r.tx.end(), alarm.begin(), alarm.end()) != r.tx.end(), "alarm content drains");
  QueuePanel s;
  s.optional("statusUpdate~keep");
  for (int i = 0; i < 31; ++i) s.send_display_command("required" + std::to_string(i));
  s.optional("weatherUpdate~drop");
  for (int i = 0; i < 32; ++i) { host_millis += 100; s.loop(); }
  auto status = Panel::encode("statusUpdate~keep");
  check(std::search(s.tx.begin(), s.tx.end(), status.begin(), status.end()) != s.tx.end(), "optional weather cannot evict status");
  return failures ? 1 : 0;
}
