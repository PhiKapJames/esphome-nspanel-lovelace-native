#include "nspanel_lovelace.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <stdio.h>
#include <stdint.h>
#include <string>
#include <time.h>
#include <vector>
#include <utility>
#include <esp_heap_caps.h>
// #include <esp32/rom/rtc.h>
#include <esp_system.h>
// #include <regex>
#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/util.h"
#include "esphome/core/version.h"

#include "cards.h"
#include "card_items.h"
#include "pages.h"
#include "page_item_visitor.h"
#include "page_visitor.h"
#include "translations.h"

namespace esphome {
namespace nspanel_lovelace {

static const char *const TAG = "nspanel_lovelace";

#ifdef USE_NSPANEL_NATIVE_WEATHER
// Component-side bounds for the accepted native callback leak. ESPHome has no
// pending-callback removal path, so these stop new dispatches rather than
// claiming cleanup.
static constexpr uint32_t WEATHER_FETCH_INTERVAL_MS = 30 * 60 * 1000;
static constexpr uint32_t WEATHER_CONNECT_DELAY_MS = 2000;
static constexpr uint32_t WEATHER_RESPONSE_TIMEOUT_MS = 30000;
static constexpr uint32_t WEATHER_DIAGNOSTIC_INTERVAL_MS = 60000;
static constexpr uint8_t WEATHER_MAX_UNANSWERED = 3;
static constexpr uint64_t WEATHER_STALL_HA_STABLE_MS = 30000;
static constexpr char WEATHER_STALL_RESTART_TIMER[] = "nspanel_forecast_restart";
#endif

NSPanelLovelace::NSPanelLovelace() {
  command_buffer_.reserve(1024);
  ha_subscription_count = 0;
}

bool NSPanelLovelace::restore_state_() {
  NSPanelRestoreState recovered{};
  this->pref_ = global_preferences->make_preference<NSPanelRestoreState>(/*this->get_object_id_hash() ^ */RESTORE_STATE_VERSION);
  bool restored = this->pref_.load(&recovered);
  // When a display schedule is configured, YAML/schedule is authoritative.
  // Skip restoring stale persisted dim values so schedule applies on boot.
  if (restored && !this->display_defaults_configured_) {
    this->display_active_dim_ = recovered.display_active_dim_;
    this->display_inactive_dim_ = recovered.display_inactive_dim_;
  }
  return restored;
}
bool NSPanelLovelace::save_state_() {
  NSPanelRestoreState state{};
  state.display_active_dim_ = this->display_active_dim_;
  state.display_inactive_dim_ = this->display_inactive_dim_;
  return this->pref_.save(&state);
}

void NSPanelLovelace::setup() {
  ha_subscription_count = 0;
#ifndef HOST_REAL_SETUP
  this->heap_before_setup_ = esp_get_free_heap_size();
  this->psram_free_before_setup_ = psram_available() ? heap_caps_get_free_size(MALLOC_CAP_SPIRAM) : 0;
#endif
#ifdef USE_NSPANEL_TFT_UPLOAD
  // Member is only declared when the uploader is compiled in.
  this->default_baud_rate_ = this->parent_->get_baud_rate();
#endif

  this->restore_state_();

  // Create default and screensaver bookmarks if they doesn't exist.
  // This won't overwrite any custom set values if set.
  uint8_t bm_set_def = this->page_mgr_.bookmark_page((uint8_t)render_page_option::default_page, this->screensaver_ ? 1 : 0);
  // Note: There will always need to be a screensaver page so use the first page regardless.
  uint8_t bm_set_scr = this->page_mgr_.bookmark_page((uint8_t)render_page_option::screensaver_page, 0);
  #if ESPHOME_LOG_LEVEL >= ESPHOME_LOG_LEVEL_DEBUG
    if (!bm_set_def) bm_set_def = 2 + this->page_mgr_.has_bookmark((uint8_t)render_page_option::default_page);
    if (!bm_set_scr) bm_set_scr = 2 + this->page_mgr_.has_bookmark((uint8_t)render_page_option::screensaver_page);
    ESP_LOGD(TAG, "Bookmarks configured def:%u,scr:%u", bm_set_def, bm_set_scr);
  #endif

#ifdef USE_TIME
  this->setup_time_();
#endif
  // Weather owns its subscriptions through the shared entity so a weather
  // source listed twice (screensaver + normal entity) yields one set.
  if (!this->weather_entity_id_.empty()) {
    this->create_entity(this->weather_entity_id_);
  }

  for (auto &entity : this->entities_) {
    auto &entity_id = entity->get_entity_id();
    ESP_LOGV(TAG, "Adding subscriptions for entity '%s'", entity_id.c_str());
    bool add_state_subscription = false;
    if (entity->is_type(entity_type::light)) {
      add_state_subscription = true;
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::supported_color_modes));
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::color_mode));
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::min_color_temp_kelvin));
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::max_color_temp_kelvin));
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::color_temp_kelvin));
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::rgb_color));
      // need to subscribe to brightness to know if brightness is supported
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::brightness));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::effect_list));
    }
    else if (entity->is_type(entity_type::switch_) ||
        entity->is_type(entity_type::input_boolean) ||
        entity->is_type(entity_type::input_text) ||
        entity->is_type(entity_type::text) ||
        entity->is_type(entity_type::automation) ||
        entity->is_type(entity_type::sun) ||
        entity->is_type(entity_type::vacuum) ||
        entity->is_type(entity_type::lock) ||
        entity->is_type(entity_type::person)) {
      add_state_subscription = true;
    }
    // icons and unit_of_measurement based on state and device_class
    else if (entity->is_type(entity_type::sensor) ||
        entity->is_type(entity_type::binary_sensor)) {
      add_state_subscription = true;
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::device_class));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::unit_of_measurement));
    }
    else if (entity->is_type(entity_type::cover)) {
      add_state_subscription = true;
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::device_class));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::supported_features));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::current_position));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::current_tilt_position));
    }
    else if (entity->is_type(entity_type::alarm_control_panel)) {
      add_state_subscription = true;
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::code_arm_required));
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::open_sensors));
    }
    else if (entity->is_type(entity_type::timer)) {
      add_state_subscription = true;
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::editable));
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::duration));
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::remaining));
      this->subscribe_homeassistant_state_attr(
        &NSPanelLovelace::on_entity_attribute_update_,
        entity_id, to_string(ha_attr_type::finishes_at));
    }
    else if (entity->is_type(entity_type::climate)) {
      add_state_subscription = true;
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::temperature));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::current_temperature));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::target_temp_high));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::target_temp_low));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::target_temp_step));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::min_temp));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::max_temp));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::hvac_action));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::preset_modes));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::swing_modes));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::fan_modes));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::hvac_modes));
    }
    else if (entity->is_type(entity_type::media_player)) {
      add_state_subscription = true;
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::supported_features));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::media_content_type));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::media_title));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::media_artist));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::volume_level));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::shuffle));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::source));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::source_list));
    }
    else if (entity->is_type(entity_type::select) ||
        entity->is_type(entity_type::input_select)) {
      add_state_subscription = true;
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::options));
    }
    else if (entity->is_type(entity_type::number) ||
        entity->is_type(entity_type::input_number)) {
      add_state_subscription = true;
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::min));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::max));
    }
    else if (entity->is_type(entity_type::weather)) {
      add_state_subscription = true;
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::temperature));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::temperature_unit));
      // Other weather attrs (humidity/pressure/wind_speed/wind_bearing/visibility)
      // remain in storage but are not subscribed until rendered.
    }
    else if (entity->is_type(entity_type::fan)) {
      add_state_subscription = true;
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::percentage_step));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::percentage));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::preset_modes));
      this->subscribe_homeassistant_state_attr(
          &NSPanelLovelace::on_entity_attribute_update_,
          entity_id, to_string(ha_attr_type::preset_mode));
    }

    if (add_state_subscription) {
      this->subscribe_homeassistant_state_counted(
        &NSPanelLovelace::on_entity_state_update_,
        entity_id);
    }
  }

#ifndef HOST_REAL_SETUP
  this->heap_after_setup_ = esp_get_free_heap_size();
  this->psram_free_after_setup_ = psram_available() ? heap_caps_get_free_size(MALLOC_CAP_SPIRAM) : 0;
#endif
  this->set_timeout(1000, [this]() {
    // The display isn't reset when ESP is reset (on ota update etc.)
    // so we need to simulate the display 'startup' instead
    // see: https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/system/misc_system_api.html#_CPPv418esp_reset_reason_t
#ifdef TEST_DEVICE_MODE
    this->process_command("event,startup,53,eu");
#else
    auto reason = esp_reset_reason();
    if (reason == esp_reset_reason_t::ESP_RST_SW ||
        reason == esp_reset_reason_t::ESP_RST_DEEPSLEEP/* ||
        reason == esp_reset_reason_t::ESP_RST_USB*/) {
      this->soft_reset_display();
    }
#endif
  });
}

bool NSPanelLovelace::observe_picker_connection_() {
  // Aggregate subscription status cannot detect an unobserved loss or identify the subscribed client.
  if (api::global_api_server != nullptr && api::global_api_server->is_connected_with_state_subscription()) return true;
  ++this->button_press_connection_generation_;
  if (this->button_press_timeout_set_ && this->button_press_ha_) {
    this->cancel_timeout("btnpr");
    this->button_press_timeout_set_ = false;
    this->button_press_type_.clear();
  }
  if (this->submitted_picker_entity_ != nullptr && this->submitted_picker_page_ != nullptr) {
    if (this->submitted_picker_page_ == this->page_mgr_.current_page()) {
      this->picker_restore_pending_ = this->submitted_picker_page_;
      this->picker_restore_checked_revision_ = this->display_queue_revision_ - 1;
      this->picker_restore_timeout_generation_ = this->submitted_picker_timeout_generation_;
    }
    this->submitted_picker_page_ = nullptr;
  }
  this->picker_connection_lost_ = true;
  this->fresh_picker_lists_.clear();
  this->submitted_picker_invalid_ = true;
  const auto queued = this->command_queue_.size();
  this->command_queue_.erase(std::remove_if(this->command_queue_.begin(), this->command_queue_.end(),
      [](const DisplayCommand &frame) { return frame.picker_entity != nullptr; }), this->command_queue_.end());
  if (queued != this->command_queue_.size()) ++this->display_queue_revision_;
  if (this->button_press_type_ == button_type::modeSelect || this->button_press_type_ == button_type::modeInputSelect ||
      this->button_press_type_ == button_type::modeMediaPlayer || this->button_press_type_ == button_type::modeLight) {
    this->cancel_timeout("btnpr");
    this->button_press_timeout_set_ = false;
    this->button_press_type_.clear();
  }
  return false;
}

void NSPanelLovelace::loop() {
  this->observe_picker_connection_();
#ifdef USE_NSPANEL_NATIVE_WEATHER
  this->observe_weather_restart_ha_();
#endif
#ifdef USE_NSPANEL_TFT_UPLOAD
#ifdef NSPANEL_TFT_UPLOAD_HARDENED
  if (this->is_updating_) {
    this->loop_hardened_upload_();
    return;
  }
#endif
  if (this->is_updating_ || this->reparse_mode_) {
    return;
  }
#endif
#ifdef USE_NSPANEL_NATIVE_WEATHER
  this->check_weather_forecast_();
  this->check_weather_forecast_stall_();
  if (millis() - this->weather_last_expire_ms_ >= 60000U) {
    this->weather_last_expire_ms_ = millis();
    this->expire_weather_slots_();
  }
#endif

  // Expire a partial frame after a 100 ms gap between RX drains (a maximum
  // frame takes ~36 ms at 115200 baud). Never scan its payload for frames:
  // without a gap, a truncated frame can consume bytes of the following one.
  static constexpr uint32_t RX_IDLE_TIMEOUT_MS = 100;
  if (!this->buffer_.empty() && millis() - this->rx_last_byte_ms_ >= RX_IDLE_TIMEOUT_MS) {
    this->buffer_.clear();
  }

  uint8_t d;
  bool received = false;
  while (this->available() && this->read_byte(&d)) {
    received = true;
    this->buffer_.push_back(d);
    if (!this->process_data_()) {
      ESP_LOGW(TAG, "Unparsed data: %s", esphome::format_hex(this->buffer_).c_str());
      // The rejected bytes can end with the start of the next frame.
      auto &buffer = this->buffer_;
      const size_t size = buffer.size();
      const size_t keep = d == 0x55 ? 1 :
          (d == 0xbb && size >= 2 && buffer[size - 2] == 0x55 ? 2 : 0);
      buffer.erase(buffer.begin(), buffer.end() - keep);
    }
  }
  if (received && !this->buffer_.empty()) this->rx_last_byte_ms_ = millis();

  // Resolve the full RX drain before retrying a cancellation or expiry.
  if (this->picker_restore_pending_ != nullptr) {
    const bool superseded = this->picker_restore_pending_ != this->page_mgr_.current_page() ||
        std::any_of(this->command_queue_.begin(), this->command_queue_.end(), [](const DisplayCommand &frame) {
          return frame.popup_transition && frame.picker_entity == nullptr;
        });
    const bool picker_waiting = std::any_of(this->command_queue_.begin(), this->command_queue_.end(),
        [](const DisplayCommand &frame) { return frame.popup_transition && frame.picker_entity != nullptr; });
    if (superseded) {
      this->picker_restore_pending_ = nullptr;
    } else if (!this->lifecycle_screensaver_due_ && !picker_waiting &&
               this->picker_restore_checked_revision_ != this->display_queue_revision_) {
      this->picker_restore_checked_revision_ = this->display_queue_revision_;
      const bool preserve_timeout = this->direct_timeout_pending_ ||
          this->timeout_generation_ != this->picker_restore_timeout_generation_;
      if (this->render_page_batch_(this->picker_restore_pending_, preserve_timeout)) this->picker_restore_pending_ = nullptr;
    }
  }
  if (this->direct_timeout_pending_) this->set_display_timeout(this->direct_timeout_value_);
  if (this->esp_sleep_cancel_pending_) {
    this->command_buffer_ = "timeout~0";
    if (this->send_buffered_command_(false, true)) {
      this->esp_sleep_cancel_pending_ = false;
      this->esp_sleep_handoff_pending_ = false;
    }
  }
  if (this->esp_sleep_timeout_ms_ != 0 && !this->esp_sleep_handoff_pending_ &&
      millis() - this->esp_sleep_start_ms_ >= this->esp_sleep_timeout_ms_) {
    // Hand the final dim and sleepReached event to the TFT. Keep the configured
    // timeout so a touch during the hand-off can re-arm the full idle period.
    this->command_buffer_ = "timeout~1";
    this->esp_sleep_handoff_pending_ = this->send_buffered_command_(false, true);
  }

  if (this->dim_pending_) this->set_display_dim();
  if (this->unlock_clear_pending_) {
    auto page = this->page_mgr_.current_page();
    if (page && page->is_type(page_type::cardUnlock)) {
      page->render(this->command_buffer_);
      this->unlock_clear_pending_ = !this->send_buffered_command_(false, false, false, true);
    } else {
      this->unlock_clear_pending_ = false;
    }
  }

  if (this->force_current_page_update_ && this->force_update_checked_revision_ != this->display_queue_revision_) {
    this->force_update_checked_revision_ = this->display_queue_revision_;
    ESP_LOGD(TAG, "Render HA update");
    bool admitted = false;
    if (this->popup_page_current_uuid_.empty()) {
      admitted = this->render_item_update_();
    } else {
      admitted = this->render_popup_page_update_(this->get_current_page_item_(this->popup_page_current_uuid_),
                                      false, this->popup_is_input_select_);
    }
    if (admitted) {
      this->force_current_page_update_ = false;
    } else {
      // light_refresh has its own retry; don't double-retry
      this->force_current_page_update_ = !this->light_refresh_pending_;
    }
  }

  if (this->light_refresh_pending_ && this->light_refresh_checked_revision_ != this->display_queue_revision_) {
    this->light_refresh_checked_revision_ = this->display_queue_revision_;
    auto item = this->get_current_page_item_(this->popup_page_current_uuid_);
    if (item == nullptr || this->popup_is_input_select_ || !item->is_type(entity_type::light)) {
      this->light_refresh_pending_ = false;
    } else if (std::none_of(this->command_queue_.begin(), this->command_queue_.end(),
                            [](const DisplayCommand &frame) { return frame.light_refresh; })) {
      this->render_popup_page_update_(item, false, false);
    }
  }

  if (this->lifecycle_screensaver_due_) this->retry_lifecycle_screensaver_();
  if (this->screensaver_dismissal_due_) this->dismiss_screensaver_notification_();

  // Throttle command processing to avoid flooding the display with commands
  if ((millis() - this->command_last_sent_) > COMMAND_COOLDOWN) {
    this->process_display_command_queue_();
  }
}

std::shared_ptr<Entity> NSPanelLovelace::create_entity(const std::string &entity_id) {
  for (auto &e : this->entities_) {
    if (entity_id == e->get_entity_id()) return e;
  }
  auto entity = std::make_shared<Entity>(entity_id);
  this->entities_.push_back(entity);
  return entity;
}

void NSPanelLovelace::on_page_item_added_callback(const std::shared_ptr<PageItem> &item) {
  bool found = false;
  auto &item_uuid = item->get_uuid();

  if (page_item_cast<StatefulPageItem>(item.get())) {
    for (auto &item : this->stateful_page_items_) {
      if (item->get_uuid() == item_uuid) {
        found = true;
        break;
      }
    }
    if (!found) {
      auto& stateful_item = (const std::shared_ptr<StatefulPageItem>&)item;
      this->stateful_page_items_.push_back(stateful_item);
      ESP_LOGV(TAG, "Adding stateful item uuid.%s %s", 
        item_uuid.c_str(),
        stateful_item->get_entity_id().c_str());
    }
  }
}

