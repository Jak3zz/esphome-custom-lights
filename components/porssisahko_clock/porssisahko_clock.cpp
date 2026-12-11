#include "porssisahko_clock.h"

#ifdef USE_ESP32

#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#ifdef USE_NETWORK
#include "esphome/components/network/util.h"
#endif
#include <esp_attr.h>
#include <esp_clk_tree.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace esphome {
namespace porssisahko_clock {

static const char *TAG = "porssisahko_clock";

// WS2812 timings in nanoseconds (same as NeoPixelBus NeoEsp32RmtSpeedWs2812x)
static const uint32_t T0H_NS = 400;
static const uint32_t T0L_NS = 850;
static const uint32_t T1H_NS = 800;
static const uint32_t T1L_NS = 450;
static const uint32_t RESET_NS = 300000;

static const size_t BYTES_PER_PIXEL = 3;
static const size_t SYMBOLS_PER_BYTE = 8;
static const size_t SEGMENTS = 12;
static const size_t MAX_RESPONSE_SIZE = 64 * 1024;
static const uint32_t RETRY_INTERVAL = 60 * 1000;

// ---------------------------------------------------------------------------
// Price data parsing
// ---------------------------------------------------------------------------

static int64_t days_from_civil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

// Parses "2026-11-14T22:45:00.000Z" or "2026-11-13T00:00:00+02:00"
static bool parse_iso8601(const char *s, const char *end, int64_t &out) {
  int year, month, day, hour, minute, second;
  if (end - s < 19 || sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d", &year, &month, &day, &hour, &minute, &second) != 6) {
    return false;
  }
  const char *p = s + 19;
  if (p < end && *p == '.') {
    do {
      p++;
    } while (p < end && *p >= '0' && *p <= '9');
  }
  int offset = 0;
  if (p < end && (*p == '+' || *p == '-')) {
    int offset_hour = 0, offset_minute = 0;
    if (sscanf(p + 1, "%2d:%2d", &offset_hour, &offset_minute) >= 1) {
      offset = (offset_hour * 3600 + offset_minute * 60) * (*p == '-' ? -1 : 1);
    }
  }
  out = days_from_civil(year, month, day) * 86400 + hour * 3600 + minute * 60 + second - offset;
  return true;
}

static bool is_quote(char c) { return c == '"' || c == '\''; }

// Finds the value of a quoted key inside one object. Returns false if the key is missing.
// value/value_end point to the value text without surrounding quotes.
static bool find_value(const char *begin, const char *end, const char *key, const char *&value,
                       const char *&value_end) {
  size_t key_len = strlen(key);
  for (const char *p = begin + 1; p + key_len < end; p++) {
    if (memcmp(p, key, key_len) != 0 || !is_quote(p[-1]) || p[key_len] != p[-1]) {
      continue;
    }
    const char *v = p + key_len + 1;
    while (v < end && (*v == ' ' || *v == ':')) {
      v++;
    }
    if (v < end && is_quote(*v)) {
      char quote = *v++;
      const char *e = v;
      while (e < end && *e != quote) {
        e++;
      }
      value = v;
      value_end = e;
    } else {
      const char *e = v;
      while (e < end && *e != ',' && *e != '}' && *e != ' ') {
        e++;
      }
      value = v;
      value_end = e;
    }
    return value < value_end;
  }
  return false;
}

static bool parse_time_value(const char *value, const char *value_end, int64_t &out) {
  char *num_end;
  double number = strtod(value, &num_end);
  if (num_end == value_end) {
    // Millisecond timestamps are converted to seconds
    out = static_cast<int64_t>(number > 1e11 ? number / 1000 : number);
    return true;
  }
  return parse_iso8601(value, value_end, out);
}

std::vector<PricePoint> parse_prices(const std::string &data, const char *price_key, float price_scale) {
  static const char *const TIME_KEYS[] = {"Timestamp", "startDate", "DateTime"};
  std::vector<PricePoint> result;
  const char *text = data.c_str();
  size_t pos = 0;
  size_t end_pos;

  // Use the innermost object around every '}'
  while ((end_pos = data.find('}', pos)) != std::string::npos) {
    size_t start_pos = data.rfind('{', end_pos);
    size_t prev_pos = pos;
    pos = end_pos + 1;
    // Skip closing braces of wrapper objects whose content was already handled
    if (start_pos == std::string::npos || start_pos < prev_pos) {
      continue;
    }
    const char *begin = text + start_pos;
    const char *end = text + end_pos;

    const char *value, *value_end;
    if (!find_value(begin, end, price_key, value, value_end)) {
      continue;
    }
    char *num_end;
    float price = strtof(value, &num_end);
    if (num_end == value) {
      continue;
    }

    int64_t timestamp;
    bool found_time = false;
    for (const char *time_key : TIME_KEYS) {
      if (find_value(begin, end, time_key, value, value_end) && parse_time_value(value, value_end, timestamp)) {
        found_time = true;
        break;
      }
    }
    if (found_time) {
      result.push_back(PricePoint{timestamp, price * price_scale});
    }
  }
  return result;
}

// ---------------------------------------------------------------------------
// RMT driver
// ---------------------------------------------------------------------------

static uint32_t rmt_resolution_hz() {
  uint32_t freq;
  esp_clk_tree_src_get_freq_hz((soc_module_clk_t) RMT_CLK_SRC_DEFAULT, ESP_CLK_TREE_SRC_FREQ_PRECISION_CACHED, &freq);
  return freq;
}

static rmt_symbol_word_t make_symbol(float ratio, uint32_t high_ns, uint32_t low_ns) {
  rmt_symbol_word_t symbol;
  symbol.level0 = 1;
  symbol.duration0 = static_cast<uint32_t>(ratio * high_ns);
  symbol.level1 = 0;
  symbol.duration1 = static_cast<uint32_t>(ratio * low_ns);
  return symbol;
}

// Converts pixel bytes to RMT symbols (MSB first) and appends the reset pulse
static size_t IRAM_ATTR encoder_callback(const void *data, size_t size, size_t symbols_written, size_t symbols_free,
                                         rmt_symbol_word_t *symbols, bool *done, void *arg) {
  auto *params = static_cast<RmtParams *>(arg);
  const auto *bytes = static_cast<const uint8_t *>(data);
  size_t index = symbols_written / SYMBOLS_PER_BYTE;

  if (index < size) {
    if (symbols_free < SYMBOLS_PER_BYTE) {
      return 0;
    }
    for (size_t i = 0; i < SYMBOLS_PER_BYTE; i++) {
      symbols[i] = (bytes[index] & (1 << (7 - i))) ? params->bit1 : params->bit0;
    }
    return SYMBOLS_PER_BYTE;
  }

  if (symbols_free < 1) {
    return 0;
  }
  symbols[0] = params->reset;
  *done = true;
  return 1;
}

// CIE L* gamma, same as NeoPixelBus NeoGammaCieLabEquationMethod
static uint8_t gamma_cie_lab(uint8_t value) {
  float unit = value / 255.0f;
  float corrected = unit <= 0.08f ? unit / 9.033f : powf((unit + 0.16f) / 1.16f, 3.0f);
  return static_cast<uint8_t>(255.0f * corrected + 0.5f);
}

static RgbColor linear_blend(RgbColor left, RgbColor right, float progress) {
  return RgbColor{static_cast<uint8_t>(left.r + ((static_cast<int16_t>(right.r) - left.r) * progress)),
                  static_cast<uint8_t>(left.g + ((static_cast<int16_t>(right.g) - left.g) * progress)),
                  static_cast<uint8_t>(left.b + ((static_cast<int16_t>(right.b) - left.b) * progress))};
}

// ---------------------------------------------------------------------------
// Component
// ---------------------------------------------------------------------------

void PorssisahkoClock::setup() {
  ESP_LOGCONFIG(TAG, "Setting up clock on GPIO %d", gpio_pin);

  for (int i = 0; i < 256; i++) {
    gamma_table[i] = gamma_cie_lab(i);
  }
  buf = new uint8_t[pixel_count * BYTES_PER_PIXEL]();

  uint32_t resolution = rmt_resolution_hz();
  float ratio = static_cast<float>(resolution) / 1e9f;
  rmt_params.bit0 = make_symbol(ratio, T0H_NS, T0L_NS);
  rmt_params.bit1 = make_symbol(ratio, T1H_NS, T1L_NS);
  // Reset is held low; split it across both halves so it fits the 15-bit duration fields
  uint32_t reset_ticks = static_cast<uint32_t>(ratio * RESET_NS);
  rmt_params.reset.level0 = 0;
  rmt_params.reset.duration0 = reset_ticks / 2;
  rmt_params.reset.level1 = 0;
  rmt_params.reset.duration1 = reset_ticks - reset_ticks / 2;

  rmt_tx_channel_config_t channel_config;
  memset(&channel_config, 0, sizeof(channel_config));
  channel_config.clk_src = RMT_CLK_SRC_DEFAULT;
  channel_config.resolution_hz = resolution;
  channel_config.gpio_num = static_cast<gpio_num_t>(gpio_pin);
  // Two memory blocks so WiFi interrupts do not starve the RMT refill
  channel_config.mem_block_symbols = 2 * SOC_RMT_MEM_WORDS_PER_CHANNEL;
  channel_config.trans_queue_depth = 1;
  if (rmt_new_tx_channel(&channel_config, &rmt_channel) != ESP_OK) {
    ESP_LOGE(TAG, "RMT channel creation failed");
    mark_failed();
    return;
  }

  rmt_simple_encoder_config_t encoder_config;
  memset(&encoder_config, 0, sizeof(encoder_config));
  encoder_config.callback = encoder_callback;
  encoder_config.arg = &rmt_params;
  encoder_config.min_chunk_size = SYMBOLS_PER_BYTE;
  if (rmt_new_simple_encoder(&encoder_config, &rmt_encoder) != ESP_OK) {
    ESP_LOGE(TAG, "RMT encoder creation failed");
    mark_failed();
    return;
  }

  if (rmt_enable(rmt_channel) != ESP_OK) {
    ESP_LOGE(TAG, "RMT channel enable failed");
    mark_failed();
    return;
  }

  show();
}

void PorssisahkoClock::loop() {
#ifdef USE_PORSSISAHKO_CLOCK_HTTP
  if (http_ != nullptr && static_cast<int32_t>(millis() - next_fetch) >= 0) {
#ifdef USE_NETWORK
    if (!network::is_connected()) {
      next_fetch = millis() + 1000;
    } else
#endif
    {
      next_fetch = millis() + (fetch_prices() ? update_interval : RETRY_INTERVAL);
    }
  }
#endif

  // Redraw when the minute changes so the hour marker and hour segments move
  if (time_ != nullptr) {
    ESPTime now = time_->now();
    if (now.is_valid() && now.minute != last_minute) {
      last_minute = now.minute;
      needs_redraw = true;
    }
  }

  if (needs_redraw) {
    needs_redraw = false;
    draw();
  }
}

light::LightTraits PorssisahkoClock::get_traits() {
  auto traits = light::LightTraits();
  traits.set_supported_color_modes({light::ColorMode::BRIGHTNESS});
  return traits;
}

void PorssisahkoClock::write_state(light::LightState *state) {
  is_on = state->current_values.is_on();
  brightness = state->current_values.get_brightness();
  // State goes 0 -> 1 during turn on/off transitions
  fade_level = state->current_values.get_state();
  draw();
}

void PorssisahkoClock::dump_config() {
  ESP_LOGCONFIG(TAG, "Porssisahko clock:");
  ESP_LOGCONFIG(TAG, "  Pin: GPIO%d", gpio_pin);
  ESP_LOGCONFIG(TAG, "  Num LEDs: %d", pixel_count);
  ESP_LOGCONFIG(TAG, "  Price resolution: %s", quarter_resolution ? "15 min" : "60 min");
#ifdef USE_PORSSISAHKO_CLOCK_HTTP
  if (http_ != nullptr) {
    ESP_LOGCONFIG(TAG, "  Price API: %s", url.c_str());
    ESP_LOGCONFIG(TAG, "  Update interval: %" PRIu32 " s", update_interval / 1000);
  }
#endif
}

#ifdef USE_NUMBER
void PorssisahkoClock::set_threshold_number(uint8_t index, number::Number *number) {
  number->add_on_state_callback([this, index](float value) {
    thresholds[index] = value;
    needs_redraw = true;
  });
  if (number->has_state()) {
    thresholds[index] = number->state;
  }
}

void PorssisahkoClock::set_fade_factor_number(number::Number *number) {
  number->add_on_state_callback([this](float value) {
    fade_factor = value;
    needs_redraw = true;
  });
  if (number->has_state()) {
    fade_factor = number->state;
  }
}
#endif

#ifdef USE_SWITCH
void PorssisahkoClock::set_hour_marker_switch(switch_::Switch *sw) {
  sw->add_on_state_callback([this](bool value) {
    hour_marker = value;
    needs_redraw = true;
  });
  hour_marker = sw->state;
}

void PorssisahkoClock::set_fade_switch(switch_::Switch *sw) {
  sw->add_on_state_callback([this](bool value) {
    fade = value;
    needs_redraw = true;
  });
  fade = sw->state;
}
#endif

#ifdef USE_TEXT_SENSOR
void PorssisahkoClock::set_price_text_sensor(text_sensor::TextSensor *sensor) {
  source = SOURCE_TEXT_SENSOR;
  sensor->add_on_state_callback([this](const std::string &value) { set_price_data(value); });
}
#endif

void PorssisahkoClock::set_price_data(const std::string &data, const char *price_key, float price_scale) {
  set_prices(parse_prices(data, price_key, price_scale));
}

void PorssisahkoClock::set_prices(std::vector<PricePoint> &&new_prices) {
  if (new_prices.empty()) {
    ESP_LOGW(TAG, "No prices found in price data");
    return;
  }
  std::sort(new_prices.begin(), new_prices.end(),
            [](const PricePoint &a, const PricePoint &b) { return a.start < b.start; });

  // Detect the price interval (15 min or 60 min) from the smallest step
  int64_t interval = 0;
  for (size_t i = 1; i < new_prices.size(); i++) {
    int64_t step = new_prices[i].start - new_prices[i - 1].start;
    if (step > 0 && (interval == 0 || step < interval)) {
      interval = step;
    }
  }
  price_interval = interval > 0 ? interval : 3600;
  prices = std::move(new_prices);

  ESP_LOGD(TAG, "Got %d prices, interval %d min", static_cast<int>(prices.size()),
           static_cast<int>(price_interval / 60));
  needs_redraw = true;
}

#ifdef USE_PORSSISAHKO_CLOCK_HTTP
bool PorssisahkoClock::fetch_prices() {
  ESP_LOGD(TAG, "Fetching prices from %s", url.c_str());
  auto container = http_->get(url);
  if (container == nullptr) {
    ESP_LOGW(TAG, "Price request failed");
    return false;
  }
  if (!http_request::is_success(container->status_code)) {
    ESP_LOGW(TAG, "Price request failed, HTTP status %d", container->status_code);
    container->end();
    return false;
  }

  std::string body;
  if (container->content_length > 0) {
    body.reserve(std::min(container->content_length, MAX_RESPONSE_SIZE));
  }
  uint8_t chunk[512];
  uint32_t last_data_time = millis();
  while (body.size() < MAX_RESPONSE_SIZE) {
    int read_or_error = container->read(chunk, sizeof(chunk));
    App.feed_wdt();
    yield();
    auto result = http_request::http_read_loop_result(read_or_error, last_data_time, http_->get_timeout(),
                                                      container->is_read_complete());
    if (result == http_request::HttpReadLoopResult::RETRY)
      continue;
    if (result != http_request::HttpReadLoopResult::DATA)
      break;
    body.append(reinterpret_cast<char *>(chunk), read_or_error);
  }
  container->end();

  // porssisahko.net prices are c/kWh, spot-hinta.fi prices are €/kWh
  auto new_prices = source == SOURCE_PORSSISAHKO ? parse_prices(body, "price", 0.01f)
                                                 : parse_prices(body, "PriceWithTax", 1.0f);
  if (new_prices.empty()) {
    ESP_LOGW(TAG, "No prices in response (%d bytes)", static_cast<int>(body.size()));
    return false;
  }
  set_prices(std::move(new_prices));
  return true;
}
#endif

float PorssisahkoClock::price_at(int64_t timestamp) const {
  auto it = std::upper_bound(prices.begin(), prices.end(), timestamp,
                             [](int64_t t, const PricePoint &p) { return t < p.start; });
  if (it == prices.begin()) {
    return NAN;
  }
  --it;
  if (timestamp >= it->start + price_interval) {
    return NAN;
  }
  return it->price;
}

float PorssisahkoClock::hour_average(int64_t hour_start) const {
  float sum = 0;
  int count = 0;
  for (int64_t t = hour_start; t < hour_start + 3600; t += std::min<int64_t>(price_interval, 3600)) {
    float price = price_at(t);
    if (!std::isnan(price)) {
      sum += price;
      count++;
    }
  }
  return count > 0 ? sum / count : NAN;
}

RgbColor PorssisahkoClock::price_color(float price, const float *limits) const {
  if (std::isnan(price)) {
    return missing;
  }
  if (price <= limits[0]) {
    return color_1;
  }
  if (price <= limits[1]) {
    return linear_blend(color_1, color_2, (price - limits[0]) / (limits[1] - limits[0]));
  }
  if (price <= limits[2]) {
    return linear_blend(color_2, color_3, (price - limits[1]) / (limits[2] - limits[1]));
  }
  if (price <= limits[3]) {
    return linear_blend(color_3, color_4, (price - limits[2]) / (limits[3] - limits[2]));
  }
  return color_4;
}

void PorssisahkoClock::set_pixel(uint16_t index, RgbColor color, uint8_t brightness) {
  // Same as NeoPixelBus RgbColor::Dim followed by gamma correction
  uint8_t *p = buf + index * BYTES_PER_PIXEL;
  p[0] = gamma_table[(color.g * (brightness + 1)) >> 8];
  p[1] = gamma_table[(color.r * (brightness + 1)) >> 8];
  p[2] = gamma_table[(color.b * (brightness + 1)) >> 8];
}

void PorssisahkoClock::draw() {
  if (buf == nullptr || rmt_channel == nullptr || is_failed()) {
    return;
  }
  // Previous frame must be fully sent before the buffer is touched again
  if (rmt_tx_wait_all_done(rmt_channel, 1000) != ESP_OK) {
    ESP_LOGE(TAG, "RMT TX timeout");
    status_set_warning();
    return;
  }
  if (!is_on) {
    memset(buf, 0, pixel_count * BYTES_PER_PIXEL);
    show();
    return;
  }

  // get brightness and calibrate
  uint8_t raw_brightness = static_cast<uint8_t>(((brightness * 225) + 30) * fade_level);
  uint16_t leds_per_segment = pixel_count / SEGMENTS;

  ESPTime now{};
  if (time_ != nullptr) {
    now = time_->now();
  }
  if (!now.is_valid()) {
    // No time yet, show all segments as missing
    for (uint16_t i = 0; i < pixel_count; i++) {
      set_pixel(i, missing, raw_brightness);
    }
    show();
    return;
  }

  float limits[4];
  std::copy(thresholds, thresholds + 4, limits);
  if (!(limits[0] < limits[1] && limits[1] < limits[2] && limits[2] < limits[3])) {
    ESP_LOGW(TAG, "Thresholds must be in ascending order");
    std::fill(limits, limits + 4, -10.0f);
  }

  int64_t hour_start = static_cast<int64_t>(now.timestamp) - now.minute * 60 - now.second;
  uint8_t current_led = (now.minute * leds_per_segment) / 60;

  // k = hours from now, the current hour is k = 0
  for (uint8_t k = 0; k < SEGMENTS; k++) {
    int64_t segment_start = hour_start + k * 3600;
    uint8_t segment = (now.hour + k) % SEGMENTS;

    uint8_t segment_brightness = raw_brightness;
    if (fade) {
      float dimmed = raw_brightness - (((raw_brightness / 3) * fade_factor) * k);
      segment_brightness = static_cast<uint8_t>(std::max(dimmed, 0.0f));
    }

    float hour_price = quarter_resolution ? NAN : hour_average(segment_start);
    if (!quarter_resolution) {
      ESP_LOGV(TAG, "Segment %d, price %f", segment, hour_price);
    }

    for (uint16_t i = 0; i < leds_per_segment; i++) {
      RgbColor color;
      if (hour_marker && k == 0 && i == current_led) {
        color = white;
      } else if (quarter_resolution) {
        // Each led shows the price at the middle of its time slice
        int64_t led_time = segment_start + ((2 * i + 1) * 3600) / (2 * leds_per_segment);
        color = price_color(price_at(led_time), limits);
      } else {
        color = price_color(hour_price, limits);
      }

      uint16_t index = ((rotation + segment) * leds_per_segment + i) % pixel_count;
      if (reversed) {
        index = pixel_count - 1 - index;
      }
      set_pixel(index, color, segment_brightness);
    }
  }
  show();
}

void PorssisahkoClock::show() {
  if (rmt_channel == nullptr || rmt_encoder == nullptr) {
    return;
  }
  status_clear_warning();

  rmt_transmit_config_t config;
  memset(&config, 0, sizeof(config));
  if (rmt_transmit(rmt_channel, rmt_encoder, buf, pixel_count * BYTES_PER_PIXEL, &config) != ESP_OK) {
    ESP_LOGE(TAG, "RMT transmit failed");
    status_set_warning();
  }
}

}  // namespace porssisahko_clock
}  // namespace esphome

#endif  // USE_ESP32
