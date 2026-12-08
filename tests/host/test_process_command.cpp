#define HOST_REAL_SETUP
#define TEST_DEVICE_MODE
#include "panel_fixture.h"

using namespace esphome;
using namespace esphome::nspanel_lovelace;

static void test_outage_debounce() {
  auto *server = api::global_api_server;
  Panel panel;
  calls.clear();
  server->state_subscribed = true;
  panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider,10"));
  panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider,20"));
  auto extracted = panel.timeouts.extract("btnpr");
  check(!extracted.empty(), "HA repeat callback was actually extracted before loss");
  server->state_subscribed = false;
  panel.loop();
  server->state_subscribed = true;
  panel.loop();
  panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider,30"));
  panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider,40"));
  check(panel.timeouts.count("btnpr") == 1, "new HA repeat is pending before stale callback runs");
  if (!extracted.empty()) extracted.mapped()();
  check(calls.size() == 2 && calls[0].action == "light.turn_on" &&
        calls[0].data == Data{{"entity_id", "light.test"}, {"brightness", "25"}} &&
        calls[1].data == Data{{"entity_id", "light.test"}, {"brightness", "76"}} &&
        panel.timeouts.count("btnpr") == 1,
        "stale HA callback cannot dispatch or cancel a newer repeat");
  panel.run_timeout();
  check(calls.size() == 3 && calls[2].data == Data{{"entity_id", "light.test"}, {"brightness", "102"}},
        "newer repeat still dispatches after stale callback");

  server->state_subscribed = false;
  panel.loop();
  panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider,30"));
  panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider,40"));
  server->state_subscribed = true;
  panel.run_timeout();
  check(calls.size() == 3, "offline HA presses cannot arm a replay after reconnect");

  auto card = panel.create_page<UnlockCard>("vault", "Vault", 10);
  card->set_pin("1234");
  card->set_destination("secret");
  auto secret = panel.create_page<GridCard>("secret", "Secret", 10);
  panel.page_mgr_.find_page("vault", true);
  server->state_subscribed = false;
  panel.feed(Panel::encode("event,buttonPress2,navigate.vault,cardUnlock-unlock,9999"));
  panel.feed(Panel::encode("event,buttonPress2,navigate.vault,cardUnlock-unlock,1234"));
  panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider,70"));
  panel.run_timeout();
  check(panel.page_mgr_.current_page() == secret && calls.size() == 3,
        "offline HA press preserves pending local PIN retry");
  panel.page_mgr_.find_page("vault", true);
  panel.feed(Panel::encode("event,buttonPress2,navigate.uuid.secret,button"));
  panel.page_mgr_.find_page("vault", true);
  panel.feed(Panel::encode("event,buttonPress2,navigate.uuid.secret,button"));
  panel.run_timeout();
  check(panel.page_mgr_.current_page() == secret, "offline navigation repeat executes");

  auto alarm = panel.create_entity("alarm_control_panel.test");
  alarm->set_attribute(ha_attr_type::open_sensors, "door");
  panel.feed(Panel::encode("event,buttonPress2,alarm_control_panel.test,opnSensorNotify"));
  panel.feed(Panel::encode("event,buttonPress2,alarm_control_panel.test,opnSensorNotify"));
  check(panel.timeouts.count("btnpr") == 1, "offline cached sensor popup repeat is queued");
  panel.run_timeout();
  check(!panel.timeouts.count("btnpr") && calls.size() == 3, "offline cached sensor popup repeat completes locally");
  server->state_subscribed = true;
}

static void test_uart_recovery() {
  Panel panel;
  std::vector<std::string> received;
  panel.add_incoming_msg_callback([&](std::string message) { received.push_back(message); });
  const std::string next = "event,custom,next";
  const auto wire = Panel::encode(next);
  const auto reached_next = [&]() {
    bool ok = received == std::vector<std::string>{next} && panel.buffered() == 0;
    received.clear();
    return ok;
  };
  panel.feed({0x55, 0xbb, 0x01, 0x10});  // 4097 bytes
  check(panel.buffered() == 0, "oversized UART header rejected immediately");
  panel.feed(wire);
  check(reached_next(), "valid frame accepted after oversized header");
  panel.feed({0x55});
  panel.feed(wire);
  check(reached_next(), "overlapping UART headers recover");
  panel.feed({0x55, 0xbb, 0xff});
  panel.feed(wire);
  check(reached_next(), "rejected length retains trailing first sync byte");
  host_millis += 200;
  panel.feed({0x55, 0xbb});
  panel.feed(wire);
  check(reached_next(), "rejected length retains trailing sync pair");
  host_millis += 200;
  panel.feed({0x88, 0x55});
  panel.feed({wire.begin() + 1, wire.end()});
  check(reached_next(), "rejected Nextion ready header retains frame sync");
  host_millis += 200;
  panel.feed({0x55, 0xbb, 0x00, 0x10, 'x'});  // In-range (4096), but truncated.
  host_millis += 200;
  panel.feed(wire);
  check(reached_next(), "valid frame accepted after idle following truncated in-range UART frame");

  // A plausible partial length swallows a whole following frame in the same drain.
  const auto lost = Panel::encode("event,custom,swallowed");
  const auto length = static_cast<uint8_t>(lost.size() + 1);
  std::vector<uint8_t> burst{0x55, 0xbb, length, 0, 'x'};
  burst.insert(burst.end(), lost.begin(), lost.end());
  const auto crc = crc16(burst.data(), burst.size());
  burst.push_back(static_cast<uint8_t>(crc ^ 1));
  burst.push_back(static_cast<uint8_t>(crc >> 8));
  burst.insert(burst.end(), wire.begin(), wire.end());
  panel.feed(burst);
  check(reached_next(), "same UART drain drops embedded frame and recovers after bad outer CRC");

  Panel fragmented;
  fragmented.add_incoming_msg_callback([&](std::string message) { received.push_back(message); });
  const std::string outer = "event,custom,outer:" + std::string(wire.begin(), wire.end()) + ":end";
  const auto outer_wire = Panel::encode(outer);
  fragmented.feed({outer_wire.begin(), outer_wire.end() - 6});
  check(received.empty(), "embedded CRC-valid packet not dispatched before outer frame completes");
  host_millis += 20;
  fragmented.feed({outer_wire.end() - 6, outer_wire.end()});
  check(received == std::vector<std::string>{outer}, "fragmented outer frame dispatches exactly once");
  received.clear();
  fragmented.feed({outer_wire.begin(), outer_wire.end() - 6});
  host_millis += 200;
  fragmented.loop();
  check(received.empty() && fragmented.buffered() == 0, "expiry discards partial frame without dispatching embedded packet");
}

static void test_wire() {
  Panel panel;
  auto climate = panel.create_entity("climate.test");
  climate->set_attribute(ha_attr_type::preset_modes, "['eco','home']");
  climate->set_attribute(ha_attr_type::swing_modes, "['off','both']");
  climate->set_attribute(ha_attr_type::fan_modes, "['auto','high']");
  panel.create_entity("light.test");
  const auto reject = [&](const std::string &wire, const std::string &label = "") {
    calls.clear();
    panel.frame("event,buttonPress2," + wire);
    check(calls.empty(), "reject " + (label.empty() ? wire : label));
  };
  const auto accept = [&](const std::string &wire, const char *action, const Data &data, const Data &templates = {}) {
    calls.clear();
    panel.frame("event,buttonPress2," + wire);
    check(calls.size() == 1 && calls.front().action == action && calls.front().data == data &&
          calls.front().data_template == templates, "dispatch " + wire);
  };
  for (const char *bad : {"abc", "-1", "2", "0junk", "", "2147483648"})
    for (const char *mode : {"preset_modes", "swing_modes", "fan_modes"})
      reject(std::string("climate.test,mode-") + mode + "," + bad);
  reject(std::string("climate.test,mode-preset_modes,0") + '\0' + 'x', "mode index with embedded NUL");
  accept("climate.test,mode-preset_modes,0", "climate.set_preset_mode", {{"entity_id", "climate.test"}, {"preset_mode", "eco"}});
  accept("climate.test,mode-swing_modes,0", "climate.set_swing_mode", {{"entity_id", "climate.test"}, {"swing_mode", "off"}});
  accept("climate.test,mode-fan_modes,0", "climate.set_fan_mode", {{"entity_id", "climate.test"}, {"fan_mode", "auto"}});
  for (const char *wire : {"light.test,OnOff,off", "light.test,OnOff,2", "light.test,,OnOff,1",
      "light.test,OnOff,,1", "light.test,OnOff,1,", "light.test,brightnessSlider,-1",
      "light.test,colorTempSlider,101", "cover.test,positionSlider,101", "cover.test,tiltSlider,-1",
      "media_player.test,volumeSlider,101", "climate.test,tempUpdHighLow,|250|190",
      "climate.test,tempUpdHighLow,250||190", "climate.test,tempUpdHighLow,250|190|",
      "climate.test,tempUpdHighLow,250|190|210", "light.test,colorWheel,80||80|160",
      "light.test,colorWheel,80|80|160|", "light.test,colorWheel,0|0|1e-46",
      "light.test,colorWheel,0|0|1e-45", "light.test,colorWheel,0|0|1e100",
      "light.test,colorWheel,1e308|0|160",
      "timer.test,timer-start,0::30:00", "timer.test,timer-start,0:35:60",
      "timer.test,timer-start,999999999:00:00", "timer.test,timer-start,abc",
      "timer.test,timer", "timer.test,timer-cancel,0:01:00", "number.test,number-set,nan"}) reject(wire);
  accept("light.test,OnOff,1", "light.turn_on", {{"entity_id", "light.test"}});
  accept("light.test,OnOff,0", "light.turn_off", {{"entity_id", "light.test"}});
  accept("light.test,brightnessSlider,100", "light.turn_on", {{"entity_id", "light.test"}, {"brightness", "255"}});
  accept("light.test,colorWheel,160|80|160", "light.turn_on", {{"entity_id", "light.test"}}, {{"rgb_color", "[255,0,0]"}});
  accept("climate.test,tempUpdHighLow,250|190", "climate.set_temperature", {{"entity_id", "climate.test"}, {"target_temp_high", "25.0"}, {"target_temp_low", "19.0"}});
  accept("climate.test,tempUpd,-32768", "climate.set_temperature", {{"entity_id", "climate.test"}, {"temperature", "-3276.8"}});
  reject("climate.test,tempUpd,-32769");
  reject("climate.test,tempUpdHighLow,32768|-32768");
  climate->set_attribute(ha_attr_type::min_temp, "-15.5");
  climate->set_attribute(ha_attr_type::max_temp, "120");
  for (const char *wire : {"climate.test,tempUpd,2147483647", "climate.test,tempUpd,-2147483648",
      "climate.test,tempUpd,1205", "climate.test,tempUpd,-160", "climate.test,tempUpdHighLow,1205|-155",
      "climate.test,tempUpdHighLow,1200|-160", "climate.test,tempUpdHighLow,2147483647|-2147483648"}) reject(wire);
  accept("climate.test,tempUpd,-155", "climate.set_temperature", {{"entity_id", "climate.test"}, {"temperature", "-15.5"}});
  accept("climate.test,tempUpd,1200", "climate.set_temperature", {{"entity_id", "climate.test"}, {"temperature", "120.0"}});
  accept("climate.test,tempUpdHighLow,1200|-155", "climate.set_temperature", {{"entity_id", "climate.test"}, {"target_temp_high", "120.0"}, {"target_temp_low", "-15.5"}});
  const std::pair<const char *, const char *> movement[] = {
    {"up", "cover.open_cover"}, {"stop", "cover.stop_cover"}, {"down", "cover.close_cover"},
    {"tiltOpen", "cover.open_cover_tilt"}, {"tiltStop", "cover.stop_cover_tilt"}, {"tiltClose", "cover.close_cover_tilt"},
  };
  for (const auto &[button, service] : movement) {
    const std::string wire = std::string("cover.test,") + button;
    reject(wire + ",0");
    accept(wire, service, {{"entity_id", "cover.test"}});
    accept(wire + ",", service, {{"entity_id", "cover.test"}});
  }
  accept("timer.test,timer-start,00:90:01", "timer.start", {{"entity_id", "timer.test"}, {"duration", "01:30:01"}});
  accept("timer.test,timer-start,00:1440:00", "timer.start", {{"entity_id", "timer.test"}, {"duration", "24:00:00"}});
  accept("timer.test,timer-start,00:65535:59", "timer.start", {{"entity_id", "timer.test"}, {"duration", "1092:15:59"}});
  for (const char *bad : {"00:65536:00", "00:90:60", "00:-90:01", "01:90:01", "00:90:01:"})
    reject(std::string("timer.test,timer-start,") + bad);
  accept("timer.test,timer-start,0:35:40", "timer.start", {{"entity_id", "timer.test"}, {"duration", "0:35:40"}});
  accept("timer.test,timer-start", "timer.start", {{"entity_id", "timer.test"}});
  accept("timer.test,timer-start,", "timer.start", {{"entity_id", "timer.test"}});
  reject("number.test,number-set,0x1p2");
  reject("climate.test,tempUpdHighLow,190|250");
  accept("number.test,number-set,12345678.123456789", "number.set_value", {{"entity_id", "number.test"}, {"value", "12345678.123456789"}});
  display.clear();
  calls.clear();
  std::vector<std::string> raw_events;
  panel.add_incoming_msg_callback([&](std::string message) { raw_events.push_back(message); });
  panel.frame("event,custom,a,b,c,d,e");
  check(raw_events == std::vector<std::string>{"event,custom,a,b,c,d,e"}, "custom multi-field event reaches callback");
  panel.frame("event,buttonPress2," + std::string(200, ','));
  check(calls.empty(), "separator-heavy frame rejected");
  const std::vector<std::string> short_details{
    "event,pageOpenDetail,cover,", "event,pageOpenDetail,,uuid.cover", "event,pageOpenDetail,cover"};
  raw_events.clear();
  for (const auto &event : short_details) panel.frame(event);
  check(display.empty(), "short detail frames do not render");
  check(raw_events == short_details, "each short detail frame reaches the raw callback exactly once");
  panel.frame("event,pageOpenDetail,cover,uuid.cover");
  check(display.empty(), "unknown detail item is ignored");
}

