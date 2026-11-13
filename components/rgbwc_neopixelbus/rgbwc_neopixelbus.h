#pragma once

#ifdef USE_ESP32

#include "esphome/core/component.h"
#include "esphome/components/light/light_output.h"
#include <driver/rmt_tx.h>

namespace esphome {
namespace rgbwc_neopixelbus {

// One WS2805 pixel, fields in the order they are sent on the wire
struct PixelColor {
  uint8_t c1;
  uint8_t c2;
  uint8_t c3;
  uint8_t ww;
  uint8_t cw;
};

// RMT symbols used by the encoder callback
struct RmtParams {
  rmt_symbol_word_t bit0;
  rmt_symbol_word_t bit1;
  rmt_symbol_word_t reset;
};

class NeoPixelRgbwc : public light::LightOutput, public Component {
 public:
  NeoPixelRgbwc(uint16_t pixel_count, uint8_t gpio_pin);
  void setup() override;
  light::LightTraits get_traits() override;
  void write_state(light::LightState *state) override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

 private:
  bool rgb_mode = true;

  uint8_t r = 0;
  uint8_t g = 0;
  uint8_t b = 0;
  uint16_t temperature_kelvins = 0;
  uint8_t brightness = 0;

  uint8_t last_r = 0;
  uint8_t last_g = 0;
  uint8_t last_b = 0;
  uint16_t last_temperature = 0;
  uint8_t last_brightness = 0;

  PixelColor off_state = {0, 0, 0, 0, 0};
  PixelColor current_state = {0, 0, 0, 0, 0};

  uint16_t pixel_count;
  uint8_t gpio_pin;

  uint8_t *buf = nullptr;
  rmt_channel_handle_t rmt_channel = nullptr;
  rmt_encoder_handle_t rmt_encoder = nullptr;
  RmtParams rmt_params;

  void set_color(PixelColor color_state);
  PixelColor calculate_rgb_values();
  PixelColor calculate_cct_values();
};

}  // namespace rgbwc_neopixelbus
}  // namespace esphome

#endif  // USE_ESP32
