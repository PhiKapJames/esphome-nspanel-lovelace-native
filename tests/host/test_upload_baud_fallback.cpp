#define USE_NSPANEL_TFT_UPLOAD
#define HOST_EXTRACT_UPLOAD_FULL
#include <esp_http_client.h>
#include <cstdint>
#include <cstdlib>
#include <string>

inline uint32_t esp_get_free_heap_size() { return 100000; }
#ifndef MALLOC_CAP_DEFAULT
#define MALLOC_CAP_DEFAULT 0
#endif
inline size_t heap_caps_get_largest_free_block(uint32_t) { return 100000; }
template<typename T> struct ExternalRAMAllocator {
  enum { ALLOW_FAILURE = 0 };
  explicit ExternalRAMAllocator(int) {}
  T *allocate(size_t n) { return static_cast<T *>(malloc(n * sizeof(T))); }
  void deallocate(T *p, size_t) { free(p); }
};
inline std::string format_hex_pretty(const uint8_t *, size_t) { return ""; }

#include "panel_fixture.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace esphome;
using namespace esphome::nspanel_lovelace;

static int http_perform_calls = 0;
static int http_open_calls = 0;
static int http_close_calls = 0;
static int http_cleanup_calls = 0;
static int http_status = 200;
static size_t http_content_length = 4096;
static size_t http_read_pos = 0;
static std::vector<uint8_t> http_body;

static void reset_http() {
  http_perform_calls = 0;
  http_open_calls = 0;
  http_close_calls = 0;
  http_cleanup_calls = 0;
  http_status = 200;
  http_content_length = 4096;
  http_read_pos = 0;
  http_body.assign(http_content_length, 0x42);
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *) {
  return reinterpret_cast<esp_http_client_handle_t>(static_cast<uintptr_t>(1));
}
esp_err_t esp_http_client_perform(esp_http_client_handle_t) { ++http_perform_calls; return ESP_OK; }
esp_err_t esp_http_client_set_method(esp_http_client_handle_t, int) { return ESP_OK; }
esp_err_t esp_http_client_set_header(esp_http_client_handle_t, const char *, const char *) { return ESP_OK; }
esp_err_t esp_http_client_open(esp_http_client_handle_t, int) { ++http_open_calls; http_read_pos = 0; return ESP_OK; }
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t) { return static_cast<int64_t>(http_content_length); }
int esp_http_client_get_status_code(esp_http_client_handle_t) { return http_status; }
int esp_http_client_get_content_length(esp_http_client_handle_t) { return static_cast<int>(http_content_length); }
int esp_http_client_get_errno(esp_http_client_handle_t) { return 0; }
bool esp_http_client_is_chunked_response(esp_http_client_handle_t) { return false; }
int esp_http_client_read(esp_http_client_handle_t, char *out, int len) {
  if (http_read_pos >= http_body.size()) return 0;
  const size_t n = std::min<size_t>(static_cast<size_t>(len), http_body.size() - http_read_pos);
  memcpy(out, http_body.data() + http_read_pos, n);
  http_read_pos += n;
  return static_cast<int>(n);
}
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t) { return http_read_pos >= http_body.size(); }
esp_err_t esp_http_client_close(esp_http_client_handle_t) { ++http_close_calls; return ESP_OK; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t) { ++http_cleanup_calls; return ESP_OK; }

struct UploadPanel : Panel {
  using NSPanelLovelace::default_baud_rate_;
  using NSPanelLovelace::update_baud_rate_;
  using NSPanelLovelace::is_updating_;
  using NSPanelLovelace::tft_startup_unconfirmed_;
  using NSPanelLovelace::upload_tft;
  using NSPanelLovelace::upload_first_chunk_sent_;
  uart::UARTComponent uart_parent;
  UploadPanel() { this->parent_ = &uart_parent; }
};

static bool tx_contains(const UploadPanel &p, const char *needle) {
  const std::string s(reinterpret_cast<const char *>(p.tx.data()), p.tx.size());
  return s.find(needle) != std::string::npos;
}

static void push_bytes(UploadPanel &p, const char *s) {
  for (const unsigned char *c = reinterpret_cast<const unsigned char *>(s); *c; ++c) p.rx.push_back(*c);
}

static void reset_state() {
  host_millis = 0;
  host_reboot_calls = 0;
  host_feed_wdt_calls = 0;
  host_gpio_high_calls = 0;
  host_feed_wdt_advances_time = true;
  host_delay_hook = {};
  host_read_byte_hook = {};
  esphome::network::connectivity_checks = 0;
  esphome::network::connected = true;
  reset_http();
}