static void test_button_validation() {
  Panel panel;
  calls.clear();
  std::vector<std::string> raw;
  panel.add_incoming_msg_callback([&](std::string event) { raw.push_back(event); });
  for (const std::string bad : {"switch.test,button,junk", "switch.test,media-next", "media_player.test,media-back,junk",
       "climate.test,hvac_action,", "climate.test,hvac_action,heating", "light.test,hvac_action,heat"}) {
    const auto event = "event,buttonPress2," + bad;
    raw.clear();
    panel.frame(event);
    check(calls.empty() && raw == std::vector<std::string>{event}, "bad action ignored, raw event kept: " + bad);
  }
  for (const auto &[action, service] : {std::pair{"switch.test,button", "switch.toggle"},
       std::pair{"media_player.test,media-back", "media_player.media_previous_track"},
       std::pair{"climate.test,hvac_action,heat", "climate.set_hvac_mode"}}) {
    calls.clear();
    panel.frame(std::string("event,buttonPress2,") + action);
    check(calls.size() == 1 && calls.front().action == service, std::string("valid action: ") + action);
  }
  calls.clear();
  for (const std::string value : {"10", "20", "30", "junk"})
    panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider," + value));
  panel.feed(Panel::encode("event,buttonPress2,switch.test,media-next"));
  const auto origin = panel.create_page<EntitiesCard>("origin");
  const auto destination = panel.create_page<EntitiesCard>("destination");
  panel.feed(Panel::encode("event,buttonPress2,navigate.uuid.missing,button"));
  panel.feed(Panel::encode("event,buttonPress2,switch.bad.name,button"));
  display.clear();
  panel.feed(Panel::encode("event,buttonPress2,navigate.uuidXdestination,button"));
  check(panel.page_mgr_.current_page() == origin && display.empty() && panel.timeouts.count("btnpr"),
        "malformed navigate.uuid delimiter cannot navigate or cancel queued repeat");
  check(calls.size() == 1 && panel.timeouts.count("btnpr"), "malformed action neither dispatches nor cancels queued repeat");
  panel.run_timeout();
  check(calls.size() == 2 && calls.back().data == Data{{"entity_id", "light.test"}, {"brightness", "76"}},
        "malformed repeat cannot replace last valid queued payload");
  panel.frame("event,buttonPress2,navigate.uuid.destination,button");
  check(panel.page_mgr_.current_page() == destination && display == std::vector<std::string>{"current page"},
        "correctly delimited navigate.uuid switches to the existing destination");
}

static void test_popup_selection() {
  Panel panel;
  const auto cover = panel.create_entity("cover.test");
  const auto sw = panel.create_entity("switch.test");
  const auto first = panel.create_page<EntitiesCard>("first");
  first->add_item(std::make_shared<EntitiesCardEntityItem>("cover", cover));
  first->add_item(std::make_shared<EntitiesCardEntityItem>("switch", sw));
  panel.create_page<EntitiesCard>("second");
  for (const std::string event : {"popupFan,uuid.cover", "popupShutter,uuid.switch", "unknown,uuid.cover"}) {
    display.clear();
    panel.frame("event,pageOpenDetail," + event);
    check(display.empty() && panel.popup_page_current_uuid_.empty(), "wrong or unsupported popup: " + event);
    panel.popup_page_current_uuid_.clear();
  }
  panel.frame("event,pageOpenDetail,popupShutter,uuid.cover");
  check(panel.popup_page_current_uuid_ == "cover", "successful popup records UUID");
  panel.popup_page_current_uuid_.clear();
  panel.frame("event,buttonPress2,uuid.cover,up");  // Populate the global UUID cache.
  panel.page_mgr_.find_page("second", true);
  display.clear();
  panel.frame("event,pageOpenDetail,popupShutter,uuid.cover");
  check(display.empty() && panel.popup_page_current_uuid_.empty(), "cached item from a different page cannot open popup");
}

static void test_media_source_subscription_refresh() {
  api::APIServer server;
  server.state_subscribed = true;
  auto *previous_server = api::global_api_server;
  api::global_api_server = &server;
  Panel panel;
  auto entity = panel.create_entity("media_player.test");
  panel.create_page<EntitiesCard>("page")->add_item(std::make_shared<EntitiesCardEntityItem>("item", entity));
  panel.setup();
  server.deliver("media_player.test", "source_list", "['Radio','TV']");
  server.deliver("media_player.test", "source", "Radio");
  panel.frame("event,pageOpenDetail,popupInSel,uuid.item");
  panel.submit_fixture_picker("item", entity.get());
  display.clear();
  server.deliver("media_player.test", "source", "TV");
  panel.run_timeout("media_player.test");
  check(!display.empty() && display.back().find("~media_player~TV~Radio?TV~") != std::string::npos,
        "subscribed source refresh preserves exact current label and options");
  calls.clear();
  panel.frame("event,buttonPress2,uuid.item,mode-media_player,0");
  check(calls.size() == 1 && calls.front().data == Data{{"entity_id", "media_player.test"}, {"source", "Radio"}},
        "source refresh preserves exact dispatch mapping");
  display.clear();
  server.deliver("media_player.test", "source", "a");
  panel.run_timeout("media_player.test");
  display.clear();
  server.deliver("media_player.test", "source", std::string("a\0b", 3));
  panel.run_timeout("media_player.test");
  check(!display.empty() && display.back().find("~media_player~a_b~Radio?TV~") != std::string::npos,
        "embedded NUL source update refreshes full sanitized label");
  api::global_api_server = previous_server;
}

static void test_light_effect_popup() {
  Panel panel;
  auto light = panel.create_entity("light.test");
  auto first = panel.create_page<EntitiesCard>("light-page");
  first->add_item(std::make_shared<EntitiesCardEntityItem>("light", light));
  panel.create_page<EntitiesCard>("other-page");
  light->set_attribute(ha_attr_type::effect_list, "['Pulse','Rainbow']");
  display.clear();
  panel.frame("event,pageOpenDetail,popupLight,uuid.light");
  check(!display.empty() && display.front().find("entityUpdateDetail~uuid.light~") == 0, "light detail opens first");
  display.clear();
  panel.frame("event,pageOpenDetail,popupInSel,uuid.light");
  panel.submit_fixture_picker("light", light.get());
  check(!display.empty() && display.front().find("entityUpdateDetail2~uuid.light~") == 0 &&
        display.front().find("~Pulse?Rainbow~") != std::string::npos, "effect button opens light options");
  calls.clear();
  panel.frame("event,buttonPress2,uuid.light,mode-light,1");
  check(calls.size() == 1 && calls.front().data == Data{{"entity_id", "light.test"}, {"effect", "Rainbow"}}, "effect index dispatches");
  display.clear();
  panel.on_entity_attribute_update_("light.test", "state", "on");
  panel.run_timeout("light.test");
  panel.on_entity_attribute_update_("light.test", "effect_list", "['Pulse','Rainbow']");
  panel.run_timeout("light.test");
  check(panel.popup_page_current_uuid_ == "light" &&
        std::find(display.begin(), display.end(), "current page") == display.end(),
        "state update and unchanged options leave effects picker open");

  calls.clear();
  panel.feed(Panel::encode("event,buttonPress2,uuid.light,mode-light,1"));
  check(panel.timeouts.count("btnpr") && calls.empty(), "valid effect repeat is queued before options change");
  display.clear();
  panel.on_entity_attribute_update_("light.test", "effect_list", "['Pulse','Sparkle']");
  check(!panel.timeouts.count("btnpr"), "options change cancels a queued effect tap");
  panel.run_timeout("light.test");
  check(display == std::vector<std::string>{"current page"}, "changed options close effects picker instead of relabeling in place");
  panel.run_timeout("btnpr");
  check(calls.empty(), "cancelled effect repeat cannot dispatch");

  // Keep an unrelated valid repeat pending while the stale frame arrives on its own.
  panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider,10"));
  panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider,30"));
  check(panel.timeouts.count("btnpr") == 1, "valid brightness repeat is pending before stale tap");
  calls.clear();
  const auto before_stale_tap = panel.debounce_state();
  panel.feed(Panel::encode("event,buttonPress2,uuid.light,mode-light,0"));
  check(calls.empty(), "standalone stale effect tap makes no HA call");
  check(panel.debounce_state() == before_stale_tap, "standalone stale effect tap leaves debounce unchanged");
  panel.run_timeout("btnpr");
  check(calls.size() == 1 && calls.front().data == Data{{"entity_id", "light.test"}, {"brightness", "76"}},
        "valid repeat still dispatches after stale effect tap");
  calls.clear();

  display.clear();
  panel.frame("event,pageOpenDetail,popupInSel,uuid.light");
  panel.submit_fixture_picker("light", light.get());
  check(!display.empty() && display.front().find("~Pulse?Sparkle~") != std::string::npos, "reopened picker shows new options");
  panel.frame("event,buttonPress2,uuid.light,mode-light,1");
  check(calls.size() == 1 && calls.front().data == Data{{"entity_id", "light.test"}, {"effect", "Sparkle"}},
        "fresh tap selects the newly displayed effect");

  panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider,10"));
  panel.feed(Panel::encode("event,buttonPress2,light.test,brightnessSlider,30"));
  check(panel.popup_page_current_uuid_ == "light" && panel.timeouts.count("btnpr") == 1,
        "brightness repeat is pending while the effects picker is open");
  const auto before_close = panel.debounce_state();
  calls.clear();
  display.clear();
  panel.on_entity_attribute_update_("light.test", "effect_list", "['Pulse','Rainbow']");
  panel.loop();
  check(display == std::vector<std::string>{"current page"} && panel.popup_page_current_uuid_.empty() &&
        panel.debounce_state() == before_close && calls.empty(),
        "effects picker closes without changing the pending brightness repeat");
  panel.run_timeout("btnpr");
  check(calls.size() == 1 && calls.front().action == "light.turn_on" &&
        calls.front().data == Data{{"entity_id", "light.test"}, {"brightness", "76"}},
        "brightness repeat queued before picker closure still dispatches");

  panel.on_entity_attribute_update_("light.test", "effect_list", "['', '?', 'Pulse?Fast', '', 'Sea~Blue, Slow']");
  display.clear();
  panel.frame("event,pageOpenDetail,popupInSel,uuid.light");
  panel.submit_fixture_picker("light", light.get());
  check(!display.empty() && display.front().find("~_?Pulse_Fast?Sea_Blue, Slow~") != std::string::npos,
        "effect labels preserve one slot per nonempty entry and escape TFT delimiters");
  for (const auto &[index, effect] : {std::pair{"0", "?"}, std::pair{"1", "Pulse?Fast"}, std::pair{"2", "Sea~Blue, Slow"}}) {
    calls.clear();
    panel.frame(std::string("event,buttonPress2,uuid.light,mode-light,") + index);
    check(calls.size() == 1 && calls.front().data == Data{{"entity_id", "light.test"}, {"effect", effect}},
          std::string("effect tap preserves original option at index ") + index);
  }
  calls.clear();
  panel.frame("event,buttonPress2,uuid.light,mode-light,3");
  check(calls.empty(), "empty entries and embedded delimiters do not add effect slots");
  panel.on_entity_attribute_update_("light.test", "effect_list", "['','']");
  display.clear();
  panel.frame("event,pageOpenDetail,popupInSel,uuid.light");
  check(!display.empty() && display.front().size() >= 2 && display.front().substr(display.front().size() - 2) == "~~",
        "all-empty effects produce an empty picker");
  panel.frame("event,buttonPress2,uuid.light,mode-light,0");
  check(calls.empty(), "empty picker does not dispatch an effect");

  panel.page_mgr_.find_page("other-page", true);
  display.clear();
  panel.frame("event,pageOpenDetail,popupInSel,uuid.light");
  check(display.empty(), "effects popup rejects a light from another page");
}