void NSPanelLovelace::set_display_timeout(uint16_t timeout) {
  // HMI protocol limit for the timeout command; longer idle periods use the ESP32 timer.
  constexpr uint16_t TFT_MAX_SLEEP_TIMEOUT_S = 65;
  // The TFT firmware only counts up to 65 seconds. Longer idle periods are
  // timed here; the TFT gets a one-second timer at the deadline so it still
  // performs the dim and sends sleepReached.
  this->command_buffer_
    .assign("timeout").append(1, SEPARATOR)
    .append(esphome::to_string(timeout > TFT_MAX_SLEEP_TIMEOUT_S ? 0 : timeout));
  if (!this->send_buffered_command_()) {
    this->direct_timeout_pending_ = true;
    this->direct_timeout_value_ = timeout;
    return;
  }
  this->direct_timeout_pending_ = false;
  ++this->timeout_generation_;
  this->retire_sleep_commands_();
  this->esp_sleep_handoff_pending_ = false;
  this->esp_sleep_cancel_pending_ = false;
  this->esp_sleep_timeout_ms_ = timeout > TFT_MAX_SLEEP_TIMEOUT_S ? static_cast<uint32_t>(timeout) * 1000U : 0;
  if (this->esp_sleep_timeout_ms_ != 0) this->esp_sleep_start_ms_ = millis();
}

void NSPanelLovelace::set_display_active_dim(uint8_t active) {
  this->set_display_dim(UINT8_MAX, active);
}
void NSPanelLovelace::set_display_inactive_dim(uint8_t inactive) {
  this->set_display_dim(inactive);
}
void NSPanelLovelace::set_display_dim(uint8_t inactive, uint8_t active) {
  bool save_state = false;

  if (active != UINT8_MAX) {
    if (active > 100) {
      active = 100;
    }
    save_state = this->display_active_dim_ != active;
    this->display_active_dim_ = active;
  }

  if (inactive != UINT8_MAX) {
    if (inactive >= active) {
      // inactive must be less than active otherwise the Nextion display breaks
      inactive = active - 1;
    }
    save_state = save_state || this->display_inactive_dim_ != inactive;
    this->display_inactive_dim_ = inactive;
  }

  if (save_state) this->save_state_();
  
  this->command_buffer_
    .assign("dimmode").append(1, SEPARATOR)
    // brightness when inactive (after timeout reached)
    .append(esphome::to_string(this->display_inactive_dim_)).append(1, SEPARATOR)
    // brightness when active (when buttons pressed)
    .append(esphome::to_string(this->display_active_dim_)).append(1, SEPARATOR)
    // background colour when active (not screensaver background, defaults to ha-dark)
    .append(esphome::to_string(6371)).append(2, SEPARATOR)
    .append(esphome::to_string(this->global_vertical_ui_ ? 1 : 0));
  
  this->dim_pending_ = !this->send_buffered_command_(false, false, true);
}

bool NSPanelLovelace::process_data_() {
  uint32_t at = this->buffer_.size() - 1;
  auto *data = &this->buffer_[0];
  uint8_t new_byte = data[at];

  // Nextion Startup event
  if (data[0] == 0x0) {
    if (at > 5) return false;
    static constexpr uint8_t seq[] = {0x00,0x00,0x00,0xFF,0xFF,0xFF};
    if (at == 5 && data[at] == seq[at]) {
      ESP_LOGD(TAG, "Nextion started");
      this->buffer_.clear();
    }
    return data[at] == seq[at];
  }
  // Nextion Ready event
  // note: This event can be removed by custom firmware and may never occur
  if (data[0] == 0x88) {
    if (at > 3) return false;
    static constexpr uint8_t seq[] = {0x88,0xFF,0xFF,0xFF};
    if (at == 3 && data[at] == seq[at]) {
      ESP_LOGD(TAG, "Nextion ready");
      this->buffer_.clear();
    }
    return data[at] == seq[at];
  }

  // Byte 0: HEADER1 (always 0x55)
  if (at == 0)
    return new_byte == 0x55;
  // Byte 1: HEADER2 (always 0xBB)
  if (at == 1) {
    if (new_byte == 0x55) {
      this->buffer_.erase(this->buffer_.begin());
      return true;
    }
    return new_byte == 0xBB;
  }

  // The display sends commands, not bulk data; bound malformed frame allocation.
  static constexpr uint16_t MAX_TFT_COMMAND_BYTES = 4096;
  if (at == 2) return true;
  if (at == 3) return encode_uint16(data[3], data[2]) <= MAX_TFT_COMMAND_BYTES;
  uint16_t length = encode_uint16(data[3], data[2]);

  // Wait until all data comes in
  if (at - 4 < length) {
    return true;
  }

  // Last two bytes: CRC; return after first one
  if (at == 4u + length) {
    return true;
  }

  uint16_t crc16 = encode_uint16(data[4 + length + 1], data[4 + length]);
  uint16_t calculated_crc16 = esphome::crc16(data, 4 + length);

  if (crc16 != calculated_crc16) {
    ESP_LOGW(TAG, "Received invalid message checksum %02X!=%02X", crc16, calculated_crc16);
    return false;
  }

  const uint8_t *message_data = data + 4;
  std::string message(message_data, message_data + length);

  this->process_command_(message);
  this->buffer_.clear();
  return true;
}

#ifdef TEST_DEVICE_MODE
void NSPanelLovelace::process_command(const std::string &message) {
  this->process_command_(message);
};
#endif

void NSPanelLovelace::process_command_(const std::string &message) {
  // The alarm numpad and cardUnlock card send the entered PIN as the last field
  // of a buttonPress2, so the generic trace must not print it verbatim. The
  // on_incoming_msg automation trigger below still receives the raw message.
  ESP_LOGD(TAG, "TFT CMD IN: %s", redact_incoming_pin(message).c_str());

  std::vector<std::string> tokens;
  tokens.reserve(5);
  // Preserve empty wire fields so truncated commands cannot shift into valid ones.
  size_t start = 0;
  for (size_t end = message.find(','); end != std::string::npos; end = message.find(',', start)) {
    if (tokens.size() == 5) {
      if (tokens.size() >= 2 && tokens[0] == "event") this->incoming_msg_callback_.call(message);
      return;
    }
    tokens.emplace_back(message, start, end - start);
    start = end + 1;
  }
  tokens.emplace_back(message, start);
  if (tokens.size() < 2 || tokens.at(0) != "event") { return; }

  // note: from luibackend/mqtt.py
  if (tokens.at(1) == action_type::buttonPress2) {
    if ((tokens.size() == 4 || tokens.size() == 5) && !tokens[2].empty() && !tokens[3].empty()) {
      if (this->esp_sleep_timeout_ms_ != 0) {
        if (this->esp_sleep_handoff_pending_) {
          auto handoff = std::find_if(this->command_queue_.begin(), this->command_queue_.end(),
              [](const DisplayCommand &command) { return command.sleep_owned && command.payload == "timeout~1"; });
          if (handoff != this->command_queue_.end()) {
            this->command_queue_.erase(handoff);
            ++this->display_queue_revision_;
            this->esp_sleep_handoff_pending_ = false;
          } else {
            this->esp_sleep_cancel_pending_ = true;
          }
        }
        this->esp_sleep_start_ms_ = millis();
      }
      if (tokens.size() == 5) {
        this->process_button_press_(tokens[2], tokens[3], tokens[4]);
      } else {
        this->process_button_press_(tokens[2], tokens[3]);
      }
    }
  } else if (tokens.at(1) == action_type::pageOpenDetail) {
    if (tokens.size() != 4 || tokens[2].empty() || tokens[3].empty()) {
      ESP_LOGW(TAG, "Short pageOpenDetail command ignored: %s", message.c_str());
    } else {
      this->render_popup_page_(tokens[2], tokens[3]);
    }
  } else if (tokens.at(1) == action_type::sleepReached) {
    ++this->timeout_generation_;
    this->retire_sleep_commands_();
    this->esp_sleep_timeout_ms_ = 0;
    this->esp_sleep_handoff_pending_ = false;
    this->esp_sleep_cancel_pending_ = false;
    this->lifecycle_screensaver_due_ = true;
    ++this->lifecycle_screensaver_generation_;
    this->lifecycle_screensaver_checked_revision_ = this->display_queue_revision_ - 1;
    this->retry_lifecycle_screensaver_();
  } else if (tokens.at(1) == action_type::startup) {
    if (tokens.size() == 4 && !tokens[3].empty()) {
      int ver = 0;
      if (str_to_int(tokens[2], ver) && ver >= 0 && ver <= UINT16_MAX) {
        Configuration::set_version(ver);
      }
      Configuration::set_model(tokens.at(3));
    }
    if (Configuration::get_model() == nspanel_model_t::unknown) {
      ESP_LOGW(TAG, "Unknown NSPanel model!");
    }
    if (Configuration::get_version() == 0) {
      ESP_LOGW(TAG, "Unknown NSPanel version!");
    }
    // restore dimmode state
    this->set_display_dim();
    this->lifecycle_screensaver_due_ = true;
    ++this->lifecycle_screensaver_generation_;
    this->lifecycle_screensaver_checked_revision_ = this->display_queue_revision_ - 1;
    this->retry_lifecycle_screensaver_();
#ifdef USE_TIME
    // If the TFT is reset then the time needs reconfiguring
    if (this->time_configured_) {
      this->update_datetime();
    }
#endif
  }

  this->incoming_msg_callback_.call(message);
}

void NSPanelLovelace::retry_lifecycle_screensaver_() {
  if (std::any_of(this->command_queue_.begin(), this->command_queue_.end(), [this](const DisplayCommand &frame) {
        return frame.popup_transition && frame.picker_entity != nullptr && !frame.picker_stale &&
            frame.lifecycle_generation == this->lifecycle_screensaver_generation_;
      })) return;
  if (this->lifecycle_screensaver_checked_revision_ == this->display_queue_revision_) return;
  this->lifecycle_screensaver_checked_revision_ = this->display_queue_revision_;
  auto page = this->page_mgr_.find_bookmarked_page((uint8_t) render_page_option::screensaver_page, false);
  if (!page) {
    this->lifecycle_screensaver_due_ = false;
    return;
  }
  if (this->render_page_batch_(page)) this->lifecycle_screensaver_due_ = false;
}

void NSPanelLovelace::render_page_(const std::string &uuid) {
  auto page = this->page_mgr_.find_page(uuid, false);
  if (!page || (page == this->page_mgr_.current_page() && !this->force_current_page_update_)) return;
  this->render_page_batch_(page);
}

void NSPanelLovelace::render_page_(render_page_option d) {
  auto current = this->page_mgr_.current_page();
  if (!current) return;
  Page *page = nullptr;
  switch (d) {
  case render_page_option::screensaver_page:
    page = current->is_type(page_type::screensaver) ? current :
      this->page_mgr_.find_bookmarked_page((uint8_t) render_page_option::screensaver_page, false);
    break;
  case render_page_option::default_page:
    page = this->page_mgr_.find_bookmarked_page((uint8_t) render_page_option::default_page, false);
    if (!page) page = this->page_mgr_.find_page(size_t(0), false);
    break;
  case render_page_option::next:
    page = this->page_mgr_.cycle_page(cycle_mode::forward, false);
    break;
  case render_page_option::prev:
    page = this->page_mgr_.cycle_page(cycle_mode::backward, false);
    break;
  default:
    return;
  }
  if (!page || (page == current && !this->force_current_page_update_ && d != render_page_option::screensaver_page)) return;
  this->render_page_batch_(page);
}

void NSPanelLovelace::render_current_page_() {
  this->render_page_batch_(this->page_mgr_.current_page());
}

bool NSPanelLovelace::render_page_batch_(Page *page, bool preserve_timeout) {
  if (!page) return false;
  std::vector<std::string> commands;
  commands.emplace_back(std::string("pageType").append(1, SEPARATOR).append(page->get_render_type_str()));
  const uint16_t timeout = page->get_sleep_timeout();
  if (!preserve_timeout) commands.emplace_back(std::string("timeout").append(1, SEPARATOR)
      .append(esphome::to_string(timeout > 65 ? 0 : timeout)));
  std::string rendered;
  page->render(rendered);
  commands.push_back(rendered);
  auto *screensaver = page->is_type(page_type::screensaver) ? static_cast<Screensaver *>(page) : nullptr;
  if (screensaver && screensaver->should_render_status_update()) {
    screensaver->render_status_update(rendered);
    commands.push_back(rendered);
  }
  const bool departing = page != this->page_mgr_.current_page();
  if (!this->admit_display_batch_(commands, departing)) return false;
  this->screensaver_status_retry_pending_ = false;
  if (!preserve_timeout) ++this->timeout_generation_;
  this->command_queue_[this->command_queue_.size() - commands.size()].popup_transition = true;
  this->lifecycle_screensaver_due_ = false;
  if (departing) {
    this->unlock_clear_pending_ = false;
    ++this->screensaver_notification_generation_;
    this->screensaver_dismissal_due_ = false;
    this->cancel_timeout("screensaver_notify");
  }
  if (!preserve_timeout) this->retire_sleep_commands_();
  this->page_mgr_.find_page(page->get_uuid(), true);
  if (screensaver && !this->screensaver_) this->screensaver_ = screensaver;
  this->popup_page_current_uuid_.clear();
  this->popup_is_input_select_ = false;
  if (!preserve_timeout) {
    this->esp_sleep_handoff_pending_ = false;
    this->esp_sleep_cancel_pending_ = false;
    this->esp_sleep_timeout_ms_ = timeout > 65 ? static_cast<uint32_t>(timeout) * 1000U : 0;
    if (this->esp_sleep_timeout_ms_ != 0) this->esp_sleep_start_ms_ = millis();
  }
  this->force_current_page_update_ = false;
  return true;
}

bool NSPanelLovelace::render_item_update_() {
  return render_item_update_(this->page_mgr_.current_page());
}

bool NSPanelLovelace::render_item_update_(Page *page, bool optional) {
  if (!page) {
    ESP_LOGW(TAG, "Render item update: page null");
    return true;
  }
  const bool screensaver = this->screensaver_ != nullptr && page->is_type(page_type::screensaver);
  if (!(screensaver && this->screensaver_status_retry_pending_)) {
    page->render(this->command_buffer_);
    if (!this->send_buffered_command_(optional)) return false;
  }

  if (screensaver && this->screensaver_->should_render_status_update()) {
    this->screensaver_->render_status_update(this->command_buffer_);
    if (!this->send_buffered_command_(optional)) {
      this->screensaver_status_retry_pending_ = true;
      return false;
    }
  }
  this->screensaver_status_retry_pending_ = false;
  return true;
}

// entityUpdateDetail~{internalName}~{tHeading}~{tHeadingColor}~{b1}~{tB1Color}~{b2}~[tB2Color}~{tText}~{tTextColor}~{sleepTimeout}~{font}~{alt_icon}~{altIconColor}
// Possible 'font' options:
//    Font 0 - Default - Size 24 (No Icons, Support for various special chars from different langs)
//    Font 1 - Size 32 (Icons and limited chars)
//    Font 2 - Size 32 (No Icons, Support for various special chars from different langs)
//    Font 3 - Size 48 (Icons and limited chars)
//    Font 4 - Size 80 (Icons and limited chars)
//    Font 5 - Size 128 (ascii only)
void NSPanelLovelace::render_popup_notify_page_(const std::string &internal_id,
    const std::string &heading, const std::string &message, uint16_t timeout,
    const std::string &btn1_text, const std::string &btn2_text) {

  auto text_colour = std::to_string(65535U);
  this->command_buffer_
    .assign("entityUpdateDetail").append(1, SEPARATOR)
    .append(internal_id).append(1, SEPARATOR)
    // heading
    .append(heading).append(1, SEPARATOR)
    .append(text_colour).append(1, SEPARATOR)
    // 'no' button
    .append(btn1_text).append(1, SEPARATOR)
    .append(text_colour).append(1, SEPARATOR)
    // 'yes' button
    .append(btn2_text).append(1, SEPARATOR)
    .append(text_colour).append(1, SEPARATOR)
    // message
    .append(message).append(1, SEPARATOR)
    .append(text_colour).append(1, SEPARATOR)
    // timeout
    .append(std::to_string(timeout));

  if (this->admit_display_batch_({"pageType~popupNotify", this->command_buffer_})) {
    if (this->command_queue_.size() >= 2)
      this->command_queue_[this->command_queue_.size() - 2].popup_transition = true;
    this->lifecycle_screensaver_due_ = false;
    this->direct_timeout_pending_ = false;
  }
  this->command_buffer_.clear();
}

StatefulPageItem *NSPanelLovelace::get_current_page_item_(const std::string &uuid) {
  auto page = this->page_mgr_.current_page();
  if (page == nullptr) return nullptr;
  for (const auto &item : page->get_items()) {
    if (item->get_uuid() == uuid) return page_item_cast<StatefulPageItem>(item.get());
  }
  return nullptr;
}

