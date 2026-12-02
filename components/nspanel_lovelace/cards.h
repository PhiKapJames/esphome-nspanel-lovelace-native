#pragma once

#include "card_base.h"
#include "defines.h"
#include "entity.h"
#include "page_visitor.h"
#include "types.h"
#include <stdint.h>
#include <string>

namespace esphome {
namespace nspanel_lovelace {

/*
 * =============== GridCard ===============
 */

class GridCard : public Card {
public:
  GridCard(const std::string &uuid) :
      Card(page_type::cardGrid, uuid) {}
  GridCard(const std::string &uuid, const std::string &title) :
      Card(page_type::cardGrid, uuid, title) {}
  GridCard(
      const std::string &uuid, const std::string &title, 
      const uint16_t sleep_timeout) :
      Card(page_type::cardGrid, uuid, title, sleep_timeout) {}
  // virtual ~GridCard() {}

  void accept(PageVisitor& visitor) override;
};

/*
 * =============== EntitiesCard ===============
 */

class EntitiesCard : public Card {
public:
  EntitiesCard(const std::string &uuid) :
      Card(page_type::cardEntities, uuid) {}
  EntitiesCard(const std::string &uuid, const std::string &title) :
      Card(page_type::cardEntities, uuid, title) {}
  EntitiesCard(const std::string &uuid, const std::string &title, const uint16_t sleep_timeout) :
      Card(page_type::cardEntities, uuid, title, sleep_timeout) {}
  // virtual ~EntitiesCard() {}

  void accept(PageVisitor& visitor) override;
};

/*
 * =============== QRCard ===============
 */

class QRCard : public Card {
public:
  QRCard(const std::string &uuid) :
      Card(page_type::cardQR, uuid) {}
  QRCard(const std::string &uuid, const std::string &title) :
      Card(page_type::cardQR, uuid, title) {}
  QRCard(
      const std::string &uuid, const std::string &title, 
      const uint16_t sleep_timeout) :
      Card(page_type::cardQR, uuid, title, sleep_timeout) {}
  // virtual ~QRCard() {}

  void accept(PageVisitor& visitor) override;

  const std::string &get_qr_text() const { return this->qr_text_; }
  void set_qr_text(const std::string &qr_text) { this->qr_text_ = qr_text; }

  std::string &render(std::string &buffer) override;

protected:
  std::string qr_text_;
};

/*
 * =============== AlarmCard ===============
 */

class AlarmCard : public Card, public IEntitySubscriber {
public:
  AlarmCard(const std::string &uuid,
      const std::shared_ptr<Entity> &alarm_entity);
  AlarmCard(const std::string &uuid,
      const std::shared_ptr<Entity> &alarm_entity,
      const std::string &title);
  AlarmCard(const std::string &uuid,
      const std::shared_ptr<Entity> &alarm_entity,
      const std::string &title, const uint16_t sleep_timeout);
  virtual ~AlarmCard();

  void accept(PageVisitor& visitor) override;

  void set_show_keypad(bool show_keypad) { this->show_keypad_ = show_keypad; }
  bool add_arm_button(alarm_arm_action action);

  void on_entity_state_change(const std::string &state) override;
  void on_entity_attribute_change(ha_attr_type attr, const psram_string &value) override;

  std::string &render(std::string &buffer) override;

protected:
  std::shared_ptr<Entity> alarm_entity_;
  bool show_keypad_, status_icon_flashing_;
  std::unique_ptr<AlarmButtonItem> disarm_button_;
  std::unique_ptr<AlarmIconItem> status_icon_;
  std::unique_ptr<AlarmIconItem> info_icon_;
};

/*
 * =============== UnlockCard ===============
 */

// PIN-gated navigation to a hidden card. The HMI has no cardUnlock page: this
// reuses the cardAlarm numpad layout with a single Unlock button, so
// render_type_ is cardAlarm while type_ stays cardUnlock for the press
// handler's page guard. The PIN is never sent to the screen; the panel echoes
// the typed code back and check_pin() compares it on-device.
class UnlockCard : public Card {
public:
  UnlockCard(const std::string &uuid);
  UnlockCard(const std::string &uuid, const std::string &title);
  UnlockCard(
      const std::string &uuid, const std::string &title,
      const uint16_t sleep_timeout);

  void accept(PageVisitor& visitor) override;

  void set_pin(const std::string &pin) { this->pin_ = pin; }
  void set_destination(const std::string &destination) {
    this->destination_ = destination;
  }
  const std::string &get_pin() const { return this->pin_; }
  const std::string &get_destination() const { return this->destination_; }

  // Exact compare on purpose: upstream compares as int, so 0123 would match 123.
  bool check_pin(const std::string &value) const {
    return !this->pin_.empty() && value == this->pin_;
  }

  std::string &render(std::string &buffer) override;

  // rgb565 red, matching the backend's rgb_dec565([255, 0, 0])
  static constexpr uint16_t COLOR_UNLOCK = 0xF800u;

protected:
  void init_items_(const std::string &uuid);

