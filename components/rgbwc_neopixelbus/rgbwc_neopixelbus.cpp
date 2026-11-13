#include "rgbwc_neopixelbus.h"

#ifdef USE_ESP32

#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include <esp_attr.h>
#include <esp_clk_tree.h>
#include <algorithm>
#include <cstring>

namespace esphome {
namespace rgbwc_neopixelbus {

static const char *TAG = "rgbwc_neopixelbus.light";

// WS2805 timings in nanoseconds (same as NeoPixelBus NeoEsp32RmtSpeedWs2805)
static const uint32_t T0H_NS = 300;
static const uint32_t T0L_NS = 790;
static const uint32_t T1H_NS = 790;
static const uint32_t T1L_NS = 300;
static const uint32_t RESET_NS = 300000;  // spec is 280us

static const size_t BYTES_PER_PIXEL = 5;
static const size_t SYMBOLS_PER_BYTE = 8;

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

NeoPixelRgbwc::NeoPixelRgbwc(uint16_t pixel_count, uint8_t gpio_pin)
  : pixel_count(pixel_count),
    gpio_pin(gpio_pin)
{}

void NeoPixelRgbwc::setup() {
  ESP_LOGCONFIG(TAG, "Setting up WS2805 on GPIO %d", gpio_pin);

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

  set_color(off_state);
}

light::LightTraits NeoPixelRgbwc::get_traits() {
  auto traits = light::LightTraits();
  traits.set_supported_color_modes({light::ColorMode::COLOR_TEMPERATURE ,light::ColorMode::RGB , light::ColorMode::BRIGHTNESS});
  traits.set_min_mireds(153.846);
  traits.set_max_mireds(333.333);
  return traits;
}

void NeoPixelRgbwc::write_state(light::LightState *state) {
  if (is_failed()) {
    return;
  }
  if(!state->current_values.is_on()){
    set_color(off_state);
    // Force the next turn on to rewrite the strip
    last_brightness = UINT8_MAX;
  }
  else {
    // Get values from HA
    brightness = static_cast<uint8_t>(state->current_values.get_brightness()*100);
    r = static_cast<uint8_t>(state->current_values.get_red()*255);
    g = static_cast<uint8_t>(state->current_values.get_green()*255);
    b = static_cast<uint8_t>(state->current_values.get_blue()*255);
    temperature_kelvins = static_cast<uint16_t>(state->current_values.get_color_temperature_kelvin());

    //ESP_LOGCONFIG(TAG, "RGB: (%d, %d, %d) CCT: (%d), Brightness: %d", r, g, b, temperature_kelvins, brightness);

    bool rgbChanged = (r != last_r || g != last_g || b != last_b);
    bool temperatureChanged = (temperature_kelvins != last_temperature);
    bool brightnessChanged = (brightness != last_brightness);

    // Dont do anything if nothing has changed
    if (rgbChanged || temperatureChanged || brightnessChanged) {
      // Update RGB mode based on color change
      if (rgbChanged) {
          rgb_mode = true;
          current_state = calculate_rgb_values();
          set_color(current_state);
      }
      else if (temperatureChanged)
      {
          rgb_mode = false;
          current_state = calculate_cct_values();
          set_color(current_state);
      }
      // Handle brightness change
      else if (brightnessChanged) {
          if (rgb_mode) {
              current_state = calculate_rgb_values();
          }
          else {
              current_state = calculate_cct_values();
          }
          set_color(current_state);
      }
      last_r = r;
      last_g = g;
      last_b = b;
      last_temperature = temperature_kelvins;
      last_brightness = brightness;
    }
  }
}

PixelColor NeoPixelRgbwc::calculate_rgb_values() {
    // Calculate scaled brightness once
    uint16_t scaled_brightness = (brightness * 256) / 100;

    // Scale r, g, b based on the brightness
    uint8_t scaled_r = (r * scaled_brightness) >> 8;
    uint8_t scaled_g = (g * scaled_brightness) >> 8;
    uint8_t scaled_b = (b * scaled_brightness) >> 8;

    // Strip color order is GRB
    return PixelColor{scaled_g, scaled_r, scaled_b, 0, 0};
}

PixelColor NeoPixelRgbwc::calculate_cct_values() {
    // Calculate scaled brightness once
    uint16_t scaled_brightness = (brightness * 256) / 100;

    // Clamp to the supported range, transitions can overshoot slightly
    uint16_t kelvins = std::clamp<uint16_t>(temperature_kelvins, 3000, 6499);

    // Calculate CW based on temperature in Kelvin (scaled to 255 range)
    uint8_t cw = static_cast<uint8_t>((static_cast<float>(kelvins - 3000) / (6499 - 3000)) * 255);
    uint8_t ww = 255 - cw;  // WW is the inverse of CW

    // Scale cw and ww (using right shift for efficiency)
    uint8_t scaled_cw = (cw * scaled_brightness) >> 8;
    uint8_t scaled_ww = (ww * scaled_brightness) >> 8;

    return PixelColor{0, 0, 0, scaled_ww, scaled_cw};
}

void NeoPixelRgbwc::dump_config() {
  ESP_LOGCONFIG(TAG, "RGBWC WS2805 light:");
  ESP_LOGCONFIG(TAG, "  Pin: GPIO%d", gpio_pin);
  ESP_LOGCONFIG(TAG, "  Num LEDs: %d", pixel_count);
}

void NeoPixelRgbwc::set_color(PixelColor color_state) {
    if (rmt_channel == nullptr || rmt_encoder == nullptr) {
        return;
    }
    // Previous frame must be fully sent before the buffer is touched
    if (rmt_tx_wait_all_done(rmt_channel, 1000) != ESP_OK) {
        ESP_LOGE(TAG, "RMT TX timeout");
        status_set_warning();
        return;
    }
    status_clear_warning();

    for (int i = 0; i < pixel_count; i++) {
        memcpy(buf + i * BYTES_PER_PIXEL, &color_state, BYTES_PER_PIXEL);
    }

    rmt_transmit_config_t config;
    memset(&config, 0, sizeof(config));
    if (rmt_transmit(rmt_channel, rmt_encoder, buf, pixel_count * BYTES_PER_PIXEL, &config) != ESP_OK) {
        ESP_LOGE(TAG, "RMT transmit failed");
        status_set_warning();
    }
}

}  // namespace rgbwc_neopixelbus
}  // namespace esphome

#endif  // USE_ESP32