void NSPanelLovelace::render_popup_page_(const std::string &detail, const std::string &internal_id) {
  auto page = this->page_mgr_.current_page();
  if (page == nullptr) return;

  if (internal_id.compare(0, 5, "uuid.") != 0) {
    if (detail != "popupThermo" || !page->is_type(page_type::cardThermo)) return;
    auto entity = static_cast<ThermoCard *>(page)->get_thermo_entity();
    if (!entity->is_type(entity_type::climate) || entity->get_entity_id() != internal_id) return;
    this->render_climate_detail_update_(entity);
    const bool admitted = this->admit_display_batch_({this->command_buffer_, "timeout~10"});
    this->command_buffer_.clear();
    if (!admitted) return;
    ++this->timeout_generation_;
    this->command_queue_[this->command_queue_.size() - 2].popup_transition = true;
    this->lifecycle_screensaver_due_ = false;
    this->retire_sleep_commands_();
    this->popup_page_current_uuid_.clear();
    this->popup_is_input_select_ = false;
    this->esp_sleep_handoff_pending_ = false;
    this->esp_sleep_cancel_pending_ = false;
    this->esp_sleep_timeout_ms_ = 0;
    return;
  }

  if (internal_id.size() == 5) return;
  const auto uuid = internal_id.substr(5);
  auto item = this->get_current_page_item_(uuid);
  if (item == nullptr) return;
  const bool timer = item->is_type(entity_type::timer);
  const bool input_select = detail == "popupInSel";
  const bool matches = (detail == "popupTimer" && timer) ||
      (detail == "popupLight" && item->is_type(entity_type::light)) ||
      (detail == "popupShutter" && item->is_type(entity_type::cover)) ||
      (detail == "popupThermo" && item->is_type(entity_type::climate)) ||
      (detail == "popupFan" && item->is_type(entity_type::fan)) ||
      (input_select && (item->is_type(entity_type::light) || item->is_type(entity_type::select) ||
        item->is_type(entity_type::input_select) || item->is_type(entity_type::media_player)));
  if (!matches) return;
  if (input_select && (!item->is_type(entity_type::light) || this->picker_connection_lost_) &&
      (!this->observe_picker_connection_() || std::find(this->fresh_picker_lists_.begin(),
          this->fresh_picker_lists_.end(), item->get_entity()) == this->fresh_picker_lists_.end())) return;
  if (!this->render_popup_page_update_(item, true, input_select)) return;
  if (this->command_queue_.size() >= 2) {
    auto &frame = this->command_queue_[this->command_queue_.size() - (timer ? 1 : 2)];
    frame.popup_transition = true;
    if (input_select) {
      frame.picker_entity = item->get_entity();
      frame.picker_page = page;
      frame.timeout_generation = this->timeout_generation_;
      frame.lifecycle_generation = this->lifecycle_screensaver_generation_;
      frame.picker_uuid = uuid;
      frame.picker_options = item->is_type(entity_type::light) ? item->get_entity()->get_effects() :
          item->get_entity()->get_selection_options();
    }
  }
  if (!input_select) this->lifecycle_screensaver_due_ = false;
  if (!input_select) ++this->timeout_generation_;
  if (input_select && this->command_queue_.size() >= 2) {
    auto &timeout = this->command_queue_.back();
    timeout.picker_timeout = true;
    timeout.picker_entity = item->get_entity();
    timeout.timeout_generation = this->timeout_generation_;
  } else {
    this->retire_sleep_commands_();
    this->esp_sleep_handoff_pending_ = false;
    this->esp_sleep_cancel_pending_ = false;
    this->esp_sleep_timeout_ms_ = 0;
  }
  this->effect_picker_invalid_ = false;
  this->popup_page_current_uuid_ = uuid;
  this->popup_is_input_select_ = input_select;
}

bool NSPanelLovelace::render_popup_page_update_(StatefulPageItem *item, bool opening, bool input_select) {
  if (item == nullptr) return false;
  if (!opening && input_select) {
    for (auto it = this->command_queue_.rbegin(); it != this->command_queue_.rend(); ++it) {
      if (!it->popup_transition) continue;
      if (it->picker_entity == item->get_entity() && it->picker_uuid == item->get_uuid()) {
        it->picker_refresh = true;
        return true;
      }
      break;
    }
  }
  if (!opening && input_select && this->submitted_picker_invalid_ &&
      this->submitted_picker_entity_ == item->get_entity() && this->submitted_picker_uuid_ == item->get_uuid())
    return false;

  if (input_select) {
    this->render_input_select_detail_update_(item, opening);
  } else if (item->is_type(entity_type::light)) {
    this->render_light_detail_update_(item);
  } else if (item->is_type(entity_type::timer)) {
    if (!this->render_timer_detail_update_(item, !opening)) return false;
  } else if (item->is_type(entity_type::cover)) {
    this->render_cover_detail_update_(item);
  } else if (item->is_type(entity_type::climate)) {
    this->render_climate_detail_update_(item);
  } else if (item->is_type(entity_type::fan)) {
    this->render_fan_detail_update_(item);
  } else {
    return false;
  }

  if (!opening) {
    const bool light_refresh = !input_select && item->is_type(entity_type::light);
    if (light_refresh) {
      const auto size = this->command_queue_.size();
      this->command_queue_.erase(std::remove_if(this->command_queue_.begin(), this->command_queue_.end(),
          [](const DisplayCommand &frame) { return frame.light_refresh; }), this->command_queue_.end());
      if (size != this->command_queue_.size()) ++this->display_queue_revision_;
      this->light_refresh_pending_ = true;
    }
    const bool has_payload = !this->command_buffer_.empty();
    const bool admitted = this->send_buffered_command_(true, false, false, false, light_refresh);
    if (light_refresh) {
      if (!has_payload) this->light_refresh_pending_ = false;
      this->light_refresh_checked_revision_ = this->display_queue_revision_;
    }
    if (admitted && has_payload && input_select && !this->command_queue_.empty())
      this->command_queue_.back().picker_entity = item->get_entity();
    return admitted;
  }
  const bool timer = item->is_type(entity_type::timer);
  const bool admitted = timer ? this->admit_display_batch_({"timeout~30", this->command_buffer_}) :
      this->admit_display_batch_({this->command_buffer_, "timeout~10"});
  this->command_buffer_.clear();
  return admitted;
}

// entityUpdateDetail~{entity_id}~{pos}~{pos_translation}: {pos_status}~{pos_translation}~{icon_id}~{icon_up}~{icon_stop}~{icon_down}~{icon_up_status}~{icon_stop_status}~{icon_down_status}~{textTilt}~{iconTiltLeft}~{iconTiltStop}~{iconTiltRight}~{iconTiltLeftStatus}~{iconTiltStopStatus}~{iconTiltRightStatus}~{tilt_pos}"
void NSPanelLovelace::render_cover_detail_update_(StatefulPageItem *item) {
  if(item == nullptr) return;

  auto entity = item->get_entity();

  std::array<const icon_char_t *, 4> cover_icons{};
  bool cover_icons_found = try_get_value(COVER_MAP,
    cover_icons,
    entity->get_attribute(ha_attr_type::device_class),
    entity_cover_type::window);

  auto &position_str = entity->
    get_attribute(ha_attr_type::current_position);
  auto &supported_features_str = entity->
    get_attribute(ha_attr_type::supported_features);
  auto &tilt_position_str = entity->
    get_attribute(ha_attr_type::current_tilt_position);

  int position = 0, tilt_position = 0;
  int supported_features = 0;
  const bool position_known = !position_str.empty() && str_to_percentage(position_str, position);
  const bool tilt_known = !tilt_position_str.empty() && str_to_percentage(tilt_position_str, tilt_position);
  if (!str_to_int(supported_features_str, supported_features) ||
      supported_features < 0 || supported_features > UINT16_MAX) supported_features = 0;

  // Icons
  const icon_char_t* cover_icon = icon_t::none;
  const icon_char_t* icon_up = icon_t::none;
  const icon_char_t* icon_stop = icon_t::none;
  const icon_char_t* icon_down = icon_t::none;
  const icon_char_t* icon_tilt_left = icon_t::none;
  const icon_char_t* icon_tilt_stop = icon_t::none;
  const icon_char_t* icon_tilt_right = icon_t::none;

  std::string text_position = "";
  std::string text_tilt = "";

  // Icon Status
  bool icon_up_status = false;
  bool icon_stop_status = false;
  bool icon_down_status = false;
  const bool position_slider_enabled = position_known && (supported_features & 0b00000100);  // SET_POSITION
  bool icon_tilt_left_status = false;
  bool icon_tilt_stop_status = false;
  bool icon_tilt_right_status = false;
  bool tilt_position_status = false;

  if (cover_icons_found) {
    if (entity->is_state(entity_state::closed)) {
      cover_icon = cover_icons.at(1);
    } else {
      cover_icon = cover_icons.at(0);
    }
  }

  // Position
  if (supported_features & 0b00001111) {
    text_position = get_translation(translation_item::position);
  }
  // OPEN
  if (supported_features & 0b00000001) {
    if (!position_known ? !(entity->is_state(entity_state::open) ||
                                  entity->is_state(entity_state::unknown)) : position != 100) {
      icon_up_status = true;
    }
    if (cover_icons_found)
      icon_up = cover_icons.at(2);
  }
  // CLOSE
  if (supported_features & 0b00000010) {
    if (!position_known ? !(entity->is_state(entity_state::closed) ||
                                  entity->is_state(entity_state::unknown)) : position != 0) {
      icon_down_status = true;
    }
    if (cover_icons_found)
      icon_down = cover_icons.at(3);
  }
  // STOP
  if (supported_features & 0b00001000) {
    icon_stop_status = !entity->is_state(entity_state::unknown);
    icon_stop = icon_t::stop;
  }

  // Tilt supported
  if (supported_features & 0b11110000) {
    text_tilt = get_translation(translation_item::tilt_position);
  }
  // SUPPORT_OPEN_TILT
  if (supported_features & 0b00010000) {
    icon_tilt_left = icon_t::arrow_top_right;
    icon_tilt_left_status = true;
  }
  // SUPPORT_CLOSE_TILT
  if (supported_features & 0b00100000) {
    icon_tilt_right = icon_t::arrow_bottom_left;
    icon_tilt_right_status = true;
  }
  // SUPPORT_STOP_TILT
  if (supported_features & 0b01000000) {
    icon_tilt_stop = icon_t::stop;
    icon_tilt_stop_status = true;
  }
  // SUPPORT_SET_TILT_POSITION only controls the slider, not the arrows.
  tilt_position_status = (supported_features & 0b10000000) && tilt_known;
  if (tilt_known && tilt_position == 0) icon_tilt_right_status = false;
  if (tilt_known && tilt_position == 100) icon_tilt_left_status = false;

  this->command_buffer_
    // entityUpdateDetail~
    .assign("entityUpdateDetail").append(1, SEPARATOR)
    // entity_id~
    .append("uuid.").append(item->get_uuid()).append(1, SEPARATOR)
    // slider_pos~
    .append(position_slider_enabled ? esphome::to_string(position) : generic_type::disable).append(1, SEPARATOR)
    // position text + state / value~
    .append(text_position).append(": ")
    .append(position_known && !text_position.empty()
      ? esphome::to_string(position).append("%")
      : entity->get_state())
    .append(1, SEPARATOR)
    // position text~
    .append(text_position).append(1, SEPARATOR)
    // icon~
    .append(CHAR8_CAST(cover_icon)).append(1, SEPARATOR)
    // icon_up~
    .append(CHAR8_CAST(icon_up)).append(1, SEPARATOR)
    // icon_stop~
    .append(CHAR8_CAST(icon_stop)).append(1, SEPARATOR)
    // icon_down~
    .append(CHAR8_CAST(icon_down)).append(1, SEPARATOR)
    // icon_up_status~
    .append(icon_up_status ? generic_type::enable : generic_type::disable)
    .append(1, SEPARATOR)
    // icon_stop_status~
    .append(icon_stop_status ? generic_type::enable : generic_type::disable)
    .append(1, SEPARATOR)
    // icon_down_status~
    .append(icon_down_status ? generic_type::enable : generic_type::disable)
    .append(1, SEPARATOR)
    // tilt text~
    .append(text_tilt).append(1, SEPARATOR)
    // icon_tilt_left~
    .append(CHAR8_CAST(icon_tilt_left)).append(1, SEPARATOR)
    // icon_tilt_stop~
    .append(CHAR8_CAST(icon_tilt_stop)).append(1, SEPARATOR)
    // icon_tilt_right~
    .append(CHAR8_CAST(icon_tilt_right)).append(1, SEPARATOR)
    // icon_tilt_left_status~
    .append(icon_tilt_left_status
      ? generic_type::enable : generic_type::disable)
    .append(1, SEPARATOR)
    // icon_tilt_stop_status~
    .append(icon_tilt_stop_status
      ? generic_type::enable : generic_type::disable)
    .append(1, SEPARATOR)
    // icon_tilt_right_status~
    .append(icon_tilt_right_status
      ? generic_type::enable : generic_type::disable)
    .append(1, SEPARATOR)
    // tilt_position_status
    .append(tilt_position_status
      ? std::to_string(tilt_position).append("%") : generic_type::disable);
}

// entityUpdateDetail~{entity_id}~~{icon_color}~{switch_val}~{brightness}~{color_temp}~{color}~{color_translation}~{color_temp_translation}~{brightness_translation}~{effect_supported}~{dot}~{white}
void NSPanelLovelace::render_light_detail_update_(StatefulPageItem *item) {
  if (item == nullptr) return;

  auto entity = item->get_entity();
  const auto &supported_modes = entity->get_supported_color_modes();
  bool enable_color_wheel = entity->is_state(entity_state::on) &&
      (contains_value(supported_modes, ha_attr_color_mode::xy) || 
      contains_value(supported_modes, ha_attr_color_mode::hs) ||
      contains_value(supported_modes, ha_attr_color_mode::rgb) ||
      contains_value(supported_modes, ha_attr_color_mode::rgbw) ||
      contains_value(supported_modes, ha_attr_color_mode::rgbww));

  auto &color_mode = entity->get_attribute(ha_attr_type::color_mode);
  psram_string color_temp = generic_type::disable;
  int min_kelvin = 0, max_kelvin = 0;
  if (contains_value(supported_modes, ha_attr_color_mode::color_temp) &&
      color_temp_kelvin_bounds(entity->get_attribute(ha_attr_type::min_color_temp_kelvin),
                               entity->get_attribute(ha_attr_type::max_color_temp_kelvin), min_kelvin, max_kelvin)) {
    if (color_mode == ha_attr_color_mode::color_temp) {
      const auto slider = color_temp_kelvin_slider(
          entity->get_attribute(ha_attr_type::min_color_temp_kelvin),
          entity->get_attribute(ha_attr_type::max_color_temp_kelvin),
          entity->get_attribute(ha_attr_type::color_temp_kelvin));
      color_temp = slider == "disable" ? psram_string(generic_type::disable) : psram_string(slider.c_str());
    } else {
      color_temp = entity_state::unknown;
    }
  } else {
    color_temp = generic_type::disable;
  }

  const bool supports_white = contains_value(supported_modes, ha_attr_color_mode::color_temp) ||
      contains_value(supported_modes, ha_attr_color_mode::hs) ||
      contains_value(supported_modes, ha_attr_color_mode::xy) ||
      contains_value(supported_modes, ha_attr_color_mode::rgb) ||
      contains_value(supported_modes, ha_attr_color_mode::rgbw) ||
      contains_value(supported_modes, ha_attr_color_mode::rgbww);
  const std::string dot = light_dot_field(entity->get_attribute(ha_attr_type::rgb_color));

  this->command_buffer_
    // entityUpdateDetail~
    .assign("entityUpdateDetail").append(1, SEPARATOR)
    // entity_id~~
    .append("uuid.").append(item->get_uuid()).append(2, SEPARATOR)
    // icon_color~
    .append(item->get_icon_color_str()).append(1, SEPARATOR)
    // switch_val~
    .append(std::to_string(entity->is_state(entity_state::on) ? 1 : 0)).append(1, SEPARATOR)
    // brightness~ (0-100)
    .append(entity->get_attribute(ha_attr_type::brightness, generic_type::disable)).append(1, SEPARATOR)
    // color_temp~ (color temperature value or 'disable')
    .append(color_temp).append(1, SEPARATOR)
    // color~ ('enable' or 'disable')
    .append(enable_color_wheel ? generic_type::enable : generic_type::disable).append(1, SEPARATOR)
    // color_translation~
    .append(get_translation(translation_item::color)).append(1, SEPARATOR)
    // color_temp_translation~
    .append(get_translation(translation_item::color_temp)).append(1, SEPARATOR)
    // brightness_translation~
    .append(get_translation(translation_item::brightness)).append(1, SEPARATOR)
    // effect_supported~ ('enable' or 'disable')
    .append(!entity->get_effects().empty() ?
      generic_type::enable : generic_type::disable).append(1, SEPARATOR)
    // dot~ ('disable' or 'x,y,color565')
    .append(dot).append(1, SEPARATOR)
    // white ('enable' or 'disable')
    .append(supports_white ? generic_type::enable : generic_type::disable);
}