static void test_effect_utf8() {
  Panel panel;
  const auto light = panel.create_entity("light.test");
  panel.create_page<EntitiesCard>("effects")->add_item(std::make_shared<EntitiesCardEntityItem>("light", light));
  const auto open = [&](const std::string &value) {
    panel.on_entity_attribute_update_("light.test", "effect_list", value);
    panel.run_timeout("light.test");
    display.clear();
    panel.frame("event,pageOpenDetail,popupInSel,uuid.light");
    panel.submit_fixture_picker("light", light.get());
  };
  const auto tap = [&](int index, const std::string &effect) {
    calls.clear();
    panel.frame("event,buttonPress2,uuid.light,mode-light," + std::to_string(index));
    return calls.size() == 1 && calls.front().action == "light.turn_on" &&
        calls.front().data == Data{{"entity_id", "light.test"}, {"effect", effect}};
  };
  open(R"(['Pulse','Warm\xa0White','Invisible\u200bMark','Tag\U000e0001','Rainbow'])");
  const std::string escaped_labels = u8"Pulse?Warm\u00a0White?Invisible\u200bMark?Tag\U000e0001?Rainbow";
  check(!display.empty() && display.front().find("~" + escaped_labels + "~") != std::string::npos,
        "Python repr escapes render UTF-8 without dropping neighbors");
  check(tap(0, "Pulse") && tap(1, u8"Warm\u00a0White") && tap(2, u8"Invisible\u200bMark") &&
        tap(3, u8"Tag\U000e0001") && tap(4, "Rainbow"), "escaped Unicode taps dispatch exact UTF-8 values");

  open(R"(['Pulse','Line\nBreak','Carriage\rReturn','Rainbow'])");
  check(!display.empty() && display.front().find("~Pulse?Line_Break?Carriage_Return?Rainbow~") != std::string::npos,
        "escaped LF and CR are sanitized only in labels");
  check(tap(0, "Pulse") && tap(1, "Line\nBreak") && tap(2, "Carriage\rReturn") && tap(3, "Rainbow"),
        "escaped LF and CR dispatch decoded values with neighboring indices intact");

  for (char control : {'\n', '\r'}) {
    open(std::string("['Pulse','Raw") + control + "Break','Rainbow']");
    calls.clear();
    panel.frame("event,buttonPress2,uuid.light,mode-light,0");
    check(!display.empty() && display.front().size() >= 2 &&
          display.front().substr(display.front().size() - 2) == "~~" && calls.empty(),
          control == '\n' ? "raw quoted LF rejects the whole list" : "raw quoted CR rejects the whole list");
  }

  for (const std::string &bad : {std::string(R"(\xG0)"), std::string(R"(\u12)"), std::string(R"(\ud800)"),
       std::string(R"(\U00110000)"), std::string("\xc0\xaf"), std::string("\xe2\x82")}) {
    open("['Pulse','" + bad + "','Rainbow']");
    calls.clear();
    panel.frame("event,buttonPress2,uuid.light,mode-light,0");
    check(!display.empty() && display.front().size() >= 2 &&
          display.front().substr(display.front().size() - 2) == "~~" && calls.empty(),
          "invalid effect encoding fails closed without shifting indices");
  }

  std::string list = "[";
  std::string labels;
  std::string last_effect;
  for (int i = 0; i < 16; ++i) {
    const std::string prefix = std::string(i == 13 ? 34 : 36, 'L') + std::to_string(10 + i);
    const std::string glyph = i >= 13 ? u8"\U0001f600" : i % 2 == 0 ? u8"\u20ac" : u8"\u00e9";
    const std::string effect = prefix + glyph + std::string(20, 'Z');
    if (i != 0) list += ',';
    list += "'" + effect + "'";
    if (i == 14) last_effect = effect;
    if (i >= 15) continue;
    if (!labels.empty()) labels += '?';
    labels += prefix;
    if (i % 2 != 0) labels += glyph;
  }
  open(list + "]");
  check(labels.size() == 598 && !display.empty() && display.front().find("~" + labels + "~") != std::string::npos,
        "15 long labels fit the TFT list and truncate only at complete UTF-8 characters");
  check(tap(14, last_effect), "15th effect dispatches its full untruncated name");
  calls.clear();
  panel.frame("event,buttonPress2,uuid.light,mode-light,15");
  check(calls.empty(), "16th effect is not selectable");
}

static void test_select_truncation() {
  Panel panel;
  auto sel = panel.create_entity("select.test");
  panel.create_page<EntitiesCard>("select-page")->add_item(std::make_shared<EntitiesCardEntityItem>("select", sel));
  std::string list = "[";
  for (int i = 0; i < 16; ++i) {
    if (i) list += ",";
    list += "'o" + std::to_string(i) + "'";
  }
  list += "]";
  panel.on_entity_attribute_update_("select.test", "options", list);
  display.clear();
  panel.frame("event,pageOpenDetail,popupInSel,uuid.select");
  panel.submit_fixture_picker("select", sel.get());
  // 15 rendered slots
  check(!display.empty() && display.front().find("~o0?o1?o2?o3?o4?o5?o6?o7?o8?o9?o10?o11?o12?o13?o14~") != std::string::npos,
        "select truncates 16 options to 15 rendered slots");
  calls.clear();
  panel.frame("event,buttonPress2,uuid.select,mode-select,14");
  check(calls.size() == 1 && calls.front().data == Data{{"entity_id", "select.test"}, {"option", "o14"}},
        "select 15th option (index 14) dispatches");
  calls.clear();
  panel.frame("event,buttonPress2,uuid.select,mode-select,15");
  check(calls.empty(), "select 16th option (index 15) is not dispatched");
}

static void test_uuid() {
  Panel panel;
  const auto cover = panel.create_entity("cover.test");
  const auto page = panel.create_page<EntitiesCard>("uuid-page");
  page->add_item(std::make_shared<EntitiesCardEntityItem>("cover", cover));
  page->add_item(std::make_shared<EntitiesCardEntityItem>("", cover));
  std::vector<std::string> raw;
  panel.add_incoming_msg_callback([&](std::string event) { raw.push_back(event); });
  for (const std::string id : {"uuid.cover", "uuid.missing", "uuid.", "uuidXcover", "uuidx.cover", "uuid"}) {
    display.clear();
    raw.clear();
    const std::string event = "event,pageOpenDetail,popupShutter," + id;
    panel.frame(event);
    check((display.empty() == (id != "uuid.cover")) && raw == std::vector<std::string>{event},
          "popup render and unchanged raw callback: " + id);
    calls.clear();
    raw.clear();
    const std::string button = "event,buttonPress2," + id + ",up";
    panel.frame(button);
    check(raw == std::vector<std::string>{button}, "unchanged button raw callback: " + id);
    check(id == "uuid.cover" ? calls.size() == 1 && calls.front().data == Data{{"entity_id", "cover.test"}} : calls.empty(),
          "cover command UUID resolution: " + id);
  }
}

static void test_thermostat_steps() {
  Panel panel;
  auto climate = panel.create_entity("climate.test");
  ThermoCard thermo("thermo", climate);
  const Data single_min{{"entity_id", "climate.test"}, {"temperature", "20.0"}};
  const Data single_max{{"entity_id", "climate.test"}, {"temperature", "25.0"}};
  auto dispatch = [&](const std::string &event, const Data &expected, const std::string &label) {
    calls.clear();
    panel.frame("event,buttonPress2,climate.test," + event);
    check(expected.empty() ? calls.empty() : calls.size() == 1 &&
          calls.front().action == "climate.set_temperature" && calls.front().data == expected, label);
  };
  auto render_controls = [&]() {
    std::string buffer;
    thermo.render(buffer);
    std::vector<std::string> fields;
    size_t start = 0, end;
    while ((end = buffer.find('~', start)) != std::string::npos) {
      fields.emplace_back(buffer, start, end - start);
      start = end + 1;
    }
    std::array<int, 5> values{};
    check(fields.size() > 57 && str_to_int(fields[16], values[0]) && str_to_int(fields[18], values[1]) &&
          str_to_int(fields[19], values[2]) && str_to_int(fields[20], values[3]) &&
          (fields[57].empty() || str_to_int(fields[57], values[4])), "TFT receives numeric thermostat fields");
    return values;
  };
  auto set_limits = [&](const char *min, const char *max, const char *step) {
    climate->set_attribute(ha_attr_type::min_temp, min);
    climate->set_attribute(ha_attr_type::max_temp, max);
    climate->set_attribute(ha_attr_type::target_temp_step, step);
  };
  set_limits("20.0", "25.0", "0.5");
  climate->set_attribute(ha_attr_type::temperature, "20.2");
  const auto lower = render_controls();
  // v4.3.3 tests the pre-step value only, then sends the result verbatim.
  int next = lower[0] > lower[1] ? lower[0] - lower[3] : lower[0];
  check(next == 197, "TFT decrements 20.2 to 19.7 before sending");
  dispatch("tempUpd," + std::to_string(next), single_min, "single lower TFT overshoot clamps to 20.0");
  climate->set_attribute(ha_attr_type::temperature, "24.8");
  const auto upper = render_controls();
  next = upper[0] < upper[2] ? upper[0] + upper[3] : upper[0];
  check(next == 253, "TFT increments 24.8 to 25.3 before sending");
  dispatch("tempUpd," + std::to_string(next), single_max, "single upper TFT overshoot clamps to 25.0");

  set_limits("-2.04", "3.07", "0.25");
  climate->set_attribute(ha_attr_type::temperature, "");
  climate->set_attribute(ha_attr_type::target_temp_high, "2.9");
  climate->set_attribute(ha_attr_type::target_temp_low, "-1.9");
  const auto [dual_high, dual_min, dual_max, dual_step, dual_low] = render_controls();
  check(dual_min == -20 && dual_max == 30 && dual_step == 2, "fractional HA bounds round inward and TFT step truncates to tenths");
  const int high = dual_high < dual_max ? dual_high + dual_step : dual_high;
  const int low = dual_low > dual_min ? dual_low - dual_step : dual_low;
  check(high == 31 && low == -21, "dual TFT buttons step past both limits before sending");
  dispatch("tempUpdHighLow," + std::to_string(high) + "|" + std::to_string(low),
          {{"entity_id", "climate.test"}, {"target_temp_high", "3.0"}, {"target_temp_low", "-2.0"}},
          "dual fractional overshoots clamp to legal signed endpoints");
  dispatch("tempUpdHighLow,30|-19", {{"entity_id", "climate.test"}, {"target_temp_high", "3.0"},
          {"target_temp_low", "-1.9"}}, "in-range negative dual setpoint is unchanged");
  dispatch("tempUpdHighLow,-21|-19", {}, "reversed pair rejects before normalization");
  dispatch("tempUpdHighLow,32|-22", {}, "a full step past either limit cannot result from TFT pre-step check");
  dispatch("tempUpd,-2000", {}, "grossly out-of-range single setpoint rejects");

  set_limits("20.04", "25.0", "0.1");
  climate->set_attribute(ha_attr_type::target_temp_high, "24.0");
  climate->set_attribute(ha_attr_type::target_temp_low, "20.04");
  const auto [high_up, min_up, max_up, step_up, low_up] = render_controls();
  check(low_up == min_up && min_up == 201, "rendered low setpoint matches the fractional minimum");
  dispatch("tempUpdHighLow," + std::to_string(high_up < max_up ? high_up + step_up : high_up) + "|" + std::to_string(low_up),
          {{"entity_id", "climate.test"}, {"target_temp_high", "24.1"}, {"target_temp_low", "20.1"}},
          "dual high-up dispatches with untouched fractional low endpoint");

  set_limits("-5.0", "-2.04", "0.1");
  climate->set_attribute(ha_attr_type::target_temp_high, "-2.04");
  climate->set_attribute(ha_attr_type::target_temp_low, "-4.0");
  const auto [high_down, min_down, max_down, step_down, low_down] = render_controls();
  check(high_down == max_down && max_down == -21, "rendered high setpoint matches the negative fractional maximum");
  dispatch("tempUpdHighLow," + std::to_string(high_down) + "|" + std::to_string(low_down > min_down ? low_down - step_down : low_down),
          {{"entity_id", "climate.test"}, {"target_temp_high", "-2.1"}, {"target_temp_low", "-4.1"}},
          "dual low-down dispatches with untouched fractional high endpoint");

  set_limits("20.04", "24.96", "0.5");
  const auto positive = render_controls();
  check(positive[1] == 201 && positive[2] == 249, "positive fractional minimum rounds toward the legal range");
  dispatch("tempUpd,200", {{"entity_id", "climate.test"}, {"temperature", "20.1"}},
          "single fractional minimum clamps inward");
  set_limits("-5.0", "-2.04", "0.5");
  const auto negative = render_controls();
  check(negative[1] == -50 && negative[2] == -21, "negative fractional maximum rounds toward the legal range");
  dispatch("tempUpd,-20", {{"entity_id", "climate.test"}, {"temperature", "-2.1"}},
          "single negative fractional maximum clamps inward");
  set_limits("20.04", "20.06", "0.5");
  dispatch("tempUpd,200", {}, "no legal tenths endpoint in an empty representable range");
}

