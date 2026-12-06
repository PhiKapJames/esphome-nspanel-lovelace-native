#pragma once
#include <cstdint>
using esp_err_t = int;
constexpr int ESP_OK = 0;
constexpr int ESP_FAIL = -1;
enum { HTTP_EVENT_ON_HEADER, HTTP_METHOD_GET, HTTP_METHOD_HEAD };
using esp_http_client_handle_t = void *;
struct esp_http_client_event_t { int event_id; esp_http_client_handle_t client; void *data; int data_len; void *user_data; char *header_key; char *header_value; };
struct esp_http_client_config_t {
  const char *url = nullptr;
  const char *cert_pem = nullptr;
  int method = 0;
  int timeout_ms = 0;
  bool disable_auto_redirect = false;
  int max_redirection_count = 0;
  bool is_async = false;
  bool keep_alive_enable = false;
  esp_err_t (*event_handler)(esp_http_client_event_t *) = nullptr;
  void *user_data = nullptr;
  esp_err_t (*crt_bundle_attach)(void *) = nullptr;
  bool skip_cert_common_name_check = false;
};
esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *);
esp_err_t esp_http_client_perform(esp_http_client_handle_t);
esp_err_t esp_http_client_set_method(esp_http_client_handle_t, int);
esp_err_t esp_http_client_set_header(esp_http_client_handle_t, const char *, const char *);
esp_err_t esp_http_client_open(esp_http_client_handle_t, int);
int64_t esp_http_client_fetch_headers(esp_http_client_handle_t);
int esp_http_client_get_status_code(esp_http_client_handle_t);
int esp_http_client_get_content_length(esp_http_client_handle_t);
int esp_http_client_get_errno(esp_http_client_handle_t);
bool esp_http_client_is_chunked_response(esp_http_client_handle_t);
int esp_http_client_read(esp_http_client_handle_t, char *, int);
bool esp_http_client_is_complete_data_received(esp_http_client_handle_t);
esp_err_t esp_http_client_close(esp_http_client_handle_t);
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t);
inline const char *esp_err_to_name(esp_err_t) { return "ERR"; }