// entityUpdateDetail~{entity_id}~~{icon_color}~{entity_id}~{min_remaining}~{sec_remaining}~{editable}~{action1}~{action2}~{action3}~{label1}~{label2}~{label3}
bool NSPanelLovelace::render_timer_detail_update_(StatefulPageItem *item, bool fallback) {
  if (item == nullptr) return false;

  auto &state = item->get_state();
  bool render = false;
  uint16_t min_remaining = 0, sec_remaining = 0;
  const bool idle = state == entity_state::paused || state == entity_state::idle;

  if (idle) {
    render = parse_timer_duration(item->get_attribute(state == entity_state::paused
      ? ha_attr_type::remaining : ha_attr_type::duration), min_remaining, sec_remaining);
  }
#ifdef USE_TIME
  else if (state == entity_state::active && this->time_id_.has_value()) {
    const auto &finishes_at = item->get_attribute(ha_attr_type::finishes_at);
    tm t{};
    const char *start = finishes_at.c_str();
    const char *end = strptime(start, "%Y-%m-%dT%H:%M:%S", &t);
    int offset_seconds = 0;
    if (finishes_at.size() >= 19 && end == start + 19) {
      // HA may append fractional seconds and an ISO 8601 timezone.
      if (*end == '.') {
        const char *fraction = ++end;
        end += strspn(end, "0123456789");
        if (end == fraction) end = nullptr;
      }
      if (end && *end == 'Z') {
        ++end;
      } else if (end && (*end == '+' || *end == '-')) {
        int sign = *end == '+' ? 1 : -1;
        tm offset{};
        end = strptime(end + 1, "%H:%M", &offset);
        if (end && offset.tm_hour <= 23 && offset.tm_min <= 59)
          offset_seconds = sign * (offset.tm_hour * 3600 + offset.tm_min * 60);
        else
          end = nullptr;
      }
    } else {
      end = nullptr;
    }
    if (end == start + finishes_at.size()) {
      ESPTime now = this->time_id_.value()->now();
      ESPTime parsed = ESPTime::from_c_tm(&t, 0);
      const bool valid_date = parsed.fields_in_range(false, false);
      if (valid_date) parsed.recalc_timestamp_utc(false);
      const time_t end = valid_date ? parsed.timestamp - offset_seconds : -1;
      if (now.is_valid() && end != -1) {
        double seconds = std::clamp(difftime(end, now.timestamp), 0.0,
                                    static_cast<double>(UINT16_MAX) * 60 + 59);
        const auto total_seconds = static_cast<uint32_t>(seconds);
        min_remaining = static_cast<uint16_t>(total_seconds / 60);
        sec_remaining = static_cast<uint16_t>(total_seconds % 60);
        render = true;
      }
    }
  }
#endif
  if (!render) {
    this->command_buffer_.clear();
    if (fallback) this->render_current_page_();
    return false;
  }

  this->command_buffer_
    // entityUpdateDetail~
    .assign("entityUpdateDetail").append(1, SEPARATOR)
    // entity_id~~
    .append("uuid.").append(item->get_uuid()).append(2, SEPARATOR)
    // icon_color~
    .append(item->get_icon_color_str()).append(1, SEPARATOR)
    // entity_id~~
    .append("uuid.").append(item->get_uuid()).append(1, SEPARATOR)
    // min_remaining~
    .append(std::to_string(min_remaining)).append(1, SEPARATOR)
    // sec_remaining~
    .append(std::to_string(sec_remaining)).append(1, SEPARATOR)
    // editable~
    .append((idle && 
      item->get_attribute(ha_attr_type::editable) == entity_state::on)
        ? "1" : "0")
    .append(1, SEPARATOR)
    // action1~
    .append(idle ? "" : ha_action_type::pause).append(1, SEPARATOR)
    // action2~
    .append(idle ? ha_action_type::start : ha_action_type::cancel)
    .append(1, SEPARATOR)
    // action3~
    .append(idle ? "" : ha_action_type::finish)
    .append(1, SEPARATOR)
    // label1~
    .append(idle ? "" : get_translation(translation_item::pause_))
    .append(1, SEPARATOR)
    // label2~
    .append(get_translation(idle ? 
      translation_item::start : translation_item::cancel))
    .append(1, SEPARATOR)
    // label3
    .append(idle ? "" : get_translation(translation_item::finish));
  return true;
}

void NSPanelLovelace::render_climate_detail_update_(StatefulPageItem *item) {
  if(item == nullptr) return;
  this->render_climate_detail_update_(item->get_entity(), item->get_uuid());
}

// entityUpdateDetail~{entity_id}~{icon_id}~{icon_color}~(3x)[{heading}~{mode}~{cur_mode}~{modes_res}~]
void NSPanelLovelace::render_climate_detail_update_(Entity *entity, const std::string &uuid) {
  if(entity == nullptr) return;

  uint16_t icon_colour = 64512U;
  auto &state = entity->get_state();
  if (state == entity_state::auto_ ||
      state == entity_state::heat_cool) {
    icon_colour = 1024U;
  } else if (state == entity_state::off ||
      state == entity_state::fan_only) {
    icon_colour = 35921U;
  } else if (state == entity_state::cool) {
    icon_colour = 11487U;
  } else if (state == entity_state::dry) {
    icon_colour = 60897U;
  }

  this->command_buffer_
    // entityUpdateDetail~
    .assign("entityUpdateDetail").append(1, SEPARATOR);

  // entity_id~
  if (!uuid.empty())
    this->command_buffer_.append("uuid.").append(uuid);
  else
    this->command_buffer_.append(entity->get_entity_id());

  this->command_buffer_.append(1, SEPARATOR)
    // icon_id~
    .append(CHAR8_CAST(get_icon(CLIMATE_ICON_MAP, entity->get_state())))
    .append(1, SEPARATOR)
    // icon_color~
    .append(std::to_string(icon_colour)).append(1, SEPARATOR);

  std::vector<ha_attr_type> mode_types = {
    ha_attr_type::preset_modes,
    ha_attr_type::swing_modes,
    ha_attr_type::fan_modes
  };

  for (auto mt : mode_types) {
    const psram_vector<psram_string> *modes_ptr = nullptr;
    if (mt == ha_attr_type::preset_modes) modes_ptr = &entity->get_preset_modes();
    else if (mt == ha_attr_type::swing_modes) modes_ptr = &entity->get_swing_modes();
    else if (mt == ha_attr_type::fan_modes) modes_ptr = &entity->get_fan_modes();
    if (modes_ptr == nullptr || modes_ptr->empty()) continue;
    const auto &modes = *modes_ptr;

    std::string mode_res;
    for (size_t i = 0; i < modes.size(); ++i) {
      if (i) mode_res.append(1, '?');
      std::string item;
      if (mt == ha_attr_type::preset_modes) item = get_translation(modes[i]);
      else item.assign(modes[i].data(), modes[i].size());
      // sanitize per-item: '?'/'~'/control -> '_'
      std::string sanitized;
      sanitized.reserve(item.size());
      for (size_t pos = 0; pos < item.size();) {
        const auto len = utf8_scalar_size(item, pos);
        if (len == 0) { ++pos; continue; }
        const char c = item[pos];
        if (len == 1 && (c == '?' || c == SEPARATOR || static_cast<unsigned char>(c) < 32 || c == 127)) sanitized += '_';
        else sanitized.append(item, pos, len);
        pos += len;
      }
      mode_res.append(sanitized);
    }
    std::string mode_type = to_string(mt);
    mode_type.pop_back();

    this->command_buffer_
      // heading~
      .append(get_translation(mode_type)).append(1, SEPARATOR)
      // mode~
      .append(to_string(mt)).append(1, SEPARATOR)
      // curr_mode~
      .append(entity->get_attribute(to_ha_attr(mode_type))).append(1, SEPARATOR)
      // mode_res~ (mode names separated by '?')
      .append(mode_res).append(1, SEPARATOR);
  }
}

// entityUpdateDetail2~{entity_id}~~{icon_color}~{ha_type}~{state}~{options}~
void NSPanelLovelace::render_input_select_detail_update_(StatefulPageItem *item, bool opening) {
  if(item == nullptr) return;

  const auto label = [](const auto &value) {
    const std::string v(value.data(), value.size());
    std::string result;
    for (size_t pos = 0; pos < v.size();) {
      const auto len = utf8_scalar_size(v, pos);
      if (len == 0 || result.size() + len > 40) break;
      const char c = v[pos];
      if (len == 1 && (c == '?' || c == SEPARATOR || static_cast<unsigned char>(c) < 32 || c == 127)) result += '_';
      else result.append(v, pos, len);
      pos += len;
    }
    return result;
  };
  const std::string &state_src = item->get_state();
  psram_string state(state_src.data(), state_src.size());
  psram_string options;
  const bool submitted = !opening && this->submitted_popup_known_ && !this->submitted_picker_invalid_ &&
      this->submitted_picker_entity_ == item->get_entity() && this->submitted_picker_uuid_ == item->get_uuid();
  const auto &values = submitted ? this->submitted_picker_options_ :
      (item->is_type(entity_type::light) ? item->get_entity()->get_effects() : item->get_entity()->get_selection_options());
  for (const auto &value : values) {
    if (!options.empty()) options += '?';
    {
      std::string lbl = label(value);
      options.append(lbl.data(), lbl.size());
    }
  }
  if (item->is_type(entity_type::media_player)) {
    const auto &source = item->get_attribute(ha_attr_type::source);
    state.assign(source.data(), source.size());
  }
  {
    std::string lbl = label(state);
    state.assign(lbl.data(), lbl.size());
  }

  this->command_buffer_
    // entityUpdateDetail2~
    .assign("entityUpdateDetail2").append(1, SEPARATOR)
    // entity_id~~
    .append("uuid.").append(item->get_uuid()).append(2, SEPARATOR)
    // icon_color~
    .append(item->get_icon_color_str()).append(1, SEPARATOR)
    // ha_type~
    .append(item->get_type()).append(1, SEPARATOR)
    // state~
    .append(state.data(), state.size()).append(1, SEPARATOR)
    // options~
    .append(options.data(), options.size()).append(1, SEPARATOR);
}

// entityUpdateDetail~{entity_id}~~{icon_color}~{switch_val}~{speed}~{speed_max}~{speed_translation}~{preset_mode}~{preset_modes}
void NSPanelLovelace::render_fan_detail_update_(StatefulPageItem *item) {
  if(item == nullptr) return;

  auto speed = item->get_attribute(ha_attr_type::percentage);
  auto percentage_step = item->get_attribute(ha_attr_type::percentage_step);
  auto preset_mode = item->get_attribute(ha_attr_type::preset_mode);
  psram_string preset_modes;
  const auto &pmodes = item->get_entity()->get_preset_modes();
  for (size_t i = 0; i < pmodes.size(); ++i) {
    if (i) preset_modes += '?';
    std::string item(pmodes[i].data(), pmodes[i].size());
    std::string sanitized;
    for (size_t pos = 0; pos < item.size();) {
      const auto len = utf8_scalar_size(item, pos);
      if (len == 0) { ++pos; continue; }
      const char c = item[pos];
      if (len == 1 && (c == '?' || c == SEPARATOR || static_cast<unsigned char>(c) < 32 || c == 127)) sanitized += '_';
      else sanitized.append(item, pos, len);
      pos += len;
    }
    preset_modes.append(sanitized.data(), sanitized.size());
  }

  uint8_t speed_max = 100;
  if (!percentage_step.empty()) {
    float speed_val = 0.0f;
    if (!str_to_float(speed, speed_val) || speed_val < 0.0f || speed_val > 100.0f) speed_val = 0.0f;
    float step_val = 1.0f;
    if (!str_to_float(percentage_step, step_val)) step_val = 1.0f;
    if (step_val < 1.0f) step_val = 1.0f; // avoid divide-by-zero
    speed = esphome::to_string(
      static_cast<uint16_t>(round(speed_val / step_val)));
    speed_max = static_cast<uint16_t>(round(100.0f / step_val));
  }

  this->command_buffer_
    // entityUpdateDetail~
    .assign("entityUpdateDetail").append(1, SEPARATOR)
    // entity_id~~
    .append("uuid.").append(item->get_uuid()).append(2, SEPARATOR)
    // icon_color~
    .append(item->get_icon_color_str()).append(1, SEPARATOR)
    // switch_val~
    .append(esphome::to_string(item->is_state(entity_state::on) ? 1 : 0))
    .append(1, SEPARATOR)
    // speed~
    .append(percentage_step.empty() ? generic_type::disable : speed)
    .append(1, SEPARATOR)
    // speed_max~
    .append(esphome::to_string(speed_max)).append(1, SEPARATOR)
    // speed_translation~
    .append(get_translation(translation_item::speed)).append(1, SEPARATOR)
    // preset_mode~
    .append(preset_mode).append(1, SEPARATOR)
    // preset_modes
    .append(preset_modes.data(), preset_modes.size());
}