static void init_panel(UploadPanel &p) {
  p.default_baud_rate_ = 115200;
  p.update_baud_rate_ = 115200;
  p.uart_parent.baud_rate = 115200;
  p.is_updating_ = false;
  p.tft_startup_unconfirmed_ = false;
  p.upload_first_chunk_sent_ = false;
}

int main() {
  // (a) No comok at any baud, then a valid 0x05 ACK at configured baud
  // during the upload handshake => transfer continues and upload completes.
  {
    reset_state();
    UploadPanel p;
    init_panel(p);
    bool saw_upload_cmd = false;
    uint32_t baud_at_upload_cmd = 0;
    bool pending_ack = false;
    bool startup_injected = false;
    int ack_injections = 0;
    host_read_byte_hook = [&pending_ack](uint8_t b) {
      if (b == 0x05) pending_ack = false;
    };
    host_delay_hook = [&](int ms) {
      host_millis += static_cast<uint64_t>(ms > 0 ? ms : 1);
      if (!tx_contains(p, "whmi-wris")) return;
      if (!saw_upload_cmd) {
        saw_upload_cmd = true;
        baud_at_upload_cmd = p.uart_parent.baud_rate;
      }
      if (pending_ack || startup_injected) return;
      // Inject only when the previous reply was consumed, so a stale ACK can
      // never satisfy a later wait.
      if (ack_injections == 0) {
        p.rx.push_back(0x05);
        pending_ack = true;
        ++ack_injections;
      } else if (ack_injections == 1 && http_read_pos >= http_body.size()) {
        p.rx.push_back(0x05);
        pending_ack = true;
        ++ack_injections;
      } else if (ack_injections >= 2 && http_read_pos >= http_body.size()) {
        push_bytes(p, "startup");
        startup_injected = true;
      }
    };

    const bool ok = p.upload_tft("http://example.invalid/fw.tft");

    assert(saw_upload_cmd);
    // The failed probe must have reverted to the configured baud before the
    // upload command, not merely at upload_end_.
    assert(baud_at_upload_cmd == 115200);
    const std::vector<uint32_t> expected_probe{115200, 19200, 9600, 57600, 38400, 4800, 2400, 115200};
    assert(p.uart_parent.baud_history == expected_probe);
    assert(http_perform_calls == 1);
    assert(http_open_calls == 1);  // the one GET transfer
    assert(ack_injections == 2);   // handshake + chunk ACK consumed
    assert(startup_injected);
    assert(ok);
    assert(!p.is_updating_);
    assert(!p.tft_startup_unconfirmed_);
    assert(p.uart_parent.baud_rate == 115200);
    assert(host_gpio_high_calls == 0);  // no display reset on success
    assert(host_feed_wdt_calls > 0);
  }

  // (b) No comok anywhere and no ACK during handshake => upload_end_(false)
  // and the documented reset behavior (baud restored, no reboot, not updating).
  {
    reset_state();
    UploadPanel p;
    init_panel(p);
    host_delay_hook = [](int ms) { host_millis += static_cast<uint64_t>(ms > 0 ? ms : 1); };
    // rx stays empty: no comok during probe, no 0x05 during handshake.

    const bool ok = p.upload_tft("http://example.invalid/fw.tft");

    assert(!ok);
    assert(http_perform_calls == 1);  // reached HTTP/handshake stage
    assert(http_open_calls == 0);     // handshake failed before any transfer
    assert(!p.is_updating_);
    assert(host_reboot_calls == 0);
    assert(host_gpio_high_calls == 1);  // documented soft reset on failure
    assert(p.uart_parent.baud_rate == 115200);
  }

  // Noisy/malformed ACK reply that is not 0x05 => treated as failure.
  {
    reset_state();
    UploadPanel p;
    init_panel(p);
    bool injected = false;
    host_delay_hook = [&p, &injected](int ms) {
      host_millis += static_cast<uint64_t>(ms > 0 ? ms : 1);
      if (!injected && tx_contains(p, "whmi-wris") && p.rx.empty()) {
        // Noise/malformed bytes, but never 0x05.
        static const unsigned char noise[] = {0x01, 0x02, 'n', 'o', 'p', 'e', 0xFF, 0x00};
        for (unsigned char c : noise) p.rx.push_back(c);
        injected = true;
      }
    };

    const bool ok = p.upload_tft("http://example.invalid/fw.tft");

    assert(!ok);
    assert(injected);
    assert(http_perform_calls == 1);
    assert(http_open_calls == 0);  // handshake failed before any transfer
    assert(!p.is_updating_);
    assert(host_reboot_calls == 0);
    assert(p.tft_startup_unconfirmed_ == false);
    assert(host_gpio_high_calls == 1);  // documented soft reset on failure
    assert(p.uart_parent.baud_rate == 115200);
  }

  puts("ok    upload baud fallback");
}