static void test_tile_callbacks() {
  const std::string switch_type = "switch", cover_type = "cover";
  const auto sw = std::make_shared<Entity>("switch.test", switch_type.c_str());
  const auto cover = std::make_shared<Entity>("cover.test", cover_type.c_str());
  GridCardEntityItem grid_switch("grid-switch", sw), grid_cover("grid-cover", cover);
  EntitiesCardEntityItem entities_switch("entities-switch", sw);
  sw->set_state("on");
  check(grid_switch.get_icon_color() == 64909, "grid switch callback sets on color");
  check(entities_switch.get_icon_color() == 64909 && entities_switch.get_value() == "1", "entities switch callback sets on wire value");
  cover->set_state("open");
  check(grid_cover.get_icon_color() == 64909, "grid cover callback sets open color");
  cover->set_state("closed");
  check(grid_cover.get_icon_color() == 17299, "grid cover callback sets closed color");

  const std::string lock_type = "lock";
  const auto lock = std::make_shared<Entity>("lock.test", lock_type.c_str());
  StatusIconItem status_lock("status-lock", lock);
  lock->set_state("locked");
  check(std::strcmp(CHAR8_CAST(status_lock.get_icon_value()), CHAR8_CAST(icon_t::lock)) == 0,
        "lock status icon is a closed padlock while locked");
  lock->set_state("unlocked");
  check(std::strcmp(CHAR8_CAST(status_lock.get_icon_value()), CHAR8_CAST(icon_t::lock_open)) == 0,
        "lock status icon opens when unlocked");
}

static void test_numeric_render() {
  auto climate = std::make_shared<Entity>("climate.test");
  ThermoCard thermo("thermo", climate);
  std::string buffer;
  climate->set_attribute(ha_attr_type::temperature, "3e38");
  climate->set_attribute(ha_attr_type::min_temp, "-214748400");
  climate->set_attribute(ha_attr_type::max_temp, "214748364.7");
  climate->set_attribute(ha_attr_type::target_temp_step, "1e20");
  thermo.render(buffer);
  check(buffer.find("~0~unknown~0~0~5~") != std::string::npos,
        "thermostat extreme values render safe single/min/max/step fallbacks");
  climate->set_attribute(ha_attr_type::temperature, "");
  climate->set_attribute(ha_attr_type::target_temp_high, "22.5");
  climate->set_attribute(ha_attr_type::target_temp_low, "-1e30");
  thermo.render(buffer);
  check(buffer.find("~225~unknown~") != std::string::npos && buffer.size() >= 4 &&
        buffer.compare(buffer.size() - 4, 4, "~0~1") == 0, "thermostat dual setpoint conversion is safe");

  auto media = std::make_shared<Entity>("media_player.test");
  MediaCard media_card("media", media);
  media->set_attribute(ha_attr_type::volume_level, "3e38");
  media_card.render(buffer);
  check(buffer.find("media_player.test~~~~~0~") != std::string::npos, "bad media volume renders safe fallback");

  const char *ranges[][4] = {
      // min_k, max_k, value_k, expected_slider (0=max_k/cool, 100=min_k/warm)
      {"2000", "6500", "6500", "0"},
      {"2000", "6500", "2000", "100"},
      {"2000", "6500", "3000", "78"},
      {"2000", "6500", "2147483647", "0"},   // clamp above max_k -> coolest
      {"2000", "6500", "-2147483648", "disable"}, // invalid negative -> disabled
      {"3000", "3000", "3000", "disable"},    // equal bounds -> disabled/predictable
      {"0", "6500", "3000", "disable"},       // zero bound -> disabled
      {"6500", "2000", "3000", "disable"},    // reversed bounds -> disabled
  };
  for (const auto &[min, max, value, expected] : ranges) {
    Entity light("light.test");
    light.set_attribute(ha_attr_type::min_color_temp_kelvin, min);
    light.set_attribute(ha_attr_type::max_color_temp_kelvin, max);
    light.set_attribute(ha_attr_type::color_temp_kelvin, value);
    const auto slider = color_temp_kelvin_slider(
        light.get_attribute(ha_attr_type::min_color_temp_kelvin),
        light.get_attribute(ha_attr_type::max_color_temp_kelvin),
        light.get_attribute(ha_attr_type::color_temp_kelvin));
    check(slider == expected,
          std::string("kelvin conversion with bounds ") + min + ".." + max + " and value " + value);
  }

  Panel panel;
  auto fan = panel.create_entity("fan.test");
  const auto page = panel.create_page<EntitiesCard>("fan-page");
  page->add_item(std::make_shared<EntitiesCardEntityItem>("fan", fan));
  fan->set_attribute(ha_attr_type::percentage_step, "25");
  fan->set_attribute(ha_attr_type::percentage, "3e38");
  display.clear();
  panel.frame("event,pageOpenDetail,popupFan,uuid.fan");
  check(!display.empty() && display.front().find("~0~4~") != std::string::npos, "bad fan speed renders safe fallback");
}

static void test_cover_popup() {
  Panel panel;
  const auto cover = panel.create_entity("cover.test");
  const auto page = panel.create_page<EntitiesCard>("cover-page");
  const auto tile = std::make_shared<EntitiesCardEntityItem>("cover", cover);
  page->add_item(tile);
  cover->set_state("opening");
  cover->set_attribute(ha_attr_type::supported_features, "240");
  cover->set_attribute(ha_attr_type::current_tilt_position, "40");
  const std::string tile_payload = tile->render();
  const auto popup_has_tilt = [](const std::string &suffix) {
    return !display.empty() && display.front().find("entityUpdateDetail~uuid.cover~") == 0 &&
           display.front().size() >= suffix.size() &&
           display.front().compare(display.front().size() - suffix.size(), suffix.size(), suffix) == 0;
  };
  display.clear();
  panel.frame("event,pageOpenDetail,popupShutter,uuid.cover");
  check(popup_has_tilt("~enable~enable~enable~40%"), "registered popup initially renders tilt 40%");
  // A stale button UUID can clear the general item lookup cache.
  panel.frame("event,buttonPress2,uuid.missing,tiltSlider,40");
  display.clear();
  panel.on_entity_attribute_update_("cover.test", "current_tilt_position", "100");
  panel.run_timeout("cover.test");
  check(display.size() == 1 && popup_has_tilt("~disable~enable~enable~100%"),
        "tilt attribute refreshes the open popup even after an unrelated UUID lookup");
  check(!tile->get_render_invalid() && tile->render() == tile_payload, "tilt refresh leaves tile cached");

  panel.popup_page_current_uuid_.clear();
  display.clear();
  panel.on_entity_attribute_update_("cover.test", "current_tilt_position", "0");
  panel.run_timeout("cover.test");
  check(display.empty() && !tile->get_render_invalid(), "tilt attribute does not refresh a closed popup or its tile");

  cover->set_attribute(ha_attr_type::supported_features, "48");  // Open/close tilt only, no stop or slider.
  for (const auto &[position, suffix] : {std::pair{"0", "~enable~disable~disable~disable"},
      std::pair{"100", "~disable~disable~enable~disable"}, std::pair{"50", "~enable~disable~enable~disable"}}) {
    cover->set_attribute(ha_attr_type::current_tilt_position, position);
    display.clear();
    panel.frame("event,pageOpenDetail,popupShutter,uuid.cover");
    check(popup_has_tilt(suffix), std::string("arrow-only tilt at ") + position);
  }
  struct Case { const char *features, *position, *slider, *text, *buttons; };
  for (const Case &test : {
      Case{"0", "40", "disable", ": opening", "disable~disable~disable"},
      Case{"1", "40", "disable", "position: 40%", "enable~disable~disable"},
      Case{"2", "40", "disable", "position: 40%", "disable~disable~enable"},
      Case{"8", "40", "disable", "position: 40%", "disable~enable~disable"},
      Case{"11", "40", "disable", "position: 40%", "enable~enable~enable"},
      Case{"128", "40", "disable", ": opening", "disable~disable~disable"},
      Case{"4", "0", "0", "position: 0%", "disable~disable~disable"},
      Case{"15", "100", "100", "position: 100%", "disable~enable~enable"},
      Case{"15", "unavailable", "disable", "position: opening", "enable~enable~enable"},
      Case{"4", "", "disable", "position: opening", "disable~disable~disable"},
      Case{"4", "101", "disable", "position: opening", "disable~disable~disable"},
      Case{"4x", "40", "disable", ": opening", "disable~disable~disable"},
  }) {
    cover->set_attribute(ha_attr_type::supported_features, test.features);
    cover->set_attribute(ha_attr_type::current_position, test.position);
    display.clear();
    panel.frame("event,pageOpenDetail,popupShutter,uuid.cover");
    std::vector<std::string> fields;
    if (!display.empty()) {
      size_t start = 0;
      for (size_t end = display.front().find('~'); end != std::string::npos; end = display.front().find('~', start)) {
        fields.emplace_back(display.front(), start, end - start);
        start = end + 1;
      }
      fields.emplace_back(display.front(), start);
    }
    check(fields.size() == 20 && fields[0] == "entityUpdateDetail" && fields[1] == "uuid.cover" &&
          fields[2] == test.slider && fields[3] == test.text &&
          fields[9] + "~" + fields[10] + "~" + fields[11] == test.buttons,
          std::string("cover popup wire: features=") + test.features + " position='" + test.position + "'");
  }
}