void NSPanelLovelace::dump_config() {
  ESP_LOGCONFIG(TAG, "NSPanelLovelace:");
  ESP_LOGCONFIG(TAG, "\tVersion: %s", NSPANEL_LOVELACE_BUILD_VERSION);
  ESP_LOGCONFIG(TAG, "\tRAM: min_heap:%lu psram_used:%zu int_min_free:%zu int_free:%zu int_max_free_blk:%zu",
    esp_get_minimum_free_heap_size(),
    psram_used(),
    heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
    heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
    heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
  ESP_LOGCONFIG(TAG, "\tState: pages:%zu,stateful_items:%zu,entities:%zu",
      this->page_mgr_.page_count(),
      this->stateful_page_items_.size(),
      this->entities_.size());
  ESP_LOGCONFIG(TAG, "\tSubscriptions: count:%d heap_before:%zu heap_after:%zu psram_free_before:%zu psram_free_after:%zu entities:%zu",
      ha_subscription_count,
      this->heap_before_setup_,
      this->heap_after_setup_,
      this->psram_free_before_setup_,
      this->psram_free_after_setup_,
      this->entities_.size());
}

void NSPanelLovelace::send_nextion_command_(const std::string &command) {
  ESP_LOGD(TAG, "Sending: %s", command.c_str());
  this->write_str(command.c_str());
  const uint8_t to_send[3] = {0xFF, 0xFF, 0xFF};
  this->write_array(to_send, sizeof(to_send));
}

void NSPanelLovelace::process_display_command_queue_() {
  this->observe_picker_connection_();
#ifdef USE_NSPANEL_TFT_UPLOAD
  if (this->is_updating_) return;
#endif
  if (this->command_queue_.empty()) return;
  auto frame = std::move(this->command_queue_.front());
  this->command_buffer_.assign(frame.payload);
  this->command_queue_.pop_front();
  ++this->display_queue_revision_;
  if (frame.light_refresh) {
    auto item = this->get_current_page_item_(this->popup_page_current_uuid_);
    if (item != nullptr && !this->popup_is_input_select_ && item->is_type(entity_type::light))
      this->render_light_detail_update_(item);
    this->light_refresh_pending_ = false;
  }

  ESP_LOGD(TAG, "TFT CMD OUT: %s", this->command_buffer_.c_str());
  std::array<uint8_t, 4> crc_data = {
    0x55, 0xBB, 
    static_cast<uint8_t>(command_buffer_.length() & 0xFF),
    static_cast<uint8_t>((command_buffer_.length() >> 8) & 0xFF)
  };
  auto crc = esphome::crc16(crc_data.data(), 4);
  crc = esphome::crc16(
    reinterpret_cast<const uint8_t *>(command_buffer_.c_str()),
    command_buffer_.length(), crc);

  this->write_array(crc_data);
  App.feed_wdt();
  this->write_str(this->command_buffer_.c_str());
  crc_data[0] = static_cast<uint8_t>(crc & 0xFF);
  crc_data[1] = static_cast<uint8_t>((crc >> 8) & 0xFF);
  this->write_array(crc_data.data(), 2);
  if (frame.picker_timeout && frame.timeout_generation == this->timeout_generation_) {
    this->retire_sleep_commands_(true);
    this->esp_sleep_timeout_ms_ = 0;
    this->esp_sleep_handoff_pending_ = false;
    this->esp_sleep_cancel_pending_ = false;
  }
  if (frame.popup_transition) {
    if (frame.picker_entity != nullptr && !frame.picker_stale &&
        frame.lifecycle_generation == this->lifecycle_screensaver_generation_)
      this->lifecycle_screensaver_due_ = false;
    this->picker_restore_pending_ = nullptr;
    if (!this->submitted_popup_known_) {
      ++this->legacy_indexed_generation_;
      if (this->button_press_timeout_set_ &&
          (this->button_press_type_ == button_type::modeSelect || this->button_press_type_ == button_type::modeInputSelect ||
           this->button_press_type_ == button_type::modeMediaPlayer) &&
          this->button_press_uuid_.rfind("uuid.", 0) != 0) {
        this->cancel_timeout("btnpr");
        this->button_press_timeout_set_ = false;
        this->button_press_type_.clear();
      }
    }
    if (this->submitted_picker_entity_ != nullptr &&
        (this->button_press_type_ == button_type::modeSelect || this->button_press_type_ == button_type::modeInputSelect ||
         this->button_press_type_ == button_type::modeMediaPlayer ||
         (this->button_press_type_ == button_type::modeLight && this->picker_connection_lost_)) &&
        (this->button_press_uuid_ == "uuid." + this->submitted_picker_uuid_ ||
         this->button_press_uuid_ == this->submitted_picker_entity_->get_entity_id())) {
      this->cancel_timeout("btnpr");
      this->button_press_timeout_set_ = false;
      this->button_press_type_.clear();
    }
    this->submitted_popup_known_ = true;
    this->submitted_picker_entity_ = frame.picker_entity;
    this->submitted_picker_page_ = frame.picker_page;
    this->submitted_picker_timeout_generation_ = frame.timeout_generation;
    this->submitted_picker_uuid_ = std::move(frame.picker_uuid);
    this->submitted_picker_options_ = std::move(frame.picker_options);
    this->submitted_picker_invalid_ = frame.picker_stale;
  }

  this->command_buffer_.clear();
  this->command_last_sent_ = millis();
  if (frame.popup_transition && frame.picker_refresh && !frame.picker_stale &&
      this->popup_is_input_select_ && this->popup_page_current_uuid_ == this->submitted_picker_uuid_ &&
      this->page_mgr_.current_page() == this->submitted_picker_page_ &&
      std::none_of(this->command_queue_.begin(), this->command_queue_.end(),
                   [](const DisplayCommand &queued) { return queued.popup_transition; })) {
    this->render_popup_page_update_(this->get_current_page_item_(this->submitted_picker_uuid_), false, true);
  }
}

bool NSPanelLovelace::send_buffered_command_(bool optional, bool sleep_owned, bool dim_owned, bool unlock_clear, bool light_refresh) {
  if (this->command_buffer_.empty()) return true;
  if (unlock_clear && std::any_of(this->command_queue_.begin(), this->command_queue_.end(),
      [](const DisplayCommand &command) { return command.unlock_clear; })) {
    this->command_buffer_.clear();
    return true;
  }
  if (dim_owned) {
    const auto size = this->command_queue_.size();
    this->command_queue_.erase(std::remove_if(this->command_queue_.begin(), this->command_queue_.end(),
        [](const DisplayCommand &command) { return command.dim_owned; }), this->command_queue_.end());
    if (size != this->command_queue_.size()) ++this->display_queue_revision_;
  }
  static constexpr size_t COMMAND_QUEUE_MAX = 32;
  if (this->command_queue_.size() >= COMMAND_QUEUE_MAX) {
    auto it = this->command_queue_.end();
    if (!optional) {
      it = std::find_if(this->command_queue_.begin(), this->command_queue_.end(),
                        [](const DisplayCommand &c) { return c.optional; });
    }
    if (it == this->command_queue_.end()) {
      ESP_LOGW(TAG, "Display command rejected: queue full");
      this->command_buffer_.clear();
      return false;
    }
    const bool evicted_plain_optional = it->optional && !it->light_refresh;
    this->command_queue_.erase(it);
    if (evicted_plain_optional) {
      this->force_current_page_update_ = true;
      this->force_update_checked_revision_ = this->display_queue_revision_ - 1;
      this->screensaver_status_retry_pending_ = false;
    }
  }
  this->command_queue_.push_back({this->command_buffer_, optional, sleep_owned, dim_owned, unlock_clear});
  this->command_queue_.back().light_refresh = light_refresh;
  ++this->display_queue_revision_;
  this->command_buffer_.clear();
  return true;
}

void NSPanelLovelace::retire_sleep_commands_(bool preserve_pending_direct) {
  if (!preserve_pending_direct) this->direct_timeout_pending_ = false;
  const auto size = this->command_queue_.size();
  this->command_queue_.erase(std::remove_if(this->command_queue_.begin(), this->command_queue_.end(),
      [](const DisplayCommand &command) { return command.sleep_owned; }), this->command_queue_.end());
  if (this->command_queue_.size() != size) ++this->display_queue_revision_;
}

bool NSPanelLovelace::admit_display_batch_(const std::vector<std::string> &commands, bool retire_unlock_clear) {
  constexpr size_t MAX_QUEUE = 32;
  if (commands.size() > MAX_QUEUE) return false;
  size_t reclaimable = 0;
  for (const auto &command : this->command_queue_)
    if (command.light_refresh || (retire_unlock_clear && command.unlock_clear)) ++reclaimable;
  const size_t retained = this->command_queue_.size() - reclaimable;
  size_t victims = commands.size() > MAX_QUEUE - retained ? commands.size() - (MAX_QUEUE - retained) : 0;
  size_t available = 0;
  for (const auto &command : this->command_queue_)
    if (command.optional && !command.light_refresh && !(retire_unlock_clear && command.unlock_clear)) ++available;
  if (victims > available) {
    ESP_LOGW(TAG, "Display batch rejected: queue full");
    return false;
  }
  for (auto &frame : this->command_queue_) frame.picker_refresh = false;
  this->light_refresh_pending_ = false;
  bool evicted_plain_optional = false;
  for (auto it = this->command_queue_.begin(); it != this->command_queue_.end();) {
    if (it->light_refresh || (retire_unlock_clear && it->unlock_clear)) it = this->command_queue_.erase(it);
    else if (victims && it->optional) { evicted_plain_optional = true; it = this->command_queue_.erase(it); --victims; }
    else ++it;
  }
  if (evicted_plain_optional) {
    this->force_current_page_update_ = true;
    this->force_update_checked_revision_ = this->display_queue_revision_ - 1;
    this->screensaver_status_retry_pending_ = false;
  }
  for (const auto &command : commands) this->command_queue_.push_back({command, false});
  if (!commands.empty()) ++this->display_queue_revision_;
  return true;
}

void NSPanelLovelace::notify_on_screensaver(
    const std::string &heading, const std::string &message,
    uint32_t timeout_ms) {
  // Notifications only show on the screensaver; the timeout is their validity
  // window, so they expire unseen rather than appearing after a later return.
  auto page = this->page_mgr_.current_page();
  if (!page || !page->is_type(page_type::screensaver)) return;
  
  if (!this->send_display_command(
    std::string("notify").append(1,SEPARATOR)
      .append(heading).append(1, SEPARATOR)
      .append(message))) return;

  const auto generation = ++this->screensaver_notification_generation_;
  this->screensaver_dismissal_due_ = false;
  this->cancel_timeout("screensaver_notify");
  if (timeout_ms > 0) {
    this->set_timeout("screensaver_notify", timeout_ms, [this, generation]() {
      if (generation != this->screensaver_notification_generation_) return;
      this->screensaver_dismissal_due_ = true;
      this->screensaver_dismissal_checked_revision_ = this->display_queue_revision_ - 1;
    });
  }
}

void NSPanelLovelace::dismiss_screensaver_notification_() {
  auto page = this->page_mgr_.current_page();
  if (!page || !page->is_type(page_type::screensaver)) return;
  if (this->screensaver_dismissal_checked_revision_ == this->display_queue_revision_) return;
  this->screensaver_dismissal_checked_revision_ = this->display_queue_revision_;
  size_t capacity = 32 - this->command_queue_.size();
  for (const auto &command : this->command_queue_) if (command.optional) ++capacity;
  auto *screensaver = static_cast<Screensaver *>(page);
  if (capacity < (screensaver->should_render_status_update() ? 4U : 3U)) return;
  if (this->render_page_batch_(page)) this->screensaver_dismissal_due_ = false;
}

bool NSPanelLovelace::send_display_command(const std::string &command) {
  this->command_buffer_.assign(command);
  const bool admitted = this->send_buffered_command_();
  if (admitted && command.rfind("pageType~", 0) == 0 && !this->command_queue_.empty()) {
    for (auto &frame : this->command_queue_) frame.picker_refresh = false;
    this->command_queue_.back().popup_transition = true;
    this->light_refresh_pending_ = false;
    const auto size = this->command_queue_.size();
    this->command_queue_.erase(std::remove_if(this->command_queue_.begin(), this->command_queue_.end(),
        [](const DisplayCommand &frame) { return frame.light_refresh; }), this->command_queue_.end());
    if (size != this->command_queue_.size()) ++this->display_queue_revision_;
    auto item = this->get_current_page_item_(this->popup_page_current_uuid_);
    if (!this->popup_is_input_select_ && item != nullptr && item->is_type(entity_type::light)) {
      this->popup_page_current_uuid_.clear();
      this->force_current_page_update_ = false;
    }
  }
  return admitted;
}

#ifdef USE_NSPANEL_TFT_UPLOAD
uint16_t NSPanelLovelace::recv_ret_string_(std::string &response, uint32_t timeout, bool recv_flag) {
#ifdef FAKE_TFT_UPLOAD
  response.assign(1, 0x05); //ok response
  return 0U;
#else
  uint16_t ret;
  uint8_t c = 0;
  uint8_t nr_of_ff_bytes = 0;
  uint64_t start;
  bool exit_flag = false;
  bool ff_flag = false;

  start = millis();

  while ((timeout == 0 && this->available()) || millis() - start <= timeout) {
    if (!this->available()) {
      App.feed_wdt();
      continue;
    }

    this->read_byte(&c);
    if (c == 0xFF) {
      nr_of_ff_bytes++;
    } else {
      nr_of_ff_bytes = 0;
      ff_flag = false;
    }

    if (nr_of_ff_bytes >= 3)
      ff_flag = true;

    response += (char)c;
    if (response.size() >= 128) {
      // Upload acks (0x05, "comok") are tiny. A much longer frame means a noisy or
      // wrong-baud line; stop appending so DRAM stays bounded (a no-exceptions build
      // would abort on heap exhaustion rather than just failing the read).
      break;
    }
    if (recv_flag) {
      if (response.find(0x05) != std::string::npos) {
        exit_flag = true;
      }
    }
    App.feed_wdt();
    delay(2);

    if (exit_flag || ff_flag) {
      break;
    }
  }

  if (ff_flag)
    response = response.substr(0, response.length() - 3); // Remove last 3 0xFF

  ret = response.length();
  return ret;
#endif
}

#endif // USE_NSPANEL_TFT_UPLOAD

void NSPanelLovelace::init_display_(int baud_rate) {
  auto *uart = reinterpret_cast<uart::IDFUARTComponent*>(this->parent_);
  uart->set_baud_rate(baud_rate);
  uart->setup();
}

#ifdef USE_TIME
// see: https://esphome.io/components/time/#strftime
// note: Because ESP-IDF doesn't support locale (due to memory constraints),
//       the only way to translate the time is to manually replace the date/time strings
void NSPanelLovelace::update_datetime(const datetime_mode mode, const char *date_format, const char *time_format) {
  ESPTime now = this->time_id_.value()->now();

  if (!now.is_valid()) {
    ESP_LOGW(TAG, "esphome time invalid, using default time");
    now = esphome::ESPTime::from_epoch_utc(0);
  }

  if ((mode & datetime_mode::date) == datetime_mode::date) {
    std::string datefmt(date_format);
    if (datefmt.empty())
      datefmt = this->date_format_;
    // newlib rejects "%-d", causing ESPHome to display "ERROR" instead of the date.
    expand_unpadded_day(datefmt, now.day_of_month);
    auto timestr = now.strftime(datefmt);

    if (this->language_ == "en" || this->language_ == "en-GB") {
      goto skip_date_translate;
    }

    if (datefmt.find("%a", 0) != std::string::npos ||
        datefmt.find("%A", 0) != std::string::npos || 
        datefmt.find("%c", 0) != std::string::npos) {
      switch(now.day_of_week) {
        case 1:
          translate_date_name_pair(timestr, "Sunday",
            get_translation(translation_item::dow_sunday), "Sun",
            get_translation(translation_item::dow_sun));
          break;
        case 2:
          translate_date_name_pair(timestr, "Monday",
            get_translation(translation_item::dow_monday), "Mon",
            get_translation(translation_item::dow_mon));
          break;
        case 3:
          translate_date_name_pair(timestr, "Tuesday",
            get_translation(translation_item::dow_tuesday), "Tue",
            get_translation(translation_item::dow_tue));
          break;
        case 4:
          translate_date_name_pair(timestr, "Wednesday",
            get_translation(translation_item::dow_wednesday), "Wed",
            get_translation(translation_item::dow_wed));
          break;
        case 5:
          translate_date_name_pair(timestr, "Thursday",
            get_translation(translation_item::dow_thursday), "Thu",
            get_translation(translation_item::dow_thu));
          break;
        case 6:
          translate_date_name_pair(timestr, "Friday",
            get_translation(translation_item::dow_friday), "Fri",
            get_translation(translation_item::dow_fri));
          break;
        case 7:
          translate_date_name_pair(timestr, "Saturday",
            get_translation(translation_item::dow_saturday), "Sat",
            get_translation(translation_item::dow_sat));
          break;
        default:
          break;
      }
    }

    if (datefmt.find("%b", 0) != std::string::npos || 
        datefmt.find("%B", 0) != std::string::npos ||
        datefmt.find("%c", 0) != std::string::npos ||
        datefmt.find("%h", 0) != std::string::npos) {
      switch(now.month) {
        case 1:
          translate_date_name_pair(timestr, "January",
            get_translation(translation_item::month_january), "Jan",
            get_translation(translation_item::month_jan));
          break;
        case 2:
          translate_date_name_pair(timestr, "February",
            get_translation(translation_item::month_february), "Feb",
            get_translation(translation_item::month_feb));
          break;
        case 3:
          translate_date_name_pair(timestr, "March",
            get_translation(translation_item::month_march), "Mar",
            get_translation(translation_item::month_mar));
          break;
        case 4:
          translate_date_name_pair(timestr, "April",
            get_translation(translation_item::month_april), "Apr",
            get_translation(translation_item::month_apr));
          break;
        case 5:
          translate_date_name_pair(timestr, "May",
            get_translation(translation_item::month_may), "May",
            get_translation(translation_item::month_may));
          break;
        case 6:
          translate_date_name_pair(timestr, "June",
            get_translation(translation_item::month_june), "Jun",
            get_translation(translation_item::month_jun));
          break;
        case 7:
          translate_date_name_pair(timestr, "July",
            get_translation(translation_item::month_july), "Jul",
            get_translation(translation_item::month_jul));
          break;
        case 8:
          translate_date_name_pair(timestr, "August",
            get_translation(translation_item::month_august), "Aug",
            get_translation(translation_item::month_aug));
          break;
        case 9:
          translate_date_name_pair(timestr, "September",
            get_translation(translation_item::month_september), "Sep",
            get_translation(translation_item::month_sep));
          break;
        case 10:
          translate_date_name_pair(timestr, "October",
            get_translation(translation_item::month_october), "Oct",
            get_translation(translation_item::month_oct));
          break;
        case 11:
          translate_date_name_pair(timestr, "November",
            get_translation(translation_item::month_november), "Nov",
            get_translation(translation_item::month_nov));
          break;
        case 12:
          translate_date_name_pair(timestr, "December",
            get_translation(translation_item::month_december), "Dec",
            get_translation(translation_item::month_dec));
          break;
        default:
          break;
      }
    }
  skip_date_translate:
    this->command_buffer_
      .assign("date").append(1, SEPARATOR)
      .append(timestr);
    this->date_pending_ = !this->send_buffered_command_();
    if (this->date_pending_) this->pending_date_format_ = date_format;
    else this->date_hour_ = now.hour;
  }

  if ((mode & datetime_mode::time) == datetime_mode::time) {
    std::string timefmt(time_format);
    if (timefmt.empty())
      timefmt = this->time_format_;
    expand_unpadded_hour(timefmt, now.hour);

    this->command_buffer_
      .assign("time").append(1, SEPARATOR)
      .append(now.strftime(timefmt));
    this->time_pending_ = !this->send_buffered_command_();
    if (this->time_pending_) this->pending_time_format_ = time_format;
    else { this->now_hour_ = now.hour; this->now_minute_ = now.minute; }
  }
}

void NSPanelLovelace::setup_time_() {
  if (this->time_id_.has_value()) {
    this->time_id_.value()->add_on_time_sync_callback([this] {
      this->update_datetime(datetime_mode::both);
    });
    // Configure a callback to check the time every 1 second
    this->set_interval("check_time", 1000, [this] {
      this->check_time_();
    });
    this->time_configured_ = true;
  } else {
    ESP_LOGW(TAG, "time_id not configured, default time displayed");
  }
}

void NSPanelLovelace::check_time_() {
  if (!this->time_id_.has_value())
    return;

  // Always checked: cheap, and keeps the screensaver clock current whenever it is shown.
  ESPTime now = this->time_id_.value()->now();
  const bool valid = now.is_valid();
  // Retry each rejected frame independently, preserving date-before-time order.
  if (this->date_pending_) {
    auto format = this->pending_date_format_;
    this->update_datetime(datetime_mode::date, format.c_str());
  } else if (valid && now.hour != this->date_hour_) {
    this->update_datetime(datetime_mode::date);
  }
  if (this->time_pending_) {
    auto format = this->pending_time_format_;
    this->update_datetime(datetime_mode::time, "", format.c_str());
  } else if (valid && (now.hour != this->now_hour_ || now.minute != this->now_minute_)) {
    this->update_datetime(datetime_mode::time);
  }
}

#endif

const std::string *NSPanelLovelace::try_replace_uuid_with_entity_id_(const std::string &internal_id) {
  if (internal_id.size() <= 5 || internal_id.compare(0, 5, "uuid.") != 0) return nullptr;
  auto item = this->get_page_item_(internal_id.substr(5));
  return item != nullptr ? &item->get_entity_id() : nullptr;
}

std::string NSPanelLovelace::get_mode_from_index_(const std::string &entity_id, ha_attr_type attr_type,
                                                   const std::string &value) {
  auto entity = this->get_entity_(entity_id);
  if (entity == nullptr) return {};
  const psram_vector<psram_string> *modes_ptr = nullptr;
  if (attr_type == ha_attr_type::preset_modes) modes_ptr = &entity->get_preset_modes();
  else if (attr_type == ha_attr_type::swing_modes) modes_ptr = &entity->get_swing_modes();
  else if (attr_type == ha_attr_type::fan_modes) modes_ptr = &entity->get_fan_modes();
  else if (attr_type == ha_attr_type::hvac_modes) modes_ptr = &entity->get_hvac_modes();
  if (modes_ptr == nullptr || modes_ptr->empty()) return {};
  int index = 0;
  if (!str_to_int(value, index) || index < 0 ||
      static_cast<size_t>(index) >= modes_ptr->size()) return {};
  const auto &m = modes_ptr->at(static_cast<size_t>(index));
  return std::string(m.data(), m.size());
}

void NSPanelLovelace::process_button_press_(
    const std::string &internal_id,
    const std::string &button_type, 
    const std::string &value,
    bool called_from_timeout) {
  if (button_type.empty()) return;

  if (button_type == button_type::bExit) {
    if (internal_id == to_string(page_type::screensaver)) {
      int taps = 0;
      if (str_to_int(value, taps) && taps >= (this->double_tap_to_unlock_ ? 2 : 1))
        this->render_page_(render_page_option::default_page);
    } else if (value.empty() && (internal_id == "popupLight" || internal_id == "popupShutter" ||
        internal_id == "popupThermo" || internal_id == "popupFan" || internal_id == "popupInSel" ||
        internal_id == "popupTimer" || internal_id == "popupNotify")) {
      this->render_current_page_();
    }
    return;
  }

  const auto dispatch_now = [&](bool ha_bound = true) {
    if (ha_bound && !this->observe_picker_connection_()) return false;
    if (called_from_timeout) return true;
    if (internal_id == this->button_press_uuid_ && button_type == this->button_press_type_) {
      this->button_press_value_ = value;
      if (!this->button_press_timeout_set_) {
        if (button_type == button_type::modeLight) this->pending_effect_entity_ = this->submitted_picker_entity_;
        const bool legacy_indexed = !this->submitted_popup_known_ &&
            (button_type == button_type::modeSelect || button_type == button_type::modeInputSelect ||
             button_type == button_type::modeMediaPlayer);
        const auto generation = this->legacy_indexed_generation_;
        const auto connection_generation = this->button_press_connection_generation_;
        this->set_timeout("btnpr", 200, [this, legacy_indexed, generation, ha_bound, connection_generation]() {
          if (ha_bound && (connection_generation != this->button_press_connection_generation_ ||
                           !this->observe_picker_connection_())) return;
          if (legacy_indexed && generation != this->legacy_indexed_generation_) return;
          this->button_press_timeout_set_ = false;
          this->process_button_press_(this->button_press_uuid_, this->button_press_type_,
                                      this->button_press_value_, true);
        });
        this->button_press_timeout_set_ = true;
      }
      return false;
    }
    if (this->button_press_timeout_set_) {
      this->cancel_timeout("btnpr");
      this->button_press_timeout_set_ = false;
    }
    this->button_press_uuid_ = internal_id;
    this->button_press_type_ = button_type;
    this->button_press_ha_ = ha_bound;
    return true;
  };

  auto entity_type = get_entity_type(internal_id);
  std::string entity_id = internal_id;
  
  if (button_type == button_type::modeLight &&
      (!this->observe_picker_connection_() || !this->submitted_popup_known_ || this->submitted_picker_invalid_ ||
       this->submitted_picker_entity_ == nullptr || !this->submitted_picker_entity_->is_type(entity_type::light) ||
       internal_id != "uuid." + this->submitted_picker_uuid_)) return;
  const bool indexed_press = button_type == button_type::modeSelect || button_type == button_type::modeInputSelect ||
      button_type == button_type::modeMediaPlayer;
  if (indexed_press && (!this->observe_picker_connection_() ||
      (this->picker_connection_lost_ && !this->submitted_popup_known_))) return;
  if (entity_type == entity_type::uuid) {
    if (indexed_press) {
      if (!this->submitted_popup_known_ || this->submitted_picker_entity_ == nullptr || internal_id != "uuid." + this->submitted_picker_uuid_ ||
          this->submitted_picker_invalid_) return;
      entity_id = this->submitted_picker_entity_->get_entity_id();
      entity_type = get_entity_type(entity_id);
    } else {
      const auto *resolved_id = this->try_replace_uuid_with_entity_id_(internal_id);
      if (resolved_id == nullptr) return;
      ESP_LOGV(TAG, "Lookup %s -> %s", internal_id.c_str(), resolved_id->c_str());
      entity_id = *resolved_id;
      entity_type = get_entity_type(entity_id);
      if (entity_type == nullptr) return;
    }
  }
  if (indexed_press && this->submitted_popup_known_ &&
      (this->submitted_picker_entity_ == nullptr || entity_id != this->submitted_picker_entity_->get_entity_id() ||
       this->submitted_picker_invalid_)) return;

  const auto dot = entity_id.find('.');
  const bool navigation = entity_type == entity_type::nav_prev || entity_type == entity_type::nav_next ||
      entity_type == entity_type::nav_up || entity_type == entity_type::navigate || entity_type == entity_type::navigate_uuid;
  if (entity_type == nullptr || (!navigation && (dot == std::string::npos || dot + 1 == entity_id.size())) ||
      entity_id.find('\0') != std::string::npos || value.find('\0') != std::string::npos) return;
  if (!navigation && !std::all_of(entity_id.begin() + dot + 1, entity_id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
      })) return;

  // Only validated paths may alter the pending repeat.
  if (button_type == button_type::onOff) {
    if (entity_type != entity_type::light && entity_type != entity_type::switch_ &&
        entity_type != entity_type::input_boolean && entity_type != entity_type::automation &&
        entity_type != entity_type::fan) return;
    if (value == "0" || value == "1") {
      if (!dispatch_now()) return;
      this->call_ha_service_(
        entity_type, 
        value == "1" ? ha_action_type::turn_on : ha_action_type::turn_off, 
        entity_id);
    }
  } 
  // fan, number, input_number
  else if (button_type == button_type::numberSet) {
    if (entity_type == entity_type::fan) {
      auto entity = this->get_entity_(entity_id);
      if (entity == nullptr) return;
      float step = 0.0f;
      if (!str_to_float(entity->get_attribute(ha_attr_type::percentage_step, "0"), step)) return;
      if (step < 0.0f) return;
      if (step > 100.0f) step = 100.0f;
      float val = 0.0f;
      if (!str_to_float(value, val) || val < 0.0f || val > 100.0f) return;
      val *= step;
      if (val > 100.0f) val = 100.0f;
      auto pct = esphome::str_snprintf("%.6f", 11, val);
      
      if (!dispatch_now()) return;
      this->call_ha_service_(
        entity_type, 
        ha_action_type::set_percentage, 
        {{
          {to_string(ha_attr_type::entity_id), entity_id},
          {to_string(ha_attr_type::percentage), pct}
        }});
    } else {
      if (entity_type != entity_type::number && entity_type != entity_type::input_number) return;
      double val = 0.0;
      if (!str_to_double(value, val) || value.find_first_of("xXpP") != std::string::npos) return;
      if (!dispatch_now()) return;
      this->call_ha_service_(
        entity_type, 
        ha_action_type::set_value, 
        {{
          {to_string(ha_attr_type::entity_id), entity_id},
          {to_string(ha_attr_type::value), value}
        }});
    }
  }
  // cover and shutter cards
  else if (button_type == button_type::up) {
    if (entity_type != entity_type::cover) return;
    if (!value.empty()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, ha_action_type::open_cover, entity_id);
  } else if (button_type == button_type::stop) {
    if (entity_type != entity_type::cover) return;
    if (!value.empty()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, ha_action_type::stop_cover, entity_id);
  } else if (button_type == button_type::down) {
    if (entity_type != entity_type::cover) return;
    if (!value.empty()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, ha_action_type::close_cover, entity_id);
  } else if (button_type == button_type::positionSlider) {
    if (entity_type != entity_type::cover) return;
    int pos_val = 0;
    if (!str_to_percentage(value, pos_val)) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, 
      ha_action_type::set_cover_position, 
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::position), std::to_string(pos_val)}
      }});
  } else if (button_type == button_type::tiltOpen) {
    if (entity_type != entity_type::cover) return;
    if (!value.empty()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, ha_action_type::open_cover_tilt, entity_id);
  } else if (button_type == button_type::tiltStop) {
    if (entity_type != entity_type::cover) return;
    if (!value.empty()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, ha_action_type::stop_cover_tilt, entity_id);
  } else if (button_type == button_type::tiltClose) {
    if (entity_type != entity_type::cover) return;
    if (!value.empty()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, ha_action_type::close_cover_tilt, entity_id);
  } else if (button_type == button_type::tiltSlider) {
    if (entity_type != entity_type::cover) return;
    int tilt_val = 0;
    if (!str_to_percentage(value, tilt_val)) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, 
      ha_action_type::set_cover_tilt_position, 
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::tilt_position), std::to_string(tilt_val)}
      }});
  } else if (button_type == button_type::button) {
    if (!value.empty()) return;
    if (entity_type == entity_type::navigate ||
        entity_type == entity_type::navigate_uuid) {
      const auto prefix_size = strlen(entity_type) + 1;
      if (entity_id.size() <= prefix_size || entity_id[prefix_size - 1] != '.') return;
      auto uuid = entity_id.substr(prefix_size);
      if (this->page_mgr_.pages_empty() || this->page_mgr_.find_page(uuid) == nullptr) return;
      if (!dispatch_now(false)) return;
      this->render_page_(uuid);
    } else if (entity_type == entity_type::nav_prev) {
      if (!dispatch_now(false)) return;
      this->render_page_(render_page_option::prev);
    } else if (entity_type == entity_type::nav_next) {
      if (!dispatch_now(false)) return;
      this->render_page_(render_page_option::next);
    } else if (entity_type == entity_type::nav_up) {
      if (!dispatch_now(false)) return;
      this->render_current_page_();
    } else if (
        entity_type == entity_type::scene ||
        entity_type == entity_type::script) {
      if (!dispatch_now()) return;
      this->call_ha_service_(
        entity_type, ha_action_type::turn_on, entity_id);
    } else if (entity_type == entity_type::service) {
      auto entity = this->get_entity_(entity_id);
      if (entity == nullptr || entity->get_ha_service().empty()) return;
      if (!dispatch_now()) return;
      this->call_ha_service_(
        entity->get_ha_service(),
        entity->get_ha_service_data(),
        entity->get_ha_service_data_template());
    } else if (
        entity_type == entity_type::light ||
        entity_type == entity_type::switch_ ||
        entity_type == entity_type::input_boolean ||
        entity_type == entity_type::automation ||
        entity_type == entity_type::fan) {
      if (!dispatch_now()) return;
      this->call_ha_service_(
        entity_type, ha_action_type::toggle, entity_id);
    } else if (
        entity_type == entity_type::button ||
        entity_type == entity_type::input_button) {
      if (!dispatch_now()) return;
      this->call_ha_service_(
        entity_type, ha_action_type::press, entity_id);
    } else if (entity_type == entity_type::input_select) {
      if (!dispatch_now()) return;
      this->call_ha_service_(
        entity_type, ha_action_type::select_next, entity_id);
    } else if (entity_type == entity_type::vacuum) {
      auto entity = this->get_entity_(entity_id);
      if (entity == nullptr) return;
      if (!dispatch_now()) return;
      this->call_ha_service_(entity_type,
        entity->is_state(entity_state::docked) 
          ? ha_action_type::start 
          : ha_action_type::return_to_base,
        entity_id);
    } else if (entity_type == entity_type::lock) {
      auto entity = this->get_entity_(entity_id);
      if (entity == nullptr) return;
      if (!dispatch_now()) return;
      this->call_ha_service_(entity_type,
        entity->is_state(entity_state::locked) 
          ? ha_action_type::unlock 
          : ha_action_type::lock,
        entity_id);
    }
  }
  // media cards
  else if (button_type == button_type::mediaNext) {
    if (entity_type != entity_type::media_player || !value.empty()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, ha_action_type::media_next_track, entity_id);
  } else if (button_type == button_type::mediaBack) {
    if (entity_type != entity_type::media_player || !value.empty()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, ha_action_type::media_previous_track, entity_id);
  } else if (button_type == button_type::mediaPause) {
    if (entity_type != entity_type::media_player || !value.empty()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, ha_action_type::media_play_pause, entity_id);
  } else if (button_type == button_type::mediaOnOff) {
    if (entity_type != entity_type::media_player || !value.empty()) return;
    auto entity = this->get_entity_(entity_id);
    if (entity == nullptr) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type,
      entity->is_state(entity_state::on) 
        ? ha_action_type::turn_off 
        : ha_action_type::turn_on,
      entity_id);
  } else if (button_type == button_type::mediaShuffle) {
    if (entity_type != entity_type::media_player || !value.empty()) return;
    auto entity = this->get_entity_(entity_id);
    if (entity == nullptr) return;
    auto shuffle = entity->get_attribute(ha_attr_type::shuffle);
    if (shuffle.empty()) return;
    shuffle = shuffle == entity_state::off 
      ? entity_state::on : entity_state::off;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type,
      ha_action_type::shuffle_set,
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::shuffle), std::string(shuffle.data(), shuffle.size())}
      }});
  } else if (button_type == button_type::volumeSlider) {
    if (entity_type != entity_type::media_player) return;
    int volume_val = 0;
    if (!str_to_percentage(value, volume_val)) return;
    auto volume = esphome::str_snprintf("%.2f", 7, volume_val * 0.01f);
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type,
      ha_action_type::volume_set,
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::volume_level), volume}
      }});
  } else if (button_type == button_type::speakerSel) {
    if (entity_type != entity_type::media_player || value.empty()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type,
      ha_action_type::select_source,
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::source), value}
      }});
  } else if (button_type == button_type::modeMediaPlayer) {
    if (entity_type != entity_type::media_player) return;
    auto entity = this->get_entity_(entity_id);
    if (entity == nullptr) return;
    const auto &source_list = this->submitted_popup_known_ ? this->submitted_picker_options_ : entity->get_selection_options();
    int index = 0;
    if (!str_to_int(value, index)) return;
    if (source_list.size() <= static_cast<size_t>(index)) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type,
      ha_action_type::select_source,
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::source), std::string(source_list.at(index).data(), source_list.at(index).size())}
      }});
  }
  // light cards
  else if (button_type == button_type::brightnessSlider) {
    if (entity_type != entity_type::light) return;
    if (value.empty()) return;
    int brightness_val = 0;
    if (!str_to_percentage(value, brightness_val)) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, 
      ha_action_type::turn_on, 
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        // scale 0-100 to ha brightness range
        {to_string(ha_attr_type::brightness), std::to_string(
          static_cast<int>(
            scale_value(brightness_val, {0, 100}, {0, 255})
          ))}
      }});
  } else if (button_type == button_type::colorTempSlider) {
    if (entity_type != entity_type::light) return;
    if (value.empty()) return;
    auto entity = this->get_entity_(entity_id);
    if (entity == nullptr) return;
    int temp_val = 0;
    if (!str_to_percentage(value, temp_val)) return;
    int kelvin = 0;
    if (!slider_to_color_temp_kelvin(entity->get_attribute(ha_attr_type::min_color_temp_kelvin),
                                     entity->get_attribute(ha_attr_type::max_color_temp_kelvin),
                                     temp_val, kelvin)) return;
    
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, 
      ha_action_type::turn_on, 
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::color_temp_kelvin), std::to_string(kelvin)}
      }});
  } else if (button_type == button_type::colorWheel) {
    if (entity_type != entity_type::light) return;
    if (value.empty()) return;

    std::array<std::string, 3> xy_tokens;
    if (!split_fixed('|', value, xy_tokens)) return;

    double x = 0.0, y = 0.0;
    float width = 0.0f;
    if (!str_to_double(xy_tokens[0], x) || !str_to_double(xy_tokens[1], y) ||
        !str_to_float(xy_tokens[2], width) || width / 2.0f <= 0.0f ||
        x < 0.0 || x > width || y < 0.0 || y > width) return;
    std::string rgb_str = to_string(xy_to_rgb(x, y, width), ',', '[', ']');

    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, 
      ha_action_type::turn_on, 
      {{
        {to_string(ha_attr_type::entity_id), entity_id}
      }},
      {{
        {to_string(ha_attr_type::rgb_color), rgb_str}
      }});
  } else if (button_type == button_type::white) {
    if (entity_type != entity_type::light) return;
    if (!value.empty()) return;
    auto entity = this->get_entity_(entity_id);
    if (entity == nullptr) return;
    const auto &supported_modes = entity->get_supported_color_modes();
    if (!dispatch_now()) return;

    if (contains_value(supported_modes, ha_attr_color_mode::color_temp)) {
      int min_kelvin = 0, max_kelvin = 0;
      int kelvin = 0;
      if (color_temp_kelvin_bounds(entity->get_attribute(ha_attr_type::min_color_temp_kelvin),
                                   entity->get_attribute(ha_attr_type::max_color_temp_kelvin),
                                   min_kelvin, max_kelvin)) {
        int current_kelvin = 0;
        if (str_to_int(entity->get_attribute(ha_attr_type::color_temp_kelvin), current_kelvin) &&
            current_kelvin >= min_kelvin && current_kelvin <= max_kelvin) {
          kelvin = current_kelvin;
        } else {
          kelvin = min_kelvin + ((max_kelvin - min_kelvin) / 2);
        }
      } else {
        kelvin = 0;
        (void)str_to_int(entity->get_attribute(ha_attr_type::color_temp_kelvin), kelvin);
        if (kelvin <= 0) kelvin = 4000;
      }
      this->call_ha_service_(
        entity_type,
        ha_action_type::turn_on,
        {{
          {to_string(ha_attr_type::entity_id), entity_id},
          {to_string(ha_attr_type::color_temp_kelvin), std::to_string(kelvin)}
        }});
    } else if (contains_value(supported_modes, ha_attr_color_mode::hs) ||
               contains_value(supported_modes, ha_attr_color_mode::xy) ||
               contains_value(supported_modes, ha_attr_color_mode::rgb) ||
               contains_value(supported_modes, ha_attr_color_mode::rgbw) ||
               contains_value(supported_modes, ha_attr_color_mode::rgbww)) {
      this->call_ha_service_(
        entity_type,
        ha_action_type::turn_on,
        {{
          {to_string(ha_attr_type::entity_id), entity_id}
        }},
        {{
          {to_string(ha_attr_type::rgb_color), std::string("[255,255,255]")}
        }});
    } else {
      this->call_ha_service_(
        entity_type,
        ha_action_type::turn_on,
        {{
          {to_string(ha_attr_type::entity_id), entity_id}
        }});
    }
  }
  // thermo/climate card
  else if (button_type == button_type::tempUpd) {
    if (entity_type != entity_type::climate) return;
    int temp_val = 0;
    if (!str_to_int(value, temp_val)) return;
    int high = temp_val;
    if (!ThermostatControls(this->get_entity_(entity_id)).normalize(temp_val, high)) return;
    auto val = esphome::str_snprintf("%.1f", 32, temp_val / 10.0);
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, 
      ha_action_type::set_temperature, 
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::temperature), val}
      }});
  } else if (button_type == button_type::tempUpdHighLow) {
    if (entity_type != entity_type::climate) return;
    std::array<std::string, 2> temp_values;
    if (!split_fixed('|', value, temp_values)) return;
    int temp_high_val = 0;
    int temp_low_val = 0;
    if (!str_to_int(temp_values[0], temp_high_val) ||
        !str_to_int(temp_values[1], temp_low_val) ||
        !ThermostatControls(this->get_entity_(entity_id)).normalize(temp_low_val, temp_high_val)) return;
    auto temp_high = esphome::str_snprintf(
      "%.1f", 32, temp_high_val / 10.0);
    auto temp_low = esphome::str_snprintf(
      "%.1f", 32, temp_low_val / 10.0);
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, 
      ha_action_type::set_temperature, 
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::target_temp_high), temp_high},
        {to_string(ha_attr_type::target_temp_low), temp_low}
      }});
  } else if (button_type == button_type::hvacAction) {
    const icon_char_t *icon;
    if (entity_type != entity_type::climate || !try_get_value(CLIMATE_ICON_MAP, icon, value)) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type, 
      ha_action_type::set_hvac_mode, 
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::hvac_mode), value}
      }});
  } else if (button_type == button_type::modePresetModes || button_type == button_type::modeSwingModes ||
             button_type == button_type::modeFanModes) {
    if (entity_type != entity_type::climate &&
        !(entity_type == entity_type::fan && button_type == button_type::modePresetModes)) return;
    const bool preset = button_type == button_type::modePresetModes;
    const bool swing = button_type == button_type::modeSwingModes;
    const auto mode = this->get_mode_from_index_(entity_id,
        preset ? ha_attr_type::preset_modes : swing ? ha_attr_type::swing_modes : ha_attr_type::fan_modes, value);
    if (mode.empty() || !dispatch_now()) return;
    this->call_ha_service_(entity_type,
        preset ? ha_action_type::set_preset_mode : swing ? ha_action_type::set_swing_mode : ha_action_type::set_fan_mode,
        {{to_string(ha_attr_type::entity_id), entity_id},
         {to_string(preset ? ha_attr_type::preset_mode : swing ? ha_attr_type::swing_mode : ha_attr_type::fan_mode), mode}});
  }
  // alarm card
  else if (
      button_type == button_type::armHome ||
      button_type == button_type::armAway ||
      button_type == button_type::armNight ||
      button_type == button_type::armVacation ||
      button_type == button_type::disarm) {
    if (entity_type != entity_type::alarm_control_panel) return;
    auto action = std::string("alarm_").append(button_type);
    if (value.empty()) {
      if (!dispatch_now()) return;
      this->call_ha_service_(entity_type, action.c_str(), entity_id);
    } else {
      if (!dispatch_now()) return;
      this->call_ha_service_(
        entity_type, action.c_str(), 
        {{
          {to_string(ha_attr_type::entity_id), entity_id},
          {to_string(ha_attr_type::code), value}
        }});
    }
  } else if (button_type == button_type::opnSensorNotify) {
    if (entity_type != entity_type::alarm_control_panel || !value.empty()) return;
    auto entity = this->get_entity_(entity_id);
    if (entity == nullptr) return;
    auto &open_sensors_str = entity->get_attribute(ha_attr_type::open_sensors);
    if (open_sensors_str.empty()) return;
    std::string message;
    message.reserve(open_sensors_str.size());
    std::vector<std::string> open_sensors;
    split_str(',', open_sensors_str, open_sensors);
    // todo: Find a way to populate entitity 'friendly_name' without subscribing to all entities
    for (auto &&sensor : open_sensors) {
      message.append("- ").append(sensor).append("\r\n");
    }
    if (!dispatch_now(false)) return;
    this->render_popup_notify_page_("", "", message);
  }
  // unlock card
  else if (button_type == button_type::cardUnlockUnlock) {
    auto page = this->page_mgr_.current_page();
    if (!page || !page->is_type(page_type::cardUnlock)) return;
    auto card = static_cast<UnlockCard*> (page);
    if (!dispatch_now(false)) return;
    if (!card->check_pin(value)) {
      // The PIN never reaches the screen, so a wrong entry can only be
      // reported by re-rendering: that is also what clears the typed digits.
      page->render(this->command_buffer_);
      this->unlock_clear_pending_ = !this->send_buffered_command_(false, false, false, true);
      return;
    }
    if (card->get_destination().empty()) {
      ESP_LOGW(TAG, "cardUnlock %s has no destination", page->get_uuid().c_str());
      return;
    }
    // find_page() does not filter hidden pages, which is the point here: the
    // destination of an unlock card is normally hidden.
    this->render_page_(card->get_destination());
  }
  // select & input_select
  else if (
      button_type == button_type::modeInputSelect ||
      button_type == button_type::modeSelect) {
    if (entity_type != (button_type == button_type::modeSelect ? entity_type::select : entity_type::input_select)) return;
    auto entity = this->get_entity_(entity_id);
    if (entity == nullptr) return;
    const auto &options = this->submitted_popup_known_ ? this->submitted_picker_options_ : entity->get_selection_options();
    int index = 0;
    if (!str_to_int(value, index) || index < 0 ||
        static_cast<size_t>(index) >= options.size()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type,
      ha_action_type::select_option,
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::option), std::string(options.at(static_cast<size_t>(index)).data(), options.at(static_cast<size_t>(index)).size())}
      }});
  }
  // light
  else if (button_type == button_type::modeLight) {
    if (entity_type != entity_type::light || this->effect_picker_invalid_ || !this->popup_is_input_select_ ||
        this->popup_page_current_uuid_.empty() || internal_id != "uuid." + this->popup_page_current_uuid_) return;
    auto item = this->get_current_page_item_(this->popup_page_current_uuid_);
    if (item == nullptr || item->get_entity_id() != entity_id) return;
    auto entity = this->get_entity_(entity_id);
    if (entity == nullptr) return;
    const auto &effects = this->submitted_picker_options_;
    int index = 0;
    if (!str_to_int(value, index) || index < 0 ||
        static_cast<size_t>(index) >= effects.size()) return;
    if (!dispatch_now()) return;
    this->call_ha_service_(
      entity_type,
      ha_action_type::turn_on,
      {{
        {to_string(ha_attr_type::entity_id), entity_id},
        {to_string(ha_attr_type::effect), std::string(effects.at(static_cast<size_t>(index)).data(), effects.at(static_cast<size_t>(index)).size())}
      }});
  }
  // timer card
  else if (button_type == button_type::timerStart || button_type == button_type::timerCancel ||
           button_type == button_type::timerPause || button_type == button_type::timerFinish) {
    if (entity_type != entity_type::timer) return;
    std::string service(button_type);
    service[5] = '.';
    if (value.empty()) {
      if (!dispatch_now()) return;
      this->call_ha_service_(service, entity_id);
    } else {
      uint16_t minutes, seconds;
      if (button_type != button_type::timerStart || !parse_timer_duration(value, minutes, seconds, true)) return;
      if (!dispatch_now()) return;
      const auto duration = value.compare(0, 3, "00:") == 0
          ? esphome::str_snprintf("%02u:%02u:%02u", 10, static_cast<unsigned>(minutes / 60),
                                 static_cast<unsigned>(minutes % 60), static_cast<unsigned>(seconds))
          : value;
      this->call_ha_service_(service,
        {{
          {to_string(ha_attr_type::entity_id), entity_id},
          {to_string(ha_attr_type::duration), duration}
        }});
    }
  } else {
    ESP_LOGW(TAG, "Unknown button press: id:%s btn:%s val:%s type:%u",
      internal_id.c_str(), button_type.c_str(), value.c_str(), called_from_timeout);
  }
}

