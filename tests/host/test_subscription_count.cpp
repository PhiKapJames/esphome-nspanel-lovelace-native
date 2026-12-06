#define HOST_REAL_SETUP
#define TEST_DEVICE_MODE
#include "panel_fixture.h"

using namespace esphome;
using namespace esphome::nspanel_lovelace;

static void test_subscription_count() {
  // Seed non-zero to prove constructor/setup reset the counter.
  NSPanelLovelace::ha_subscription_count = 999;
  api::CustomAPIDevice::host_subscribe_homeassistant_state_calls = 0;

  api::APIServer server;
  server.state_subscribed = true;
  auto *previous_server = api::global_api_server;
  api::global_api_server = &server;

  Panel panel;
  panel.create_entity("light.test");
  panel.create_entity("sensor.test");
  panel.create_entity("select.test");
  panel.set_weather_entity_id("weather.test");
  panel.setup();

  // 8 light + 3 sensor + 2 select + 3 weather (state/temp/temp_unit) = 16 total (no forecast subscription on this base)
  check(NSPanelLovelace::ha_subscription_count == 16,
        "ha_subscription_count reset and counted all paths");
  // plain state calls: 3 weather + 3 entity state = 6
  check(api::CustomAPIDevice::host_subscribe_homeassistant_state_calls == 6,
        "recorded plain subscribe calls");
  // attr subscriptions recorded via APIServer map: 7 + 2 + 1 = 10
  check(server.subscriptions.size() == 10,
        "APIServer recorded attribute subscriptions");

  api::global_api_server = previous_server;
}

int main() {
  test_subscription_count();
  printf("failures: %d\n", failures);
  return failures ? 1 : 0;
}
