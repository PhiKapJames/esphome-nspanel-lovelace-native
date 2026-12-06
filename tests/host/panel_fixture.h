// Shared host fixture: real panel methods, with ESPHome services and display
// output replaced by host fixtures. Include from a test TU only; it defines
// the ESPHome stub environment, host_panel.inc and the Panel subclass.
#include <algorithm>
#include <cinttypes>
#include <cstdarg>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <deque>
#include <utility>
#include <functional>
#include <map>
#include <optional>
#include <tuple>
#include <string>
#include <vector>

#define USE_TIME
// Native weather is compiled in so the weather dispatch/guard/renderer methods
// are the production code paths; JSON-dependent methods are extracted only
// when a real ArduinoJson include dir is available (see run.sh).
#define USE_NSPANEL_NATIVE_WEATHER
#ifndef ESP_LOGD
#define ESP_LOGD(...) ((void)0)
#endif
#ifndef ESP_LOGE
#define ESP_LOGE(...) ((void)0)
#endif
#ifndef ESP_LOGI
#define ESP_LOGI(...) ((void)0)
#endif
#ifndef ESP_LOGW
#define ESP_LOGW(...) ((void)0)
#endif
#ifndef ESP_LOGV
#define ESP_LOGV(...) ((void)0)
#endif
#define GPIO_NUM_4 4
#define pdMS_TO_TICKS(n) (n)
inline int host_gpio_high_calls = 0;
inline void gpio_set_level(int, int level) { if (level) ++host_gpio_high_calls; }
static std::function<void(int)> host_delay_hook;
inline void vTaskDelay(int ms) { if (host_delay_hook) host_delay_hook(ms); }
inline void delay(uint32_t ms) { if (host_delay_hook) host_delay_hook(static_cast<int>(ms)); }
inline void yield() {}
static std::function<void(uint8_t)> host_read_byte_hook;