StatefulPageItem* NSPanelLovelace::get_page_item_(const std::string &uuid) {
  // use cached version if possible
  if (this->cached_page_item_ != nullptr && 
      this->cached_page_item_->get_uuid() == uuid) 
    return this->cached_page_item_;

  for (auto& item : this->stateful_page_items_) {
    if (item->get_uuid() != uuid) continue;
    return this->cached_page_item_ = item.get();
  }
  return this->cached_page_item_ = nullptr;
}

Entity* NSPanelLovelace::get_entity_(const std::string &entity_id) {
  // use cached version if possible
  if (this->cached_entity_ != nullptr && 
      this->cached_entity_->get_entity_id() == entity_id) 
    return this->cached_entity_;

  for (auto& entity : this->entities_) {
    if (entity->get_entity_id() != entity_id) continue;
    return this->cached_entity_ = entity.get();
  }
  return this->cached_entity_ = nullptr;
}

void NSPanelLovelace::call_ha_service_(
    const std::string &service, const std::string &entity_id) {
  this->call_ha_service_(service, {{to_string(ha_attr_type::entity_id), entity_id}});
}

void NSPanelLovelace::call_ha_service_(
    const char *entity_type, const std::string &action, const std::string &entity_id) {
  this->call_ha_service_(entity_type, action, {{to_string(ha_attr_type::entity_id), entity_id}});
}

