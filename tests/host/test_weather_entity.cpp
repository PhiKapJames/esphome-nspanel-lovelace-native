// Permanent host regressions for the first weather-entity slice:
// ownership/dedup, unchanged screensaver wire bytes, scalar attributes, and
// missing-attribute non-overwrite.
#include <cstdio>
#include <string>
#include <vector>

#define HOST_REAL_SETUP
#define TEST_DEVICE_MODE
#include "panel_fixture.h"

using namespace esphome;
using namespace esphome::nspanel_lovelace;

static void check(bool ok, const char *label) {
  if (!ok) { std::printf("FAIL: %s\n", label); std::exit(1); }
}

struct WeatherEntityPanel : Panel {
  using Panel::entities_;
  using Panel::on_weather_temperature_update_;
};

static int count_weather_subscriptions(api::APIServer &server) {
  int n = 0;
  for (auto &kv : server.subscriptions)
    if (kv.first.first == "weather.lab") ++n;
  return n;
}

static void test_one_entity_one_subscription_set() {
  api::APIServer server;
  server.state_subscribed = true;
  auto *prev = api::global_api_server;
  api::global_api_server = &server;
  WeatherEntityPanel panel;
  panel.set_weather_entity_id("weather.lab");
  // Same id also listed as a normal entity: must dedup.
  panel.create_entity("weather.lab");
  auto *screensaver = panel.create_screensaver("screensaver");
  auto current = std::make_shared<WeatherItem>("current");
  current->set_icon_by_weather_condition("sunny");
  current->set_value("21.5");
  screensaver->add_item(current);
  for (int i = 0; i < 4; ++i)
    screensaver->add_item(std::make_shared<WeatherItem>(std::string("fc") + char('0' + i)));
  panel.page_mgr_.find_page("screensaver", true);
  panel.setup();

  check(panel.entities_.size() == 1, "one WeatherEntity when weather id appears twice");
  // The host fake only records attribute subscriptions (state goes through
  // the no-op CustomAPIDevice path), so 7 is the pinned, recordable count.
  check(count_weather_subscriptions(server) == 7,
        "one recorded subscription set (7) for the weather source");
  api::global_api_server = prev;
}

static void test_screensaver_bytes_unchanged() {
  WeatherEntityPanel panel;
  host_millis += 70000;
  display.clear();
  api::APIServer server;
  server.state_subscribed = false;
  api::global_api_server = &server;
  panel.set_weather_entity_id("weather.lab");
  auto *screensaver = panel.create_screensaver("screensaver");
  auto current = std::make_shared<WeatherItem>("current");
  current->set_icon_by_weather_condition("sunny");
  current->set_value("21.5");
  screensaver->add_item(current);
  for (int i = 0; i < 4; ++i)
    screensaver->add_item(std::make_shared<WeatherItem>(std::string("fc") + char('0' + i)));
  panel.page_mgr_.find_page("screensaver", true);
  panel.init_weather_forecast_slots();
  panel.on_weather_temperature_update_("weather.lab", "21.5");
  check(display.size() == 1, "initial render publishes once");
  const std::string expected = "weatherUpdate~~~\356\226\230~65504~~21.5\302\260C~~~~~~~~~~~~~~~~~~~~~~~~";
  check(display.back() == expected, "screensaver wire bytes unchanged");
}

static void test_scalar_attributes_readable() {
  api::APIServer server;
  server.state_subscribed = true;
  auto *prev = api::global_api_server;
  api::global_api_server = &server;
  Panel panel;
  panel.set_weather_entity_id("weather.lab");
  auto entity = panel.create_entity("weather.lab");
  panel.setup();
  server.deliver("weather.lab", "humidity", "45");
  server.deliver("weather.lab", "pressure", "1013");
  server.deliver("weather.lab", "wind_speed", "3.5");
  server.deliver("weather.lab", "wind_bearing", "270");
  server.deliver("weather.lab", "visibility", "10");
  check(entity->get_attribute(ha_attr_type::humidity) == "45", "humidity readable");
  check(entity->get_attribute(ha_attr_type::pressure) == "1013", "pressure readable");
  check(entity->get_attribute(ha_attr_type::wind_speed) == "3.5", "wind_speed readable");
  check(entity->get_attribute(ha_attr_type::wind_bearing) == "270", "wind_bearing readable");
  check(entity->get_attribute(ha_attr_type::visibility) == "10", "visibility readable");
  api::global_api_server = prev;
}

static void test_missing_attribute_does_not_overwrite() {
  api::APIServer server;
  server.state_subscribed = true;
  auto *prev = api::global_api_server;
  api::global_api_server = &server;
  Panel panel;
  panel.set_weather_entity_id("weather.lab");
  auto entity = panel.create_entity("weather.lab");
  panel.setup();
  server.deliver("weather.lab", "humidity", "45");
  check(entity->get_attribute(ha_attr_type::humidity) == "45", "humidity present");
  server.deliver("weather.lab", "humidity", "");
  check(entity->get_attribute(ha_attr_type::humidity) == "45", "empty does not overwrite present value");
  // An unrelated attribute delivery does not clobber humidity either.
  server.deliver("weather.lab", "pressure", "1013");
  check(entity->get_attribute(ha_attr_type::humidity) == "45", "other attr does not clobber humidity");
  api::global_api_server = prev;
}

int main() {
  test_one_entity_one_subscription_set();
  test_screensaver_bytes_unchanged();
  test_scalar_attributes_readable();
  test_missing_attribute_does_not_overwrite();
  std::printf("ok weather entity slice\n");
  return 0;
}