#include "host_time.h"
namespace esphome {
using std::optional;
using std::to_string;
using StringRef = std::string;
struct ESPPreferenceObject {
  bool *loaded{nullptr};
  void *data{nullptr};
  size_t len{0};
  template<typename T> bool load(T *dest) {
    if (loaded != nullptr && !*loaded) return false;
    if (data != nullptr && len == sizeof(T)) {
      memcpy(dest, data, sizeof(T));
      return true;
    }
    return loaded != nullptr ? *loaded : false;
  }
  template<typename T> bool save(T *src) {
    if (data != nullptr && len == sizeof(T)) memcpy(data, src, sizeof(T));
    return true;
  }
};
struct ESPPreferences {
  bool loaded{false};
  uint8_t stored[64]{};
  template<typename T> ESPPreferenceObject make_preference(uint32_t) {
    return ESPPreferenceObject{&loaded, stored, sizeof(T)};
  }
};
static ESPPreferences host_prefs;
static ESPPreferences *global_preferences = &host_prefs;
struct ESPTime {
  static HostLocalTime from_epoch_local(time_t epoch) { return host_local_time(epoch); }
  time_t timestamp = 0;
  bool is_valid() const { return timestamp != 0; }
  tm value{};
  uint8_t hour = 0, minute = 0, day_of_month = 1, day_of_week = 1, month = 1;
  static ESPTime from_epoch_utc(time_t ts) { tm t{}; gmtime_r(&ts, &t); return from_c_tm(&t, ts); }
  std::string strftime(const std::string &format) const { char out[256]; return ::strftime(out, sizeof(out), format.c_str(), &value) ? out : "ERROR"; }
  static ESPTime from_c_tm(tm *t, time_t ts) { ESPTime result; result.value = *t; result.timestamp = ts; result.hour = t->tm_hour; result.minute = t->tm_min; result.day_of_month = t->tm_mday; result.day_of_week = t->tm_wday + 1; result.month = t->tm_mon + 1; return result; }
  bool fields_in_range(bool, bool) const {
    tm t = value;
    const time_t ts = timegm(&t);
    return ts != -1 && t.tm_year == value.tm_year && t.tm_mon == value.tm_mon &&
           t.tm_mday == value.tm_mday && t.tm_hour == value.tm_hour &&
           t.tm_min == value.tm_min && t.tm_sec == value.tm_sec;
  }
  void recalc_timestamp_utc(bool) { timestamp = timegm(&value); }
};
namespace time { struct RealTimeClock { ESPTime current; std::function<void()> sync; ESPTime now() { return current; } void add_on_time_sync_callback(std::function<void()> fn) { sync = std::move(fn); } }; }
namespace setup_priority { constexpr float DATA = 0; }
struct Component {
  virtual void setup() {}
  virtual void loop() {}
  virtual void dump_config() {}
  virtual float get_setup_priority() const { return 0; }
  std::function<void()> interval;
  std::map<std::string, std::function<void()>> timeouts;
  void set_timeout(const char *name, int, std::function<void()> fn) { timeouts[name] = std::move(fn); }
  void set_timeout(int, std::function<void()>) {}
  void cancel_timeout(const char *name) { timeouts.erase(name); }
  void set_interval(const char *, int, std::function<void()> fn) { interval = std::move(fn); }
  void cancel_interval(const char *) { interval = {}; }
};
namespace uart {
struct UARTComponent {
  uint32_t baud_rate{115200};
  std::vector<uint32_t> baud_history;
  uint32_t get_baud_rate() const { return baud_rate; }
  void set_baud_rate(uint32_t b) { baud_rate = b; baud_history.push_back(b); }
  void load_settings() {}
};
struct UARTDevice {
  UARTComponent *parent_{nullptr};
  std::deque<uint8_t> rx;
  std::vector<uint8_t> tx;
  void write_array(const uint8_t *data, size_t size) { tx.insert(tx.end(), data, data + size); }
  template<size_t N> void write_array(const std::array<uint8_t, N> &data) { write_array(data.data(), N); }
  void write_str(const char *s) { tx.insert(tx.end(), s, s + strlen(s)); }
  void flush() {}
  size_t available() const { return rx.size(); }
  bool read_byte(uint8_t *value) {
    if (rx.empty()) return false;
    *value = rx.front();
    rx.pop_front();
    if (host_read_byte_hook) host_read_byte_hook(*value);
    return true;
  }
};
}
uint64_t host_millis = 0;
uint32_t millis() { return static_cast<uint32_t>(host_millis); }
uint64_t millis_64() { return host_millis; }
int host_reboot_calls = 0;
int host_feed_wdt_calls = 0;
// Opt-in: lets a test drive a feed-only wait loop (no delays) through fake time.
bool host_feed_wdt_advances_time = false;
struct HostApp {
  void feed_wdt() {
    ++host_feed_wdt_calls;
    if (host_feed_wdt_advances_time && host_delay_hook) host_delay_hook(1);
  }
  std::function<void()> teardown;
  void safe_reboot() {
    ++host_reboot_calls;
    if (teardown) teardown();
  }
} App;
#ifdef USE_NSPANEL_TFT_UPLOAD
namespace network {
inline int connectivity_checks = 0;
inline bool connected = false;
bool is_connected() { ++connectivity_checks; return connected; }
}
#endif
namespace api {
struct CustomAPIDevice {
  static inline int host_subscribe_homeassistant_state_calls = 0;
  template<typename Ret, typename Class, typename... Args>
  void subscribe_homeassistant_state(Ret (Class::*callback)(Args...), const std::string &entity_id);
};
struct APIServer {
  bool state_subscribed = false;
  std::map<std::pair<std::string, std::string>, std::function<void(StringRef)>> subscriptions;
  std::vector<std::pair<std::string, std::string>> subscription_calls;
  void subscribe_home_assistant_state(const std::string &entity, optional<std::string> attribute,
                                      std::function<void(StringRef)> callback) {
    subscription_calls.push_back({entity, attribute.value_or("")});
    subscriptions[{entity, attribute.value_or("")}] = std::move(callback);
  }
  void deliver(const std::string &entity, const std::string &attribute, const std::string &value) {
    auto it = subscriptions.find({entity, attribute});
    if (it != subscriptions.end()) it->second(value);
  }
  bool is_connected_with_state_subscription() const { return state_subscribed; }
};
APIServer *global_api_server = nullptr;
template<typename Ret, typename Class, typename... Args>
void CustomAPIDevice::subscribe_homeassistant_state(Ret (Class::*callback)(Args...), const std::string &entity_id) {
  ++host_subscribe_homeassistant_state_calls;
  if (!global_api_server) return;
  auto f = [this, callback, entity_id](std::string value) {
    (static_cast<Class *>(this)->*callback)(entity_id, value);
  };
  global_api_server->subscribe_home_assistant_state(entity_id, std::optional<std::string>(), std::move(f));
}


}
namespace api {
// Stub of esphome::api::HomeAssistantServiceCallAction<>: only play() is
// observable from the component; each instance counts its own dispatches.
template<typename... Ts> struct HomeAssistantServiceCallAction {
  int plays = 0;
  void play() { ++plays; }
};
}
template<class> struct CallbackManager;
template<class... Args> struct CallbackManager<void(Args...)> {
  std::vector<std::function<void(Args...)>> callbacks;
  void add(std::function<void(Args...)> fn) { callbacks.push_back(std::move(fn)); }
  void call(Args... args) { for (auto &fn : callbacks) fn(args...); }
};
bool str_startswith(const std::string &s, const char *prefix) { return s.rfind(prefix, 0) == 0; }
std::string str_snprintf(const char *format, size_t len, ...) {
  std::vector<char> buffer(len + 1);
  va_list args;
  va_start(args, len);
  vsnprintf(buffer.data(), buffer.size(), format, args);
  va_end(args);
  return buffer.data();
}
uint16_t encode_uint16(uint8_t high, uint8_t low) { return (high << 8) | low; }
inline std::string format_hex(const std::vector<uint8_t> &) { return {}; }
uint16_t crc16(const uint8_t *bytes, size_t count, uint16_t crc = 0xffff) {
  while (count--) {
    crc ^= *bytes++;
    for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((crc & 1) ? 0xa001 : 0);
  }
  return crc;
}
}

