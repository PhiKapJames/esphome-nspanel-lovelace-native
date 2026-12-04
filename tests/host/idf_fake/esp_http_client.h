#pragma once
#include <cstdint>
using esp_err_t = int;
constexpr int ESP_OK = 0;
enum { HTTP_EVENT_ON_HEADER, HTTP_METHOD_GET };
using esp_http_client_handle_t = void *;
struct esp_http_client_event_t { int event_id; esp_http_client_handle_t client; void *data; int data_len; void *user_data; char *header_key; char *header_value; };
struct esp_http_client_config_t {
  const char *url; int method; int timeout_ms; bool disable_auto_redirect;
  esp_err_t (*event_handler)(esp_http_client_event_t *); void *user_data;
  esp_err_t (*crt_bundle_attach)(void *); bool skip_cert_common_name_check;
};
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *);
esp_err_t esp_http_client_set_header(esp_http_client_handle_t, const char *, const char *);
esp_err_t esp_http_client_open(esp_http_client_handle_t, int);
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t);
int esp_http_client_get_status_code(esp_http_client_handle_t);
bool esp_http_client_is_chunked_response(esp_http_client_handle_t);
int esp_http_client_read(esp_http_client_handle_t, char *, int);
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t);
esp_err_t esp_http_client_close(esp_http_client_handle_t);
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t);