void NSPanelLovelace::call_ha_service_(
    const char *entity_type, const std::string &action,
    const std::map<std::string, std::string> &data,
    const std::map<std::string, std::string> &data_template) {
  if (!entity_type) return;
  this->call_ha_service_(
    std::string(entity_type).append(1, '.').append(action),
    data, data_template);
}

void NSPanelLovelace::call_ha_service_(
    const std::string &service,
    const std::map<std::string, std::string> &data,
    const std::map<std::string, std::string> &data_template) {
  api::HomeassistantActionRequest resp;
  // decltype: ESPHome 2026.11 made these fields ProgmemStringRef, constructed explicitly from a StringRef
  resp.service = decltype(resp.service)(esphome::StringRef(service));

#if ESPHOME_LOG_LEVEL >= ESPHOME_LOG_LEVEL_DEBUG
  auto it = data.find(to_string(ha_attr_type::entity_id));
  if (it != data.end())
    ESP_LOGD(TAG, "Call HA: %s -> %s", service.c_str(), it->second.c_str());
  else
    ESP_LOGD(TAG, "Call HA: %s", service.c_str());
#endif
  
  resp.data.init(data.size());
  for (auto &it : data) {
    api::HomeassistantServiceMap kv;
    kv.key = decltype(kv.key)(esphome::StringRef(it.first));

    kv.value = decltype(kv.value)(esphome::StringRef(it.second));
    resp.data.push_back(kv);
  }

  resp.data_template.init(data_template.size());
  for (auto &it : data_template) {
    api::HomeassistantServiceMap kv;
    kv.key = decltype(kv.key)(esphome::StringRef(it.first));

    kv.value = decltype(kv.value)(esphome::StringRef(it.second));
    resp.data_template.push_back(kv);
  }

    api::global_api_server->send_homeassistant_action(resp);
}

void NSPanelLovelace::on_entity_state_update_(
    const std::string &entity_id, esphome::StringRef state
) {
  this->on_entity_attribute_update_(entity_id, to_string(ha_attr_type::state), state);
}

void NSPanelLovelace::on_entity_attribute_update_(
    const std::string &entity_id, const std::string &attr_name, esphome::StringRef attr_value
) {
  auto entity = this->get_entity_(entity_id);
  if (entity == nullptr) return;
  auto ha_attr = to_ha_attr(attr_name);
  if (ha_attr == ha_attr_type::unknown) return;

  const auto previous_effects = ha_attr == ha_attr_type::effect_list && entity->is_type(entity_type::light) ?
      entity->get_effects() : psram_vector<psram_string>{};
  if (ha_attr == ha_attr_type::effect_list && entity->is_type(entity_type::light)) {
    entity->set_attribute(ha_attr, attr_value);
    if (this->picker_connection_lost_ && this->observe_picker_connection_() &&
        std::find(this->fresh_picker_lists_.begin(), this->fresh_picker_lists_.end(), entity) == this->fresh_picker_lists_.end())
      this->fresh_picker_lists_.push_back(entity);
    if (previous_effects != entity->get_effects()) {
      const bool canceled_target = this->popup_is_input_select_ &&
          std::any_of(this->command_queue_.begin(), this->command_queue_.end(), [this, entity](const DisplayCommand &frame) {
            return frame.popup_transition && frame.picker_entity == entity && frame.picker_uuid == this->popup_page_current_uuid_;
          });
      if (canceled_target) {
        // keep popup_page_current_uuid_ - visible popupLight is still current
        this->popup_is_input_select_ = false;
        this->effect_picker_invalid_ = true;
      }
      const auto queued = this->command_queue_.size();
      this->command_queue_.erase(std::remove_if(this->command_queue_.begin(), this->command_queue_.end(),
          [entity](const DisplayCommand &frame) { return frame.picker_entity == entity; }), this->command_queue_.end());
      if (queued != this->command_queue_.size()) ++this->display_queue_revision_;
      if (this->submitted_picker_entity_ == entity) {
        this->submitted_picker_invalid_ = true;
        if (this->submitted_picker_page_ != nullptr && this->submitted_picker_page_ == this->page_mgr_.current_page()) {
          this->picker_restore_pending_ = this->submitted_picker_page_;
          this->picker_restore_checked_revision_ = this->display_queue_revision_ - 1;
          this->picker_restore_timeout_generation_ = this->submitted_picker_timeout_generation_;
          this->submitted_picker_page_ = nullptr;
        }
      }
      if (this->button_press_type_ == button_type::modeLight && this->pending_effect_entity_ == entity) {
        this->cancel_timeout("btnpr");
        this->button_press_timeout_set_ = false;
        this->button_press_type_.clear();
        this->pending_effect_entity_ = nullptr;
      }
    }
  }

  if (ha_attr == ha_attr_type::effect_list && this->popup_is_input_select_ &&
      !this->popup_page_current_uuid_.empty()) {
    auto item = this->get_current_page_item_(this->popup_page_current_uuid_);
    if (item != nullptr && item->is_type(entity_type::light) && item->get_entity() == entity) {
      if (previous_effects != entity->get_effects()) {
        // The visible labels may no longer match the updated indices.
        this->effect_picker_invalid_ = true;
      }
      return;
    }
  }

  const bool indexed_list = (ha_attr == ha_attr_type::options &&
      (entity->is_type(entity_type::select) || entity->is_type(entity_type::input_select))) ||
      (ha_attr == ha_attr_type::source_list && entity->is_type(entity_type::media_player));
  if (indexed_list && this->observe_picker_connection_() &&
      std::find(this->fresh_picker_lists_.begin(), this->fresh_picker_lists_.end(), entity) == this->fresh_picker_lists_.end())
    this->fresh_picker_lists_.push_back(entity);
  const auto previous = indexed_list ? entity->get_selection_options() : psram_vector<psram_string>{};
  if (ha_attr == ha_attr_type::state) {
    entity->set_state(attr_value);
  } else if (ha_attr != ha_attr_type::effect_list || !entity->is_type(entity_type::light)) {
    entity->set_attribute(ha_attr, attr_value);
  }
  // Screensaver consumes the weather entity instead of separate subscriptions.
  if (!this->weather_entity_id_.empty() && entity_id == this->weather_entity_id_ && this->screensaver_ != nullptr) {
    if (ha_attr == ha_attr_type::state) {
      auto item = this->screensaver_->get_item<WeatherItem>(0);
      if (item != nullptr) item->set_icon_by_weather_condition(attr_value);
      this->send_weather_update_command_();
    } else if (ha_attr == ha_attr_type::temperature) {
      auto item = this->screensaver_->get_item<WeatherItem>(0);
      if (item != nullptr) item->set_value(attr_value);
      this->send_weather_update_command_();
    } else if (ha_attr == ha_attr_type::temperature_unit) {
      WeatherItem::temperature_unit = attr_value;
      this->screensaver_->set_items_render_invalid();
      this->send_weather_update_command_();
    }
  }
  if (indexed_list && previous != entity->get_selection_options()) {
    const auto expected = entity->is_type(entity_type::select) ? button_type::modeSelect :
        entity->is_type(entity_type::input_select) ? button_type::modeInputSelect : button_type::modeMediaPlayer;
    if (!this->submitted_popup_known_ && this->button_press_type_ == expected && this->button_press_uuid_ == entity_id) {
      ++this->legacy_indexed_generation_;
      this->cancel_timeout("btnpr");
      this->button_press_timeout_set_ = false;
      this->button_press_type_.clear();
    }
    const bool canceled_target = this->popup_is_input_select_ &&
        std::any_of(this->command_queue_.begin(), this->command_queue_.end(), [this, entity](const DisplayCommand &frame) {
          return frame.popup_transition && frame.picker_entity == entity && frame.picker_uuid == this->popup_page_current_uuid_;
        });
    if (canceled_target) {
      this->popup_page_current_uuid_.clear();
      this->popup_is_input_select_ = false;
    }
    const auto queued = this->command_queue_.size();
    this->command_queue_.erase(std::remove_if(this->command_queue_.begin(), this->command_queue_.end(),
        [entity](const DisplayCommand &frame) { return frame.picker_entity == entity; }), this->command_queue_.end());
    if (queued != this->command_queue_.size()) ++this->display_queue_revision_;
    if (this->submitted_picker_entity_ == entity) {
      this->submitted_picker_invalid_ = true;
      if (this->submitted_picker_page_ != nullptr && this->submitted_picker_page_ == this->page_mgr_.current_page()) {
        this->picker_restore_pending_ = this->submitted_picker_page_;
        this->picker_restore_checked_revision_ = this->display_queue_revision_ - 1;
        this->picker_restore_timeout_generation_ = this->submitted_picker_timeout_generation_;
        this->submitted_picker_page_ = nullptr;
      }
      const auto expected = entity->is_type(entity_type::select) ? button_type::modeSelect :
          entity->is_type(entity_type::input_select) ? button_type::modeInputSelect : button_type::modeMediaPlayer;
      if (this->button_press_type_ == expected &&
          (this->button_press_uuid_ == "uuid." + this->submitted_picker_uuid_ || this->button_press_uuid_ == entity_id)) {
        this->cancel_timeout("btnpr");
        this->button_press_timeout_set_ = false;
        this->button_press_type_.clear();
      }
    }
  }

  ESP_LOGD(TAG, "HA update: %s %s='%s'",
    entity_id.c_str(), attr_name.c_str(), 
    ha_attr == ha_attr_type::state
      ? entity->get_state().c_str()
      : entity->get_attribute(ha_attr).c_str());

  // Tilt is not shown on the tile. Refresh only the matching open cover popup.
  if (ha_attr == ha_attr_type::current_tilt_position && entity->is_type(entity_type::cover)) {
    if (!this->popup_page_current_uuid_.empty()) {
      auto item = this->get_current_page_item_(this->popup_page_current_uuid_);
      if (item != nullptr && item->get_entity_id() == entity_id) {
        this->force_current_page_update_ = true;
        this->force_update_checked_revision_ = this->display_queue_revision_ - 1;
      }
    }
    return;
  }

  // If there are lots of entity attributes that update within a short time
  // then this will queue lots of commands unnecessarily.
  // This re-schedules updates every time one happens within a 200ms period.
  this->set_timeout(entity->get_entity_id().c_str(), 200, [this, entity_id] () {
    if (this->force_current_page_update_ && this->force_update_checked_revision_ != this->display_queue_revision_) return;
    auto page = this->page_mgr_.current_page();
    if (!page) return;

    if (this->screensaver_ != nullptr && 
        page->is_type(page_type::screensaver)) {
      if (this->screensaver_->should_render_status_update(entity_id)) {
        force_current_page_update_ = true;
        this->force_update_checked_revision_ = this->display_queue_revision_ - 1;
      }
      return;
    }

    if (!this->popup_page_current_uuid_.empty()) {
      auto item = this->get_current_page_item_(this->popup_page_current_uuid_);
      if (item != nullptr && item->get_entity_id() == entity_id) {
        this->force_current_page_update_ = true;
        this->force_update_checked_revision_ = this->display_queue_revision_ - 1;
      }
      return;
    }

    // re-render only if the entity is on the currently active card
    for (auto &item : page->get_items()) {
      auto stateful_item = page_item_cast<StatefulPageItem>(item.get());
      if (stateful_item == nullptr) continue;
      
      if (stateful_item->get_entity_id() == entity_id) {
        force_current_page_update_ = true;
      this->force_update_checked_revision_ = this->display_queue_revision_ - 1;
        return;
      }
    }

    auto entity_type = get_entity_type(entity_id);
    // Thermo cards don't have items to check, only a single thermo entity
    // render updates when climate entitites are updated
    if (entity_type == entity_type::climate &&
        page->is_type(page_type::cardThermo)) {
      force_current_page_update_ = true;
      this->force_update_checked_revision_ = this->display_queue_revision_ - 1;
      return;
    }
    else if (entity_type == entity_type::media_player &&
        page->is_type(page_type::cardMedia)) {
      force_current_page_update_ = true;
      this->force_update_checked_revision_ = this->display_queue_revision_ - 1;
      return;
    }
    else if (entity_type == entity_type::alarm_control_panel &&
        page->is_type(page_type::cardAlarm)) {
      force_current_page_update_ = true;
      this->force_update_checked_revision_ = this->display_queue_revision_ - 1;
      return;
    }
    // PowerCard renders its home_entity_id and tiles inline (not as tile
    // items), so the item loop above never matches them; any sensor refresh
    // keeps the existing PowerCard behaviour.
    else if (entity_type == entity_type::sensor &&
        page->is_type(page_type::cardPower)) {
      force_current_page_update_ = true;
      this->force_update_checked_revision_ = this->display_queue_revision_ - 1;
      return;
    }
    // ChartCard also renders its values inline, but only its own entities
    // appear on screen: refresh only when one of them updates.
    else if (entity_type == entity_type::sensor &&
        page->is_type(page_type::cardChart)) {
      auto *chart = static_cast<ChartCard *>(page);
      auto *updated = this->get_entity_(entity_id);
      if (updated != nullptr && chart->uses_entity(updated)) {
        force_current_page_update_ = true;
      this->force_update_checked_revision_ = this->display_queue_revision_ - 1;
        return;
      }
    }
  });
}

