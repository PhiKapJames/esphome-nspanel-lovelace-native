// Permanent host regressions for the first weather-entity slice:
// ownership/dedup, unchanged screensaver wire bytes, scalar attributes, and
// missing-attribute clearing.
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
  using Panel::on_entity_attribute_update_;
};

static void count_weather_subscriptions(api::APIServer &server, int &state_calls, int &attr_calls) {
  state_calls = 0;
  attr_calls = 0;
  for (auto &kv : server.subscriptions) {
    if (kv.first.first != "weather.lab") continue;
    if (kv.first.second.empty()) ++state_calls;
    else ++attr_calls;
  }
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

  check(panel.entities_.size() == 1, "one Entity when weather id appears twice");
  int state_calls = 0, attr_calls = 0;
  count_weather_subscriptions(server, state_calls, attr_calls);
  check(state_calls == 1, "exactly one state subscription for the weather source");
  check(attr_calls == 7, "exactly seven attribute subscriptions for the weather source");
  api::global_api_server = prev;
}

static void test_recorded_subscription_path_updates_screensaver() {
  WeatherEntityPanel panel;
  host_millis += 70000;
  display.clear();
  api::APIServer server;
  server.state_subscribed = false;
  auto *prev = api::global_api_server;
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
  panel.setup();
  server.state_subscribed = true;
  display.clear();
  server.deliver("weather.lab", "", "rainy");
  server.deliver("weather.lab", "temperature", "18.0");
  server.deliver("weather.lab", "temperature_unit", "\302\260F");
  check(display.size() >= 1, "recorded subscription path renders");
  // The final delivery drives the wire; check the temperature/unit made it.
  check(display.back().find("18.0") != std::string::npos, "temperature delivered through recorded path");
  check(display.back().find("\302\260F") != std::string::npos, "temperature_unit delivered through recorded path");
  api::global_api_server = prev;
}

static void test_screensaver_bytes_unchanged() {
  WeatherEntityPanel panel;
  host_millis += 70000;
  display.clear();
  WeatherItem::temperature_unit = "\302\260C";
  panel.set_weather_entity_id("weather.lab");
  panel.create_entity("weather.lab");
  auto *screensaver = panel.create_screensaver("screensaver");
  auto current = std::make_shared<WeatherItem>("current");
  current->set_icon_by_weather_condition("sunny");
  current->set_value("21.5");
  screensaver->add_item(current);
  for (int i = 0; i < 4; ++i)
    screensaver->add_item(std::make_shared<WeatherItem>(std::string("fc") + char('0' + i)));
  panel.page_mgr_.find_page("screensaver", true);
  panel.init_weather_forecast_slots();
  panel.on_entity_attribute_update_("weather.lab", "temperature", "21.5");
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

static void test_missing_attribute_clears() {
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
  check(entity->get_attribute(ha_attr_type::humidity) == "", "empty clears the attribute");
  server.deliver("weather.lab", "pressure", "1013");
  check(entity->get_attribute(ha_attr_type::humidity) == "", "other attr does not change humidity");
  api::global_api_server = prev;
}

int main() {
  test_one_entity_one_subscription_set();
  test_recorded_subscription_path_updates_screensaver();
  test_screensaver_bytes_unchanged();
  test_scalar_attributes_readable();
  test_missing_attribute_clears();
  std::printf("ok weather entity slice\n");
  return 0;
}