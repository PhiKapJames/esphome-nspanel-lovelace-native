#include "upload_http_idf.h"
#include <esp_http_client.h>
#include <esp_crt_bundle.h>
#include <esphome/core/application.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace esphome::nspanel_lovelace;
static int watchdog_feeds = 0;
namespace esphome { Application App; void Application::feed_wdt() { ++watchdog_feeds; } }
struct Fixture {
  esp_http_client_config_t config{};
  std::vector<std::pair<std::string, std::string>> headers;
  std::vector<std::pair<std::string, std::string>> sent;
  std::string body = std::string(4096, 'x');
  size_t position = 0;
  int closed = 0, cleaned = 0, status = 206;
  bool chunked = false, fail_open = false, fail_header = false;
} f;
esp_err_t esp_crt_bundle_attach(void *) { return 0; }
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c) { f.config = *c; return &f; }
esp_err_t esp_http_client_set_header(esp_http_client_handle_t, const char *k, const char *v) { f.sent.emplace_back(k, v); return f.fail_header ? -1 : 0; }
esp_err_t esp_http_client_open(esp_http_client_handle_t, int) { return f.fail_open ? -1 : 0; }
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t h) {
  for (auto &p : f.headers) {
    esp_http_client_event_t e{}; e.event_id = HTTP_EVENT_ON_HEADER; e.client = h; e.user_data = f.config.user_data;
    e.header_key = &p.first[0]; e.header_value = &p.second[0]; f.config.event_handler(&e);
  }
  for (auto &p : f.headers) if (p.first == "CONTENT-LENGTH") return std::stoll(p.second);
  return 0;
}
int esp_http_client_get_status_code(esp_http_client_handle_t) { return f.status; }
bool esp_http_client_is_chunked_response(esp_http_client_handle_t) { return f.chunked; }
int esp_http_client_read(esp_http_client_handle_t, char *out, int len) {
  size_t n = std::min<size_t>(len, f.body.size() - f.position); n = std::min<size_t>(n, 500);
  memcpy(out, f.body.data() + f.position, n); f.position += n; return n;
}
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t) { return f.position == f.body.size(); }
esp_err_t esp_http_client_close(esp_http_client_handle_t) { ++f.closed; return 0; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t) { ++f.cleaned; return 0; }
void reset() { f = Fixture{}; f.headers = {{"content-range", "bytes 0-4095/5000"}, {"CONTENT-LENGTH", "4096"}, {"eTaG", "\"v1\""}}; }
bool run(UploadBlock &block, uint8_t *buffer) { return fetch_upload_block("https://example.test/file", 0, 4095, 0, "", buffer, 4096, block); }
int main() {
  uint8_t buffer[4096] = {}; UploadBlock block{};
  reset(); assert(run(block, buffer));
  assert(watchdog_feeds == 0);
  assert(block.total == 5000 && block.length == 4096 && block.etag == "\"v1\"" && buffer[4095] == 'x');
  assert(f.config.crt_bundle_attach == esp_crt_bundle_attach && !f.config.skip_cert_common_name_check && f.config.disable_auto_redirect);
  assert(f.sent[0] == std::make_pair(std::string("Range"), std::string("bytes=0-4095")));
  assert(f.sent[1] == std::make_pair(std::string("Accept-Encoding"), std::string("identity")));
  assert(f.closed == 1 && f.cleaned == 1);
  reset(); f.headers.emplace_back("Content-Length", "4096"); assert(!run(block, buffer)); assert(f.position == 0 && f.cleaned == 1);
  reset(); f.headers.emplace_back("Transfer-Encoding", "chunked"); assert(!run(block, buffer)); assert(f.position == 0 && f.cleaned == 1);
  reset(); f.body.resize(4000); assert(!run(block, buffer)); assert(f.cleaned == 1);
  reset(); f.status = 302; assert(!run(block, buffer)); assert(f.position == 0 && f.cleaned == 1);
  reset(); f.chunked = true; assert(!run(block, buffer)); assert(f.position == 0 && f.cleaned == 1);
  reset(); f.headers.emplace_back("ETAG", "\"v1\""); assert(!run(block, buffer)); assert(f.position == 0);
  reset(); f.headers.emplace_back("content-encoding", "gzip"); assert(!run(block, buffer)); assert(f.position == 0);
  reset(); f.headers[1].second = "4096, 4096"; assert(!run(block, buffer)); assert(f.position == 0);
  reset(); f.headers[2].second = std::string(257, 'a'); assert(!run(block, buffer)); assert(f.position == 0);
  reset(); f.fail_open = true; assert(!run(block, buffer)); assert(f.cleaned == 1);
  reset(); f.fail_header = true; assert(!run(block, buffer)); assert(f.cleaned == 1);
  reset(); f.headers[0].second = "bytes 4096-4999/5000"; f.headers[1].second = "904"; f.body.resize(904);
  assert(fetch_upload_block("https://example.test/file", 4096, 4999, 5000, "\"v1\"", buffer, sizeof(buffer), block));
  assert(block.length == 904 && f.sent[2].first == "If-Range" && f.sent[2].second == "\"v1\"");
  reset(); assert(!fetch_upload_block("http://example.test/file", 0, 4095, 0, "", buffer, sizeof(buffer), block)); assert(f.cleaned == 0);
  puts("ok    upload HTTP adapter");
}