// Forward declaration matching the real ArduinoJson 7 class; the JSON-gated
// weather test includes the real header instead (guard: the real class lives
// in an ArduinoJson inline namespace and would be ambiguous with this one).
#ifndef HOST_ARDUINOJSON
namespace ArduinoJson { class JsonObjectConst; }
#endif

#include "host_panel.h"

#include "card_items.h"
#include "cards.h"
#include "pages.h"
#include "translations.h"

namespace esphome::nspanel_lovelace {
FrozenCharMap<const char *, TRANSLATION_MAP_SIZE> TRANSLATION_MAP{};
#include "host_panel.inc"

using Data = std::map<std::string, std::string>;
struct Call { std::string action; Data data; Data data_template; };
static std::vector<Call> calls;
static std::vector<std::string> display;
#ifndef HOST_REAL_SETUP
void NSPanelLovelace::setup() {}
#else
void NSPanelLovelace::setup_time_() {}
void NSPanelLovelace::process_command(const std::string &command) { process_command_(command); }
#endif
#ifdef HOST_REAL_PAGES
#include "host_pages.inc"
#else
bool NSPanelLovelace::render_page_batch_(Page *page, bool) { if (!page) return false; page_mgr_.find_page(page->get_uuid(), true); popup_page_current_uuid_.clear(); popup_is_input_select_ = false; display.emplace_back("current page"); return true; }
bool NSPanelLovelace::render_item_update_() { display.emplace_back("tile update"); return true; }
bool NSPanelLovelace::render_item_update_(Page *, bool) { display.emplace_back("tile update"); return true; }
void NSPanelLovelace::render_page_(render_page_option) {}
void NSPanelLovelace::render_current_page_() { popup_page_current_uuid_.clear(); popup_is_input_select_ = false; display.emplace_back("current page"); }
#endif
void NSPanelLovelace::dump_config() {}
#ifdef HOST_REAL_CLOCK
#include "host_clock.inc"
#else
void NSPanelLovelace::update_datetime(datetime_mode, const char *, const char *) {}
#endif
#ifndef HOST_REAL_PAGES
void NSPanelLovelace::render_popup_notify_page_(const std::string &, const std::string &,
    const std::string &, uint16_t, const std::string &, const std::string &) {}
void NSPanelLovelace::render_climate_detail_update_(Entity *, const std::string &) {}
void NSPanelLovelace::render_climate_detail_update_(StatefulPageItem *) {}
#endif
#ifdef HOST_REAL_QUEUE
#define ESP_LOGVV(...) ((void)0)
#include "host_queue.inc"
#else
void NSPanelLovelace::dismiss_screensaver_notification_() {}
bool NSPanelLovelace::send_display_command(const std::string &command) { command_buffer_ = command; return send_buffered_command_(); }
bool NSPanelLovelace::admit_display_batch_(const std::vector<std::string> &commands, bool) { for (const auto &command : commands) display.push_back(command); return true; }
void NSPanelLovelace::retire_sleep_commands_(bool) {}
bool NSPanelLovelace::send_buffered_command_(bool, bool, bool, bool unlock_clear, bool) {
  if (unlock_clear) { command_buffer_.clear(); display.emplace_back("tile update"); return true; }
  if (!command_buffer_.empty()) { display.push_back(command_buffer_); command_buffer_.clear(); }
  return true;
}
void NSPanelLovelace::process_display_command_queue_() {
  if (command_buffer_.empty()) return;
  display.push_back(command_buffer_);
  command_buffer_.clear();
}
#endif
void NSPanelLovelace::call_ha_service_(const std::string &action, const Data &data, const Data &templates) {
  calls.push_back({action, data, templates});
}

struct Panel : NSPanelLovelace {
  using NSPanelLovelace::render_popup_page_update_;
  using NSPanelLovelace::render_cover_detail_update_;
  using NSPanelLovelace::command_buffer_;
  using NSPanelLovelace::page_mgr_;
  using NSPanelLovelace::popup_page_current_uuid_;
  using NSPanelLovelace::on_entity_attribute_update_;
  void feed(const std::vector<uint8_t> &bytes) {
    rx.insert(rx.end(), bytes.begin(), bytes.end());
    loop();
  }
  size_t buffered() const { return buffer_.size(); }
  static std::vector<uint8_t> encode(const std::string &payload) {
    std::vector<uint8_t> wire{0x55, 0xbb, static_cast<uint8_t>(payload.size()),
                             static_cast<uint8_t>(payload.size() >> 8)};
    wire.insert(wire.end(), payload.begin(), payload.end());
    auto crc = crc16(wire.data(), wire.size());
    wire.push_back(crc & 0xff);
    wire.push_back(crc >> 8);
    return wire;
  }
  void run_timeout(const char *name = "btnpr") {
    auto pending = timeouts.extract(name);
    if (!pending.empty()) pending.mapped()();
    loop();
  }
#ifndef HOST_REAL_QUEUE
  void submit_fixture_picker(const std::string &uuid, Entity *entity) {
    submitted_picker_entity_ = entity;
    submitted_picker_page_ = page_mgr_.current_page();
    submitted_picker_timeout_generation_ = timeout_generation_;
    submitted_picker_uuid_ = uuid;
    submitted_picker_options_ = entity->is_type(entity_type::light) ? entity->get_effects() : entity->get_selection_options();
    submitted_picker_invalid_ = false;
    submitted_popup_known_ = true;
  }
#endif
  auto debounce_state() const {
    return std::make_tuple(button_press_timeout_set_, button_press_uuid_, button_press_type_, button_press_value_,
                           timeouts.count("btnpr"));
  }
  void frame(const std::string &payload) {
    feed(encode(payload));
    run_timeout();
  }
};

static int failures;
static void check(bool ok, const std::string &label) {
  printf("%s %s\n", ok ? "ok  " : "FAIL", label.c_str());
  failures += !ok;
}
}  // namespace esphome::nspanel_lovelace