static void test_details() {
  Panel panel;
  auto cover = panel.create_entity("cover.test");
  EntitiesCardEntityItem tile("cover", cover);
  cover->set_state("closed");
  cover->set_attribute(ha_attr_type::current_position, "0");
  cover->set_attribute(ha_attr_type::supported_features, "255");
  for (const char *bad : {"abc", "256", "-1"}) {
    cover->set_attribute(ha_attr_type::current_position, bad);
    check(tile.get_value().find("|enable|enable|disable") != std::string::npos,
          std::string("invalid position retains state-based controls: ") + bad);
    panel.render_cover_detail_update_(&tile);
    const auto &detail = panel.command_buffer_;
    check(std::count(detail.begin(), detail.end(), '~') == 19 &&
          detail.find("~enable~enable~disable~") != std::string::npos,
          std::string("complete state-based cover detail: ") + bad);
  }
  cover->set_state("opening");
  cover->set_attribute(ha_attr_type::current_position, "40");
  cover->set_attribute(ha_attr_type::current_tilt_position, "unavailable");
  panel.render_cover_detail_update_(&tile);
  check(panel.command_buffer_.find("~enable~enable~enable~") != std::string::npos,
        "invalid tilt preserves position controls and stop");
  cover->set_attribute(ha_attr_type::current_position, "unavailable");
  check(tile.get_value().find("|enable|") != std::string::npos, "invalid position preserves stop control");
  cover->set_attribute(ha_attr_type::current_tilt_position, "");
  cover->set_attribute(ha_attr_type::current_position, "");
  cover->set_state("open");
  panel.render_cover_detail_update_(&tile);
  check(panel.command_buffer_.find("~disable~enable~enable~") != std::string::npos,
        "open cover without position can close");
  cover->set_state("closed");
  panel.render_cover_detail_update_(&tile);
  check(panel.command_buffer_.find("~enable~enable~disable~") != std::string::npos,
        "closed cover without position can open");
  cover->set_attribute(ha_attr_type::current_position, "0");
  cover->set_attribute(ha_attr_type::current_position, "101");
  cover->set_attribute(ha_attr_type::current_position, "40");
  check(tile.get_value() != "|||disable|disable|disable", "cover recovers after invalid position");
  cover->set_attribute(ha_attr_type::current_tilt_position, "bad");
  check(tile.get_value() != "|||disable|disable|disable", "tile ignores unrelated invalid tilt");
  auto timer = panel.create_entity("timer.test");
  auto page = panel.create_page<EntitiesCard>("test-page");
  auto timer_item = std::make_shared<EntitiesCardEntityItem>("timer", timer);
  page->add_item(timer_item);
  EntitiesCardEntityItem &popup = *timer_item;
  timer->set_state("idle");
  for (const char *bad : {"0:bad:00", "00:90:01", "2147483647:59:59", "0::00:00", "0:00:60", "0:00:00:"}) {
    timer->set_attribute(ha_attr_type::duration, bad);
    display.clear();
    panel.command_buffer_ = "stale";
    panel.popup_page_current_uuid_ = "timer";
    const bool rendered = panel.render_popup_page_update_(&popup, true);
    check(!rendered && display.empty() &&
          !panel.interval && panel.command_buffer_.empty() && panel.popup_page_current_uuid_ == "timer",
          std::string("invalid timer opening leaves existing popup intact: ") + bad);
  }
  timer->set_attribute(ha_attr_type::duration, "1:02:03");
  display.clear();
  calls.clear();
  panel.frame("event,pageOpenDetail,popupTimer,uuid.timer");
  check(display.size() >= 2 && display[1].find("~uuid.timer~62~3~") != std::string::npos,
        "popupTimer frame resolves registered item and renders details");
  panel.frame("event,buttonPress2,uuid.timer,timer-start,0:35:40");
  check(calls.size() == 1 && calls[0].action == "timer.start" &&
        calls[0].data == Data{{"entity_id", "timer.test"}, {"duration", "0:35:40"}},
        "timer button resolves registered item and sends exact action");
  display.clear();
  check(panel.render_popup_page_update_(&popup, true) && display.size() == 2 &&
        display.back().find("~uuid.timer~62~3~") != std::string::npos && !panel.interval,
        "idle timer renders duration without periodic redraw");

  display.clear();
  host_millis += 1000;
  panel.loop();
  check(display.empty(), "idle timer leaves TFT inactivity alone");

  esphome::time::RealTimeClock clock{{1735689600}};  // 2025-01-01 00:00:00 UTC
  panel.set_time_id(&clock);
  timer->set_state("active");
  timer->set_attribute(ha_attr_type::finishes_at, "2025-01-01T00:01:05.123+00:00");
  panel.popup_page_current_uuid_ = "timer";
  display.clear();
  check(panel.render_popup_page_update_(&popup, true) && !panel.interval &&
        display.back().find("~uuid.timer~1~5~") != std::string::npos, "active timer renders snapshot without interval");
  timer->set_attribute(ha_attr_type::finishes_at, "2025-01-02T00:00:00Z");
  display.clear();
  check(panel.render_popup_page_update_(&popup, true) && display.back().find("~uuid.timer~1440~0~") != std::string::npos,
        "24-hour active timer retains full duration");
  timer->set_attribute(ha_attr_type::finishes_at, "2025-02-30T00:01:05Z");
  display.clear();
  check(!panel.render_popup_page_update_(&popup, true) && !panel.interval, "invalid calendar date rejected");
  timer->set_attribute(ha_attr_type::finishes_at, "2025-01-01T01:01:05+01:00");
  panel.popup_page_current_uuid_ = "timer";
  display.clear();
  check(panel.render_popup_page_update_(&popup, true) && display.back().find("~uuid.timer~1~5~") != std::string::npos,
        "active timer respects timezone offset");
  ++clock.current.timestamp;
  display.clear();
  panel.on_entity_attribute_update_("timer.test", "finishes_at", "2025-01-01T00:02:00Z");
  panel.run_timeout("timer.test");
  check(display.size() == 1 && display.back().find("~uuid.timer~1~59~") != std::string::npos,
        "HA restart refreshes the open timer with a new snapshot");
  timer->set_attribute(ha_attr_type::finishes_at, "2025-01-01T00:10:00Z");
  const auto opened_at = host_millis;
  display.clear();
  panel.frame("event,pageOpenDetail,popupTimer,uuid.timer");
  check(std::count(display.begin(), display.end(), "timeout~30") == 1 &&
        std::count(display.begin(), display.end(), "timeout~10") == 0, "timer popup uses only its 30-second timeout");
  for (int i = 1; i <= 35; ++i) {
    host_millis = opened_at + i * 1000;
    ++clock.current.timestamp;
    if (panel.interval) { auto refresh = panel.interval; refresh(); }
    panel.loop();
  }
  check(!panel.interval && panel.popup_page_current_uuid_ == "timer" && display.size() == 2,
        "timer takes one snapshot and leaves touch-driven expiry to the TFT");

}

static void test_service_tile() {
  Panel panel;
  auto service_tile = panel.create_entity("service.power_off");
  service_tile->set_ha_service(
      "remote.send_command",
      {{"entity_id", "remote.example_remote"}},
      {{"command", "['standby']"}});
  panel.create_entity("service.unconfigured");
  auto page = panel.create_page<GridCard>("service-page");
  page->add_item(std::make_shared<GridCardEntityItem>("power", service_tile));

  calls.clear();
  panel.frame("event,buttonPress2,service.power_off,button");
  check(calls.size() == 1 && calls.back().action == "remote.send_command" &&
        calls.back().data == Data{{"entity_id", "remote.example_remote"}} &&
        calls.back().data_template == Data{{"command", "['standby']"}},
        "service tile dispatches named action with plain and templated data");

  calls.clear();
  panel.frame("event,buttonPress2,service.unconfigured,button");
  check(calls.empty(), "service tile without configured action is ignored");
}

static void test_long_sleep_timeout() {
  Panel panel;
  const uint64_t start = 10000;
  host_millis = start;

  display.clear();
  panel.set_display_timeout(10);
  check(display == std::vector<std::string>{"timeout~10"}, "timeout <=65 stays under TFT control");

  display.clear();
  panel.set_display_timeout(600);
  check(display == std::vector<std::string>{"timeout~0"}, "long timeout disables the TFT timer");

  display.clear();
  host_millis = start + 599000;
  panel.loop();
  check(display.empty(), "ESP32 timer does not fire before the configured deadline");

  // A touch restarts the idle countdown even when it does not change the page.
  panel.frame("event,buttonPress2,none,button");
  display.clear();
  host_millis = start + 600000;
  panel.loop();
  check(display.empty(), "touch resets the ESP32 idle countdown");

  host_millis = start + 1198999;
  panel.loop();
  check(display.empty(), "reset countdown still holds one millisecond before expiry");
  host_millis = start + 1199000;
  panel.loop();
  check(display == std::vector<std::string>{"timeout~1"}, "expiry hands sleep back to the TFT with a one-second timer");

  panel.loop();
  check(display == std::vector<std::string>{"timeout~1"}, "expiry fires only once");

  // A touch before sleepReached must retain the configured 600 s, not leave the TFT at 1 s.
  display.clear();
  panel.frame("event,buttonPress2,none,button");
  check(display == std::vector<std::string>{"timeout~0"}, "hand-off touch stops the TFT countdown");
  host_millis = start + 1798999;
  panel.loop();
  check(display == std::vector<std::string>{"timeout~0"}, "hand-off touch re-arms the full timeout");
  host_millis = start + 1799000;
  panel.loop();
  check(display.back() == "timeout~1", "re-armed timeout expires 600 s after the touch");

  display.clear();
  panel.set_display_timeout(600);
  panel.frame("event,sleepReached,cardGrid");
  host_millis = start + 2399000;
  panel.loop();
  check(display == std::vector<std::string>{"timeout~0"}, "sleepReached cancels the ESP32 timer");

  // Malformed button frames are not user activity.
  display.clear();
  panel.set_display_timeout(600);
  host_millis = start + 2399000;
  panel.frame("event,buttonPress2,,");
  display.clear();
  host_millis = start + 2999000;
  panel.loop();
  check(display == std::vector<std::string>{"timeout~1"}, "invalid button frame does not reset the timer");

  // A shorter popup timeout cancels the long one.
  display.clear();
  panel.set_display_timeout(600);
  display.clear();
  panel.set_display_timeout(10);
  host_millis = start + 3599000;
  panel.loop();
  check(display == std::vector<std::string>{"timeout~10"}, "popup timeout cancels the long timer");
}

static void test_single_status_icon() {
  const std::string lock_type = "lock";
  const auto lock = std::make_shared<Entity>("lock.front_door", lock_type.c_str());
  const auto right = std::make_shared<StatusIconItem>("status-right", lock);
  lock->set_state("unlocked");

  Screensaver screensaver("screensaver");
  screensaver.set_icon_right(right);
  check(screensaver.should_render_status_update(), "single status icon requests an update");

  std::string buffer;
  screensaver.render_status_update(buffer);
  check(buffer.rfind("statusUpdate~~~", 0) == 0 &&
        buffer.find(CHAR8_CAST(icon_t::lock_open)) != std::string::npos,
        "single right status icon renders with a blank left side");
}

