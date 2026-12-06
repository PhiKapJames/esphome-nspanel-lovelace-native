#define HOST_REAL_SETUP
#define TEST_DEVICE_MODE
#include "panel_fixture.h"

using namespace esphome;
using namespace esphome::nspanel_lovelace;

static void test_subscription_count() {
  NSPanelLovelace::ha_subscription_count = 0;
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

  check(NSPanelLovelace::ha_subscription_count == 16,
        "subscription count: 8 light + 3 sensor + 2 select + 3 weather");

  api::global_api_server = previous_server;
}

int main() {
  test_subscription_count();
  printf("failures: %d\n", failures);
  return failures ? 1 : 0;
}
