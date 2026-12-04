#if defined(USE_NSPANEL_TFT_UPLOAD) && defined(NSPANEL_TFT_UPLOAD_HARDENED)
#include "upload_http_idf.h"
#include "upload_response.h"

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include "esphome/core/application.h"

namespace esphome {
namespace nspanel_lovelace {
namespace {
struct Metadata {
  UploadResponse response{};
  bool invalid = false;
};

esp_err_t on_http_event(esp_http_client_event_t *event) {
  if (event->event_id != HTTP_EVENT_ON_HEADER) return ESP_OK;
  auto &m = *static_cast<Metadata *>(event->user_data);
  const char *key = event->header_key;
  const char *value = event->header_value;
  if (!key || !value) { m.invalid = true; return ESP_OK; }
  auto &r = m.response;
  std::string *target = nullptr;
  unsigned *count = nullptr;
  if (strcasecmp(key, "Content-Range") == 0) { target = &r.content_range; count = &r.content_range_count; }
  else if (strcasecmp(key, "Content-Encoding") == 0) { target = &r.encoding; count = &r.encoding_count; }
  else if (strcasecmp(key, "ETag") == 0) { target = &r.etag; count = &r.etag_count; }
  else if (strcasecmp(key, "Content-Length") == 0) {
    if (++r.length_count != 1) { m.invalid = true; return ESP_OK; }
    size_t len = strnlen(value, 12);
    if (len == 0 || len > 10) { m.invalid = true; return ESP_OK; }
    std::string s(value, len); size_t pos = 0;
    if (!upload_range_number(s, pos, r.length) || pos != s.size()) m.invalid = true;
    return ESP_OK;
  } else if (strcasecmp(key, "Transfer-Encoding") == 0) {
    m.invalid = true;
    return ESP_OK;
  }
  if (count) {
    if (++*count != 1) { m.invalid = true; return ESP_OK; }
    size_t len = strnlen(value, 257);
    if (len > 256) m.invalid = true;
    else target->assign(value, len);
  }
  return ESP_OK;
}

struct Client {
  esp_http_client_handle_t handle;
  ~Client() { if (handle) { esp_http_client_close(handle); esp_http_client_cleanup(handle); } }
};
}  // namespace

bool fetch_upload_block(const std::string &url, uint32_t start, uint32_t end, uint32_t expected_total,
                        const std::string &pin, uint8_t *buffer, size_t capacity, UploadBlock &block) {
  const bool first = start == 0 && expected_total == 0 && pin.empty();
  if (url.rfind("https://", 0) != 0 || !buffer || end < start ||
      static_cast<uint64_t>(end) - start + 1 > 4096 || static_cast<uint64_t>(end) - start + 1 > capacity ||
      (!first && (expected_total == 0 || end >= expected_total || !upload_strong_etag(pin))) || pin.size() > 256)
    return false;
  Metadata metadata;
  esp_http_client_config_t config{};
  config.url = url.c_str();
  config.method = HTTP_METHOD_GET;
  config.timeout_ms = 4000;
  config.disable_auto_redirect = true;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  config.event_handler = on_http_event;
  config.user_data = &metadata;
  Client client{esp_http_client_init(&config)};
  if (!client.handle) return false;
  char range[32];
  snprintf(range, sizeof(range), "bytes=%" PRIu32 "-%" PRIu32, start, end);
  if (esp_http_client_set_header(client.handle, "Range", range) != ESP_OK ||
      esp_http_client_set_header(client.handle, "Accept-Encoding", "identity") != ESP_OK ||
      (!first && esp_http_client_set_header(client.handle, "If-Range", pin.c_str()) != ESP_OK)) return false;
  App.feed_wdt();
  if (esp_http_client_open(client.handle, 0) != ESP_OK) return false;
  App.feed_wdt();
  int64_t length = esp_http_client_fetch_headers(client.handle);
  App.feed_wdt();
  metadata.response.status = esp_http_client_get_status_code(client.handle);
  uint32_t total = 0;
  if (length < 0 || metadata.invalid || esp_http_client_is_chunked_response(client.handle) ||
      length != metadata.response.length ||
      !validate_upload_response(metadata.response, start, end, expected_total, pin, total)) return false;
  uint32_t received = 0;
  while (received < metadata.response.length) {
    App.feed_wdt();
    int n = esp_http_client_read(client.handle, reinterpret_cast<char *>(buffer + received), metadata.response.length - received);
    App.feed_wdt();
    if (n <= 0 || static_cast<uint32_t>(n) > metadata.response.length - received) return false;
    received += n;
  }
  if (!esp_http_client_is_complete_data_received(client.handle)) return false;
  block = UploadBlock{total, received, metadata.response.etag};
  return true;
}
}  // namespace nspanel_lovelace
}  // namespace esphome
#endif