static void test_unlock_card_render() {
  Panel panel;
  auto card = panel.create_page<UnlockCard>("unlock-1", "Unlock", 10);
  card->set_pin("1234");
  card->set_destination("secret");

  check(std::string(card->get_render_type_str()) == "cardAlarm",
        "unlock card renders on the cardAlarm numpad page");
  check(card->is_type(page_type::cardUnlock),
        "unlock card keeps the cardUnlock page type");
  check(card->check_pin("1234"), "matching PIN accepted");
  check(!card->check_pin("123"), "shorter PIN rejected");
  check(!card->check_pin("01234"), "PIN compare is exact, not numeric");

  std::string buffer;
  const std::string &out = card->render(buffer);

  // Everything after the shared navigation block: the alarm entity slot holds
  // the navigate id, then one Unlock arm button, then six empty fields for the
  // three unused arm slots, then the status icon, numpad and flashing flags.
  // Upstream's generate_unlock_page ends with "~{numpad}~disable~": the alarm
  // card's info-button slot is an empty trailing field, so the wire ends with a
  // separator after "disable".
  const std::string tail =
      "navigate.unlock-1~" +
      std::string(get_translation(translation_item::unlock)) +
      "~cardUnlock-unlock~~~~~~~" +
      std::string(icon_t::lock) + "~63488~enable~disable~";

  // A plain card render is "entityUpd~title~<nav>", so this pins the whole
  // message against the shared nav block instead of hard-coding its width.
  auto plain = panel.create_page<GridCard>("plain", "Unlock", 10);
  std::string plain_buffer;
  const std::string expected = plain->render(plain_buffer) + "~" + tail;
  check(out == expected,
        "unlock wire is the shared nav plus the cardAlarm numpad fields");
  if (out != expected) {
    printf("     got:      %s\nexpected: %s\n", out.c_str(), expected.c_str());
  }
}

static void test_unlock_card_press() {
  Panel panel;
  panel.create_page<GridCard>("origin", "Origin", 0);
  auto secret = panel.create_page<GridCard>("secret", "Secret", 10);
  secret->set_hidden(true);
  auto card = panel.create_page<UnlockCard>("vault", "Vault", 10);
  card->set_pin("1234");
  card->set_destination("secret");

  panel.page_mgr_.find_page("vault", true);
  display.clear();
  panel.frame("event,buttonPress2,navigate.vault,cardUnlock-unlock,9999");
  check(panel.page_mgr_.current_page() == card,
        "wrong PIN leaves the unlock card current");
  check(display == std::vector<std::string>{"tile update"},
        "wrong PIN re-renders the pad so the typed digits clear");

  panel.frame("event,buttonPress2,navigate.vault,cardUnlock-unlock,1234");
  check(panel.page_mgr_.current_page() == secret,
        "correct PIN navigates to the hidden destination");

  // A stray press while some other page is showing must not unlock anything.
  panel.page_mgr_.find_page("vault", true);
  panel.page_mgr_.find_page("origin", true);
  display.clear();
  panel.frame("event,buttonPress2,navigate.vault,cardUnlock-unlock,1234");
  check(panel.page_mgr_.current_page() != secret,
        "press ignored unless the unlock card is the current page");

  auto novalue = panel.create_page<UnlockCard>("bare", "Bare", 10);
  novalue->set_pin("1234");
  panel.page_mgr_.find_page("bare", true);
  display.clear();
  panel.frame("event,buttonPress2,navigate.bare,cardUnlock-unlock,1234");
  check(panel.page_mgr_.current_page() == novalue,
        "unlock card with no destination stays put");
}

static void test_pin_trace_redacted_but_callback_raw() {
  Panel panel;
  auto card = panel.create_page<UnlockCard>("vault", "Vault", 10);
  card->set_pin("1234");
  card->set_destination("secret");
  panel.create_page<GridCard>("secret", "Secret", 10);
  panel.page_mgr_.find_page("vault", true);

  std::vector<std::string> raw;
  panel.add_incoming_msg_callback([&](std::string event) { raw.push_back(event); });
  const std::string pressed = "event,buttonPress2,navigate.vault,cardUnlock-unlock,1234";
  panel.frame(pressed);

  // The on_incoming_msg automation trigger keeps the documented raw behaviour:
  // only the generic "TFT CMD IN" debug trace is redacted (helpers.h), and that
  // redaction is unit-tested in test_helpers.cpp. If the callback started
  // redacting, this guard fires.
  check(raw == std::vector<std::string>{pressed},
        "on_incoming_msg still receives the raw PIN");
}

static void test_chart_card_render() {
  Panel panel;
  // A plain card render is "entityUpd~title~<nav>", so every expectation is
  // pinned against the shared nav block instead of hard-coding its width.
  auto plain = panel.create_page<GridCard>("plain", "Power", 10);
  std::string plain_buffer;
  const std::string nav = plain->render(plain_buffer);
  const std::string axes = "~65504~Akku [%]~25:50:75:100";

  // Two single-value sensors: each becomes one point. The HMI reads value fields
  // until the first empty one, so trailing empties are pointless — the block is
  // the real points plus the upstream trailing separator, with no padding.
  auto card = panel.create_page<ChartCard>("chart-1", "Power", 10);
  auto one = panel.create_entity("sensor.one");
  one->set_state("10");
  auto two = panel.create_entity("sensor.two");
  two->set_state("75.5");
  card->add_tile_entity(one);
  card->add_tile_entity(two);
  std::string buffer;
  const std::string &out = card->render(buffer);
  check(out == nav + axes + "~10~75.5~",
        "two single-value sensors emit two points plus the trailing separator");
  if (out != nav + axes + "~10~75.5~") {
    printf("     got:      %s\nexpected: %s\n",
      out.c_str(), (nav + axes + "~10~75.5~").c_str());
  }

  // A value update reaches the next render, which is what the sensor refresh
  // for cardChart in on_entity_state_update_ exists for.
  one->set_state("12.5");
  std::string again;
  check(card->render(again) == nav + axes + "~12.5~75.5~",
        "a changed tile value re-renders into the wire");

  // Colour and axis settings replace the defaults; with no tiles the block is
  // just the trailing separator.
  auto coloured = panel.create_page<ChartCard>("chart-2", "Power", 10);
  coloured->set_color(0x001Fu);
  coloured->set_y_axis_description("kWh");
  coloured->set_y_axis_ticks("0:20:40");
  std::string coloured_buffer;
  check(coloured->render(coloured_buffer) == nav + "~31~kWh~0:20:40~",
        "colour and axis settings replace the defaults, no tiles emits no points");

  // A single packed labelled block passes through verbatim: the points are the
  // "~" tokens inside the one state, not the entity count.
  auto packed = panel.create_page<ChartCard>("chart-p", "Power", 10);
  auto block = panel.create_entity("sensor.block");
  block->set_state("19^22:00~17~12");
  packed->add_tile_entity(block);
  std::string packed_buffer;
  check(packed->render(packed_buffer) == nav + axes + "~19^22:00~17~12~",
        "a packed labelled block is emitted verbatim as three points");

  // The cap is on point tokens, not entities: a packed block of 25 values keeps
  // the first 24 and drops the 25th.
  auto over = panel.create_page<ChartCard>("chart-o", "Power", 10);
  auto many = panel.create_entity("sensor.many");
  std::string packed25, expected25;
  for (int i = 0; i < 25; i++) {
    if (i) packed25 += "~";
    packed25 += std::to_string(i);
    if (i < 24) expected25 += "~" + std::to_string(i);
  }
  many->set_state(packed25);
  over->add_tile_entity(many);
  std::string over_buffer;
  check(over->render(over_buffer) == nav + axes + expected25 + "~",
        "the 25th point token is dropped, not the 25th entity");

  // Gaps: an empty reading is omitted, not zeroed, so no interior empty field
  // can stop the HMI's value loop.
  auto gap = panel.create_page<ChartCard>("chart-g", "Power", 10);
  auto g0 = panel.create_entity("sensor.g0"); g0->set_state("10");
  auto g1 = panel.create_entity("sensor.g1"); g1->set_state("");
  auto g2 = panel.create_entity("sensor.g2"); g2->set_state("30");
  gap->add_tile_entity(g0);
  gap->add_tile_entity(g1);
  gap->add_tile_entity(g2);
  std::string gap_buffer;
  check(gap->render(gap_buffer) == nav + axes + "~10~30~",
        "empty readings are omitted, not fabricated as zero");

  // Byte budget: the HMI copies the command into a 275-byte strCommand variable,
  // so long points are dropped whole (never cut in half) to stay within it.
  auto big = panel.create_page<ChartCard>("chart-b", "Power", 10);
  for (int i = 0; i < 24; i++) {
    auto entity = panel.create_entity("sensor.b" + std::to_string(i));
    entity->set_state("1234567890");
    big->add_tile_entity(entity);
  }
  std::string big_buffer;
  big->render(big_buffer);
  const std::string prefix = nav + axes;
  check(big_buffer.size() <= 275,
        "chart command stays within the 275-byte TFT strCommand buffer");
  check(big_buffer.rfind(prefix, 0) == 0, "byte-capped chart keeps the full header");
  std::string body = big_buffer.substr(prefix.size());
  check(!body.empty() && body.back() == '~',
        "byte-capped chart keeps the trailing separator");
  std::string pts = body.substr(0, body.size() - 1);
  size_t n = 0, pos = 0; bool whole = true;
  while (pos < pts.size()) {
    if (pts.compare(pos, 11, "~1234567890") != 0) { whole = false; break; }
    pos += 11; n++;
  }
  check(whole && pos == pts.size(), "no point is cut in half at the byte boundary");
  check(n >= 1 && n < 24, "the byte budget drops trailing points before the 24 cap");
  check(prefix.size() + 11 * (n + 1) + 1 > 275, "one more whole point would not fit");

  // Oversize header: a header whose trailing separator would exceed 275 bytes
  // can only reach the TFT already truncated, so the card emits nothing at all
  // (an empty buffer is skipped by send_buffered_command_).
  const std::string long_title(250, 'x');
  auto bigt = panel.create_page<ChartCard>("chart-t", long_title, 10);
  auto te = panel.create_entity("sensor.t"); te->set_state("5");
  bigt->add_tile_entity(te);
  std::string bigt_buffer = "sentinel";
  bigt->render(bigt_buffer);
  check(bigt_buffer.empty(),
        "an oversize header emits nothing, not an oversized command");

  // Exact boundary: header + trailing separator landing on exactly 275 bytes
  // is a valid command and must be sent whole; one byte more emits nothing.
  // The header is linear in title length (nav and axis fields are fixed), so
  // measure a 1-char-title card and derive both titles from it.
  auto probe = panel.create_page<ChartCard>("chart-e", "T", 10);
  std::string probe_buffer;
  probe->render(probe_buffer);
  const size_t fit_len = 275 - (probe_buffer.size() - 1);  // with trailing '~'
  auto fits = panel.create_page<ChartCard>("chart-f", std::string(fit_len, 'f'), 10);
  std::string fits_buffer;
  fits->render(fits_buffer);
  check(fits_buffer.size() == 275 && fits_buffer.back() == '~',
        "a header ending exactly at 275 bytes is sent whole");
  auto over_b = panel.create_page<ChartCard>("chart-x", std::string(fit_len + 1, 'x'), 10);
  std::string over_b_buffer = "sentinel";
  over_b->render(over_b_buffer);
  check(over_b_buffer.empty(),
        "one byte past 275 in the header emits nothing");
}

static void test_redundant_updates() {
  Panel panel;
  panel.create_entity("light.duplicate");
  auto update = [&](const std::string &attribute, const std::string &value) {
    panel.timeouts.erase("light.duplicate");
    panel.on_entity_attribute_update_("light.duplicate", attribute, value);
    return panel.timeouts.count("light.duplicate") != 0;
  };
  check(update("state", "on"), "changed state schedules redraw");
  check(update("state", "on"), "identical state can recover an undelivered redraw");
  check(update("brightness", "128"), "changed brightness schedules redraw");
  check(update("brightness", "128"), "identical normalized brightness can recover an undelivered redraw");
  check(update("color_mode", "a"), "changed attribute schedules redraw");
  check(update("color_mode", std::string("a\0b", 3)), "embedded NUL attribute change schedules redraw");
  check(update("color_mode", std::string("a\0b", 3)), "identical embedded NUL attribute can recover an undelivered redraw");
  check(update("effect_list", "['One']"), "changed effects schedule redraw");
  check(update("effect_list", "[\"One\"]"), "equivalent effects can recover an undelivered redraw");
  panel.create_entity("select.duplicate");
  panel.on_entity_attribute_update_("select.duplicate", "options", "['One']");
  panel.timeouts.erase("select.duplicate");
  panel.on_entity_attribute_update_("select.duplicate", "options", "[\"One\"]");
  check(panel.timeouts.count("select.duplicate"), "equivalent options can recover an undelivered redraw");
}

