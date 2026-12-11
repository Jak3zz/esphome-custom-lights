#pragma once

#ifdef USE_ESP32

#include "esphome/core/component.h"
#include "esphome/components/light/light_output.h"
#include "esphome/components/light/light_state.h"
#include <driver/rmt_tx.h>
#include <vector>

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
  void loop() override;
  light::LightTraits get_traits() override;
  void write_state(light::LightState *state) override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  /// Listen for WLED UDP realtime data (WARLS, DRGB, DRGBW, DNRGB) on this port
  void set_wled(uint16_t port, bool only_when_on) {
    wled_port = port;
    wled_only_when_on = only_when_on;
  }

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
  bool last_rgb_mode = true;
  bool force_update = true;

  PixelColor off_state = {0, 0, 0, 0, 0};
  PixelColor current_state = {0, 0, 0, 0, 0};

  uint16_t pixel_count;
  uint8_t gpio_pin;

  uint8_t *buf = nullptr;
  rmt_channel_handle_t rmt_channel = nullptr;
  rmt_encoder_handle_t rmt_encoder = nullptr;
  RmtParams rmt_params;

  // WLED realtime
  uint16_t wled_port = 0;
  bool wled_only_when_on = false;
  int wled_socket = -1;
  std::vector<uint8_t> wled_packet;
  std::vector<PixelColor> realtime_pixels;
  bool realtime_active = false;
  uint32_t realtime_last = 0;
  uint32_t realtime_timeout = 0;  // 0 = no timeout
  bool light_on = false;
  uint8_t realtime_brightness = 255;

  void set_color(PixelColor color_state);
  void show_realtime();
  bool wait_idle();
  void transmit();
  void wled_open();
  bool wled_parse(const uint8_t *data, size_t size);
  void set_realtime_pixel(size_t index, uint8_t red, uint8_t green, uint8_t blue, uint8_t white);
  PixelColor calculate_rgb_values();
  PixelColor calculate_cct_values();
};

}  // namespace rgbwc_neopixelbus
}  // namespace esphome

#endif  // USE_ESP32
