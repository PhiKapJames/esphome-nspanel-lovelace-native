typedef void *esp_http_client_handle_t;
#define USE_NSPANEL_TFT_UPLOAD
#define HOST_EXTRACT_UPLOAD_END
#include "panel_fixture.h"

#include <cassert>
#include <cstdio>

using namespace esphome;
using namespace esphome::nspanel_lovelace;

struct UploadEndPanel : Panel {
  using NSPanelLovelace::default_baud_rate_;
  using NSPanelLovelace::is_updating_;
  using NSPanelLovelace::upload_end_;
  uart::UARTComponent uart_parent;
  UploadEndPanel() { this->parent_ = &uart_parent; }
};

static void reset_state() {
  host_millis = 0;
  host_reboot_calls = 0;
  host_delay_hook = {};
}

static UploadEndPanel make_panel() {
  UploadEndPanel p;
  p.is_updating_ = true;
  // Match production default so upload_end_() keeps the baud branch quiet.
  p.default_baud_rate_ = 115200;
  p.uart_parent.baud_rate = 115200;
  return p;
}

static void push_bytes(UploadEndPanel &p, const char *s) {
  for (const unsigned char *c = reinterpret_cast<const unsigned char *>(s); *c; ++c) {
    p.rx.push_back(*c);
  }
}

int main() {
  // Startup seen -> reboot once and report success.
  {
    reset_state();
    auto p = make_panel();
    push_bytes(p, "startup");
    host_delay_hook = [](int ms) { host_millis += static_cast<uint64_t>(ms); };

    const bool ok = p.upload_end_(true);

    assert(ok);
    assert(host_reboot_calls == 1);
    assert(!p.is_updating_);
  }

  // Never seen -> no reboot, report failure so caller does not treat as success.
  {
    reset_state();
    auto p = make_panel();
    host_delay_hook = [](int ms) { host_millis += static_cast<uint64_t>(ms); };

    const bool ok = p.upload_end_(true);

    assert(!ok);
    assert(host_reboot_calls == 0);
    assert(!p.is_updating_);
  }

  // Startup arriving only after the window -> no reboot.
  {
    reset_state();
    auto p = make_panel();
    host_delay_hook = [&p](int ms) {
      host_millis += static_cast<uint64_t>(ms);
      if (host_millis >= 180000) {
        // Arrives after the window: inject now, but the loop will have exited.
        push_bytes(p, "startup");
        host_delay_hook = [](int) {};  // stop further injection
      }
    };

    const bool ok = p.upload_end_(true);

    assert(!ok);
    assert(host_reboot_calls == 0);
    assert(!p.is_updating_);
  }

  puts("ok    upload end");
}

