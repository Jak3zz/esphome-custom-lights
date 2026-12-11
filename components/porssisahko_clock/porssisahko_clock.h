#pragma once

#ifdef USE_ESP32

#include "esphome/core/component.h"
#include "esphome/components/light/light_output.h"
#include "esphome/components/light/light_state.h"
#include "esphome/components/time/real_time_clock.h"
#ifdef USE_NUMBER
#include "esphome/components/number/number.h"
#endif
#ifdef USE_SWITCH
#include "esphome/components/switch/switch.h"
#endif
#ifdef USE_TEXT_SENSOR
#include "esphome/components/text_sensor/text_sensor.h"
#endif
#ifdef USE_PORSSISAHKO_CLOCK_HTTP
#include "esphome/components/http_request/http_request.h"
#endif
#include <driver/rmt_tx.h>
#include <string>
#include <vector>

namespace esphome {
namespace porssisahko_clock {

struct RgbColor {
  uint8_t r;
  uint8_t g;
  uint8_t b;
};

struct PricePoint {
  int64_t start;  // unix timestamp
  float price;    // €/kWh
};

// RMT symbols used by the encoder callback
struct RmtParams {
  rmt_symbol_word_t bit0;
  rmt_symbol_word_t bit1;
  rmt_symbol_word_t reset;
};

enum PriceSource : uint8_t {
  SOURCE_PORSSISAHKO,
  SOURCE_SPOT_HINTA,
  SOURCE_TEXT_SENSOR,
};

/// Parses price entries from JSON or Python style dict text.
/// Every object containing price_key and one of the time keys becomes one entry.
std::vector<PricePoint> parse_prices(const std::string &data, const char *price_key, float price_scale);

class PorssisahkoClock : public light::LightOutput, public Component {
 public:
  PorssisahkoClock(uint16_t pixel_count, uint8_t gpio_pin) : pixel_count(pixel_count), gpio_pin(gpio_pin) {}

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  light::LightTraits get_traits() override;
  void write_state(light::LightState *state) override;

  void set_time(time::RealTimeClock *time) { time_ = time; }
  void set_quarter_resolution(bool quarter) { quarter_resolution = quarter; }
  void set_layout(uint8_t rotation, bool reversed) {
    this->rotation = rotation;
    this->reversed = reversed;
  }
  void set_thresholds(float t1, float t2, float t3, float t4) {
    thresholds[0] = t1;
    thresholds[1] = t2;
    thresholds[2] = t3;
    thresholds[3] = t4;
  }
  void set_fade_factor(float fade_factor) { this->fade_factor = fade_factor; }
  void set_hour_marker(bool hour_marker) { this->hour_marker = hour_marker; }
  void set_fade(bool fade) { this->fade = fade; }

#ifdef USE_NUMBER
  void set_threshold_number(uint8_t index, number::Number *number);
  void set_fade_factor_number(number::Number *number);
#endif
#ifdef USE_SWITCH
  void set_hour_marker_switch(switch_::Switch *sw);
  void set_fade_switch(switch_::Switch *sw);
#endif
#ifdef USE_TEXT_SENSOR
  void set_price_text_sensor(text_sensor::TextSensor *sensor);
#endif
#ifdef USE_PORSSISAHKO_CLOCK_HTTP
  void set_http_source(http_request::HttpRequestComponent *http, PriceSource source, const std::string &url,
                       uint32_t update_interval) {
    http_ = http;
    this->source = source;
    this->url = url;
    this->update_interval = update_interval;
  }
#endif

  /// Replace price data from text, for use in lambdas
  void set_price_data(const std::string &data, const char *price_key = "PriceWithTax", float price_scale = 1.0f);

 private:
  // G R B on the wire, colors here are real RGB
  RgbColor color_1 = {0, 0, 255};   // blue
  RgbColor color_2 = {0, 255, 0};   // green
  RgbColor color_3 = {255, 255, 0}; // yellow
  RgbColor color_4 = {255, 0, 0};   // red
  RgbColor missing = {80, 80, 80};  // darkgrey
  RgbColor white = {255, 255, 255};

  uint16_t pixel_count;
  uint8_t gpio_pin;
  uint8_t rotation = 7;
  bool reversed = true;
  bool quarter_resolution = true;

  float thresholds[4] = {0.02f, 0.05f, 0.10f, 0.20f};
  float fade_factor = 0.20f;
  bool hour_marker = false;
  bool fade = false;

  time::RealTimeClock *time_ = nullptr;
  std::vector<PricePoint> prices;
  int64_t price_interval = 3600;

  bool is_on = false;
  float brightness = 0.0f;
  float fade_level = 0.0f;
  bool needs_redraw = false;
  int last_minute = -1;

  PriceSource source = SOURCE_TEXT_SENSOR;
#ifdef USE_PORSSISAHKO_CLOCK_HTTP
  http_request::HttpRequestComponent *http_ = nullptr;
  std::string url;
  uint32_t update_interval = 30 * 60 * 1000;
  uint32_t next_fetch = 0;
  bool fetch_prices();
#endif

  uint8_t gamma_table[256];
  uint8_t *buf = nullptr;
  rmt_channel_handle_t rmt_channel = nullptr;
  rmt_encoder_handle_t rmt_encoder = nullptr;
  RmtParams rmt_params;

  void set_prices(std::vector<PricePoint> &&new_prices);
  float price_at(int64_t timestamp) const;
  float hour_average(int64_t hour_start) const;
  RgbColor price_color(float price, const float *limits) const;
  void set_pixel(uint16_t index, RgbColor color, uint8_t brightness);
  void draw();
  void show();
};

}  // namespace porssisahko_clock
}  // namespace esphome

#endif  // USE_ESP32