void NSPanelLovelace::send_weather_update_command_() {
  if (!this->screensaver_ ||
      this->page_mgr_.current_page() != this->screensaver_)
    return;
  this->screensaver_->render(this->command_buffer_);
  this->send_buffered_command_(true);
}

#ifdef USE_NSPANEL_NATIVE_WEATHER
void NSPanelLovelace::log_weather_forecast_diagnostic_(const char *reason) {
  const uint32_t now = millis();
  if (this->weather_diagnostic_logged_ &&
      static_cast<uint32_t>(now - this->weather_last_diagnostic_ms_) < WEATHER_DIAGNOSTIC_INTERVAL_MS)
    return;
  this->weather_diagnostic_logged_ = true;
  this->weather_last_diagnostic_ms_ = now;
  ESP_LOGW(TAG, "Native weather: %s", reason);
}

void NSPanelLovelace::check_weather_forecast_() {
  if (this->weather_entity_id_.empty()) return;

  // A state subscriber is the only verified signal that the API client is HA
  // rather than a logger-only connection. Actions sent before that subscriber
  // attaches are dropped by ESPHome while still registering a callback.
  const bool ready = api::global_api_server != nullptr &&
    api::global_api_server->is_connected_with_state_subscription();
  if (ready != this->weather_api_ready_) {
    this->weather_api_ready_ = ready;
    this->weather_in_flight_ = false;
    this->weather_pending_slot_ = WEATHER_ACTION_SLOTS;
    if (ready) {
      this->weather_unanswered_ = 0;
      this->weather_next_fetch_ms_ = millis() + WEATHER_CONNECT_DELAY_MS;
    } else {
      this->weather_next_fetch_ms_ = 0;
    }
    return;
  }
  if (!ready) return;

  if (this->weather_in_flight_) {
    if (static_cast<int32_t>(millis() - this->weather_response_deadline_ms_) >= 0) {
      this->weather_in_flight_ = false;
      this->weather_pending_slot_ = WEATHER_ACTION_SLOTS;
      if (this->weather_unanswered_ < WEATHER_MAX_UNANSWERED) ++this->weather_unanswered_;
      this->weather_next_fetch_ms_ = millis() + WEATHER_FETCH_INTERVAL_MS;
      this->log_weather_forecast_diagnostic_("no forecast reply before self-timeout");
    }
    return;
  }

  // Opt in to another bounded try after backoff, but only in a free callback slot.
  if (!this->weather_stall_restart_delay_ms_ && this->weather_unanswered_ >= WEATHER_MAX_UNANSWERED) return;
  if (static_cast<int32_t>(millis() - this->weather_next_fetch_ms_) < 0) return;

  uint8_t slot = WEATHER_ACTION_SLOTS;
  for (uint8_t i = 0; i < WEATHER_ACTION_SLOTS; ++i) {
    const uint8_t candidate = (this->weather_last_slot_ + 1 + i) % WEATHER_ACTION_SLOTS;
    if (!this->weather_slot_used_[candidate] &&
        this->weather_forecast_actions_[candidate] != nullptr) {
      slot = candidate;
      break;
    }
  }
  if (slot == WEATHER_ACTION_SLOTS) {
    this->weather_next_fetch_ms_ = millis() + WEATHER_DIAGNOSTIC_INTERVAL_MS;
    this->log_weather_forecast_diagnostic_("all forecast slots hold unanswered replies");
    return;
  }

  this->weather_slot_used_[slot] = true;
  this->weather_pending_slot_ = slot;
  this->weather_last_slot_ = slot;
  this->weather_in_flight_ = true;
  this->weather_response_deadline_ms_ = millis() + WEATHER_RESPONSE_TIMEOUT_MS;
  // Only dispatch can transition from a free slot to full occupancy.
  if (this->weather_stall_restart_delay_ms_ && this->weather_forecast_slots_full_()) {
    this->weather_stall_restart_deadline_ms_ = millis_64() + this->weather_stall_restart_delay_ms_;
    ESP_LOGI(TAG, "All forecast callback slots occupied; restart armed");
  }
  this->weather_forecast_actions_[slot]->play();
}

bool NSPanelLovelace::weather_forecast_slots_full_() const {
  for (bool used : this->weather_slot_used_) {
    if (!used) return false;
  }
  return true;
}

void NSPanelLovelace::observe_weather_restart_ha_() {
  if (!this->weather_stall_restart_delay_ms_ || this->weather_entity_id_.empty()) return;
  // The public predicate cannot rule out a closing connection or an unprocessed reply.
  if (api::global_api_server == nullptr || !api::global_api_server->is_connected_with_state_subscription()) {
    this->weather_restart_ha_ready_since_ms_.reset();
  } else if (!this->weather_restart_ha_ready_since_ms_.has_value()) {
    this->weather_restart_ha_ready_since_ms_ = millis_64();
  }
}

bool NSPanelLovelace::weather_stall_restart_ready_() const {
#ifdef USE_NSPANEL_TFT_UPLOAD
  if (this->is_updating_ || this->reparse_mode_) return false;
#endif
  return this->weather_stall_restart_deadline_ms_.has_value() &&
         millis_64() >= *this->weather_stall_restart_deadline_ms_ &&
         !this->weather_in_flight_ && this->weather_forecast_slots_full_() &&
         this->weather_restart_ha_ready_since_ms_.has_value() &&
         millis_64() - *this->weather_restart_ha_ready_since_ms_ >= WEATHER_STALL_HA_STABLE_MS;
}

void NSPanelLovelace::check_weather_forecast_stall_() {
  if (this->weather_stall_restart_queued_ || !this->weather_stall_restart_ready_()) return;
  this->weather_stall_restart_queued_ = true;
  // Run the safe shutdown lifecycle outside the component loop.
  this->set_timeout(WEATHER_STALL_RESTART_TIMER, 0, [this]() {
    this->weather_stall_restart_queued_ = false;
    this->observe_weather_restart_ha_();
    if (!this->weather_stall_restart_ready_()) return;
    this->weather_stall_restart_deadline_ms_.reset();
#ifdef USE_NSPANEL_TFT_UPLOAD
    // API teardown can dispatch a TFT upload after safe shutdown starts.
    this->weather_stall_restart_committed_ = true;
#endif
    ESP_LOGW(TAG, "Forecast callback slots still occupied; restarting panel");
    App.safe_reboot();
  });
}

bool NSPanelLovelace::clear_weather_forecast_(uint8_t slot) {
  if (slot >= WEATHER_ACTION_SLOTS) return false;
  if (this->weather_slot_used_[slot] && this->weather_stall_restart_deadline_ms_.has_value()) {
    this->weather_stall_restart_deadline_ms_.reset();
    if (this->weather_stall_restart_queued_) {
      this->cancel_timeout(WEATHER_STALL_RESTART_TIMER);
      this->weather_stall_restart_queued_ = false;
    }
    ESP_LOGI(TAG, "Forecast callback slot freed; restart cancelled");
  }
  this->weather_slot_used_[slot] = false;
  if (!this->weather_in_flight_ || slot != this->weather_pending_slot_) {
    this->log_weather_forecast_diagnostic_("late forecast reply ignored");
    return false;
  }
  const uint32_t now = millis();
  const bool timely = static_cast<int32_t>(now - this->weather_response_deadline_ms_) < 0;
  this->weather_in_flight_ = false;
  this->weather_pending_slot_ = WEATHER_ACTION_SLOTS;
  this->weather_next_fetch_ms_ = now + WEATHER_FETCH_INTERVAL_MS;
  if (timely) {
    this->weather_unanswered_ = 0;
  } else {
    if (this->weather_unanswered_ < WEATHER_MAX_UNANSWERED) ++this->weather_unanswered_;
    this->log_weather_forecast_diagnostic_("late forecast reply ignored");
  }
  return timely;
}

void NSPanelLovelace::apply_weather_forecast(
    ArduinoJson::JsonObjectConst response, uint8_t slot
) {
  if (!this->clear_weather_forecast_(slot)) return;

  std::array<WeatherForecastOutputSlot, WEATHER_FORECAST_SLOT_COUNT> slots{};
  bool accepted = false;
  const auto outer = response["response"].as<ArduinoJson::JsonObjectConst>();
  if (!outer.isNull()) {
    const auto entity = outer[this->weather_entity_id_.c_str()]
      .as<ArduinoJson::JsonObjectConst>();
    const auto forecast = entity["forecast"].as<ArduinoJson::JsonArrayConst>();
    if (!forecast.isNull() && forecast.size() != 0) {
      // JsonObjectConst is borrowed for this callback only; consume it before
      // returning. Build slots now and do not retain borrowed JSON.
      std::vector<WeatherForecastSlotData> entries;
      entries.reserve(forecast.size());
      for (const auto &item : forecast) {
        WeatherForecastSlotData entry;
        const char *datetime = item["datetime"];
        const char *condition = item["condition"];
        if (datetime == nullptr || condition == nullptr) continue;
        if (!weather_datetime_to_local_day(datetime, entry.date_key, entry.weekday))
          continue;
        entry.condition = condition;
        entry.temperature = item["temperature"] | std::nanf("");
        entry.valid = true;
        entries.push_back(std::move(entry));
      }
      build_weather_forecast_slots(entries, this->weather_today_date_key_(), slots);
      accepted = true;
    }
  }
  if (!accepted) {
    this->log_weather_forecast_diagnostic_("daily forecast unavailable");
  }
  // A failed/unsupported daily forecast blanks the forecast slots but never
  // touches the current-condition item or its subscriptions.
  this->publish_weather_slots_(slots);
}

void NSPanelLovelace::handle_weather_forecast_error(
    const std::string &error, uint8_t slot
) {
  if (this->clear_weather_forecast_(slot)) {
    // The forecast the panel was showing has no fresh data: blank the forecast
    // slots only; the current-condition item keeps its last state and subscriptions.
    std::array<WeatherForecastOutputSlot, WEATHER_FORECAST_SLOT_COUNT> slots{};
    this->publish_weather_slots_(slots);
  }
  this->log_weather_forecast_diagnostic_(error.c_str());
}

void NSPanelLovelace::init_weather_forecast_slots() {
  if (this->screensaver_ == nullptr) return;
  for (size_t i = 0; i < WEATHER_FORECAST_SLOT_COUNT; ++i) {
    auto item = this->screensaver_->get_item<WeatherItem>(i + 1);
    if (item != nullptr)
      item->set_forecast_blank();
    this->weather_slot_dates_[i].clear();
  }
}

std::string NSPanelLovelace::weather_today_date_key_() {
  const auto local = ESPTime::from_epoch_local(::time(nullptr));
  char buffer[16] = {};
  snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u", local.year, local.month, local.day_of_month);
  return buffer;
}

void NSPanelLovelace::publish_weather_slots_(
    const std::array<WeatherForecastOutputSlot, WEATHER_FORECAST_SLOT_COUNT> &slots
) {
  if (this->screensaver_ == nullptr) return;
  for (size_t i = 0; i < WEATHER_FORECAST_SLOT_COUNT; ++i) {
    auto item = this->screensaver_->get_item<WeatherItem>(i + 1);
    if (item == nullptr) continue;
    const auto &slot = slots[i];
    if (!slot.filled) {
      // WeatherItem::set_forecast_blank serializes every field empty, so no
      // cached icon, day label or 0.0 temperature can linger on the TFT.
      item->set_forecast_blank();
      this->weather_slot_dates_[i].clear();
      continue;
    }
    item->set_icon_by_weather_condition(slot.condition);
    switch (slot.weekday) {
      case 0: item->set_display_name(get_translation(translation_item::dow_sun)); break;
      case 1: item->set_display_name(get_translation(translation_item::dow_mon)); break;
      case 2: item->set_display_name(get_translation(translation_item::dow_tue)); break;
      case 3: item->set_display_name(get_translation(translation_item::dow_wed)); break;
      case 4: item->set_display_name(get_translation(translation_item::dow_thu)); break;
      case 5: item->set_display_name(get_translation(translation_item::dow_fri)); break;
      case 6: item->set_display_name(get_translation(translation_item::dow_sat)); break;
      default: item->set_display_name("DOW_UNK"); break;
    }
    item->set_value(slot.temperature);
    this->weather_slot_dates_[i] = slot.date_key;
  }
  this->send_weather_update_command_();
}

void NSPanelLovelace::expire_weather_slots_() {
  if (this->screensaver_ == nullptr) return;
  const std::string today = this->weather_today_date_key_();
  if (today.empty()) return;
  bool changed = false;
  for (size_t i = 0; i < WEATHER_FORECAST_SLOT_COUNT; ++i) {
    if (this->weather_slot_dates_[i].empty() ||
        this->weather_slot_dates_[i] >= today)
      continue;
    this->weather_slot_dates_[i].clear();
    auto item = this->screensaver_->get_item<WeatherItem>(i + 1);
    if (item != nullptr)
      item->set_forecast_blank();
    changed = true;
  }
  if (changed) this->send_weather_update_command_();
}
#endif

} // namespace nspanel_lovelace
} // namespace esphome
