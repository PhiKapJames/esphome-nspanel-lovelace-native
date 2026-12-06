#define HOST_REAL_CLOCK
#define HOST_REAL_QUEUE
#define HOST_REAL_PAGES
#include "panel_fixture.h"
#include "config.h"

using namespace esphome;
using namespace esphome::nspanel_lovelace;

struct QueuePanel : Panel {
  size_t queued() const { return command_queue_.size(); }
  void clock_setup(esphome::time::RealTimeClock &clock) { set_time_id(&clock); set_language("en"); setup_time_(); }
  void tick() { check_time_(); }
  void drain_one() { process_display_command_queue_(); }
  bool optional(const std::string &value) { command_buffer_ = value; return send_buffered_command_(true); }
  bool sleep_command(const std::string &value) { command_buffer_ = value; return send_buffered_command_(false, true); }
  void go(const std::string &uuid) { render_page_(uuid); }
  auto state() const { return std::make_tuple(page_mgr_.current_index(), popup_page_current_uuid_, popup_is_input_select_, esp_sleep_timeout_ms_, esp_sleep_start_ms_, esp_sleep_handoff_pending_, force_current_page_update_, effect_picker_invalid_); }
  void set_marker() { popup_page_current_uuid_ = "old"; popup_is_input_select_ = true; effect_picker_invalid_ = true; esp_sleep_timeout_ms_ = 90000; esp_sleep_start_ms_ = 21; esp_sleep_handoff_pending_ = true; }
  void go(render_page_option option) { render_page_(option); }
  void redraw() { render_current_page_(); }
  void event(const std::string &payload) { process_command_(payload); }
  void refresh() { force_current_page_update_ = true; }
  bool refresh_picker(const std::string &uuid) { return render_popup_page_update_(get_current_page_item_(uuid), false, true); }
  bool refresh_light(const std::string &uuid) { return render_popup_page_update_(get_current_page_item_(uuid), false, false); }
  bool light_pending() const { return light_refresh_pending_; }
  void notify() { render_popup_notify_page_("", "", "alarm"); }
  bool invalid() const { return effect_picker_invalid_; }
  void pending_cancel() { esp_sleep_timeout_ms_ = 70000; esp_sleep_start_ms_ = millis(); esp_sleep_handoff_pending_ = true; esp_sleep_cancel_pending_ = true; }
  bool cancel_pending() const { return esp_sleep_cancel_pending_; }
  bool force() const { return force_current_page_update_; }
  void bookmark(render_page_option option, size_t index) { page_mgr_.bookmark_page((uint8_t) option, index); }
  std::vector<std::string> queued_payloads() const { std::vector<std::string> result; for (auto &c : command_queue_) result.push_back(c.payload); return result; }
  bool render_item_update(bool optional = false) { return render_item_update_(page_mgr_.current_page(), optional); }
  bool status_retry_pending() const { return screensaver_status_retry_pending_; }
  bool admit_batch(const std::vector<std::string> &commands, bool retire_unlock_clear = false) {
    return admit_display_batch_(commands, retire_unlock_clear);
  }
};

