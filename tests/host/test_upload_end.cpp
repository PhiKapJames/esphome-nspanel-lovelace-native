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
  using NSPanelLovelace::tft_startup_unconfirmed_;
  using NSPanelLovelace::upload_end_;
  uart::UARTComponent uart_parent;
  UploadEndPanel() { this->parent_ = &uart_parent; }
};

static void reset_state() {
  host_millis = 0;
  host_reboot_calls = 0;
  host_feed_wdt_calls = 0;
  host_delay_hook = {};
  host_read_byte_hook = {};
}

static void init_panel(UploadEndPanel &p) {
  p.is_updating_ = true;
  // Match production default so upload_end_() keeps the baud branch quiet.
  p.default_baud_rate_ = 115200;
  p.uart_parent.baud_rate = 115200;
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
    UploadEndPanel p;
    init_panel(p);
    push_bytes(p, "startup");
    host_delay_hook = [](int ms) { host_millis += static_cast<uint64_t>(ms); };

    const bool ok = p.upload_end_(true);

    assert(ok);
    assert(host_reboot_calls == 1);
    assert(!p.is_updating_);
    assert(!p.tft_startup_unconfirmed_);
  }

  // Never seen -> no reboot, report failure so caller does not treat as success.
  {
    reset_state();
    UploadEndPanel p;
    init_panel(p);
    host_delay_hook = [](int ms) { host_millis += static_cast<uint64_t>(ms); };

    const bool ok = p.upload_end_(true);

    assert(!ok);
    assert(host_reboot_calls == 0);
    assert(!p.is_updating_);
    assert(p.tft_startup_unconfirmed_);
  }

  // Startup arriving only after the window -> no reboot.
  {
    reset_state();
    UploadEndPanel p;
    init_panel(p);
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

  // Startup marker found after >4096 bytes of noise (rolling window must not lose it).
  {
    reset_state();
    UploadEndPanel p;
    init_panel(p);
    for (int i = 0; i < 5000; ++i) p.rx.push_back(static_cast<uint8_t>('x'));
    push_bytes(p, "startup");
    host_delay_hook = [](int ms) { host_millis += static_cast<uint64_t>(ms); };

    const bool ok = p.upload_end_(true);

    assert(ok);
    assert(host_reboot_calls == 1);
    assert(!p.is_updating_);
    const int feeds = host_feed_wdt_calls;
    assert(feeds > 0);
    // 256-byte pass cap; the final pass that finds "startup" exits before feeding.
    const int pass_cap = 256;
    const int expected_passes = (5000 + 7) / pass_cap;
    assert(feeds >= expected_passes);
    assert(feeds <= expected_passes + 2);
  }

  // Deadline crossing during RX must not accept a match.
  {
    reset_state();
    UploadEndPanel p;
    init_panel(p);
    for (int i = 0; i < 300; ++i) p.rx.push_back(static_cast<uint8_t>('x'));
    push_bytes(p, "startup"); // marker is in RX but deadline crosses as final byte is returned
    host_read_byte_hook = [](uint8_t value) {
      if (value == static_cast<uint8_t>('p')) {
        host_millis = 180001; // cross deadline during byte drain
        host_read_byte_hook = {};
      }
    };
    host_delay_hook = [](int ms) { host_millis += static_cast<uint64_t>(ms); };

    const bool ok = p.upload_end_(true);

    assert(!ok);
    assert(host_reboot_calls == 0);
    assert(!p.is_updating_);
    assert(p.tft_startup_unconfirmed_);
  }

  // Explicit recovery: clear latch so a fresh service call can proceed.
  {
    reset_state();
    UploadEndPanel p;
    init_panel(p);
    p.tft_startup_unconfirmed_ = true;
    p.clear_tft_startup_unconfirmed();
    assert(!p.tft_startup_unconfirmed_);
  }

  puts("ok    upload end");
}