// Exercise the chart refresh through the HA callback and debounce timeout.
static void test_chart_refresh_scope() {
  Panel panel;
  auto in1 = panel.create_entity("sensor.in1");
  auto other = panel.create_entity("sensor.other");
  auto chart = panel.create_page<ChartCard>("chart-r", "Power", 10);
  chart->add_tile_entity(in1);
  auto home = panel.create_entity("sensor.home");
  auto power = panel.create_page<PowerCard>("power-r", home, "Power", 10);
  static_cast<void>(power);

  panel.page_mgr_.find_page("chart-r", true);
  display.clear();
  panel.on_entity_attribute_update_("sensor.in1", "state", "42");
  panel.run_timeout("sensor.in1");
  check(display == std::vector<std::string>{"tile update"},
        "a chart's own sensor update queues a render through the queue");

  display.clear();
  panel.on_entity_attribute_update_("sensor.other", "state", "1");
  panel.run_timeout("sensor.other");
  check(display.empty(),
        "a sensor outside the chart no longer queues a chart render");

  // PowerCard keeps its existing any-sensor refresh behaviour.
  panel.page_mgr_.find_page("power-r", true);
  display.clear();
  panel.on_entity_attribute_update_("sensor.other", "state", "2");
  panel.run_timeout("sensor.other");
  check(display == std::vector<std::string>{"tile update"},
        "cardPower still refreshes for any sensor update");
}

static std::string light_temperature_field() {
  for (const auto &message : display) {
    if (message.rfind("entityUpdateDetail~uuid.", 0) != 0) continue;
    size_t start = 0;
    for (int i = 0; i < 6; ++i) {
      start = message.find('~', start);
      if (start == std::string::npos) return "<missing>";
      ++start;
    }
    return message.substr(start, message.find('~', start) - start);
  }
  return "<missing>";
}

static void test_light_temperature_refresh() {
  Panel panel;
  auto light = panel.create_entity("light.refresh");
  auto page = panel.create_page<EntitiesCard>("refresh-page");
  page->add_item(std::make_shared<EntitiesCardEntityItem>("refresh", light));
  light->set_state("on");
  light->set_attribute(ha_attr_type::supported_color_modes, "['color_temp', 'rgb']");
  light->set_attribute(ha_attr_type::color_mode, "color_temp");
  light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
  display.clear();
  panel.frame("event,pageOpenDetail,popupLight,uuid.refresh");
  check(light_temperature_field() == "disable", "missing bounds disable exact temperature field");
  auto update = [&](const char *attribute, const std::string &value) {
    display.clear();
    panel.on_entity_attribute_update_("light.refresh", attribute, value);
    panel.run_timeout("light.refresh");
  };
  update("min_color_temp_kelvin", "2000");
  check(light_temperature_field() == "disable", "one late bound keeps temperature disabled");
  update("max_color_temp_kelvin", "6500");
  check(light_temperature_field() == "78", "late bounds refresh temperature to 78");
  for (const char *invalid : {"garbage", "0", "-1", "2147483648"}) {
    update("color_temp_kelvin", invalid);
    check(light_temperature_field() == "disable", std::string("invalid current disables temperature: ") + invalid);
    update("color_temp_kelvin", "3000");
    check(light_temperature_field() == "78", "valid current restores temperature after invalid");
  }
  update("color_temp_kelvin", std::string("3000\0junk", 9));
  check(light_temperature_field() == "disable", "embedded NUL current clears cached temperature");
  update("color_temp_kelvin", "3000");
  check(light_temperature_field() == "78", "valid current restores temperature after embedded NUL");
  update("color_mode", "rgb");
  check(light_temperature_field() == "unknown", "valid bounds in RGB mode advertise unknown temperature");
  for (const char *mode : {"rgb", "color_temp"}) {
    if (std::string(mode) == "color_temp") update("color_mode", mode);
    for (const char *invalid : {"2000", "1000", "0", "bad", "2147483648"}) {
      update("max_color_temp_kelvin", invalid);
      check(light_temperature_field() == "disable", std::string("invalid bounds disable ") + mode + ": " + invalid);
      calls.clear();
      panel.frame("event,buttonPress2,uuid.refresh,colorTempSlider,50");
      check(calls.empty(), "invalid bounds reject temperature action");
      update("max_color_temp_kelvin", "6500");
      check(light_temperature_field() == (std::string(mode) == "rgb" ? "unknown" : "78"),
            "restored bounds restore temperature control");
    }
  }
  check(color_temp_kelvin_slider(std::string("2000"), std::string("6500"), std::string("0")) == "disable",
        "nonpositive current is rejected by slider helper");
}

static void test_light_color_temp_kelvin() {
  Panel panel;
  auto light = panel.create_entity("light.test");
  auto page = panel.create_page<EntitiesCard>("light-page");
  page->add_item(std::make_shared<EntitiesCardEntityItem>("light", light));

  // Kelvin-only fixture enables and correctly positions temperature control.
  light->set_state("on");
  light->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
  light->set_attribute(ha_attr_type::color_mode, "color_temp");
  light->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
  light->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
  light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
  display.clear();
  panel.frame("event,pageOpenDetail,popupLight,uuid.light");
  check(light_temperature_field() == "78",
        "kelvin-only light renders slider at 78 for 3000K in 2000-6500K");

  // Both slider endpoints send values within the actual light's supported range.
  calls.clear();
  panel.frame("event,buttonPress2,uuid.light,colorTempSlider,0");
  check(calls.size() == 1 && calls.front().action == "light.turn_on" &&
        calls.front().data == Data{{"entity_id", "light.test"}, {"color_temp_kelvin", "6500"}},
        "slider 0 sends max kelvin (cool end)");
  calls.clear();
  panel.frame("event,buttonPress2,uuid.light,colorTempSlider,100");
  check(calls.size() == 1 && calls.front().action == "light.turn_on" &&
        calls.front().data == Data{{"entity_id", "light.test"}, {"color_temp_kelvin", "2000"}},
        "slider 100 sends min kelvin (warm end)");

  // Different temperature ranges behave correctly.
  Panel panel2;
  auto light2 = panel2.create_entity("light.kitchen");
  auto page2 = panel2.create_page<EntitiesCard>("kitchen-page");
  page2->add_item(std::make_shared<EntitiesCardEntityItem>("kitchen", light2));
  light2->set_state("on");
  light2->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
  light2->set_attribute(ha_attr_type::color_mode, "color_temp");
  light2->set_attribute(ha_attr_type::min_color_temp_kelvin, "2700");
  light2->set_attribute(ha_attr_type::max_color_temp_kelvin, "5000");
  light2->set_attribute(ha_attr_type::color_temp_kelvin, "2700");
  display.clear();
  panel2.frame("event,pageOpenDetail,popupLight,uuid.kitchen");
  check(light_temperature_field() == "100",
        "2700K in 2700-5000K renders slider at warm end");

  // Receiving current value before limits produces same final result as limits first.
  Panel panel3;
  auto light3 = panel3.create_entity("light.late");
  auto page3 = panel3.create_page<EntitiesCard>("late-page");
  page3->add_item(std::make_shared<EntitiesCardEntityItem>("late", light3));
  light3->set_state("on");
  light3->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
  light3->set_attribute(ha_attr_type::color_mode, "color_temp");
  light3->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
  light3->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
  light3->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
  display.clear();
  panel3.frame("event,pageOpenDetail,popupLight,uuid.late");
  check(light_temperature_field() == "78",
        "value before limits produces same slider position once limits arrive");

  // Missing or invalid attributes leave the control in a predictable state.
  Panel panel4;
  auto light4 = panel4.create_entity("light.bad");
  auto page4 = panel4.create_page<EntitiesCard>("bad-page");
  page4->add_item(std::make_shared<EntitiesCardEntityItem>("bad", light4));
  light4->set_state("on");
  light4->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
  light4->set_attribute(ha_attr_type::color_mode, "color_temp");
  // No kelvin attrs set - control should be disabled/predictable
  display.clear();
  panel4.frame("event,pageOpenDetail,popupLight,uuid.bad");
  check(light_temperature_field() == "disable",
        "missing kelvin attrs leave temperature control disabled");
  calls.clear();
  panel4.frame("event,buttonPress2,uuid.bad,colorTempSlider,50");
  check(calls.empty(), "missing/invalid kelvin attrs do not produce service call");
}

static void test_mode_list_comma_regression() {
  Panel panel;
  auto climate = panel.create_entity("climate.test");
  climate->set_attribute(ha_attr_type::preset_modes, "['Eco, low','High']");
  calls.clear();
  panel.frame("event,buttonPress2,climate.test,mode-preset_modes,0");
  check(calls.size() == 1 && calls.front().data == Data{{"entity_id", "climate.test"}, {"preset_mode", "Eco, low"}},
        "preset mode value containing comma renders as one option");
}

static void test_mode_list_truncation_regression() {
  Panel panel;
  auto climate = panel.create_entity("climate.test");
  std::string list = "[";
  for (int i = 0; i < 16; ++i) {
    if (i) list += ",";
    list += "'m" + std::to_string(i) + "'";
  }
  list += "]";
  climate->set_attribute(ha_attr_type::preset_modes, list);
  calls.clear();
  panel.frame("event,buttonPress2,climate.test,mode-preset_modes,0");
  check(calls.size() == 1 && calls.front().data == Data{{"entity_id", "climate.test"}, {"preset_mode", "m0"}},
        "16-item mode list keeps index 0 aligned after truncation");
  calls.clear();
  panel.frame("event,buttonPress2,climate.test,mode-preset_modes,14");
  check(calls.size() == 1 && calls.front().data == Data{{"entity_id", "climate.test"}, {"preset_mode", "m14"}},
        "16-item mode list keeps index 14 aligned after truncation");
  calls.clear();
  panel.frame("event,buttonPress2,climate.test,mode-preset_modes,15");
  check(calls.empty(), "16-item mode list truncates index 15");
}

static void test_supported_color_modes_enum_regression() {
  Panel panel;
  auto light = panel.create_entity("light.test");
  auto page = panel.create_page<EntitiesCard>("light-page");
  page->add_item(std::make_shared<EntitiesCardEntityItem>("light", light));
  light->set_state("on");
  light->set_attribute(ha_attr_type::supported_color_modes, "[<ColorMode.X: 'xcolor_temp'>]");
  light->set_attribute(ha_attr_type::color_mode, "color_temp");
  light->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
  light->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
  light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
  display.clear();
  panel.frame("event,pageOpenDetail,popupLight,uuid.light");
  check(light_temperature_field() == "disable", "enum-repr supported_color_modes exact membership");
}


static void test_fan_preset_sanitization_regression() {
  Panel panel;
  auto fan = panel.create_entity("fan.test");
  auto page = panel.create_page<EntitiesCard>("fan-page");
  page->add_item(std::make_shared<EntitiesCardEntityItem>("fan", fan));
  fan->set_state("on");
  fan->set_attribute(ha_attr_type::preset_modes, "['a?b','c']");
  display.clear();
  panel.frame("event,pageOpenDetail,popupFan,uuid.fan");
  std::string out;
  for (const auto &m : display) out += m + "\n";
  check(out.find("a_b") != std::string::npos && out.find("a?b") == std::string::npos,
        "fan preset value containing '?' renders sanitized");
}