int main() {
  api::APIServer server;
  server.state_subscribed = true;
  api::global_api_server = &server;
  {
    QueuePanel p;
    auto alarm = p.create_entity("alarm_control_panel.offline");
    alarm->set_attribute(ha_attr_type::open_sensors, "door");
    server.state_subscribed = false;
    p.event("event,buttonPress2,alarm_control_panel.offline,opnSensorNotify");
    while (p.queued()) p.drain_one();
    auto wire = Panel::encode("pageType~popupNotify");
    auto detail = Panel::encode("entityUpdateDetail~~~65535~~65535~~65535~- door\r\n~65535~0");
    wire.insert(wire.end(), detail.begin(), detail.end());
    check(p.tx == wire, "offline cached alarm popup sends exact framed wire payload");
    server.state_subscribed = true;
  }
  for (int mode = 0; mode < 4; ++mode) {
    const auto saved_millis = host_millis;
    QueuePanel p;
    auto light = p.create_entity("light.raw_transition");
    light->set_state("on");
    light->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
    light->set_attribute(ha_attr_type::color_mode, "color_temp");
    light->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
    light->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
    light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("lamp", light));
    p.event("event,pageOpenDetail,popupLight,uuid.lamp");
    while (p.queued()) p.drain_one();
    p.tx.clear();
    const int count = mode == 2 ? 32 : mode == 3 ? 30 : 31;
    for (int i = 0; i < count; ++i) p.send_display_command("rawfill" + std::to_string(i));
    light->set_attribute(ha_attr_type::color_temp_kelvin, "invalid");
    check(p.refresh_light("lamp") == (mode != 2), "light refresh admission matches capacity");
    const auto owner = p.state();
    const std::string raw = mode == 1 ? "entityUpdateDetail~other" : "pageType~cardGrid";
    check(p.send_display_command(raw) == (mode != 2), "raw transition or detail admission matches capacity");
    check(p.queued() <= 32, "raw command respects queue cap");
    if (mode == 2 || mode == 1) check(p.state() == owner && p.light_pending(), "raw detail or rejection preserves light owner and refresh");
    if (mode == 0 || mode == 3) check(!p.light_pending() && p.state() != owner, "admitted raw page transition retires light owner and refresh");
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); }
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (int i = 0; i < count; ++i) { auto f = Panel::encode("rawfill" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    if (mode != 2) { auto f = Panel::encode(raw); wire.insert(wire.end(), f.begin(), f.end()); }
    if (mode == 1 || mode == 2) { auto f = Panel::encode("entityUpdateDetail~uuid.lamp~~64909~1~disable~disable~disable~color~color_temp~brightness~disable"); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, mode == 0 ? "raw page transition after eviction sends exact wire without stale detail" : mode == 3 ? "raw page transition retires queued light detail" : mode == 1 ? "raw detail preserves retried light detail exact wire" : "rejected raw page transition preserves retried light detail exact wire");
    host_millis = saved_millis;
  }
  for (int mode = 0; mode < 3; ++mode) {
    const auto saved_millis = host_millis;
    QueuePanel p;
    auto light = p.create_entity("light.raw_debounce");
    light->set_state("on");
    light->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
    light->set_attribute(ha_attr_type::color_mode, "color_temp");
    light->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
    light->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
    light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("lamp", light));
    p.event("event,pageOpenDetail,popupLight,uuid.lamp");
    while (p.queued()) p.drain_one();
    p.tx.clear();
    const int count = mode == 2 ? 32 : 0;
    for (int i = 0; i < count; ++i) p.send_display_command("debounce" + std::to_string(i));
    p.on_entity_attribute_update_("light.raw_debounce", "color_temp_kelvin", "invalid");
    auto callback = p.timeouts.extract("light.raw_debounce");
    check(!callback.empty(), "light update schedules actual debounce callback");
    if (!callback.empty()) callback.mapped()();
    check(p.force(), "light debounce marks popup update before raw command");
    const std::string raw = mode == 1 ? "entityUpdateDetail~other" : "pageType~cardGrid";
    check(p.send_display_command(raw) == (mode != 2), "debounced raw command admission matches capacity");
    check(p.force() == (mode != 0), "only admitted raw page retires debounced popup update");
    bool bounded = true;
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); bounded &= p.queued() <= 32; }
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (int i = 0; i < count; ++i) { auto f = Panel::encode("debounce" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    if (mode != 2) { auto f = Panel::encode(raw); wire.insert(wire.end(), f.begin(), f.end()); }
    if (mode != 0) { auto f = Panel::encode("entityUpdateDetail~uuid.lamp~~64909~1~disable~disable~disable~color~color_temp~brightness~disable"); wire.insert(wire.end(), f.begin(), f.end()); }
    check(bounded && p.tx == wire && p.queued() == 0, mode == 0 ? "raw page suppresses debounced old-card exact wire" : mode == 1 ? "raw detail preserves debounced popup exact wire" : "rejected raw page preserves debounced popup exact wire");
    host_millis = saved_millis;
  }
  {
    QueuePanel p;
    auto e = p.create_entity("sensor.screensaver_non_status");
    p.create_page<Screensaver>("screen");
    p.bookmark(render_page_option::screensaver_page, 0);
    p.go(render_page_option::screensaver_page);
    while (p.queued()) p.drain_one();
    p.tx.clear();
    p.refresh();
    check(p.force(), "screensaver forced redraw pending before non-status update");
    p.on_entity_attribute_update_("sensor.screensaver_non_status", "state", "1");
    auto callback = p.timeouts.extract("sensor.screensaver_non_status");
    check(!callback.empty(), "non-status screensaver update schedules debounce");
    if (!callback.empty()) callback.mapped()();
    check(p.force(), "non-status screensaver debounce keeps forced redraw pending");
  }
  for (bool evict : {false, true}) {
    const auto saved_millis = host_millis;
    QueuePanel p;
    auto light = p.create_entity("light.kelvin");
    light->set_state("on");
    light->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
    light->set_attribute(ha_attr_type::color_mode, "color_temp");
    light->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
    light->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
    light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("lamp", light));
    p.event("event,pageOpenDetail,popupLight,uuid.lamp");
    while (p.queued()) p.drain_one();
    check(p.tx == [&]() { auto wire = Panel::encode("entityUpdateDetail~uuid.lamp~~64909~1~disable~78~disable~color~color_temp~brightness~disable"); auto timeout = Panel::encode("timeout~10"); wire.insert(wire.end(), timeout.begin(), timeout.end()); return wire; }(), "initial Kelvin popup submits valid slider exact wire");
    p.tx.clear();
    for (int i = 0; i < (evict ? 31 : 32); ++i) p.send_display_command("fill" + std::to_string(i));
    p.on_entity_attribute_update_("light.kelvin", "color_temp_kelvin", "invalid");
    p.run_timeout("light.kelvin");
    if (evict) p.send_display_command("required");
    check(p.queued() == 32, "rejected or evicted refresh retains 32-frame cap");
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); }
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (int i = 0; i < (evict ? 31 : 32); ++i) { auto f = Panel::encode("fill" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    if (evict) { auto f = Panel::encode("required"); wire.insert(wire.end(), f.begin(), f.end()); }
    auto corrected = Panel::encode("entityUpdateDetail~uuid.lamp~~64909~1~disable~disable~disable~color~color_temp~brightness~disable");
    wire.insert(wire.end(), corrected.begin(), corrected.end());
    check(p.tx == wire, evict ? "same Kelvin callback repairs evicted refresh exact wire" : "same Kelvin callback repairs rejected refresh exact wire");
    host_millis = saved_millis;
  }
  {
    const auto saved_millis = host_millis;
    QueuePanel p;
    auto light = p.create_entity("light.latest");
    light->set_state("on");
    light->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
    light->set_attribute(ha_attr_type::color_mode, "color_temp");
    light->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
    light->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
    light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("lamp", light));
    p.event("event,pageOpenDetail,popupLight,uuid.lamp");
    while (p.queued()) p.drain_one();
    p.tx.clear(); p.send_display_command("ahead");
    p.on_entity_attribute_update_("light.latest", "color_temp_kelvin", "invalid");
    p.run_timeout("light.latest");
    host_millis += 100; p.loop();
    light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
    while (p.queued()) p.drain_one();
    auto wire = Panel::encode("ahead");
    auto latest = Panel::encode("entityUpdateDetail~uuid.lamp~~64909~1~disable~78~disable~color~color_temp~brightness~disable");
    wire.insert(wire.end(), latest.begin(), latest.end());
    check(p.tx == wire, "queued light refresh submits latest value");
    host_millis = saved_millis;
  }
  {
    const auto saved_millis = host_millis;
    QueuePanel p;
    auto light = p.create_entity("light.reopen");
    light->set_state("on");
    light->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
    light->set_attribute(ha_attr_type::color_mode, "color_temp");
    light->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
    light->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
    light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("lamp", light));
    p.event("event,pageOpenDetail,popupLight,uuid.lamp");
    while (p.queued()) p.drain_one();
    p.tx.clear();
    p.send_display_command("ahead");
    p.on_entity_attribute_update_("light.reopen", "color_temp_kelvin", "invalid");
    p.run_timeout("light.reopen");
    host_millis += 100; p.loop();
    light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
    p.event("event,pageOpenDetail,popupLight,uuid.lamp");
    while (p.queued()) p.drain_one();
    auto wire = Panel::encode("ahead");
    auto opening = Panel::encode("entityUpdateDetail~uuid.lamp~~64909~1~disable~78~disable~color~color_temp~brightness~disable"); wire.insert(wire.end(), opening.begin(), opening.end());
    auto timeout = Panel::encode("timeout~10"); wire.insert(wire.end(), timeout.begin(), timeout.end());
    check(p.tx == wire, "same popup reopen supersedes older queued light refresh");
    host_millis = saved_millis;
  }
  {
    QueuePanel p;
    auto entity = p.create_entity("select.deferred");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("choice", entity));
    p.on_entity_attribute_update_("select.deferred", "options", "['One','Two']");
    p.on_entity_attribute_update_("select.deferred", "state", "One");
    p.run_timeout("select.deferred");
    while (p.queued()) p.drain_one();
    p.tx.clear();
    for (int i = 0; i < 30; ++i) p.send_display_command("fill" + std::to_string(i));
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    p.on_entity_attribute_update_("select.deferred", "state", "Two");
    p.run_timeout("select.deferred");
    p.on_entity_attribute_update_("select.deferred", "state", "Latest");
    p.run_timeout("select.deferred");
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (int i = 0; i < 30; ++i) { auto f = Panel::encode("fill" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const auto &s : {std::string("entityUpdateDetail2~uuid.choice~~17299~select~One~One?Two~"), std::string("timeout~10"), std::string("entityUpdateDetail2~uuid.choice~~17299~select~Latest~One?Two~")}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(p.tx == wire, "saturated queued opening coalesces latest value after opening and timeout");
    calls.clear(); p.event("event,buttonPress2,uuid.choice,mode-select,1");
    check(calls.size() == 1 && calls[0].action == "select.select_option" && calls[0].data == Data{{"entity_id", "select.deferred"}, {"option", "Two"}}, "deferred refresh preserves exact selection action");
  }
  {
    QueuePanel p;
    auto entity = p.create_entity("select.comma");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("choice", entity));
    p.on_entity_attribute_update_("select.comma", "options", "['One, with comma','Two']");
    p.on_entity_attribute_update_("select.comma", "state", "One, with comma");
    p.run_timeout("select.comma");
    while (p.queued()) p.drain_one();
    p.tx.clear();
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (const auto &s : {std::string("entityUpdateDetail2~uuid.choice~~17299~select~One, with comma~One, with comma?Two~"), std::string("timeout~10")}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(p.tx == wire, "quoted option containing a comma survives the picker wire");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("select.empty_deferred");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("empty", e));
    p.on_entity_attribute_update_("select.empty_deferred", "options", "[]");
    p.send_display_command("ahead");
    p.event("event,pageOpenDetail,popupInSel,uuid.empty");
    p.on_entity_attribute_update_("select.empty_deferred", "state", "Latest");
    p.run_timeout("select.empty_deferred");
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (const auto &s : {std::string("ahead"), std::string("entityUpdateDetail2~uuid.empty~~17299~select~unknown~~"), std::string("timeout~10"), std::string("entityUpdateDetail2~uuid.empty~~17299~select~Latest~~")}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(p.tx == wire, "deferred refresh retains empty submitted options");
  }
  for (bool same : {false, true}) {
    QueuePanel p;
    auto a = p.create_entity("select.supersede_a");
    auto b = p.create_entity("select.supersede_b");
    auto page = p.create_page<EntitiesCard>("p");
    page->add_item(std::make_shared<EntitiesCardEntityItem>("a", a));
    page->add_item(std::make_shared<EntitiesCardEntityItem>("b", b));
    p.on_entity_attribute_update_("select.supersede_a", "options", "['A']");
    p.on_entity_attribute_update_("select.supersede_b", "options", "['B']");
    p.send_display_command("ahead");
    p.event("event,pageOpenDetail,popupInSel,uuid.a");
    p.on_entity_attribute_update_("select.supersede_a", "state", "Updated");
    p.run_timeout("select.supersede_a");
    p.event(same ? "event,pageOpenDetail,popupInSel,uuid.a" : "event,pageOpenDetail,popupInSel,uuid.b");
    auto expected = p.queued_payloads();
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (const auto &s : expected) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire, "superseded opening drops deferred refresh including same-tile reopen");
  }
  {
    QueuePanel p;
    auto entity = p.create_entity("select.ownership");
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", entity));
    p.on_entity_attribute_update_("select.ownership", "options", "['One']");
    p.set_display_timeout(70); p.drain_one(); p.tx.clear();
    p.send_display_command("ahead");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    auto opening = p.queued_payloads();
    check(std::get<3>(p.state()) == 70000 && opening.size() == 3 && opening[2] == "timeout~10",
          "picker admission preserves long card timer");
    host_millis += 70001; p.loop();
    check(std::get<5>(p.state()), "card expiry can queue a handoff while picker waits");
    p.send_display_command("timeout~1");
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (const auto &s : {std::string("ahead"), opening[1], std::string("timeout~10"), std::string("timeout~1")}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(p.tx == wire && std::get<3>(p.state()) == 0 && !std::get<5>(p.state()),
          "submitted picker timeout retires sleep handoff but retains identical unrelated timeout");
  }
  for (int scenario = 0; scenario < 4; ++scenario) {
    QueuePanel p;
    auto entity = p.create_entity("select.retire");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("choice", entity));
    p.on_entity_attribute_update_("select.retire", "options", "['Old']");
    p.set_display_timeout(70); p.drain_one(); p.tx.clear();
    p.send_display_command("ahead");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    auto opening = p.queued_payloads();
    p.send_display_command("timeout~10");
    p.send_display_command("after");
    p.drain_one();
    if (scenario == 1 || scenario == 3) {
      p.drain_one();
      check(std::get<3>(p.state()) == 70000, "card timer remains armed after picker detail submission");
    }
    if (scenario >= 2) p.on_entity_attribute_update_("select.retire", "options", "['New']");
    else { server.state_subscribed = false; p.drain_one(); server.state_subscribed = true; }
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    std::vector<std::string> expected{"ahead"};
    if (scenario == 1 || scenario == 3) expected.push_back(opening[1]);
    expected.insert(expected.end(), {"timeout~10", "after"});
    for (const auto &s : expected) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire, "invalidated picker pair retires without removing unrelated identical timeout or reordering FIFO");
    check(std::get<3>(p.state()) == 70000, "invalidated picker never takes card timer ownership");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("select.changed_restore");
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.on_entity_attribute_update_("select.changed_restore", "options", "['Old']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    p.drain_one(); p.drain_one(); p.tx.clear();
    p.on_entity_attribute_update_("select.changed_restore", "options", "['New']");
    for (int i = 0; i < 8; ++i) { host_millis += 100; p.loop(); }
    std::string paint; page->render(paint);
    std::vector<uint8_t> wire;
    for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~0"), paint}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(p.tx == wire, "changed submitted selection restores the current page");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("light.changed_restore");
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("lamp", e));
    p.on_entity_attribute_update_("light.changed_restore", "effect_list", "['Old']");
    p.event("event,pageOpenDetail,popupInSel,uuid.lamp");
    p.drain_one(); p.drain_one(); p.tx.clear();
    for (int i = 0; i < 32; ++i) p.send_display_command("fill" + std::to_string(i));
    p.on_entity_attribute_update_("light.changed_restore", "effect_list", "['New']");
    bool bounded = true;
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); bounded &= p.queued() <= 32; }
    check(bounded, "light effect restore stays within queue cap throughout retry");
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("fill" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    std::string paint; page->render(paint);
    for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~0"), paint}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(p.tx == wire && p.queued() == 0, "changed light effects restore after full queue without resend");
  }
  for (const auto &kind : {std::string("input_select"), std::string("media_player")}) {
    QueuePanel p;
    const auto id = kind + ".changed_restore";
    auto e = p.create_entity(id);
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    const auto attribute = kind == "media_player" ? "source_list" : "options";
    p.on_entity_attribute_update_(id, attribute, "['Old']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    p.drain_one(); p.drain_one(); p.tx.clear();
    for (int i = 0; i < 31; ++i) p.send_display_command("fill" + std::to_string(i));
    p.on_entity_attribute_update_(id, attribute, "['New']");
    p.run_timeout(id.c_str());
    p.refresh();
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 31; ++i) { auto f = Panel::encode("fill" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    std::string paint; page->render(paint);
    for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~0"), paint}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(p.tx == wire && p.queued() == 0, "changed " + kind + " retries restore without invalid detail refresh");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("select.unsent_change");
    auto page = p.create_page<EntitiesCard>("p");
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.on_entity_attribute_update_("select.unsent_change", "options", "['Old']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    p.on_entity_attribute_update_("select.unsent_change", "options", "['New']");
    p.run_timeout("select.unsent_change");
    for (int i = 0; i < 8; ++i) { host_millis += 100; p.loop(); }
    std::string paint; page->render(paint);
    check(p.tx.empty() || p.tx == Panel::encode(paint), "changed unsent-only picker produces no detail or restore");
  }
  {
    QueuePanel p;
    auto old = p.create_entity("select.old_pending");
    auto newer = p.create_entity("select.new_pending");
    auto page = p.create_page<EntitiesCard>("p");
    page->add_item(std::make_shared<EntitiesCardEntityItem>("old", old));
    page->add_item(std::make_shared<EntitiesCardEntityItem>("new", newer));
    p.on_entity_attribute_update_("select.old_pending", "options", "['Old']");
    p.on_entity_attribute_update_("select.new_pending", "options", "['New']");
    p.event("event,pageOpenDetail,popupInSel,uuid.old");
    p.event("event,pageOpenDetail,popupInSel,uuid.new");
    auto openings = p.queued_payloads();
    check(openings.size() == 4 && openings[2].find("entityUpdateDetail2~uuid.new~") == 0 && openings[3] == "timeout~10",
          "newer picker detail and timeout queued before invalidation");
    std::vector<std::string> expected{openings[2], openings[3]};
    p.on_entity_attribute_update_("select.old_pending", "options", "['Changed']");
    p.run_timeout("select.old_pending");
    for (int i = 0; i < 8; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire;
    for (const auto &s : expected) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && std::get<1>(p.state()) == "new", "newer unrelated picker survives old list invalidation");
    p.tx.clear();
    p.on_entity_attribute_update_("select.new_pending", "state", "Updated");
    p.run_timeout("select.new_pending");
    while (p.queued()) p.drain_one();
    check(p.tx == Panel::encode("entityUpdateDetail2~uuid.new~~17299~select~Updated~New~"),
          "newer unrelated picker refreshes after opening");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("select.unsent_notify");
    auto page = p.create_page<EntitiesCard>("p");
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.on_entity_attribute_update_("select.unsent_notify", "options", "['Old']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    p.notify();
    auto queued = p.queued_payloads();
    const std::vector<std::string> notification{"pageType~popupNotify", "entityUpdateDetail~~~65535~~65535~~65535~alarm~65535~0"};
    check(queued.size() == 4 && queued[2] == notification[0] && queued[3] == notification[1],
          "notification retains exact two payloads");
    p.on_entity_attribute_update_("select.unsent_notify", "options", "['New']");
    p.run_timeout("select.unsent_notify");
    for (int i = 0; i < 8; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire;
    for (const auto &s : notification) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    std::string paint; page->render(paint);
    auto card = Panel::encode(paint);
    auto with_card = wire; with_card.insert(with_card.end(), card.begin(), card.end());
    check(!notification.empty() && (p.tx == wire || p.tx == with_card) && p.queued() == 0,
          "notification survives unsent picker invalidation without stale detail or restore");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("select.changed_notify");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.on_entity_attribute_update_("select.changed_notify", "options", "['Old']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice"); p.drain_one(); p.drain_one(); p.tx.clear();
    p.on_entity_attribute_update_("select.changed_notify", "options", "['New']");
    p.notify();
    auto expected = p.queued_payloads();
    for (int i = 0; i < 8; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire;
    for (const auto &s : expected) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "new notification supersedes changed picker restore");
  }
  {
    QueuePanel p;
    auto a = p.create_entity("select.restore_a"); auto b = p.create_entity("select.restore_b");
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("a", a));
    page->add_item(std::make_shared<EntitiesCardEntityItem>("b", b));
    p.on_entity_attribute_update_("select.restore_a", "options", "['A']");
    p.on_entity_attribute_update_("select.restore_b", "options", "['B']");
    p.event("event,pageOpenDetail,popupInSel,uuid.a");
    p.drain_one(); p.drain_one(); p.tx.clear();
    p.event("event,pageOpenDetail,popupInSel,uuid.b");
    server.state_subscribed = false; p.loop();
    for (int i = 0; i < 5; ++i) { host_millis += 100; p.loop(); }
    server.state_subscribed = true;
    std::string paint; page->render(paint);
    std::vector<uint8_t> wire;
    for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~0"), paint}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(p.tx == wire, "subscription loss restores submitted A despite unsent B with exact page batch");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("select.notify_restore");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.on_entity_attribute_update_("select.notify_restore", "options", "['A']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice"); p.drain_one(); p.drain_one(); p.tx.clear();
    p.notify();
    auto expected = p.queued_payloads();
    server.state_subscribed = false; p.loop();
    for (int i = 0; i < 8; ++i) { host_millis += 100; p.loop(); }
    server.state_subscribed = true;
    std::vector<uint8_t> wire;
    for (const auto &s : expected) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "queued notification supersedes stale picker restore");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("select.capacity_restore");
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.on_entity_attribute_update_("select.capacity_restore", "options", "['A']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice"); p.drain_one(); p.drain_one(); p.tx.clear();
    for (int i = 0; i < 32; ++i) p.send_display_command("fill" + std::to_string(i));
    server.state_subscribed = false;
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); check(p.queued() <= 32, "restore retry respects capacity"); }
    server.state_subscribed = true;
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("fill" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    std::string paint; page->render(paint);
    for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~0"), paint}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "full queue retries exactly one restore in FIFO order");
  }
  for (bool list_change : {false, true}) for (bool direct_after_detail : {false, true}) for (bool submitted : {false, true}) {
    QueuePanel p;
    auto e = p.create_entity("select.pre_loss_direct");
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.on_entity_attribute_update_("select.pre_loss_direct", "options", "['A']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    if (direct_after_detail) p.drain_one();
    p.set_display_timeout(600);
    const auto start = std::get<4>(p.state());
    if (!direct_after_detail) p.drain_one();
    p.drain_one();
    if (submitted) p.drain_one();
    if (list_change) p.on_entity_attribute_update_("select.pre_loss_direct", "options", "['B']");
    else server.state_subscribed = false;
    for (int i = 0; i < 8; ++i) { host_millis += 100; p.loop(); }
    server.state_subscribed = true;
    std::string paint; page->render(paint);
    std::vector<uint8_t> wire;
    for (const auto &s : {std::string("entityUpdateDetail2~uuid.choice~~17299~select~unknown~A~"), std::string("timeout~10"), std::string("timeout~0"), std::string("pageType~cardEntities"), paint}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(p.tx == wire && p.queued() == 0, "pre-loss direct timeout preserves exact UART order without default");
    check(std::get<3>(p.state()) == 600000 && std::get<4>(p.state()) == start, "pre-loss direct timeout retains original deadline");
  }
  for (bool list_change : {false, true}) {
    QueuePanel p;
    auto e = p.create_entity("select.old_direct");
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->set_sleep_timeout(90);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.on_entity_attribute_update_("select.old_direct", "options", "['A']");
    p.set_display_timeout(600); p.drain_one();
    p.event("event,pageOpenDetail,popupInSel,uuid.choice"); p.drain_one(); p.drain_one(); p.tx.clear();
    if (list_change) p.on_entity_attribute_update_("select.old_direct", "options", "['B']");
    else server.state_subscribed = false;
    for (int i = 0; i < 8; ++i) { host_millis += 100; p.loop(); }
    server.state_subscribed = true;
    std::string paint; page->render(paint);
    std::vector<uint8_t> wire;
    for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~0"), paint}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(p.tx == wire && std::get<3>(p.state()) == 90000, "older direct timeout yields to picker and default restore");
  }
  for (bool admitted : {false, true}) {
    QueuePanel p;
    auto e = p.create_entity("select.timeout_restore");
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.on_entity_attribute_update_("select.timeout_restore", "options", "['A']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice"); p.drain_one(); p.drain_one(); p.tx.clear();
    for (int i = 0; i < 32; ++i) p.send_display_command("fill" + std::to_string(i));
    server.state_subscribed = false;
    auto before = p.state();
    p.loop();
    check(p.queued() == 32 && p.state() == before && p.tx.empty(), "rejected restore is atomic");
    if (admitted) p.drain_one();
    p.set_display_timeout(600);
    const auto start = host_millis;
    if (!admitted) {
      p.drain_one(); p.drain_one();
      check(p.optional("optional1") && p.optional("optional2"), "restore can evict optional frames while direct timeout remains pending");
    }
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); check(p.queued() <= 32, "timeout restore respects capacity"); }
    server.state_subscribed = true;
    std::vector<std::string> expected;
    for (int i = 0; i < 32; ++i) expected.push_back("fill" + std::to_string(i));
    std::string paint; page->render(paint);
    if (admitted) expected.push_back("timeout~0");
    expected.push_back("pageType~cardEntities"); expected.push_back(paint);
    if (!admitted) expected.push_back("timeout~0");
    std::vector<uint8_t> wire;
    for (const auto &s : expected) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "restore preserves newer direct timeout and exact FIFO wire order");
    check(std::get<3>(p.state()) == 600000 && (admitted ? std::get<4>(p.state()) == start : std::get<4>(p.state()) >= start),
          "restore preserves direct long timeout state and deadline");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("select.lifecycle_restore");
    p.create_page<EntitiesCard>("p", "Page", 0)->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.create_page<Screensaver>("screen"); p.bookmark(render_page_option::screensaver_page, 1);
    p.on_entity_attribute_update_("select.lifecycle_restore", "options", "['A']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice"); p.drain_one(); p.drain_one(); p.tx.clear();
    for (int i = 0; i < 32; ++i) p.send_display_command("life" + std::to_string(i));
    server.state_subscribed = false;
    auto rx = Panel::encode("event,sleepReached,cardGrid"); p.rx.insert(p.rx.end(), rx.begin(), rx.end());
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); }
    server.state_subscribed = true;
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("life" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"pageType~screensaver", "timeout~20", "weatherUpdate"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "rejected RX lifecycle transition wins over picker restore");
  }
  for (bool retired : {false, true}) {
    QueuePanel p;
    auto e = p.create_entity("select.fresh_restore");
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.on_entity_attribute_update_("select.fresh_restore", "options", "['A']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice"); p.drain_one(); p.drain_one(); p.tx.clear();
    for (int i = 0; i < 32; ++i) p.send_display_command("fresh" + std::to_string(i));
    server.state_subscribed = false; p.loop();
    server.state_subscribed = true;
    p.on_entity_attribute_update_("select.fresh_restore", "options", "['A']");
    p.drain_one(); p.drain_one();
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    auto queued = p.queued_payloads();
    if (retired) p.on_entity_attribute_update_("select.fresh_restore", "options", "['B']");
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("fresh" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    if (!retired) {
      for (size_t i = queued.size() - 2; i < queued.size(); ++i) { auto f = Panel::encode(queued[i]); wire.insert(wire.end(), f.begin(), f.end()); }
    } else {
      std::string paint; page->render(paint);
      for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~0"), paint}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    }
    check(p.tx == wire && p.queued() == 0, "fresh picker defers restore until submission or retirement");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("select.lifecycle_retired");
    p.create_page<EntitiesCard>("p", "Page", 0)->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.create_page<Screensaver>("screen"); p.bookmark(render_page_option::screensaver_page, 1);
    p.on_entity_attribute_update_("select.lifecycle_retired", "options", "['A']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice"); p.drain_one(); p.drain_one(); p.tx.clear();
    for (int i = 0; i < 32; ++i) p.send_display_command("retain" + std::to_string(i));
    server.state_subscribed = false; p.loop();
    server.state_subscribed = true;
    p.on_entity_attribute_update_("select.lifecycle_retired", "options", "['A']");
    p.event("event,sleepReached,cardGrid");
    p.drain_one(); p.drain_one();
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    check(p.queued() == 32, "picker fills only two available lifecycle queue slots");
    p.on_entity_attribute_update_("select.lifecycle_retired", "options", "['B']");
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); check(p.queued() <= 32, "lifecycle retry stays bounded"); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("retain" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"pageType~screensaver", "timeout~20", "weatherUpdate"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "retired picker preserves rejected lifecycle intent and never restores old card");
  }
  for (bool newer_lifecycle : {false, true}) {
    QueuePanel p;
    auto e = p.create_entity("select.lifecycle_order");
    p.create_page<EntitiesCard>("p", "Page", 0)->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.create_page<Screensaver>("screen"); p.bookmark(render_page_option::screensaver_page, 1);
    p.on_entity_attribute_update_("select.lifecycle_order", "options", "['A']");
    for (int i = 0; i < (newer_lifecycle ? 30 : 32); ++i) p.send_display_command("order" + std::to_string(i));
    if (!newer_lifecycle) { p.event("event,sleepReached,cardGrid"); p.drain_one(); p.drain_one(); }
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    auto queued = p.queued_payloads();
    if (newer_lifecycle) p.event("event,sleepReached,cardGrid");
    while (p.queued()) p.drain_one();
    for (int i = 0; i < 6; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < (newer_lifecycle ? 30 : 32); ++i) { auto f = Panel::encode("order" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    for (size_t i = queued.size() - 2; i < queued.size(); ++i) { auto f = Panel::encode(queued[i]); wire.insert(wire.end(), f.begin(), f.end()); }
    if (newer_lifecycle) for (const std::string s : {"pageType~screensaver", "timeout~20", "weatherUpdate"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "submitted picker supersedes only older lifecycle intent");
  }
  for (bool retire : {false, true}) {
    QueuePanel p;
    auto e = p.create_entity("select.loop_order");
    p.create_page<EntitiesCard>("p", "Page", 0)->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.create_page<Screensaver>("screen"); p.bookmark(render_page_option::screensaver_page, 1);
    p.on_entity_attribute_update_("select.loop_order", "options", "['A']");
    for (int i = 0; i < 32; ++i) p.send_display_command("order" + std::to_string(i));
    p.event("event,sleepReached,cardGrid");
    p.drain_one(); p.drain_one();
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    auto queued = p.queued_payloads();
    if (retire) p.on_entity_attribute_update_("select.loop_order", "options", "['B']");
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); check(p.queued() <= 32, "loop lifecycle queue remains bounded"); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("order" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    if (!retire) for (size_t i = queued.size() - 2; i < queued.size(); ++i) { auto f = Panel::encode(queued[i]); wire.insert(wire.end(), f.begin(), f.end()); }
    if (retire) for (const std::string s : {"pageType~screensaver", "timeout~20", "weatherUpdate"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "loop defers older lifecycle until newer picker submits or retires");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("select.newer_lifecycle_loop");
    p.create_page<EntitiesCard>("p", "Page", 0)->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.create_page<Screensaver>("screen"); p.bookmark(render_page_option::screensaver_page, 1);
    p.on_entity_attribute_update_("select.newer_lifecycle_loop", "options", "['A']");
    for (int i = 0; i < 30; ++i) p.send_display_command("newer" + std::to_string(i));
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    auto queued = p.queued_payloads();
    p.event("event,sleepReached,cardGrid");
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); check(p.queued() <= 32, "newer lifecycle remains bounded"); }
    std::vector<uint8_t> wire;
    for (const auto &s : queued) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"pageType~screensaver", "timeout~20", "weatherUpdate"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "newer lifecycle wins behind older picker with interleaved loop");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("light.unsent_effect");
    p.create_page<EntitiesCard>("p", "Page", 0)->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.create_page<Screensaver>("screen"); p.bookmark(render_page_option::screensaver_page, 1);
    p.on_entity_attribute_update_("light.unsent_effect", "effect_list", "['A']");
    for (int i = 0; i < 32; ++i) p.send_display_command("lightfill" + std::to_string(i));
    p.event("event,sleepReached,cardGrid"); p.drain_one(); p.drain_one();
    p.event("event,pageOpenDetail,popupInSel,uuid.choice"); p.drain_one();
    p.on_entity_attribute_update_("light.unsent_effect", "effect_list", "['B']");
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("lightfill" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"pageType~screensaver", "timeout~20", "weatherUpdate"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "unsent light list change preserves lifecycle without card redraw");
  }
  {
    QueuePanel p;
    auto e = p.create_entity("light.reopen_lifecycle");
    p.create_page<EntitiesCard>("p", "Page", 0)->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.create_page<Screensaver>("screen"); p.bookmark(render_page_option::screensaver_page, 1);
    p.on_entity_attribute_update_("light.reopen_lifecycle", "effect_list", "['A']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice"); p.drain_one(); p.drain_one(); p.tx.clear();
    for (int i = 0; i < 30; ++i) p.send_display_command("reopen" + std::to_string(i));
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    check(p.queued() == 32, "same light reopen fills queue");
    p.event("event,sleepReached,cardGrid"); p.drain_one();
    p.on_entity_attribute_update_("light.reopen_lifecycle", "effect_list", "['B']");
    check(p.queued() == 29 && p.invalid(), "effect change retires reopen and invalidates visible picker");
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); check(p.queued() <= 32, "reopen lifecycle queue stays bounded"); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 30; ++i) { auto f = Panel::encode("reopen" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"pageType~screensaver", "timeout~20", "weatherUpdate"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "newer lifecycle survives same-light reopen retirement without stale redraw");
  }
  for (bool page_type : {false, true}) {
    QueuePanel p;
    auto e = p.create_entity("select.raw_restore");
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", e));
    p.on_entity_attribute_update_("select.raw_restore", "options", "['A']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice"); p.drain_one(); p.drain_one(); p.tx.clear();
    const std::string raw = page_type ? "pageType~cardGrid" : "entityUpdateDetail~ignored";
    p.send_display_command(raw);
    server.state_subscribed = false;
    for (int i = 0; i < 8; ++i) { host_millis += 100; p.loop(); }
    server.state_subscribed = true;
    std::vector<uint8_t> wire = Panel::encode(raw);
    if (!page_type) {
      std::string paint; page->render(paint);
      for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~0"), paint}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    }
    check(p.tx == wire && p.queued() == 0, "raw page transition supersedes restore but raw detail does not");
  }
  for (bool loss : {false, true}) {
    QueuePanel p;
    auto entity = p.create_entity("select.refresh");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("choice", entity));
    p.on_entity_attribute_update_("select.refresh", "options", "['Old']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    p.drain_one(); p.drain_one(); p.tx.clear();
    p.send_display_command("before");
    check(p.refresh_picker("choice"), "routine picker refresh admitted");
    p.send_display_command("after");
    if (loss) { server.state_subscribed = false; p.drain_one(); server.state_subscribed = true; }
    else p.on_entity_attribute_update_("select.refresh", "options", "['New']");
    while (p.queued()) p.drain_one();
    auto wire = Panel::encode("before"); auto after = Panel::encode("after"); wire.insert(wire.end(), after.begin(), after.end());
    check(p.tx == wire, "invalidated routine picker refresh retires with unrelated FIFO intact");
  }
  {
    QueuePanel p;
    auto entity = p.create_entity("select.full");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("choice", entity));
    p.on_entity_attribute_update_("select.full", "options", "['Old']");
    for (int i = 0; i < 32; ++i) p.send_display_command("keep" + std::to_string(i));
    check(!p.refresh_picker("choice"), "full queue rejects routine picker refresh");
    p.on_entity_attribute_update_("select.full", "options", "['New']");
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("keep" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    while (p.queued()) p.drain_one();
    check(p.tx == wire, "rejected refresh never tags a previously admitted frame");
  }
  {
    QueuePanel p;
    auto a = p.create_entity("select.a"); auto b = p.create_entity("select.b");
    auto page = p.create_page<EntitiesCard>("p");
    page->add_item(std::make_shared<EntitiesCardEntityItem>("a", a));
    page->add_item(std::make_shared<EntitiesCardEntityItem>("b", b));
    p.on_entity_attribute_update_("select.a", "options", "['A']");
    p.on_entity_attribute_update_("select.b", "options", "['B']");
    p.set_display_timeout(70); p.drain_one(); p.tx.clear();
    p.event("event,pageOpenDetail,popupInSel,uuid.a");
    auto opening = p.queued_payloads();
    p.event("event,pageOpenDetail,popupInSel,uuid.b");
    host_millis += 70001; p.loop();
    p.on_entity_attribute_update_("select.b", "options", "['Changed']");
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (const auto &s : {opening[0], std::string("timeout~10")}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && std::get<3>(p.state()) == 0 && !std::get<5>(p.state()),
          "surviving A picker timeout retires old card handoff after B invalidation");
  }
  {
    QueuePanel p;
    auto a = p.create_entity("select.pending_a"); auto b = p.create_entity("select.pending_b");
    auto page = p.create_page<EntitiesCard>("p");
    page->add_item(std::make_shared<EntitiesCardEntityItem>("a", a));
    page->add_item(std::make_shared<EntitiesCardEntityItem>("b", b));
    p.on_entity_attribute_update_("select.pending_a", "options", "['A']");
    p.on_entity_attribute_update_("select.pending_b", "options", "['B']");
    p.set_display_timeout(70); p.drain_one(); p.tx.clear();
    p.event("event,pageOpenDetail,popupInSel,uuid.a");
    auto detail = p.queued_payloads()[0];
    p.event("event,pageOpenDetail,popupInSel,uuid.b");
    p.on_entity_attribute_update_("select.pending_b", "options", "['Changed']");
    p.drain_one();
    p.sleep_command("timeout~1");
    for (int i = 0; i < 30; ++i) p.send_display_command("required" + std::to_string(i));
    check(p.queued() == 32, "pending direct setup fills queue behind picker timeout");
    p.set_display_timeout(80);
    check(std::get<3>(p.state()) == 70000 && p.queued() == 32, "full queue defers direct timeout without changing card timer");
    p.drain_one();
    check(p.queued() == 30 && std::get<3>(p.state()) == 0, "picker timeout retires only old sleep work");
    host_millis += 100; p.loop();
    check(std::get<3>(p.state()) == 80000, "pending direct timeout retries and commits after picker submission");
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (const auto &s : {detail, std::string("timeout~10")}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    for (int i = 0; i < 30; ++i) { auto f = Panel::encode("required" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    auto direct = Panel::encode("timeout~0"); wire.insert(wire.end(), direct.begin(), direct.end());
    check(p.tx == wire, "pending direct retry preserves exact unrelated FIFO and omits old sleep handoff");
  }
  for (bool direct : {false, true}) {
    QueuePanel p;
    auto a = p.create_entity("select.fence_a"); auto b = p.create_entity("select.fence_b");
    auto page = p.create_page<EntitiesCard>("p");
    page->add_item(std::make_shared<EntitiesCardEntityItem>("a", a));
    page->add_item(std::make_shared<EntitiesCardEntityItem>("b", b));
    p.create_page<EntitiesCard>("next", "Next", 0)->set_sleep_timeout(90);
    p.on_entity_attribute_update_("select.fence_a", "options", "['A']");
    p.on_entity_attribute_update_("select.fence_b", "options", "['B']");
    p.set_display_timeout(70); p.drain_one(); p.tx.clear();
    p.event("event,pageOpenDetail,popupInSel,uuid.a");
    auto opening = p.queued_payloads();
    p.event("event,pageOpenDetail,popupInSel,uuid.b");
    p.on_entity_attribute_update_("select.fence_b", "options", "['Changed']");
    if (direct) p.set_display_timeout(80); else p.go("next");
    auto expected = p.queued_payloads();
    check(expected.size() >= 3 && expected[0] == opening[0] && expected[1] == "timeout~10",
          "new timeout owner retains earlier surviving picker FIFO");
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (const auto &s : expected) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && std::get<3>(p.state()) == (direct ? 80000U : 90000U),
          "newer direct or card timeout fences surviving picker takeover with exact FIFO wire");
  }
  for (bool direct : {false, true}) {
    QueuePanel p;
    auto entity = p.create_entity("select.superseded");
    auto page = p.create_page<EntitiesCard>("p", "Page", 0);
    page->add_item(std::make_shared<EntitiesCardEntityItem>("choice", entity));
    auto next = p.create_page<EntitiesCard>("next", "Next", 0);
    next->set_sleep_timeout(90);
    p.on_entity_attribute_update_("select.superseded", "options", "['One']");
    p.set_display_timeout(70); p.drain_one();
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    if (direct) p.set_display_timeout(80); else p.go("next");
    p.drain_one(); p.drain_one();
    check(std::get<3>(p.state()) == (direct ? 80000U : 90000U),
          direct ? "newer direct timeout survives old picker submission" : "newer card timeout survives old picker submission");
  }
  {
    QueuePanel p;
    auto light = p.create_entity("light.repeat");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("repeat", light));
    p.on_entity_attribute_update_("light.repeat", "effect_list", "['Old','Other']");
    p.event("event,pageOpenDetail,popupInSel,uuid.repeat");
    p.drain_one(); p.drain_one();
    calls.clear(); p.event("event,buttonPress2,uuid.repeat,mode-light,0");
    p.event("event,buttonPress2,uuid.repeat,mode-light,1");
    check(p.timeouts.count("btnpr") == 1, "connected light repeat scheduled before reopening");
    p.create_entity("light.unrelated");
    p.on_entity_attribute_update_("light.unrelated", "effect_list", "['Different']");
    check(p.timeouts.count("btnpr") == 1, "unrelated effect list change preserves pending repeat");
    p.event("event,pageOpenDetail,popupInSel,uuid.repeat");
    p.drain_one(); p.drain_one();
    calls.clear(); p.run_timeout();
    check(calls.size() == 1 && calls[0].action == "light.turn_on" &&
          calls[0].data == Data{{"entity_id", "light.repeat"}, {"effect", "Other"}},
          "connected light repeat survives submitted reopening and dispatches exact effect");
  }
  for (bool submit_light : {false, true}) {
    QueuePanel p;
    auto light = p.create_entity("light.changed_repeat");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("changed_repeat", light));
    p.on_entity_attribute_update_("light.changed_repeat", "effect_list", "['Old','Other']");
    p.event("event,pageOpenDetail,popupInSel,uuid.changed_repeat");
    p.drain_one(); p.drain_one();
    p.event("event,buttonPress2,uuid.changed_repeat,mode-light,0");
    p.event("event,buttonPress2,uuid.changed_repeat,mode-light,1");
    check(p.timeouts.count("btnpr") == 1, "old effect repeat pending before light popup admission");
    p.event("event,pageOpenDetail,popupLight,uuid.changed_repeat");
    if (submit_light) { p.drain_one(); p.drain_one(); }
    p.on_entity_attribute_update_("light.changed_repeat", "effect_list", "['New','Changed']");
    p.event("event,pageOpenDetail,popupInSel,uuid.changed_repeat");
    while (p.queued()) p.drain_one();
    calls.clear(); p.run_timeout();
    check(calls.empty(), "invalidated effect repeat cannot dispatch through fresh submitted picker");
    calls.clear(); p.event("event,buttonPress2,uuid.changed_repeat,mode-light,1");
    check(calls.size() == 1 && calls[0].action == "light.turn_on" &&
          calls[0].data == Data{{"entity_id", "light.changed_repeat"}, {"effect", "Changed"}},
          "fresh effect tap dispatches exact new selection");
  }
  for (const std::string kind : {"select", "input_select", "media_player", "light"}) {
    for (bool pending : {false, true}) {
      QueuePanel p;
      const std::string id = kind + ".loss";
      const std::string attr = kind == "light" ? "effect_list" : kind == "media_player" ? "source_list" : "options";
      const std::string mode = kind == "light" ? "mode-light" : kind == "media_player" ? "mode-media_player" : kind == "input_select" ? "mode-input_select" : "mode-select";
      auto entity = p.create_entity(id);
      p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("loss", entity));
      p.on_entity_attribute_update_(id, attr, "['Old','Other']");
      p.event("event,pageOpenDetail,popupInSel,uuid.loss");
      if (!pending) { p.drain_one(); p.drain_one(); }
      if (!pending) {
        p.event("event,buttonPress2,uuid.loss," + mode + ",0");
        p.event("event,buttonPress2,uuid.loss," + mode + ",1");
        check(p.timeouts.count("btnpr") == 1, "picker repeat pending before observed loss");
      }
      server.state_subscribed = false;
      p.loop();
      check(p.timeouts.count("btnpr") == 0, "observed loss cancels deferred picker input");
      while (p.queued()) p.drain_one();
      server.state_subscribed = true;
      p.event("event,pageOpenDetail,popupInSel,uuid.loss");
      calls.clear();
      p.event("event,buttonPress2,uuid.loss," + mode + ",0");
      check(calls.empty(), "reconnect without fresh list rejects picker input");
      p.on_entity_attribute_update_(id, attr, "['Old','Other']");
      if (pending) { p.drain_one(); p.drain_one(); }
      calls.clear();
      p.event("event,buttonPress2,uuid.loss," + mode + ",0");
      check(calls.empty(), "observed loss rejects old active or queued picker after identical list");
      p.event("event,pageOpenDetail,popupInSel,uuid.loss");
      p.drain_one(); p.drain_one();
      if (kind == "light") {
        calls.clear(); p.event("event,buttonPress2,uuid.loss,brightnessSlider,42");
        check(calls.size() == 1 && calls[0].action == "light.turn_on" &&
              calls[0].data == Data{{"entity_id", "light.loss"}, {"brightness", "107"}},
              "brightness dispatches exact action after reconnect");
      }
      calls.clear();
      p.event("event,buttonPress2,uuid.loss," + mode + ",0");
      check(calls.size() == 1 && (kind != "light" ||
            (calls[0].action == "light.turn_on" && calls[0].data == Data{{"entity_id", "light.loss"}, {"effect", "Old"}})),
            "fresh identical list and submitted opening rearm picker");
    }
  }
  {
    QueuePanel p;
    auto light = p.create_entity("light.change");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("change", light));
    p.on_entity_attribute_update_("light.change", "effect_list", "['Old']");
    server.state_subscribed = false; p.loop(); server.state_subscribed = true;
    p.on_entity_attribute_update_("light.change", "effect_list", "['Old']");
    p.event("event,pageOpenDetail,popupInSel,uuid.change");
    p.on_entity_attribute_update_("light.change", "effect_list", "['New']");
    p.drain_one(); p.drain_one();
    p.event("event,pageOpenDetail,popupInSel,uuid.change");
    calls.clear(); p.event("event,buttonPress2,uuid.change,mode-light,0");
    check(calls.empty(), "changed effect list cannot rearm via obsolete submitted opening");
    while (p.queued()) p.drain_one();
    calls.clear(); p.event("event,buttonPress2,uuid.change,mode-light,0");
    check(calls.size() == 1 && calls[0].data.at("effect") == "New", "changed effect list rearms after fresh submission");
  }
  {
    QueuePanel p;
    auto light = p.create_entity("light.startup");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("startup", light));
    p.on_entity_attribute_update_("light.startup", "effect_list", "['Sea~Blue, Slow','Other']");
    p.event("event,pageOpenDetail,popupInSel,uuid.startup");
    calls.clear(); p.event("event,buttonPress2,uuid.startup,mode-light,0");
    check(calls.empty(), "first light picker rejects tap before UART submission");
    p.drain_one(); p.drain_one();
    calls.clear(); p.event("event,buttonPress2,uuid.startup,mode-light,0");
    check(calls.size() == 1 && calls[0].data == Data{{"entity_id", "light.startup"}, {"effect", "Sea~Blue, Slow"}},
          "submitted first light picker dispatches original effect");
  }
  {
    QueuePanel p;
    auto light = p.create_entity("light.obsolete");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("obsolete", light));
    p.on_entity_attribute_update_("light.obsolete", "effect_list", "['Old']");
    p.event("event,pageOpenDetail,popupInSel,uuid.obsolete");
    p.on_entity_attribute_update_("light.obsolete", "effect_list", "['New']");
    p.event("event,pageOpenDetail,popupInSel,uuid.obsolete");
    calls.clear(); p.event("event,buttonPress2,uuid.obsolete,mode-light,0");
    check(calls.empty(), "obsolete first opening cannot authorize replacement before UART");
    while (p.queued()) p.drain_one();
    calls.clear(); p.event("event,buttonPress2,uuid.obsolete,mode-light,0");
    check(calls.size() == 1 && calls[0].data == Data{{"entity_id", "light.obsolete"}, {"effect", "New"}},
          "replacement light opening authorizes its submitted mapping");
  }
  for (int kind = 0; kind < 3; ++kind) for (int boundary = 0; boundary < 3; ++boundary) {
    QueuePanel p;
    const std::string id = kind == 0 ? "select.legacy" : kind == 1 ? "input_select.legacy" : "media_player.legacy";
    const std::string attr = kind == 2 ? "source_list" : "options";
    const std::string mode = kind == 0 ? "mode-select" : kind == 1 ? "mode-input_select" : "mode-media_player";
    const std::string action = kind == 0 ? "select.select_option" : kind == 1 ? "input_select.select_option" : "media_player.select_source";
    const std::string field = kind == 2 ? "source" : "option";
    auto entity = p.create_entity(id);
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("legacy", entity));
    p.on_entity_attribute_update_(id, attr, "['Old','Other']");
    calls.clear();
    const auto tap = "event,buttonPress2," + id + "," + mode + ",";
    p.event(tap + "0");
    check(calls.size() == 1 && calls[0].action == action && calls[0].data == Data{{"entity_id", id}, {field, "Old"}}, "legacy immediate exact action");
    p.event(tap + "1");
    auto pending = p.timeouts.extract("btnpr");
    check(!pending.empty(), "legacy repeat scheduled");
    calls.clear();
    if (boundary == 0) p.on_entity_attribute_update_(id, attr, "['Other','Old']");
    if (boundary == 1) { p.event("event,pageOpenDetail,popupInSel,uuid.legacy"); p.drain_one(); }
    if (boundary == 2) p.on_entity_attribute_update_(id, attr, "[\"Old\", \"Other\"]");
    if (!pending.empty()) pending.mapped()();
    if (boundary == 2) {
      check(calls.size() == 1 && calls[0].action == action && calls[0].data == Data{{"entity_id", id}, {field, "Other"}}, "unchanged decoded list preserves legacy repeat");
    } else {
      check(calls.empty(), "legacy repeat cannot cross list change or first submitted transition");
      if (boundary == 0) { p.event("event,pageOpenDetail,popupInSel,uuid.legacy"); p.drain_one(); }
      calls.clear(); p.event("event,buttonPress2,uuid.legacy," + mode + ",0");
      check(calls.size() == 1 && calls[0].action == action && calls[0].data == Data{{"entity_id", id}, {field, boundary == 0 ? "Other" : "Old"}}, "fresh submitted picker exact action");
    }
  }
  for (bool media : {false, true}) {
    QueuePanel p;
    const std::string id = media ? "media_player.startup" : "select.startup";
    const std::string attr = media ? "source_list" : "options";
    const std::string mode = media ? "mode-media_player" : "mode-select";
    auto entity = p.create_entity(id);
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("startup", entity));
    p.on_entity_attribute_update_(id, attr, "['Old']");
    p.event("event,pageOpenDetail,popupInSel,uuid.startup");
    p.on_entity_attribute_update_(id, attr, "['New, value']");
    calls.clear();
    p.event("event,buttonPress2,uuid.startup," + mode + ",0");
    check(calls.empty(), media ? "startup media UUID tap waits for submitted picker" : "startup select UUID tap waits for submitted picker");
    p.drain_one(); p.drain_one();
    calls.clear();
    p.event("event,buttonPress2,uuid.startup," + mode + ",0");
    check(calls.empty(), media ? "stale submitted media picker rejects tap" : "stale submitted select picker rejects tap");
    p.event("event,pageOpenDetail,popupInSel,uuid.startup");
    p.drain_one(); p.drain_one();
    p.event("event,buttonPress2,uuid.startup," + mode + ",0");
    check(calls.size() == 1 && calls[0].action == (media ? "media_player.select_source" : "select.select_option") &&
          calls[0].data.at(media ? "source" : "option") == "New, value",
          media ? "fresh submitted media picker selects exact value" : "fresh submitted select picker selects exact value");
  }
  {
    QueuePanel p;
    auto a = p.create_entity("select.a");
    auto b = p.create_entity("select.b");
    auto page = p.create_page<EntitiesCard>("p");
    page->add_item(std::make_shared<EntitiesCardEntityItem>("a", a));
    page->add_item(std::make_shared<EntitiesCardEntityItem>("b", b));
    p.on_entity_attribute_update_("select.a", "options", "['TV, HD?~','Other']");
    p.on_entity_attribute_update_("select.b", "options", "['Bee','Other']");
    p.event("event,pageOpenDetail,popupInSel,uuid.a");
    check(p.queued_payloads().front().find("TV, HD__?Other") != std::string::npos, "quoted option renders as one sanitized label");
    p.drain_one(); p.drain_one();
    calls.clear(); p.event("event,buttonPress2,uuid.a,mode-select,0");
    check(calls.size() == 1 && calls[0].data.at("option") == "TV, HD?~", "submitted picker dispatches exact decoded value");
    host_millis += 1000;
    p.event("event,pageOpenDetail,popupInSel,uuid.b");
    calls.clear(); p.event("event,buttonPress2,uuid.b,mode-select,0");
    check(calls.empty(), "queued different picker cannot dispatch before detail submission");
    p.drain_one(); p.drain_one();
    calls.clear(); p.event("event,buttonPress2,uuid.b,mode-select,0");
    check(calls.size() == 1 && calls[0].data.at("option") == "Bee", "new picker dispatches after its detail reaches UART");
  }
  {
    QueuePanel p;
    auto a = p.create_entity("select.a"); auto b = p.create_entity("select.b");
    auto page = p.create_page<EntitiesCard>("p");
    page->add_item(std::make_shared<EntitiesCardEntityItem>("a", a));
    page->add_item(std::make_shared<EntitiesCardEntityItem>("b", b));
    p.on_entity_attribute_update_("select.a", "options", "['A, one','Other']");
    p.on_entity_attribute_update_("select.b", "options", "['Bee']");
    p.event("event,pageOpenDetail,popupInSel,uuid.a"); p.drain_one(); p.drain_one();
    while (p.queued() < 32) p.send_display_command("fill");
    p.event("event,pageOpenDetail,popupInSel,uuid.b");
    calls.clear(); p.event("event,buttonPress2,uuid.a,mode-select,0");
    check(calls.size() == 1 && calls[0].data.at("option") == "A, one", "rejected replacement preserves submitted picker mapping");
  }
  {
    QueuePanel p; p.create_page<EntitiesCard>("p", "P", 0); p.pending_cancel();
    host_millis += 100; p.feed(Panel::encode("event,buttonPress2,light.test,onOff,1"));
    p.send_display_command("keep"); p.set_display_timeout(10);
    auto queued = p.queued_payloads();
    check(queued == std::vector<std::string>({"keep", "timeout~10"}), "direct timeout retires stale sleep-owned cancellation");
  }
  for (uint16_t requested : {uint16_t(0), uint16_t(10), uint16_t(70)}) {
    QueuePanel p; p.create_page<EntitiesCard>("p", "P", 0); p.set_marker();
    for (int i = 0; i < 32; ++i) p.send_display_command("full" + std::to_string(i));
    auto state = p.state(); auto queued = p.queued_payloads();
    p.set_display_timeout(requested);
    check(p.state() == state && p.queued_payloads() == queued, "rejected direct timeout preserves state and queue");
    p.drain_one();
    for (int i = 0; i < 34; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire;
    for (const auto &s : queued) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    auto f = Panel::encode(requested > 65 ? "timeout~0" : "timeout~" + std::to_string(requested)); wire.insert(wire.end(), f.begin(), f.end());
    check(p.tx == wire && p.queued() == 0, "direct timeout retries with exact FIFO wire");
  }
  {
    QueuePanel p; p.create_page<EntitiesCard>("p", "P", 0);
    for (int i = 0; i < 32; ++i) p.send_display_command("fill");
    p.set_display_timeout(10); p.set_display_timeout(0); p.set_display_timeout(25);
    p.drain_one(); for (int i = 0; i < 34; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire; for (int i = 0; i < 32; ++i) { auto f = Panel::encode("fill"); wire.insert(wire.end(), f.begin(), f.end()); }
    auto f = Panel::encode("timeout~25"); wire.insert(wire.end(), f.begin(), f.end());
    check(p.tx == wire, "only newest rejected direct timeout retries");
  }
  for (bool accept : {false, true}) {
    QueuePanel p; p.create_page<EntitiesCard>("p", "P", 0);
    auto alarm = p.create_entity("alarm_control_panel.home");
    alarm->set_attribute(ha_attr_type::open_sensors, "door,window");
    for (int i = 0; i < 32; ++i) p.send_display_command("fill" + std::to_string(i));
    p.set_display_timeout(25);
    if (accept) for (int i = 0; i < 2; ++i) p.drain_one();
    auto before = p.state();
    p.event("event,buttonPress2,alarm_control_panel.home,opnSensorNotify");
    check(p.state() == before && p.queued() == 32, "alarm admission preserves committed timer and queue cap");
    for (int i = 0; i < 36; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("fill" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    if (accept) {
      for (const std::string s : {"pageType~popupNotify", "entityUpdateDetail~~~65535~~65535~~65535~- door\r\n- window\r\n~65535~0"}) {
        auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
      }
    } else { auto f = Panel::encode("timeout~25"); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, accept ? "accepted alarm supersedes pending timeout exact wire" : "rejected alarm preserves pending timeout exact wire");
  }
  {
    QueuePanel p; auto page = p.create_page<EntitiesCard>("p", "P", 10);
    for (int i = 0; i < 32; ++i) p.send_display_command("fill");
    p.set_display_timeout(25);
    for (int i = 0; i < 3; ++i) p.drain_one();
    p.redraw();
    for (int i = 0; i < 36; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("fill"); wire.insert(wire.end(), f.begin(), f.end()); }
    std::string paint; page->render(paint);
    for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~10"), paint}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire && p.queued() == 0, "accepted same-page redraw supersedes pending timeout exact wire");
  }
  for (bool accept : {false, true}) {
    QueuePanel p; auto light = p.create_entity("light.test");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("light", light));
    for (int i = 0; i < 32; ++i) p.send_display_command("fill");
    p.set_display_timeout(70);
    if (accept) for (int i = 0; i < 2; ++i) p.drain_one();
    p.event("event,pageOpenDetail,popupLight,uuid.light");
    auto queued = p.queued_payloads();
    for (int i = 0; i < 36; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire; for (int i = 0; i < (accept ? 2 : 0); ++i) { auto f = Panel::encode("fill"); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const auto &s : queued) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    if (!accept) { auto f = Panel::encode("timeout~0"); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire, accept ? "accepted detail supersedes pending timeout" : "rejected detail retains pending timeout");
  }
  for (bool accept : {false, true}) {
    QueuePanel p; p.create_page<EntitiesCard>("p", "P", 0); auto next = p.create_page<EntitiesCard>("next", "Next", 10);
    for (int i = 0; i < 32; ++i) p.send_display_command("fill");
    p.set_display_timeout(70);
    if (accept) for (int i = 0; i < 3; ++i) p.drain_one();
    p.go("next");
    auto queued = p.queued_payloads();
    for (int i = 0; i < 36; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire; for (int i = 0; i < (accept ? 3 : 0); ++i) { auto f = Panel::encode("fill"); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const auto &s : queued) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    if (!accept) { auto f = Panel::encode("timeout~0"); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire, accept ? "accepted page supersedes pending timeout" : "rejected page retains pending timeout");
  }
  {
    QueuePanel n;
    auto card = n.create_page<UnlockCard>("vault", "Vault", 10); card->set_pin("1234");
    for (int i = 0; i < 29; ++i) n.send_display_command("required" + std::to_string(i));
    n.event("event,buttonPress2,navigate.vault,cardUnlock-unlock,9999");
    auto before = n.queued_payloads(); auto state = n.state();
    n.redraw();
    check(n.queued_payloads() == before && n.state() == state, "same-page redraw cannot reclaim keypad clear");
  }
  for (int count : {29, 30}) {
    QueuePanel n;
    auto card = n.create_page<UnlockCard>("vault", "Vault", 10); card->set_pin("1234"); card->set_destination("other");
    auto other = n.create_page<EntitiesCard>("other", "Other", 0);
    for (int i = 0; i < count; ++i) n.send_display_command("required" + std::to_string(i));
    n.event("event,buttonPress2,navigate.vault,cardUnlock-unlock,9999");
    auto before = n.queued_payloads(); auto state = n.state();
    n.event("event,buttonPress2,navigate.vault,cardUnlock-unlock,1234");
    auto pending = n.timeouts.extract("btnpr"); if (!pending.empty()) pending.mapped()();
    if (count == 29) check(std::get<0>(n.state()) == 1 && n.queued() == 32, "destination reclaims clear at exact capacity");
    else check(std::get<0>(n.state()) == std::get<0>(state) && n.queued_payloads() == before, "one slot short retains clear and current page");
    for (int i = 0; i < 34; ++i) { host_millis += 100; n.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < count; ++i) { auto f = Panel::encode("required" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    std::string paint;
    if (count == 29) {
      other->render(paint);
      for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~0"), paint}) {
        auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
      }
    } else { card->render(paint); auto f = Panel::encode(paint); wire.insert(wire.end(), f.begin(), f.end()); }
    check(n.tx == wire && n.queued() == 0, "capacity boundary drains exact FIFO wire");
  }
  {
    QueuePanel n;
    auto card = n.create_page<UnlockCard>("vault", "Vault", 10); card->set_pin("1234"); card->set_destination("other");
    auto other = n.create_page<EntitiesCard>("other", "Other", 0);
    n.event("event,buttonPress2,navigate.vault,cardUnlock-unlock,9999");
    n.event("event,buttonPress2,navigate.vault,cardUnlock-unlock,1234");
    n.run_timeout();
    for (int i = 0; i < 5; ++i) { host_millis += 100; n.loop(); }
    std::string paint; other->render(paint);
    std::vector<uint8_t> wire;
    for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~0"), paint}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(n.tx == wire && n.queued() == 0 && std::get<0>(n.state()) == 1,
          "correct PIN transition retires admitted unsent clear");
  }
  {
    QueuePanel n;
    auto card = n.create_page<UnlockCard>("vault", "Vault", 10);
    card->set_pin("1234");
    for (int i = 0; i < 32; ++i) n.send_display_command("filler");
    n.event("event,buttonPress2,navigate.vault,cardUnlock-unlock,9999");
    for (int i = 0; i < 35; ++i) { host_millis += 100; n.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    std::string paint; card->render(paint);
    auto frame = Panel::encode(paint); wire.insert(wire.end(), frame.begin(), frame.end());
    check(n.tx == wire && n.queued() == 0, "wrong PIN clear retries exactly once after saturation");
  }
  {
    QueuePanel n;
    auto card = n.create_page<UnlockCard>("vault", "Vault", 10);
    card->set_pin("1234");
    n.event("event,buttonPress2,navigate.vault,cardUnlock-unlock,9999");
    n.event("event,buttonPress2,navigate.vault,cardUnlock-unlock,9999");
    n.run_timeout();
    for (int i = 0; i < 4; ++i) { host_millis += 100; n.loop(); }
    std::string paint; card->render(paint);
    check(n.tx == Panel::encode(paint) && n.queued() == 0, "repeated wrong PIN has at most one unsent clear");
  }
  {
    QueuePanel n;
    auto card = n.create_page<UnlockCard>("vault", "Vault", 10); card->set_pin("1234");
    auto other = n.create_page<EntitiesCard>("other", "Other", 0);
    for (int i = 0; i < 32; ++i) n.send_display_command("filler");
    n.event("event,buttonPress2,navigate.vault,cardUnlock-unlock,9999");
    for (int i = 0; i < 3; ++i) n.drain_one();
    n.go("other");
    for (int i = 0; i < 40; ++i) { host_millis += 100; n.loop(); }
    n.go("vault");
    for (int i = 0; i < 5; ++i) { host_millis += 100; n.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    std::string other_paint, vault_paint; other->render(other_paint); card->render(vault_paint);
    for (const auto &s : {std::string("pageType~cardEntities"), std::string("timeout~0"), other_paint,
                          std::string("pageType~cardAlarm"), std::string("timeout~10"), vault_paint}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(n.tx == wire && n.queued() == 0, "accepted departure retires rejected clear across reentry");
  }
  {
    QueuePanel n;
    n.create_page<EntitiesCard>("origin");
    n.create_page<Screensaver>("screen");
    n.bookmark(render_page_option::screensaver_page, 1);
    for (int i = 0; i < 32; ++i) n.send_display_command("filler");
    n.event("event,startup,433,eu");
    n.set_display_dim(25, 75);
    for (int i = 0; i < 40; ++i) { host_millis += 100; n.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"dimmode~25~75~6371~~0", "pageType~screensaver", "timeout~20", "weatherUpdate"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(n.tx == wire && n.queued() == 0, "new dim supersedes rejected startup restore");
  }
  {
    QueuePanel n;
    n.set_display_dim(20, 80);
    n.send_display_command("between");
    n.set_display_dim(30, 70);
    for (int i = 0; i < 4; ++i) { host_millis += 100; n.loop(); }
    auto wire = Panel::encode("between");
    auto frame = Panel::encode("dimmode~30~70~6371~~0"); wire.insert(wire.end(), frame.begin(), frame.end());
    check(n.tx == wire && n.queued() == 0, "new dim supersedes admitted unsent dim without reordering other frames");
  }
  {
    QueuePanel n;
    for (int i = 0; i < 32; ++i) n.send_display_command("filler");
    n.set_display_dim(20, 80);
    n.set_display_dim(30, 70);
    for (int i = 0; i < 35; ++i) { host_millis += 100; n.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    auto f = Panel::encode("dimmode~30~70~6371~~0"); wire.insert(wire.end(), f.begin(), f.end());
    check(n.tx == wire && n.queued() == 0, "rejected updates retry only latest dim");
  }
  {
    QueuePanel n;
    for (int i = 0; i < 32; ++i) n.send_display_command("filler");
    n.set_display_dim(20, 80);
    for (int i = 0; i < 35; ++i) { host_millis += 100; n.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    auto f = Panel::encode("dimmode~20~80~6371~~0"); wire.insert(wire.end(), f.begin(), f.end());
    check(n.tx == wire && n.queued() == 0, "rejected dim retries once after queue drains");
  }
  {
    QueuePanel n;
    n.create_page<Screensaver>("screen");
    for (int i = 0; i < 32; ++i) n.send_display_command("filler");
    n.notify_on_screensaver("rejected", "message", 100);
    check(n.timeouts.empty(), "rejected notification does not arm dismissal");
    for (int i = 0; i < 32; ++i) { host_millis += 100; n.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    check(n.tx == wire && n.queued() == 0, "rejected notification emits only existing frames");
  }
  {
    QueuePanel n;
    auto screen = n.create_page<Screensaver>("screen");
    n.notify_on_screensaver("old", "message", 100);
    for (int i = 0; i < 31; ++i) n.send_display_command("filler");
    auto fire = [&]() { auto it = n.timeouts.begin(); if (it != n.timeouts.end()) { auto fn = it->second; n.timeouts.erase(it); fn(); } };
    fire();
    check(n.queued() == 32, "full queue defers dismissal");
    for (int i = 0; i < 3; ++i) { host_millis += 100; n.loop(); }
    fire();
    std::string paint; screen->render(paint);
    for (int i = 0; i < 35; ++i) { host_millis += 100; n.loop(); }
    std::vector<uint8_t> wire;
    for (const std::string &s : {std::string("notify~old~message")}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    for (int i = 0; i < 31; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string &s : {std::string("pageType~screensaver"), std::string("timeout~20"), paint}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(n.tx == wire && n.queued() == 0, "deferred dismissal emits ordered framed redraw");
  }
  {
    QueuePanel n;
    auto screen = n.create_page<Screensaver>("screen");
    n.create_page<EntitiesCard>("other", "Other", 0);
    n.notify_on_screensaver("bounded", "message", 100);
    for (int i = 0; i < 31; ++i) n.send_display_command("filler");
    n.notify_on_screensaver("rejected", "message", 0);
    n.go("other");
    check(std::get<0>(n.state()) == 0, "rejected page transition leaves screensaver active");
    for (int i = 0; i < 40; ++i) {
      auto it = n.timeouts.begin();
      if (it != n.timeouts.end()) { auto fn = it->second; n.timeouts.erase(it); fn(); }
      host_millis += 100;
    }
    check(n.queued() == 32, "long saturation and rejected replacement preserve bounded queue");
    for (int i = 0; i < 40; ++i) { host_millis += 100; n.loop(); }
    std::vector<uint8_t> expected = Panel::encode("notify~bounded~message");
    for (int i = 0; i < 31; ++i) { auto f = Panel::encode("filler"); expected.insert(expected.end(), f.begin(), f.end()); }
    std::string paint; screen->render(paint);
    for (const std::string &s : {std::string("pageType~screensaver"), std::string("timeout~20"), paint}) { auto f = Panel::encode(s); expected.insert(expected.end(), f.begin(), f.end()); }
    check(n.tx == expected && n.queued() == 0, "long saturation and rejected replacement yield exactly one framed dismissal");
  }
  {
    QueuePanel n;
    n.create_page<Screensaver>("screen");
    n.create_page<EntitiesCard>("other", "Other", 0);
    n.notify_on_screensaver("old", "message", 100);
    auto stale = n.timeouts.begin()->second;
    n.notify_on_screensaver("new", "message", 0);
    stale();
    for (int i = 0; i < 3; ++i) { host_millis += 100; n.loop(); }
    auto a = Panel::encode("notify~old~message"); auto b = Panel::encode("notify~new~message");
    a.insert(a.end(), b.begin(), b.end());
    check(n.tx == a && n.queued() == 0, "stale dismissal cannot redraw newer notification");
    n.notify_on_screensaver("exit", "message", 100);
    auto exit_timer = n.timeouts.begin()->second;
    n.go("other");
    auto before = n.queued_payloads();
    exit_timer();
    check(n.queued_payloads() == before, "dismissal after page exit queues no redraw");
    for (int i = 0; i < 8; ++i) { host_millis += 100; n.loop(); }
    std::vector<uint8_t> expected = a;
    for (auto &s : before) { auto f = Panel::encode(s); expected.insert(expected.end(), f.begin(), f.end()); }
    check(n.tx == expected, "page exit emits only queued framed commands");
  }
  {
    QueuePanel n;
    auto screen = n.create_page<Screensaver>("screen");
    auto other = n.create_page<EntitiesCard>("other", "Other", 0);
    n.notify_on_screensaver("old", "message", 100);
    auto stale = n.timeouts.begin()->second;
    n.go("other");
    n.go("screen");
    n.notify_on_screensaver("new", "message", 0);
    stale();
    for (int i = 0; i < 15; ++i) { host_millis += 100; n.loop(); }
    std::string screen_paint, other_paint; screen->render(screen_paint); other->render(other_paint);
    std::vector<uint8_t> wire;
    for (const std::string &s : {std::string("notify~old~message"), std::string("pageType~cardEntities"),
         std::string("timeout~0"), other_paint, std::string("pageType~screensaver"),
         std::string("timeout~20"), screen_paint, std::string("notify~new~message")}) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(n.tx == wire && n.queued() == 0, "stale callback after exit and reentry cannot dismiss new notification");
  }
  {
    QueuePanel clock_panel;
    esphome::time::RealTimeClock clock;
    clock.current = ESPTime::from_epoch_utc(1735732800); // 2025-01-01 12:00 UTC
    clock_panel.clock_setup(clock);
    for (int i = 0; i < 32; ++i) clock_panel.send_display_command("filler");
    clock.sync();
    check(clock_panel.queued() == 32, "full queue rejects clock sync");
    host_millis += 100; clock_panel.loop();
    clock_panel.tick();
    auto queued = clock_panel.queued_payloads();
    check(queued.size() == 32 && queued.back() == "date~Wednesday, 01. January 2025", "date retries after first slot drains");
    host_millis += 100; clock_panel.loop();
    clock_panel.tick();
    queued = clock_panel.queued_payloads();
    check(queued.size() == 32 && queued.back() == "time~12:00", "time retries after partial date admission");
    for (int i = 0; i < 32; ++i) { host_millis += 100; clock_panel.loop(); clock_panel.tick(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"date~Wednesday, 01. January 2025", "time~12:00"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(clock_panel.tx == wire, "clock retry sends exactly one date and time in order");
  }
  {
    QueuePanel latest;
    esphome::time::RealTimeClock clock;
    clock.current = ESPTime::from_epoch_utc(1735732800);
    latest.clock_setup(clock);
    for (int i = 0; i < 32; ++i) latest.send_display_command("filler");
    {
      std::string date_format = "%Y-%m-%d";
      std::string time_format = "%-I:%M?%p";
      latest.update_datetime(datetime_mode::both, date_format.c_str(), time_format.c_str());
      std::fill(date_format.begin(), date_format.end(), 'x');
      std::fill(time_format.begin(), time_format.end(), 'x');
    }
    clock.current = ESPTime::from_epoch_utc(1735732860);
    host_millis += 100; latest.loop(); latest.tick();
    host_millis += 100; latest.loop(); latest.tick();
    for (int i = 0; i < 32; ++i) { host_millis += 100; latest.loop(); latest.tick(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"date~2025-01-01", "time~12:01?PM"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(latest.tx == wire, "public formats retry latest time without stale or duplicate frames");
  }
  {
    QueuePanel superseded;
    esphome::time::RealTimeClock clock;
    clock.current = ESPTime::from_epoch_utc(1735732800);
    superseded.clock_setup(clock);
    for (int i = 0; i < 32; ++i) superseded.send_display_command("filler");
    {
      std::string date_format = "%Y-%m-%d";
      std::string time_format = "%H:%M custom";
      superseded.update_datetime(datetime_mode::both, date_format.c_str(), time_format.c_str());
    }
    clock.current = ESPTime::from_epoch_utc(1735732860);
    clock.sync();
    for (int i = 0; i < 36; ++i) { host_millis += 100; superseded.loop(); superseded.interval(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"date~Wednesday, 01. January 2025", "time~12:01"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(superseded.tx == wire && superseded.queued() == 0,
          "sync supersedes rejected scoped custom formats");
  }
  {
    QueuePanel invalid_startup;
    esphome::time::RealTimeClock clock;
    invalid_startup.clock_setup(clock);
    invalid_startup.interval();
    check(invalid_startup.queued() == 0 && invalid_startup.tx.empty(), "invalid RTC interval before startup queues nothing");
    invalid_startup.create_page<EntitiesCard>("p");
    invalid_startup.create_page<Screensaver>("screen");
    invalid_startup.bookmark(render_page_option::screensaver_page, 1);
    for (int i = 0; i < 32; ++i) invalid_startup.send_display_command("filler");
    invalid_startup.event("event,startup,433,eu");
    for (int i = 0; i < 40; ++i) { host_millis += 100; invalid_startup.loop(); invalid_startup.interval(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"date~Thursday, 01. January 1970", "time~00:00", "dimmode~50~100~6371~~0", "pageType~screensaver", "timeout~20", "weatherUpdate"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(invalid_startup.tx == wire && invalid_startup.queued() == 0,
          "invalid RTC retries startup fallback once without periodic traffic");
  }
  {
    QueuePanel startup_clock;
    esphome::time::RealTimeClock clock;
    clock.current = ESPTime::from_epoch_utc(1735732800);
    startup_clock.clock_setup(clock);
    startup_clock.create_page<EntitiesCard>("p");
    startup_clock.create_page<Screensaver>("screen");
    startup_clock.bookmark(render_page_option::screensaver_page, 1);
    for (int i = 0; i < 32; ++i) startup_clock.send_display_command("filler");
    startup_clock.event("event,startup,433,eu");
    host_millis += 100; startup_clock.loop(); startup_clock.tick();
    clock.current = ESPTime::from_epoch_utc(1735732860);
    host_millis += 100; startup_clock.loop();
    clock.sync();
    for (int i = 0; i < 34; ++i) { host_millis += 100; startup_clock.loop(); startup_clock.tick(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("filler"); wire.insert(wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"date~Wednesday, 01. January 2025", "date~Wednesday, 01. January 2025", "time~12:01", "dimmode~50~100~6371~~0"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(startup_clock.tx == wire, "startup rejection and subsequent sync supersede pending time");
  }
  QueuePanel p;
  for (int i = 0; i < 32; ++i) check(p.send_display_command("required" + std::to_string(i)), "required admission");
  check(!p.send_display_command("required32"), "required overflow reports failure");
  check(p.queued() == 32, "33rd required frame does not overflow queue");
  host_millis = 0;
  p.loop();
  check(p.tx.empty(), "cooldown prevents immediate transmission");
  for (int i = 0; i < 32; ++i) {
    host_millis += 100;
    p.loop();
  }
  std::vector<uint8_t> expected;
  for (int i = 0; i < 32; ++i) {
    auto frame = Panel::encode("required" + std::to_string(i));
    expected.insert(expected.end(), frame.begin(), frame.end());
  }
  check(p.tx == expected, "admitted required frames drain FIFO with original framing");
  QueuePanel q;
  for (int i = 0; i < 31; ++i) q.send_display_command("required" + std::to_string(i));
  q.send_display_command("entityUpd~first-paint");
  q.send_display_command("statusUpdate~refresh");
  for (int i = 0; i < 32; ++i) { host_millis += 100; q.loop(); }
  auto first_paint = Panel::encode("entityUpd~first-paint");
  check(std::search(q.tx.begin(), q.tx.end(), first_paint.begin(), first_paint.end()) != q.tx.end(),
        "required first paint is not evicted based on its wire prefix");
  QueuePanel r;
  check(r.optional("statusUpdate~old"), "status refresh admitted");
  for (int i = 0; i < 31; ++i) r.send_display_command("required" + std::to_string(i));
  check(!r.optional("weatherUpdate~new"), "optional refresh rejected when full");
  check(r.send_display_command("entityUpdateDetail~alarm"), "required alarm content evicts optional refresh");
  for (int i = 0; i < 32; ++i) { host_millis += 100; r.loop(); }
  auto alarm = Panel::encode("entityUpdateDetail~alarm");
  check(std::search(r.tx.begin(), r.tx.end(), alarm.begin(), alarm.end()) != r.tx.end(), "alarm content drains");
  QueuePanel s;
  s.optional("statusUpdate~keep");
  for (int i = 0; i < 31; ++i) s.send_display_command("required" + std::to_string(i));
  s.optional("weatherUpdate~drop");
  for (int i = 0; i < 32; ++i) { host_millis += 100; s.loop(); }
  auto status = Panel::encode("statusUpdate~keep");
  check(std::search(s.tx.begin(), s.tx.end(), status.begin(), status.end()) != s.tx.end(), "optional weather cannot evict status");
  QueuePanel page;
  page.create_page<EntitiesCard>("origin", "Origin", 0);
  page.create_page<EntitiesCard>("dest", "Destination", 120);
  page.set_marker();
  auto before = page.state();
  for (int i = 0; i < 30; ++i) page.send_display_command("old" + std::to_string(i));
  page.go("dest");
  check(page.state() == before, "one-slot-short page transition leaves state unchanged");
  check(page.queued() == 30, "rejected page transition does not enqueue a partial batch");
  QueuePanel exact;
  exact.create_page<EntitiesCard>("origin", "Origin", 0);
  auto dest = exact.create_page<EntitiesCard>("dest", "Destination", 120);
  exact.set_marker();
  for (int i = 0; i < 29; ++i) exact.send_display_command("old" + std::to_string(i));
  exact.go("dest");
  std::string paint;
  dest->render(paint);
  auto values = exact.queued_payloads();
  check(values.size() == 32 && values[29] == "pageType~cardEntities" && values[30] == "timeout~0" && values[31] == paint,
        "exact fit admits page sequence in wire order");
  check(std::get<0>(exact.state()) == 1 && std::get<1>(exact.state()).empty() && std::get<3>(exact.state()) == 120000,
        "exact fit commits page, popup and sleep state");
  QueuePanel victims;
  victims.create_page<EntitiesCard>("origin", "Origin", 0);
  victims.create_page<EntitiesCard>("dest", "Destination", 10);
  victims.set_marker();
  for (int i = 0; i < 30; ++i) victims.send_display_command("keep" + std::to_string(i));
  victims.optional("optional-one");
  victims.optional("optional-two");
  auto prior = victims.queued_payloads();
  auto old_state = victims.state();
  victims.go("dest");
  check(victims.queued_payloads() == prior && victims.state() == old_state, "too few optional victims leaves queue and state unchanged");
  QueuePanel retained;
  retained.create_page<EntitiesCard>("origin", "Origin", 0);
  retained.create_page<EntitiesCard>("dest", "Destination", 10);
  retained.optional("remove-a");
  retained.send_display_command("keep-a");
  retained.optional("remove-b");
  for (int i = 0; i < 28; ++i) retained.send_display_command("keep" + std::to_string(i));
  retained.go("dest");
  values = retained.queued_payloads();
  check(values.size() == 32 && values[0] == "keep-a" && values[1] == "keep0" && values[29] == "pageType~cardEntities", "victims removed without reordering retained frames");
  QueuePanel screen;
  screen.create_page<EntitiesCard>("origin", "Origin", 0);
  auto saver = screen.create_page<Screensaver>("screen");
  auto sensor = std::make_shared<Entity>("sensor.status");
  saver->set_icon_left(std::make_shared<StatusIconItem>("status", sensor));
  screen.bookmark(render_page_option::screensaver_page, 1);
  for (int i = 0; i < 28; ++i) screen.send_display_command("old" + std::to_string(i));
  screen.go(render_page_option::screensaver_page);
  values = screen.queued_payloads();
  check(values.size() == 32 && values[28] == "pageType~screensaver" && values[30] == "weatherUpdate" && values[31].find("statusUpdate~") == 0,
        "screensaver status joins required batch");
  std::vector<uint8_t> wire;
  for (const auto &value : values) { auto frame = Panel::encode(value); wire.insert(wire.end(), frame.begin(), frame.end()); }
  for (int i = 0; i < 32; ++i) { host_millis += 100; screen.loop(); }
  check(screen.tx == wire, "screensaver batch drains with retained FIFO and UART framing");
  QueuePanel routes;
  routes.create_page<EntitiesCard>("origin", "Origin", 0);
  auto hidden = routes.create_page<EntitiesCard>("hidden", "Hidden", 0);
  hidden->set_hidden(true);
  routes.create_page<EntitiesCard>("third", "Third", 0);
  routes.bookmark(render_page_option::default_page, 0);
  routes.go(render_page_option::next);
  check(std::get<0>(routes.state()) == 2, "next skips hidden destination");
  routes.go(render_page_option::prev);
  check(std::get<0>(routes.state()) == 0, "previous skips hidden destination");
  routes.go("hidden");
  check(std::get<0>(routes.state()) == 1, "UUID navigation admits hidden destination");
  routes.go(render_page_option::default_page);
  check(std::get<0>(routes.state()) == 0, "default destination is admitted");
  auto size_before_redraw = routes.queued();
  routes.redraw();
  check(routes.queued() == size_before_redraw + 3, "redraw admits a complete page batch");
  QueuePanel screen_reject;
  screen_reject.create_page<EntitiesCard>("origin", "Origin", 0);
  auto full_saver = screen_reject.create_page<Screensaver>("screen");
  full_saver->set_icon_left(std::make_shared<StatusIconItem>("status", sensor));
  screen_reject.bookmark(render_page_option::screensaver_page, 1);
  screen_reject.set_marker();
  for (int i = 0; i < 29; ++i) screen_reject.send_display_command("old" + std::to_string(i));
  auto screen_before = screen_reject.state();
  auto screen_queue = screen_reject.queued_payloads();
  screen_reject.go(render_page_option::screensaver_page);
  check(screen_reject.state() == screen_before && screen_reject.queued_payloads() == screen_queue, "screensaver status requires fourth slot before state commit");
  QueuePanel redraw_reject;
  redraw_reject.create_page<EntitiesCard>("origin", "Origin", 0);
  redraw_reject.set_marker();
  for (int i = 0; i < 30; ++i) redraw_reject.send_display_command("old" + std::to_string(i));
  auto redraw_state = redraw_reject.state();
  auto redraw_queue = redraw_reject.queued_payloads();
  redraw_reject.redraw();
  check(redraw_reject.state() == redraw_state && redraw_reject.queued_payloads() == redraw_queue, "rejected redraw preserves state and queue");
  QueuePanel startup;
  startup.create_page<EntitiesCard>("origin", "Origin", 0);
  startup.create_page<Screensaver>("screen");
  startup.bookmark(render_page_option::screensaver_page, 1);
  startup.set_marker();
  for (int i = 0; i < 32; ++i) startup.send_display_command("old" + std::to_string(i));
  auto startup_state = startup.state();
  auto startup_queue = startup.queued_payloads();
  startup.event("event,startup,433,eu");
  check(startup.state() == startup_state && startup.queued_payloads() == startup_queue, "rejected startup preserves state and required queue; dim separately rejected");
  host_millis += 100;
  startup.loop();
  check(!startup.force() && startup.queued() == 31, "rejected startup does not schedule old popup refresh");
  for (int i = 0; i < 40; ++i) { host_millis += 100; startup.loop(); }
  std::vector<uint8_t> startup_wire;
  for (const auto &s : startup_queue) { auto f = Panel::encode(s); startup_wire.insert(startup_wire.end(), f.begin(), f.end()); }
  for (const std::string s : {"dimmode~50~100~6371~~0", "pageType~screensaver", "timeout~20", "weatherUpdate"}) { auto f = Panel::encode(s); startup_wire.insert(startup_wire.end(), f.begin(), f.end()); }
  check(startup.tx == startup_wire && startup.queued() == 0, "saturated startup retries one complete screensaver batch in FIFO order");
  for (bool accept : {false, true}) {
    QueuePanel p;
    p.create_page<EntitiesCard>("origin", "Origin", 0);
    auto next = p.create_page<EntitiesCard>("next", "Next", 0);
    p.create_page<Screensaver>("screen")->set_sleep_timeout(0);
    p.bookmark(render_page_option::screensaver_page, 2);
    for (int i = 0; i < 32; ++i) p.send_display_command("old" + std::to_string(i));
    p.event("event,sleepReached,cardGrid");
    if (accept) for (int i = 0; i < 3; ++i) p.drain_one();
    p.go("next");
    for (int i = 0; i < 40; ++i) { host_millis += 100; p.loop(); }
    std::vector<uint8_t> wire;
    for (int i = 0; i < 32; ++i) { auto f = Panel::encode("old" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    std::string paint; next->render(paint);
    for (const auto &s : (accept ? std::vector<std::string>{"pageType~cardEntities", "timeout~0", paint} :
                                  std::vector<std::string>{"pageType~screensaver", "timeout~0", "weatherUpdate"})) {
      auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end());
    }
    check(p.tx == wire && p.queued() == 0, accept ? "accepted navigation supersedes lifecycle retry" : "rejected navigation preserves lifecycle retry");
  }
  for (const auto &scenario : {std::make_pair("select.test", "mode-select"), std::make_pair("input_select.test", "mode-input_select"), std::make_pair("media_player.test", "mode-media_player")}) {
    QueuePanel p;
    auto entity = p.create_entity(scenario.first);
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("choice", entity));
    const char *attr = std::string(scenario.first).find("media_player") == 0 ? "source_list" : "options";
    p.on_entity_attribute_update_(scenario.first, attr, "['Old','Other']");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    p.drain_one(); p.drain_one();
    const std::string tap = std::string("event,buttonPress2,uuid.choice,") + scenario.second + ",";
    calls.clear(); p.event(tap + "0"); p.event(tap + "1");
    while (p.queued() < 32) p.send_display_command("fill");
    p.on_entity_attribute_update_(scenario.first, attr, "['New','Changed']");
    calls.clear(); p.run_timeout(); p.event(tap + "0");
    check(calls.empty(), "changed indexed picker ignores stale and deferred taps at saturation");
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    p.event(tap + "0"); check(calls.empty(), "rejected opening cannot rearm indexed picker");
    for (int i = 0; i < 32; ++i) p.drain_one();
    p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    p.event(tap + "0"); check(calls.empty(), "queued opening cannot rearm indexed picker before UART");
    p.on_entity_attribute_update_(scenario.first, attr, "['Newest','Changed']");
    p.drain_one(); p.event(tap + "0");
    check(calls.empty(), "obsolete queued opening cannot rearm indexed picker");
    p.drain_one();
    auto light = p.create_entity("light.other");
    p.page_mgr_.current_page()->add_item(std::make_shared<EntitiesCardEntityItem>("other", light));
    p.event("event,pageOpenDetail,popupLight,uuid.other");
    p.drain_one(); p.drain_one(); p.event(tap + "0");
    check(calls.empty(), "another popup cannot rearm indexed picker");
    p.event("event,buttonPress2,uuid.other,brightnessSlider,42");
    check(calls.size() == 1, "unrelated action still dispatches with indexed picker invalid");
    calls.clear(); p.event("event,pageOpenDetail,popupInSel,uuid.choice");
    p.drain_one(); p.event(tap + "0");
    check(calls.size() == 1, "transmitted fresh opening rearms indexed picker");
  }
  for (bool transition : {false, true}) {
    QueuePanel p;
    auto a = p.create_entity("select.a");
    auto b = p.create_entity("select.b");
    auto page = p.create_page<EntitiesCard>("p");
    page->add_item(std::make_shared<EntitiesCardEntityItem>("a", a));
    page->add_item(std::make_shared<EntitiesCardEntityItem>("b", b));
    p.create_page<EntitiesCard>("next");
    p.on_entity_attribute_update_("select.a", "options", "['One','Two']");
    p.on_entity_attribute_update_("select.b", "options", "['Bee','Other']");
    p.event("event,pageOpenDetail,popupInSel,uuid.a"); p.drain_one(); p.drain_one();
    calls.clear();
    p.event("event,buttonPress2,uuid.a,mode-select,0");
    p.event("event,buttonPress2,uuid.a,mode-select,1");
    check(p.timeouts.count("btnpr") == 1, "submitted A has pending repeat");
    if (transition) p.go("next"); else p.event("event,pageOpenDetail,popupInSel,uuid.b");
    p.on_entity_attribute_update_("select.a", "options", "['Changed','One']");
    check(p.timeouts.count("btnpr") == 0, "A update cancels submitted A repeat despite queued transition");
    calls.clear(); p.event("event,buttonPress2,select.a,mode-select,0");
    check(calls.empty(), "submitted A stale raw tap blocked while transition queued");
    if (!transition) {
      p.on_entity_attribute_update_("select.b", "options", "['NewBee','Other']");
      p.event("event,buttonPress2,uuid.a,mode-select,0");
      check(calls.empty(), "B update does not unblock A");
      p.drain_one(); p.drain_one();
      p.event("event,buttonPress2,uuid.b,mode-select,0");
      check(calls.empty(), "B opening queued before list change remains invalid");
      p.event("event,pageOpenDetail,popupInSel,uuid.b"); p.drain_one();
      p.event("event,buttonPress2,uuid.b,mode-select,0");
      check(calls.size() == 1 && calls[0].action == "select.select_option" && calls[0].data.at("option") == "NewBee", "fresh B UART opening dispatches exact value");
    }
  }
  {
    QueuePanel p;
    auto entity = p.create_entity("select.raw");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("raw", entity));
    p.on_entity_attribute_update_("select.raw", "options", "['First','Second']");
    calls.clear();
    p.event("event,buttonPress2,select.raw,mode-select,0");
    check(calls.size() == 1 && calls[0].data.at("option") == "First", "raw indexed input works before any submission");
    p.event("event,pageOpenDetail,popupInSel,uuid.raw"); p.drain_one(); p.drain_one();
    p.redraw(); p.drain_one(); p.drain_one(); p.drain_one();
    calls.clear(); p.event("event,buttonPress2,select.raw,mode-select,1");
    check(calls.empty(), "raw indexed tap rejected after page transition submitted");
    p.event("event,pageOpenDetail,popupInSel,uuid.raw"); p.drain_one();
    p.event("event,buttonPress2,select.raw,mode-select,1");
    check(calls.size() == 1 && calls[0].action == "select.select_option" &&
          calls[0].data == Data{{"entity_id", "select.raw"}, {"option", "Second"}},
          "fresh submitted picker dispatches raw indexed action and value");
    auto media = p.create_entity("media_player.direct");
    (void) media;
    calls.clear(); p.event("event,buttonPress2,media_player.direct,speaker-sel,Radio");
    check(calls.size() == 1 && calls[0].action == "media_player.select_source" &&
          calls[0].data.at("source") == "Radio", "direct media source remains independent");
  }
  QueuePanel picker;
  auto light = picker.create_entity("light.test");
  picker.create_page<EntitiesCard>("lights", "Lights", 0)->add_item(std::make_shared<EntitiesCardEntityItem>("light", light));
  picker.on_entity_attribute_update_("light.test", "effect_list", "['Old','Other']");
  picker.event("event,pageOpenDetail,popupInSel,uuid.light");
  picker.drain_one(); picker.drain_one();
  calls.clear();
  picker.event("event,buttonPress2,uuid.light,mode-light,0");
  picker.event("event,buttonPress2,uuid.light,mode-light,1");
  check(picker.timeouts.count("btnpr") == 1, "effect repeat queued before list change");
  while (picker.queued() < 32) picker.send_display_command("filler");
  auto picker_state = picker.state();
  picker.on_entity_attribute_update_("light.test", "effect_list", "['New','Changed']");
  check(std::get<0>(picker.state()) == std::get<0>(picker_state) && std::get<1>(picker.state()) == std::get<1>(picker_state) && std::get<2>(picker.state()) == std::get<2>(picker_state) && picker.invalid() && picker.timeouts.count("btnpr") == 0, "rejected picker close retains ownership and cancels effect repeat");
  calls.clear();
  picker.event("event,buttonPress2,uuid.light,mode-light,0");
  picker.run_timeout();
  check(calls.empty(), "stale effect tap cannot dispatch after rejected close");
  picker.event("event,buttonPress2,uuid.light,brightnessSlider,42");
  check(calls.size() == 1 && calls.front().data.count("brightness") == 1, "unrelated brightness action still dispatches");
  while (picker.queued() < 32) picker.send_display_command("filler");
  picker.event("event,pageOpenDetail,popupInSel,uuid.light");
  calls.clear();
  picker.event("event,buttonPress2,uuid.light,mode-light,0");
  check(calls.empty(), "rejected fresh opening does not rearm picker");
  picker.refresh();
  host_millis += 100;
  picker.loop();
  calls.clear();
  picker.event("event,buttonPress2,uuid.light,mode-light,0");
  check(calls.empty(), "ordinary refresh does not rearm stale picker");
  for (int i = 0; i < 32; ++i) { host_millis += 100; picker.loop(); }
  while (picker.queued()) picker.drain_one();
  picker.event("event,pageOpenDetail,popupInSel,uuid.light");
  picker.drain_one(); picker.drain_one();
  calls.clear();
  picker.event("event,buttonPress2,uuid.light,mode-light,0");
  check(calls.size() == 1 && calls.front().data.at("effect") == "New", "fresh picker opening permits new effect selection");
  for (int slots : {1, 2}) {
    QueuePanel detail;
    auto entity = detail.create_entity("light.test");
    detail.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("light", entity));
    detail.set_marker();
    for (int i = 0; i < 32 - slots; ++i) detail.send_display_command("old" + std::to_string(i));
    auto before_state = detail.state(); auto before_queue = detail.queued_payloads();
    detail.event("event,pageOpenDetail,popupLight,uuid.light");
    auto out = detail.queued_payloads();
    if (slots == 1) check(out == before_queue && detail.state() == before_state, "UUID popup rejects atomically one slot short");
    else check(out.size() == 32 && out[30].find("entityUpdateDetail~") == 0 && out[31] == "timeout~10" && std::get<1>(detail.state()) == "light" && !detail.invalid() && std::get<3>(detail.state()) == 0 && !std::get<5>(detail.state()), "UUID popup exact fit preserves wire order and commits ownership");
    QueuePanel timer;
    auto e = timer.create_entity("timer.test"); e->set_state("idle"); e->set_attribute(ha_attr_type::duration, "1:02:03");
    timer.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("timer", e));
    timer.set_marker();
    for (int i = 0; i < 32 - slots; ++i) timer.send_display_command("old" + std::to_string(i));
    before_state = timer.state(); before_queue = timer.queued_payloads();
    timer.event("event,pageOpenDetail,popupTimer,uuid.timer"); out = timer.queued_payloads();
    if (slots == 1) check(out == before_queue && timer.state() == before_state, "timer rejects atomically one slot short");
    else check(out.size() == 32 && out[30] == "timeout~30" && out[31].find("entityUpdateDetail~") == 0 && std::get<1>(timer.state()) == "timer" && !timer.invalid() && std::get<3>(timer.state()) == 0 && !std::get<5>(timer.state()), "timer exact fit preserves wire order and commits ownership");
    QueuePanel thermo;
    auto climate = thermo.create_entity("climate.test"); thermo.create_page<ThermoCard>("p", climate);
    thermo.set_marker();
    for (int i = 0; i < 32 - slots; ++i) thermo.send_display_command("old" + std::to_string(i));
    before_state = thermo.state(); before_queue = thermo.queued_payloads();
    thermo.event("event,pageOpenDetail,popupThermo,climate.test"); out = thermo.queued_payloads();
    if (slots == 1) check(out == before_queue && thermo.state() == before_state, "thermo rejects atomically one slot short");
    else check(out.size() == 32 && out[30].find("entityUpdateDetail~") == 0 && out[31] == "timeout~10" && std::get<1>(thermo.state()).empty() && !std::get<2>(thermo.state()) && std::get<3>(thermo.state()) == 0 && !std::get<5>(thermo.state()), "thermo exact fit preserves wire order and commits ownership");
    QueuePanel alarm; alarm.set_marker();
    for (int i = 0; i < 32 - slots; ++i) alarm.send_display_command("old" + std::to_string(i));
    before_state = alarm.state(); before_queue = alarm.queued_payloads(); alarm.notify(); out = alarm.queued_payloads();
    if (slots == 1) check(out == before_queue && alarm.state() == before_state, "alarm notification rejects atomically one slot short");
    else check(out.size() == 32 && out[30] == "pageType~popupNotify" && out[31].find("entityUpdateDetail~") == 0 && alarm.state() == before_state, "alarm notification exact fit preserves wire order");
    if (slots == 2) {
      for (QueuePanel *panel : {&detail, &timer, &thermo, &alarm}) {
        auto payloads = panel->queued_payloads();
        std::vector<uint8_t> wire;
        for (const auto &payload : payloads) { auto frame = Panel::encode(payload); wire.insert(wire.end(), frame.begin(), frame.end()); }
        for (int i = 0; i < 32; ++i) { host_millis += 100; panel->loop(); }
        check(panel->tx == wire, "popup batch drains in FIFO order with framed UART");
      }
    }
  }
  QueuePanel invalid_timer;
  auto bad_timer = invalid_timer.create_entity("timer.test"); bad_timer->set_state("idle"); bad_timer->set_attribute(ha_attr_type::duration, "bad");
  invalid_timer.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("timer", bad_timer));
  invalid_timer.set_marker(); auto invalid_state = invalid_timer.state();
  invalid_timer.event("event,pageOpenDetail,popupTimer,uuid.timer");
  check(invalid_timer.queued() == 0 && invalid_timer.state() == invalid_state, "invalid timer data cannot partially open");
  QueuePanel sleep;
  sleep.create_page<EntitiesCard>("sleep", "Sleep", 0);
  host_millis = 1000;
  sleep.set_display_timeout(70);
  for (int i = 0; i < 31; ++i) sleep.send_display_command("full" + std::to_string(i));
  host_millis += 70000;
  sleep.loop();
  check(!std::get<5>(sleep.state()), "rejected sleep handoff stays uncommitted");
  sleep.loop();
  check(std::get<5>(sleep.state()), "sleep handoff retries after queue drains");
  sleep.send_display_command("fill");
  sleep.event("event,buttonPress2,light.test,onOff,1");
  check(!std::get<5>(sleep.state()), "touch removes the unsent handoff even when the queue is full");
  host_millis += 100; sleep.loop();
  sleep.loop();
  check(!std::get<5>(sleep.state()), "TFT countdown cancellation retries after drain");
  for (int count : {0, 30}) {
    QueuePanel rx;
    rx.create_page<EntitiesCard>("p", "Page", 0);
    rx.create_page<Screensaver>("screen")->set_sleep_timeout(0); rx.bookmark(render_page_option::screensaver_page, 1);
    for (int i = 0; i < count; ++i) rx.send_display_command("old" + std::to_string(i));
    rx.pending_cancel();
    rx.feed(Panel::encode("event,sleepReached,cardGrid"));
    check(!rx.cancel_pending() && !std::get<5>(rx.state()) && std::get<3>(rx.state()) == 0, "sleepReached retires pending sleep independently of admission");
    for (int i = 0; i < 36; ++i) { host_millis += 100; rx.loop(); }
    std::vector<uint8_t> expected_wire;
    for (int i = 0; i < count; ++i) { auto f = Panel::encode("old" + std::to_string(i)); expected_wire.insert(expected_wire.end(), f.begin(), f.end()); }
    for (const std::string s : {"pageType~screensaver", "timeout~0", "weatherUpdate"}) { auto f = Panel::encode(s); expected_wire.insert(expected_wire.end(), f.begin(), f.end()); }
    check(rx.tx == expected_wire, "sleepReached admits exactly one screensaver batch after retained work");
  }
  for (bool sleep_first : {false, true}) {
    QueuePanel mixed; mixed.create_page<EntitiesCard>("p", "Page", 0); mixed.pending_cancel();
    auto touch = Panel::encode("event,buttonPress2,light.test,onOff,1");
    auto reached = Panel::encode("event,sleepReached,cardGrid");
    auto frames = sleep_first ? reached : touch;
    auto &second = sleep_first ? touch : reached;
    frames.insert(frames.end(), second.begin(), second.end()); mixed.feed(frames);
    for (int i = 0; i < 3; ++i) { host_millis += 100; mixed.loop(); }
    check(mixed.tx.empty() && !mixed.cancel_pending() && std::get<3>(mixed.state()) == 0, "same-drain touch and sleep never emits stale cancellation");
  }
  QueuePanel repeated; repeated.create_page<EntitiesCard>("p", "Page", 0); repeated.pending_cancel();
  auto touch = Panel::encode("event,buttonPress2,light.test,onOff,1"); auto touches = touch; touches.insert(touches.end(), touch.begin(), touch.end()); repeated.feed(touches);
  for (int i = 0; i < 3; ++i) { host_millis += 100; repeated.loop(); }
  check(repeated.tx == Panel::encode("timeout~0"), "repeated touches produce exactly one cancellation");
  QueuePanel transition; transition.create_page<EntitiesCard>("p", "Page", 0); transition.create_page<EntitiesCard>("next", "Next", 10); transition.pending_cancel();
  transition.feed(Panel::encode("event,buttonPress2,navNext,button"));
  check(std::get<0>(transition.state()) == 1 && !transition.cancel_pending(), "navigation frame admits transition and retires cancellation");
  for (int i = 0; i < 6; ++i) { host_millis += 100; transition.loop(); }
  std::string next_paint;
  transition.page_mgr_.find_page("next")->render(next_paint);
  std::vector<uint8_t> transition_wire;
  for (const auto &payload : {std::string("pageType~cardEntities"), std::string("timeout~10"), next_paint}) {
    auto frame = Panel::encode(payload); transition_wire.insert(transition_wire.end(), frame.begin(), frame.end());
  }
  check(transition.tx == transition_wire, "admitted page transition emits only its exact batch, without stale cancellation");
  for (int scenario : {0, 1, 2}) {
    QueuePanel queued_sleep;
    queued_sleep.create_page<EntitiesCard>("p", "Page", 0);
    auto next = queued_sleep.create_page<EntitiesCard>("next", "Next", 10);
    queued_sleep.send_display_command("timeout~0");
    queued_sleep.send_display_command("keep");
    queued_sleep.pending_cancel();
    host_millis += 100;
    queued_sleep.feed(Panel::encode("event,buttonPress2,light.test,onOff,1"));
    if (scenario == 2) while (queued_sleep.queued() < 31) queued_sleep.send_display_command("fill");
    const auto before = queued_sleep.queued_payloads();
    queued_sleep.feed(Panel::encode(scenario == 0 ? "event,sleepReached,cardGrid" : "event,buttonPress2,navNext,button"));
    auto after = queued_sleep.queued_payloads();
    if (scenario == 0) check(after == std::vector<std::string>{"keep"}, "sleepReached removes queued cancellation but retains custom timeout already sent");
    if (scenario == 1) check(after.size() == 4 && after[0] == "keep" && after[1] == "pageType~cardEntities" && after[2] == "timeout~10", "admitted page retires queued cancellation");
    if (scenario == 2) check(after == before && std::get<0>(queued_sleep.state()) == 0, "rejected page leaves queued cancellation intact");
    std::vector<std::string> want;
    want.push_back("timeout~0");
    if (scenario == 0) want.push_back("keep");
    if (scenario == 1) { std::string paint; next->render(paint); want.insert(want.end(), {"keep", "pageType~cardEntities", "timeout~10", paint}); }
    if (scenario == 2) want.insert(want.end(), before.begin(), before.end());
    for (int i = 0; i < 35; ++i) { host_millis += 100; queued_sleep.loop(); }
    std::vector<uint8_t> wire;
    for (const auto &value : want) { auto frame = Panel::encode(value); wire.insert(wire.end(), frame.begin(), frame.end()); }
    check(queued_sleep.tx == wire, "two-drain queued cancellation preserves exact retained FIFO wire");
  }
  for (bool full : {false, true}) {
    QueuePanel pending; pending.create_page<EntitiesCard>("p", "Page", 0);
    pending.set_display_timeout(70);
    host_millis += 100; pending.loop();
    pending.send_display_command("ahead");
    host_millis += 70000; pending.loop();
    pending.send_display_command("timeout~1");
    if (full) while (pending.queued() < 32) pending.send_display_command("fill");
    const auto before = pending.queued_payloads();
    check(before.front() == "timeout~1" && before[1] == "timeout~1", "handoff is queued ahead of unrelated timeout");
    pending.feed(Panel::encode("event,buttonPress2,light.test,onOff,1"));
    auto after = pending.queued_payloads();
    check(after.size() == before.size() - 1 && after.front() == "timeout~1", "touch removes only unsent handoff");
    for (int i = 0; i < 35; ++i) { host_millis += 100; pending.loop(); }
    std::vector<uint8_t> wire;
    for (const auto &s : {std::string("timeout~0"), std::string("ahead")}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    for (size_t i = 1; i < before.size(); ++i) { auto f = Panel::encode(before[i]); wire.insert(wire.end(), f.begin(), f.end()); }
    check(pending.tx == wire, "unsent handoff touch preserves exact FIFO wire");
  }
  {
    QueuePanel sent; sent.create_page<EntitiesCard>("p", "Page", 0); sent.set_display_timeout(70);
    host_millis += 100; sent.loop(); host_millis += 70000; sent.loop();
    sent.feed(Panel::encode("event,buttonPress2,light.test,onOff,1"));
    host_millis += 100; sent.loop();
    std::vector<uint8_t> wire;
    for (const std::string s : {"timeout~0", "timeout~1", "timeout~0"}) { auto f = Panel::encode(s); wire.insert(wire.end(), f.begin(), f.end()); }
    check(sent.tx == wire, "transmitted handoff touch sends one cancellation");
  }
  QueuePanel expiry;
  expiry.create_page<EntitiesCard>("p", "Page", 0);
  expiry.send_display_command("ahead"); expiry.send_display_command("timeout~1");
  expiry.set_display_timeout(70);
  host_millis += 70000; expiry.loop();
  expiry.feed(Panel::encode("event,sleepReached,cardGrid"));
  for (int i = 0; i < 5; ++i) { host_millis += 100; expiry.loop(); }
  std::vector<uint8_t> expiry_wire;
  for (const std::string value : {"ahead", "timeout~1", "timeout~0"}) { auto f = Panel::encode(value); expiry_wire.insert(expiry_wire.end(), f.begin(), f.end()); }
  check(expiry.tx == expiry_wire, "sleepReached retires unsent handoff while retaining custom timeout and configured timeout");
  for (bool accept : {false, true}) {
    QueuePanel popup;
    auto light = popup.create_entity("light.test");
    popup.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("light", light));
    popup.send_display_command("timeout~0"); popup.send_display_command("keep"); popup.pending_cancel();
    host_millis += 100; popup.feed(Panel::encode("event,buttonPress2,light.test,onOff,1"));
    if (!accept) while (popup.queued() < 31) popup.send_display_command("fill");
    auto prior = popup.queued_payloads();
    popup.feed(Panel::encode("event,pageOpenDetail,popupLight,uuid.light"));
    auto result = popup.queued_payloads();
    if (accept) check(result.size() == 3 && result[0] == "keep" && result[1].find("entityUpdateDetail~") == 0 && result[2] == "timeout~10", "accepted popup retires only sleep-owned cancellation");
    else check(result == prior, "rejected popup retains sleep-owned cancellation and FIFO");
    std::vector<std::string> expected{"timeout~0"};
    expected.insert(expected.end(), result.begin(), result.end());
    for (int i = 0; i < 35; ++i) { host_millis += 100; popup.loop(); }
    std::vector<uint8_t> wire;
    for (const auto &payload : expected) { auto f = Panel::encode(payload); wire.insert(wire.end(), f.begin(), f.end()); }
    check(popup.tx == wire, "popup transition drains exact retained framed FIFO");
  }

  // Defect A: forced card redraw lost when queue full / evicted
  for (bool eviction : {false, true}) {
    const auto saved_millis = host_millis;
    std::vector<uint8_t> expected_render;
    {
      QueuePanel ref;
      auto light = ref.create_entity("light.card_a");
      light->set_state("off");
      auto page = ref.create_page<EntitiesCard>("p");
      page->add_item(std::make_shared<EntitiesCardEntityItem>("lamp", light));
      ref.go("p");
      while (ref.queued()) ref.drain_one();
      light->set_state("on");
      ref.tx.clear();
      ref.refresh();
      ref.loop();
      while (ref.queued()) ref.drain_one();
      expected_render = ref.tx;
    }
    QueuePanel p;
    auto light = p.create_entity("light.card_a");
    light->set_state("off");
    auto page = p.create_page<EntitiesCard>("p");
    page->add_item(std::make_shared<EntitiesCardEntityItem>("lamp", light));
    p.go("p");
    while (p.queued()) p.drain_one();
    p.tx.clear();
    for (int i = 0; i < 31; ++i) p.send_display_command("fill" + std::to_string(i));
    if (!eviction) p.send_display_command("fill31");
    light->set_state("on");
    p.refresh();
    p.loop();
    if (eviction) {
      p.send_display_command("pad");
      p.send_display_command("evictor");
    }
    bool has_render_early = p.tx.size() >= expected_render.size();
    // drain queue
    for (int i = 0; i < 120; ++i) { host_millis += 100; p.loop(); }
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (int i = 0; i < 31; ++i) { auto f = Panel::encode("fill" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    if (!eviction) { auto f = Panel::encode("fill31"); wire.insert(wire.end(), f.begin(), f.end()); }
    if (eviction) { auto f = Panel::encode("pad"); wire.insert(wire.end(), f.begin(), f.end()); auto g = Panel::encode("evictor"); wire.insert(wire.end(), g.begin(), g.end()); }
    wire.insert(wire.end(), expected_render.begin(), expected_render.end());
    check(!has_render_early || eviction == false, eviction ? "evicted card update not rendered before drain" : "saturated card update not rendered while full");
    check(p.tx == wire, eviction ? "evicted forced card redraw renders once after drain" : "saturated forced card redraw renders once after drain");
    host_millis = saved_millis;
  }

  // Screensaver status-only retry: one free slot (weather admitted, status pending, then status on next slot)
  {
    const auto saved_millis = host_millis;
    QueuePanel p;
    auto e = p.create_entity("sensor.outside");
    auto *scr = static_cast<Screensaver *>(p.create_page<Screensaver>("screen"));
    scr->set_icon_left(std::make_shared<StatusIconItem>("i", e));
    p.bookmark(render_page_option::screensaver_page, 1);
    p.go(render_page_option::screensaver_page);
    while (p.queued()) p.drain_one();
    std::string weather; scr->render(weather);
    std::string status; scr->render_status_update(status);
    p.tx.clear();
    for (int i = 0; i < 31; ++i) p.send_display_command("d" + std::to_string(i));
    p.refresh();
    p.loop();
    check(p.status_retry_pending(), "status-only retry pending after one-free-slot status rejection");
    p.drain_one(); // free one slot
    p.loop();      // retry status only
    check(!p.status_retry_pending(), "status retry clears after status admitted");
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (int i = 0; i < 31; ++i) { auto f = Panel::encode("d" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    { auto f = Panel::encode(weather); wire.insert(wire.end(), f.begin(), f.end()); }
    { auto f = Panel::encode(status); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire, "one free slot admits weather then retries status on next slot");
    host_millis = saved_millis;
  }

  // Full screensaver page batch clears stale status-only retry pending
  {
    const auto saved_millis = host_millis;
    QueuePanel p;
    auto e = p.create_entity("sensor.outside_full");
    auto *scr = static_cast<Screensaver *>(p.create_page<Screensaver>("screen"));
    scr->set_icon_left(std::make_shared<StatusIconItem>("i", e));
    p.bookmark(render_page_option::screensaver_page, 1);
    p.go(render_page_option::screensaver_page);
    while (p.queued()) p.drain_one();
    std::string weather; scr->render(weather);
    std::string status; scr->render_status_update(status);
    p.tx.clear();
    for (int i = 0; i < 31; ++i) p.send_display_command("d" + std::to_string(i));
    p.refresh();
    p.loop();
    check(p.status_retry_pending(), "status-only retry pending before full page batch");
    // drain to make room, then perform a successful full page batch (redraw)
    while (p.queued()) p.drain_one();
    p.tx.clear();
    p.redraw();
    check(!p.status_retry_pending(), "full screensaver page batch clears status-only retry pending");
    // trigger a state change and assert a weatherUpdate is emitted again (not status-only)
    while (p.queued()) p.drain_one();
    p.tx.clear();
    p.refresh();
    p.loop();
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    { auto f = Panel::encode(weather); wire.insert(wire.end(), f.begin(), f.end()); }
    { auto f = Panel::encode(status); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire, "state change after full page batch renders weather then status");
    host_millis = saved_millis;
  }

  // Screensaver weather loss after eviction: evicted optional weather must not be skipped by status-only retry
  for (int site = 0; site < 2; ++site) {
    const auto saved_millis = host_millis;
    QueuePanel p;
    auto e = p.create_entity(site == 0 ? "sensor.outside_evict_buf" : "sensor.outside_evict_batch");
    auto *scr = static_cast<Screensaver *>(p.create_page<Screensaver>("screen"));
    scr->set_icon_left(std::make_shared<StatusIconItem>("i", e));
    p.bookmark(render_page_option::screensaver_page, 1);
    p.go(render_page_option::screensaver_page);
    while (p.queued()) p.drain_one();
    std::string weather; scr->render(weather);
    std::string status; scr->render_status_update(status);
    p.tx.clear();
    for (int i = 0; i < 31; ++i) p.send_display_command("d" + std::to_string(i));
    // Queue weather as optional; status will fail (queue full) and set status_retry_pending.
    p.render_item_update(true);
    check(p.status_retry_pending(), site == 0 ? "eviction(send_buffered_command_) sets status-only retry pending" : "eviction(admit_display_batch_) sets status-only retry pending");
    // Evict the queued optional weather frame with a required frame.
    bool admitted = false;
    if (site == 0) {
      admitted = p.send_display_command("req");
    } else {
      admitted = p.admit_batch({"req"});
    }
    check(admitted, site == 0 ? "required frame evicts optional weather (send_buffered_command_)" : "required batch evicts optional weather (admit_display_batch_)");
    check(!p.status_retry_pending(), site == 0 ? "eviction(send_buffered_command_) clears status-only retry flag" : "eviction(admit_display_batch_) clears status-only retry flag");
    for (int i = 0; i < 80; ++i) { host_millis += 100; p.loop(); }
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (int i = 0; i < 31; ++i) { auto f = Panel::encode("d" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    { auto f = Panel::encode("req"); wire.insert(wire.end(), f.begin(), f.end()); }
    { auto f = Panel::encode(weather); wire.insert(wire.end(), f.begin(), f.end()); }
    { auto f = Panel::encode(status); wire.insert(wire.end(), f.begin(), f.end()); }
    check(p.tx == wire, site == 0 ? "evicted weather is redrawn with status (send_buffered_command_)" : "evicted weather is redrawn with status (admit_display_batch_)");
    host_millis = saved_millis;
  }

  // Defect B: canceled queued light-effect picker leaves popup target stale
  {
    const auto saved_millis = host_millis;
    QueuePanel p;
    auto light = p.create_entity("light.effect_cancel");
    light->set_state("on");
    light->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
    light->set_attribute(ha_attr_type::color_mode, "color_temp");
    light->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
    light->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
    light->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
    light->set_attribute(ha_attr_type::effect_list, "['None','Party']");
    p.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("lamp", light));
    p.event("event,pageOpenDetail,popupLight,uuid.lamp");
    while (p.queued()) p.drain_one();
    p.tx.clear();
    for (int i = 0; i < 30; ++i) p.send_display_command("fill" + std::to_string(i));
    p.event("event,pageOpenDetail,popupInSel,uuid.lamp");
    // change effect list before picker is sent - cancels queued picker
    p.on_entity_attribute_update_("light.effect_cancel", "effect_list", "['None']");
    // clear Kelvin - should refresh visible popupLight, not unsent popupInSel
    light->set_attribute(ha_attr_type::color_temp_kelvin, "invalid");
    p.on_entity_attribute_update_("light.effect_cancel", "color_temp_kelvin", "invalid");
    p.run_timeout("light.effect_cancel");
    for (int i = 0; i < 120; ++i) { host_millis += 100; p.loop(); }
    while (p.queued()) p.drain_one();
    std::vector<uint8_t> wire;
    for (int i = 0; i < 30; ++i) { auto f = Panel::encode("fill" + std::to_string(i)); wire.insert(wire.end(), f.begin(), f.end()); }
    std::vector<uint8_t> refresh;
    {
      QueuePanel ref;
      auto l = ref.create_entity("light.effect_cancel");
      l->set_state("on");
      l->set_attribute(ha_attr_type::supported_color_modes, "['color_temp']");
      l->set_attribute(ha_attr_type::color_mode, "color_temp");
      l->set_attribute(ha_attr_type::min_color_temp_kelvin, "2000");
      l->set_attribute(ha_attr_type::max_color_temp_kelvin, "6500");
      l->set_attribute(ha_attr_type::color_temp_kelvin, "3000");
      l->set_attribute(ha_attr_type::effect_list, "['None','Party']");
      ref.create_page<EntitiesCard>("p")->add_item(std::make_shared<EntitiesCardEntityItem>("lamp", l));
      ref.event("event,pageOpenDetail,popupLight,uuid.lamp");
      while (ref.queued()) ref.drain_one();
      l->set_attribute(ha_attr_type::color_temp_kelvin, "invalid");
      ref.tx.clear();
      ref.refresh();
      ref.loop();
      while (ref.queued()) ref.drain_one();
      refresh = ref.tx;
    }
    wire.insert(wire.end(), refresh.begin(), refresh.end());
    check(p.tx == wire, "canceled light effect picker keeps Kelvin clear refresh on popupLight");
    host_millis = saved_millis;
  }

  {
    QueuePanel thermo;
    auto climate = thermo.create_entity("climate.test");
    climate->set_state("heat");
    climate->set_attribute(ha_attr_type::preset_modes, "['a?b','c']");
    thermo.create_page<ThermoCard>("p", climate);
    thermo.set_marker();
    for (int i = 0; i < 30; ++i) thermo.send_display_command("old" + std::to_string(i));
    thermo.event("event,pageOpenDetail,popupThermo,climate.test");
    std::string out;
    for (const auto &pl : thermo.queued_payloads()) out += pl + "\n";
    check(out.find("a_b") != std::string::npos && out.find("a?b") == std::string::npos,
          "mode value containing '?' renders sanitized without extra slot");
  }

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
  return failures ? 1 : 0;
}