  std::unique_ptr<AlarmButtonItem> unlock_button_;
  std::unique_ptr<AlarmIconItem> status_icon_;
  std::string pin_, destination_;
};

/*
 * =============== ChartCard ===============
 */

// A values-only bar chart. The panel fetches nothing, so every tile entity
// must carry its own pre-formatted value: one template sensor emitting
// "10~20~30", or N sensors holding one number each. The '~'-joined values are
// counted as point tokens (not entities), empty readings are omitted, and the
// block is capped at MAX_TILE_ENTITIES points and at the TFT's command buffer.
class ChartCard : public Card {
public:
  ChartCard(const std::string &uuid);
  ChartCard(const std::string &uuid, const std::string &title);
  ChartCard(
      const std::string &uuid, const std::string &title,
      const uint16_t sleep_timeout);

  void accept(PageVisitor& visitor) override;

  // Beyond MAX_TILE_ENTITIES the extra entities are ignored, so the wire
  // keeps at most 24 bars.
  void add_tile_entity(const std::shared_ptr<Entity> &entity);

  // True if the entity contributes a value point to this chart; used to
  // scope sensor-triggered page refreshes to the card's own entities.
  bool uses_entity(const Entity *entity) const {
    for (const auto &e : this->tile_entities_)
      if (e.get() == entity) return true;
    return false;
  }

  void set_color(const uint16_t color) { this->color_ = color; }
  void set_y_axis_description(const std::string &text) {
    this->y_axis_description_ = text;
  }
  void set_y_axis_ticks(const std::string &ticks) { this->y_axis_ticks_ = ticks; }

  std::string &render(std::string &buffer) override;

  // The HMI chart page has a fixed number of bars.
  static constexpr int MAX_TILE_ENTITIES = 24;
  // The v4.3.3 cardChart page copies the incoming command into a string
  // variable sized 275 ("strCommand", Max. Text Size 275); a longer command is
  // truncated by the TFT and parses as garbage, so the whole entityUpd must fit.
  static constexpr size_t MAX_CHART_COMMAND_BYTES = 275;

protected:
  // rgb565 yellow and the axis labels the upstream backend defaults to, so a
  // card with no chart options sends the same payload as upstream.
  uint16_t color_ = 65504u;
  std::string y_axis_description_ = "Akku [%]";
  std::string y_axis_ticks_ = "25:50:75:100";
  std::vector<std::shared_ptr<Entity>> tile_entities_;
};

/*
 * =============== ThermoCard ===============
 */

class ThermoCard : public Card, public IEntitySubscriber {
public:
  ThermoCard(const std::string &uuid,
      const std::shared_ptr<Entity> &thermo_entity);
  ThermoCard(const std::string &uuid,
      const std::shared_ptr<Entity> &thermo_entity,
      const std::string &title);
  ThermoCard(
      const std::string &uuid,
      const std::shared_ptr<Entity> &thermo_entity,
      const std::string &title, const uint16_t sleep_timeout);
  virtual ~ThermoCard();

  void accept(PageVisitor& visitor) override;

  void configure_temperature_unit();
  Entity *get_thermo_entity() const { return this->thermo_entity_.get(); }

  std::string &render(std::string &buffer) override;

protected:
  std::shared_ptr<Entity> thermo_entity_;
  const icon_char_t* temperature_unit_icon_;
};

/*
 * =============== MediaCard ===============
 */

class MediaCard : public Card, public IEntitySubscriber {
public:
  MediaCard(const std::string &uuid,
      const std::shared_ptr<Entity> &media_entity);
  MediaCard(const std::string &uuid,
      const std::shared_ptr<Entity> &media_entity,
      const std::string &title);
  MediaCard(const std::string &uuid,
      const std::shared_ptr<Entity> &media_entity,
      const std::string &title, 
      const uint16_t sleep_timeout);
  virtual ~MediaCard();

  void accept(PageVisitor& visitor) override;

  std::string &render(std::string &buffer) override;

protected:
  std::shared_ptr<Entity> media_entity_;
};

/*
 * =============== PowerCard ===============
 */

class PowerCard : public Card, public IEntitySubscriber {
public:
  PowerCard(const std::string &uuid,
      const std::shared_ptr<Entity> &home_entity);
  PowerCard(const std::string &uuid,
      const std::shared_ptr<Entity> &home_entity,
      const std::string &title);
  PowerCard(const std::string &uuid,
      const std::shared_ptr<Entity> &home_entity,
      const std::string &title, const uint16_t sleep_timeout);
  virtual ~PowerCard();

  void accept(PageVisitor& visitor) override;

  void on_entity_state_change(const std::string &state) override;
  void on_entity_attribute_change(ha_attr_type attr, const psram_string &value) override;

  std::string &render(std::string &buffer) override;

  // rgb565 grey shown when home entity is unavailable/zero
  static constexpr uint16_t COLOR_INACTIVE = 33808u; // #808080

protected:
  std::shared_ptr<Entity> home_entity_;
  std::string home_value_str_;
  std::string home_ha_unit_;
  const icon_char_t *home_icon_ = icon_t::home;
  uint16_t home_color_ = 17299u;
  bool home_is_active_ = false;

  void update_home_value_();
};

} // namespace nspanel_lovelace
} // namespace esphome