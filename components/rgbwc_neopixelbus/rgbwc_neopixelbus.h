#pragma once

#ifdef USE_ESP32

#include "esphome/core/component.h"
#include "esphome/components/light/light_output.h"
#include "esphome/components/light/light_state.h"
#include "esphome/core/preferences.h"
#include <driver/rmt_tx.h>
#include <cmath>
#include <vector>

namespace esphome {
#ifdef USE_RGBWC_TIZEN_HTTP
namespace web_server_base {
class WebServerBase;
}
#endif
namespace rgbwc_neopixelbus {

class TizenHttpApi;

// Picture settings of the Tizen ambilight app, changed from the TV and saved to flash
struct TizenSettings {
  uint8_t brightness;
  uint8_t wb[3];
  float gamma;
  float saturation;
  uint32_t smoothing;
  bool power;
  uint8_t led_mode;  // 0 = plain (normal light), 1 = dynamic (TV picture)
};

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

  /// Receive frames from the Tizen ambilight app (github.com/exzos28/tizen-os-ambilight)
  void set_tizen_ambilight(bool bottom, bool reversed, uint32_t smoothing, float gamma, uint32_t timeout,
                           bool only_when_on) {
    tizen_enabled = true;
    tizen_bottom = bottom;
    tizen_reversed = reversed;
    tizen.smoothing = smoothing;
    tizen.gamma = gamma;
    tizen_timeout = timeout;
    tizen_only_when_on = only_when_on;
  }
#ifdef USE_RGBWC_TIZEN_HTTP
  void set_web_server_base(web_server_base::WebServerBase *base) { web_server = base; }
#endif

 private:
  friend class TizenHttpApi;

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

  // Realtime input from WLED or Tizen ambilight, overrides the normal light state while data arrives
  uint16_t wled_port = 0;
  bool wled_only_when_on = false;
  int wled_socket = -1;

  bool tizen_enabled = false;
  bool tizen_bottom = false;
  bool tizen_reversed = false;
  bool tizen_only_when_on = false;
  uint32_t tizen_timeout = 3000;
  TizenSettings tizen = {255, {255, 255, 255}, 2.2f, 1.0f, 200, true, 1};
  ESPPreferenceObject tizen_pref;
  uint8_t gamma_table[256];
  uint32_t frames_rx = 0;
  uint32_t last_frame = 0;
  uint32_t config_rev = 1;
  uint32_t identify_until = 0;
#ifdef USE_RGBWC_TIZEN_HTTP
  web_server_base::WebServerBase *web_server = nullptr;
#endif
  int tizen_socket = -1;
  int discovery_socket = -1;

  bool sockets_open = false;
  std::vector<uint8_t> packet;
  std::vector<PixelColor> realtime_pixels;   // latest frame
  std::vector<uint16_t> realtime_current;    // smoothed output, 8.8 fixed point per byte
  bool realtime_active = false;
  bool realtime_moving = false;
  uint32_t realtime_last = 0;
  uint32_t realtime_timeout = 0;  // 0 = no timeout
  uint32_t realtime_smoothing = 0;
  uint32_t last_show = 0;
  bool light_on = false;
  uint8_t realtime_brightness = 255;

  void set_color(PixelColor color_state);
  void show_realtime();
  bool wait_idle();
  void transmit();
  void open_sockets();
  bool wled_parse(const uint8_t *data, size_t size);
  void tizen_discovery();
  bool tizen_parse(const uint8_t *data, size_t size);
  void setup_tizen();
  void apply_tizen_settings(const TizenSettings &settings);
  void update_gamma_table();
  void show_identify();
  void set_realtime_pixel(size_t index, uint8_t red, uint8_t green, uint8_t blue, uint8_t white);
  PixelColor calculate_rgb_values();
  PixelColor calculate_cct_values();
};

}  // namespace rgbwc_neopixelbus
}  // namespace esphome

#endif  // USE_ESP32