static void test_weather_card_row_render() {
  // Weather card row: condition icon + temperature in the value field.
  {
    auto weather = std::make_shared<Entity>("weather.lab", "weather");
    weather->set_state("sunny");
    weather->set_attribute(ha_attr_type::temperature, "21.5");
    weather->set_attribute(ha_attr_type::temperature_unit, "\302\260C");
    EntitiesCardEntityItem item("w", weather);
    const std::string expected = std::string("text~uuid.w~") + CHAR8_CAST(icon_t::weather_sunny) + "~65504~~21.5\302\260C";
    check(item.render() == expected, "weather card row renders condition icon plus temperature");

    auto distinct = std::make_shared<Entity>("weather.distinct", "weather");
    distinct->set_state("sunny");
    distinct->set_attribute(ha_attr_type::temperature, "21.5");
    distinct->set_attribute(ha_attr_type::temperature_unit, "K");
    EntitiesCardEntityItem distinct_item("k", distinct);
    const std::string expected_distinct = std::string("text~uuid.k~") + CHAR8_CAST(icon_t::weather_sunny) + "~65504~~21.5K";
    check(distinct_item.render() == expected_distinct, "weather card row preserves a distinctive attribute unit");

    Configuration::set_temperature_unit(temperature_unit_t::fahrenheit);
    auto fallback = std::make_shared<Entity>("weather.fallback", "weather");
    fallback->set_state("sunny");
    fallback->set_attribute(ha_attr_type::temperature, "21.5");
    EntitiesCardEntityItem fallback_item("f", fallback);
    const std::string expected_fallback = std::string("text~uuid.f~") + CHAR8_CAST(icon_t::weather_sunny) + "~65504~~21.5\302\260F";
    check(fallback_item.render() == expected_fallback, "weather card row falls back to the configured temperature unit");
    Configuration::set_temperature_unit(temperature_unit_t::celcius);

    auto missing = std::make_shared<Entity>("weather.missing", "weather");
    missing->set_state("sunny");
    EntitiesCardEntityItem missing_item("m", missing);
    const std::string expected_missing = std::string("text~uuid.m~") + CHAR8_CAST(icon_t::weather_sunny) + "~65504~~";
    check(missing_item.render() == expected_missing, "weather card row with missing temperature renders icon only");

    auto stale = std::make_shared<Entity>("weather.stale", "weather");
    stale->set_state("sunny");
    stale->set_attribute(ha_attr_type::temperature, "21.5");
    stale->set_attribute(ha_attr_type::temperature_unit, "\302\260C");
    EntitiesCardEntityItem stale_item("s", stale);
    const std::string expected_stale_before = std::string("text~uuid.s~") + CHAR8_CAST(icon_t::weather_sunny) + "~65504~~21.5\302\260C";
    check(stale_item.render() == expected_stale_before, "weather card row renders before an empty temperature delivery");
    stale->set_attribute(ha_attr_type::temperature, "");
    const std::string expected_stale_after = std::string("text~uuid.s~") + CHAR8_CAST(icon_t::weather_sunny) + "~65504~~";
    check(stale_item.render() == expected_stale_after, "weather card row clears a stale temperature after an empty delivery");

    auto unknown = std::make_shared<Entity>("weather.unknown", "weather");
    unknown->set_state("frob");
    unknown->set_attribute(ha_attr_type::temperature, "18.0");
    unknown->set_attribute(ha_attr_type::temperature_unit, "\302\260C");
    EntitiesCardEntityItem unknown_item("u", unknown);
    const std::string expected_unknown = std::string("text~uuid.u~") + CHAR8_CAST(icon_t::alert_circle_outline) + "~63878~~18.0\302\260C";
    check(unknown_item.render() == expected_unknown, "weather card row with unknown condition uses default icon");
  }
}

static void test_hvac_modes_render_regression() {
  Panel panel;
  auto climate = panel.create_entity("climate.test");
  auto page = panel.create_page<EntitiesCard>("climate-page");
  page->add_item(std::make_shared<EntitiesCardEntityItem>("climate", climate));
  climate->set_state("heat");
  climate->set_attribute(ha_attr_type::hvac_modes, "['cool','heat']");
  ThermoCard thermo("thermo", climate);
  std::string buffer;
  thermo.render(buffer);
  // exact mode field: ...~active~mode (mode is the field value)
  check(buffer.find("~0~cool") != std::string::npos, "hvac_modes render includes inactive cool field");
  check(buffer.find("~1~heat") != std::string::npos, "hvac_modes render includes active heat field");
}

static void test_hvac_modes_nine_clamped_regression() {
  Panel panel;
  auto climate = panel.create_entity("climate.test");
  auto page = panel.create_page<EntitiesCard>("climate-page");
  page->add_item(std::make_shared<EntitiesCardEntityItem>("climate", climate));
  climate->set_state("heat");
  climate->set_attribute(ha_attr_type::hvac_modes,
      "['off','heat','cool','heat_cool','auto','dry','fan_only','eco','aux']");
  ThermoCard thermo("thermo", climate);
  std::string buffer;
  thermo.render(buffer);
  // 9 modes supplied: render first 8 only, no 9th, no size_t underflow/padding explosion.
  check(buffer.find("~1~heat") != std::string::npos, "hvac_modes 9: active heat rendered");
  check(buffer.find("~0~fan_only") != std::string::npos, "hvac_modes 9: 8th mode rendered");
  check(buffer.find("aux") == std::string::npos, "hvac_modes 9: 9th mode not rendered");
}


static void test_light_color_dot_and_white() {
  struct LightPanel : Panel {
    using NSPanelLovelace::render_light_detail_update_;
  };

  LightPanel panel;
  auto light = panel.create_entity("light.test");
  auto page = panel.create_page<EntitiesCard>("light-page");
  auto item = std::make_shared<EntitiesCardEntityItem>("light", light);
  page->add_item(item);

  const auto render_fields = [&](void) {
    panel.render_light_detail_update_(item.get());
    std::vector<std::string> fields;
    std::string &buf = panel.command_buffer_;
    size_t start = 0;
    for (size_t i = 0; i <= buf.size(); ++i) {
      if (i == buf.size() || buf[i] == '~') {
        fields.emplace_back(buf.substr(start, i - start));
        start = i + 1;
      }
    }
    return fields;
  };

  light->set_state("on");
  light->set_attribute(ha_attr_type::supported_color_modes, "['rgb']");
  light->set_attribute(ha_attr_type::color_mode, "rgb");
  light->set_attribute(ha_attr_type::rgb_color, "[255, 0, 0]");
  auto fields = render_fields();
  check(fields.size() == 14, "light detail has dot and white fields");
  check(fields.size() > 12 && fields[12] == "100,50,63488", "red rgb maps to dot field");

  light->set_attribute(ha_attr_type::rgb_color, "255,255,255");
  fields = render_fields();
  check(fields.size() > 12 && fields[12] == "50,50,65535", "white rgb maps to center dot field");

  light->set_attribute(ha_attr_type::rgb_color, "bogus");
  fields = render_fields();
  check(fields.size() > 12 && fields[12] == "disable", "invalid rgb maps to disabled dot field");

  light->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
  fields = render_fields();
  check(fields.size() > 13 && fields[13] == "enable", "color_temp light exposes white button");
  light->set_attribute(ha_attr_type::supported_color_modes, "['rgb']");
  fields = render_fields();
  check(fields.size() > 13 && fields[13] == "enable", "rgb light exposes white button");
  light->set_attribute(ha_attr_type::supported_color_modes, "['white']");
  fields = render_fields();
  check(fields.size() > 13 && fields[13] == "disable", "white-only light hides white button");
  light->set_attribute(ha_attr_type::supported_color_modes, "['onoff']");
  fields = render_fields();
  check(fields.size() > 13 && fields[13] == "disable", "onoff-only light hides white button");

  calls.clear();
  light->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
  light->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
  light->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
  light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
  panel.frame("event,buttonPress2,light.test,white");
  check(calls.size() == 1 && calls[0].action == "light.turn_on" &&
        calls[0].data == Data{{"entity_id", "light.test"}, {"color_temp_kelvin", "3000"}},
        "white button uses current kelvin when in range");

  calls.clear();
  light->set_attribute(ha_attr_type::color_temp_kelvin, "9999");
  panel.frame("event,buttonPress2,light.test,white");
  check(calls.size() == 1 && calls[0].action == "light.turn_on" &&
        calls[0].data == Data{{"entity_id", "light.test"}, {"color_temp_kelvin", "4250"}},
        "white button uses kelvin midpoint when current is out of range");

  calls.clear();
  light->set_attribute(ha_attr_type::supported_color_modes, "['rgb']");
  panel.frame("event,buttonPress2,light.test,white");
  check(calls.size() == 1 && calls[0].action == "light.turn_on" &&
        calls[0].data == Data{{"entity_id", "light.test"}} &&
        calls[0].data_template == Data{{"rgb_color", "[255,255,255]"}},
        "white button uses rgb white fallback for color lights");

  calls.clear();
  light->set_attribute(ha_attr_type::supported_color_modes, "['onoff']");
  panel.frame("event,buttonPress2,light.test,white");
  check(calls.size() == 1 && calls[0].action == "light.turn_on" &&
        calls[0].data == Data{{"entity_id", "light.test"}} && calls[0].data_template.empty(),
        "white button falls back to plain turn_on");

  calls.clear();
  light->set_attribute(ha_attr_type::supported_color_modes, "['rgb']");
  panel.frame("event,buttonPress2,light.test,white,bogus");
  check(calls.empty(), "malformed white button value rejected");

  uint8_t r = 0, g = 0, b = 0;
  check(parse_rgb_color(std::string("[255, 0, 0]"), r, g, b) && r == 255 && g == 0 && b == 0, "parse_rgb_color accepts bracketed rgb");
  check(parse_rgb_color(std::string("255,0,0"), r, g, b) && r == 255 && g == 0 && b == 0, "parse_rgb_color accepts bare rgb");
  check(!parse_rgb_color(std::string("256,0,0"), r, g, b), "parse_rgb_color rejects out of range");
  check(!parse_rgb_color(std::string("-1,0,0"), r, g, b), "parse_rgb_color rejects negative");
  check(!parse_rgb_color(std::string("1,2"), r, g, b), "parse_rgb_color rejects short");
  check(!parse_rgb_color(std::string("1,2,3,4"), r, g, b), "parse_rgb_color rejects long");
  check(!parse_rgb_color(std::string("1,2,3foo"), r, g, b), "parse_rgb_color rejects trailing junk");
}

static void test_supported_color_modes_enum_positive_regression() {
  Panel panel;
  auto light = panel.create_entity("light.test");
  auto page = panel.create_page<EntitiesCard>("light-page");
  page->add_item(std::make_shared<EntitiesCardEntityItem>("light", light));
  light->set_state("on");
  light->set_attribute(ha_attr_type::supported_color_modes, "[<ColorMode.COLOR_TEMP: 'color_temp'>]");
  light->set_attribute(ha_attr_type::color_mode, "color_temp");
  light->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
  light->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
  light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
  display.clear();
  panel.frame("event,pageOpenDetail,popupLight,uuid.light");
  check(light_temperature_field() == "78", "enum-repr supported_color_modes positive case recognized");
}


static void test_effect_list_slot_agreement_regression() {
  Panel panel;
  auto light = panel.create_entity("light.test");
  light->set_attribute(ha_attr_type::effect_list, "['fx1','fx2']");
  check(light->get_effects().size() == 2 && light->has_attribute(ha_attr_type::effect_list),
        "effect_list has_attribute agrees with get_effects on success");
  light->set_attribute(ha_attr_type::effect_list, "['bad");
  check(light->get_effects().empty() && !light->has_attribute(ha_attr_type::effect_list),
        "effect_list has_attribute agrees with get_effects on failure");
}

int main() {
  api::APIServer server;
  server.state_subscribed = true;
  api::global_api_server = &server;
  test_outage_debounce();
  test_uart_recovery();
  test_service_tile();
  test_long_sleep_timeout();
  test_single_status_icon();
  test_wire();
  test_button_validation();
  test_popup_selection();
  test_media_source_subscription_refresh();
  test_light_effect_popup();
  test_light_color_temp_kelvin();
  test_light_temperature_refresh();
  test_effect_utf8();
  test_select_truncation();
  test_cover_popup();
  test_details();
  test_thermostat_steps();
  test_tile_callbacks();
  test_numeric_render();
  test_unlock_card_render();
  test_unlock_card_press();
  test_pin_trace_redacted_but_callback_raw();
  test_chart_card_render();
  test_weather_card_row_render();
  test_redundant_updates();
  test_chart_refresh_scope();
  test_uuid();
  test_effect_list_slot_agreement_regression();
  test_light_color_dot_and_white();
  test_supported_color_modes_enum_positive_regression();
  test_supported_color_modes_enum_regression();
  test_mode_list_comma_regression();
  test_mode_list_truncation_regression();
  test_fan_preset_sanitization_regression();
  test_hvac_modes_render_regression();
  test_hvac_modes_nine_clamped_regression();
  return failures != 0;
}
