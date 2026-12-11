#include "rgbwc_neopixelbus.h"
#include "tizen_http.h"

#ifdef USE_ESP32

#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#ifdef USE_NETWORK
#include "esphome/components/network/util.h"
#endif
#include <esp_attr.h>
#include <esp_clk_tree.h>
#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <lwip/sockets.h>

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

// Tizen ambilight protocol (github.com/exzos28/tizen-os-ambilight, docs/NETWORKING.md)
static const uint16_t TIZEN_DISCOVERY_PORT = 9003;
static const uint16_t TIZEN_FRAME_PORT = 9001;
static const char *const TIZEN_DISCOVER = "AMBILIGHT_DISCOVER";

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

  if (tizen_enabled) {
    setup_tizen();
  }
  set_color(off_state);
}

void NeoPixelRgbwc::setup_tizen() {
  // Settings changed from the TV are kept over restarts, changing the YAML defaults resets them
  char key[48];
  snprintf(key, sizeof(key), "rgbwc_tizen_%d_%.2f_%u", gpio_pin, tizen.gamma, static_cast<unsigned>(tizen.smoothing));
  uint32_t hash = fnv1_hash(key);
  tizen_pref = global_preferences->make_preference<TizenSettings>(hash);
  TizenSettings saved;
  if (tizen_pref.load(&saved)) {
    tizen = saved;
  }
  update_gamma_table();
}

void NeoPixelRgbwc::apply_tizen_settings(const TizenSettings &settings) {
  tizen = settings;
  update_gamma_table();
  tizen_pref.save(&tizen);
  config_rev++;
  ESP_LOGD(TAG, "Ambilight settings: brightness %d, gamma %.2f, saturation %.2f, smoothing %u ms, power %s, mode %d",
           tizen.brightness, tizen.gamma, tizen.saturation, static_cast<unsigned>(tizen.smoothing),
           ONOFF(tizen.power), tizen.led_mode);
}

void NeoPixelRgbwc::update_gamma_table() {
  for (int i = 0; i < 256; i++) {
    gamma_table[i] = static_cast<uint8_t>(powf(i / 255.0f, tizen.gamma) * 255.0f + 0.5f);
  }
}

void NeoPixelRgbwc::show_identify() {
  // Blink white with the white leds, 250 ms on and off
  bool on = ((identify_until - millis()) / 250) % 2 == 1;
  set_color(on ? PixelColor{0, 0, 0, 128, 128} : off_state);
}

void NeoPixelRgbwc::loop() {
  if (identify_until != 0) {
    if (static_cast<int32_t>(millis() - identify_until) < 0) {
      show_identify();
      return;
    }
    identify_until = 0;
    if (realtime_active) {
      show_realtime();
    } else {
      set_color(current_state);
    }
  }
  if (wled_port == 0 && !tizen_enabled) {
    return;
  }
  if (!sockets_open) {
    open_sockets();
    return;
  }

  // Read all queued packets and show only the newest frame
  bool got_frame = false;
  ssize_t len;
  if (wled_socket >= 0) {
    while ((len = recvfrom(wled_socket, packet.data(), packet.size(), 0, nullptr, nullptr)) > 0) {
      if (wled_only_when_on && !light_on) {
        ESP_LOGV(TAG, "WLED packet ignored, light is off");
        continue;
      }
      if (wled_parse(packet.data(), len)) {
        got_frame = true;
      } else {
        ESP_LOGD(TAG, "WLED packet ignored: protocol %d, %d bytes", packet[0], static_cast<int>(len));
      }
    }
  }
  if (discovery_socket >= 0) {
    tizen_discovery();
  }
  if (tizen_socket >= 0) {
    while ((len = recvfrom(tizen_socket, packet.data(), packet.size(), 0, nullptr, nullptr)) > 0) {
      if (tizen_only_when_on && !light_on) {
        ESP_LOGV(TAG, "Ambilight packet ignored, light is off");
        continue;
      }
      if (!tizen.power || tizen.led_mode != 1) {
        ESP_LOGV(TAG, "Ambilight packet ignored, turned off from the TV");
        continue;
      }
      if (tizen_parse(packet.data(), len)) {
        frames_rx++;
        last_frame = millis();
        got_frame = true;
      } else {
        ESP_LOGD(TAG, "Ambilight packet ignored: %d bytes", static_cast<int>(len));
      }
    }
  }

  if (got_frame) {
    if (!realtime_active) {
      ESP_LOGI(TAG, "Realtime started");
      realtime_active = true;
      last_show = millis();
    }
  } else if (realtime_active && realtime_timeout != 0 && millis() - realtime_last > realtime_timeout) {
    ESP_LOGI(TAG, "Realtime ended");
    realtime_active = false;
    std::fill(realtime_pixels.begin(), realtime_pixels.end(), off_state);
    std::fill(realtime_current.begin(), realtime_current.end(), 0);
    set_color(current_state);
    return;
  }

  // Keep drawing while smoothing is still moving towards the latest frame
  if (realtime_active && (got_frame || realtime_moving)) {
    show_realtime();
  }
}

static int open_udp_socket(uint16_t port, bool broadcast) {
  int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) {
    ESP_LOGE(TAG, "Cannot create UDP socket");
    return -1;
  }
  int enable = 1;
  if (broadcast) {
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &enable, sizeof(enable));
  }
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(port);
  if (bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
    ESP_LOGE(TAG, "Cannot bind UDP port %d", port);
    close(fd);
    return -1;
  }
  fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
  return fd;
}

void NeoPixelRgbwc::open_sockets() {
#ifdef USE_NETWORK
  if (!network::is_connected()) {
    return;
  }
#endif
  if (wled_port != 0) {
    wled_socket = open_udp_socket(wled_port, false);
    if (wled_socket >= 0) {
      ESP_LOGI(TAG, "Listening for WLED realtime data on UDP port %d", wled_port);
    }
  }
  if (tizen_enabled) {
    discovery_socket = open_udp_socket(TIZEN_DISCOVERY_PORT, true);
    tizen_socket = open_udp_socket(TIZEN_FRAME_PORT, false);
    if (tizen_socket >= 0) {
      ESP_LOGI(TAG, "Listening for Tizen ambilight on UDP ports %d and %d", TIZEN_DISCOVERY_PORT, TIZEN_FRAME_PORT);
    }
#ifdef USE_RGBWC_TIZEN_HTTP
    // The HTTP server can only start once the network stack is up
    if (web_server != nullptr) {
      web_server->init();
      web_server->add_handler_without_auth(new TizenHttpApi(this));  // NOLINT
      ESP_LOGI(TAG, "Tizen ambilight HTTP API on port %d", web_server->get_port());
    }
#endif
  }

  packet.resize(1500);
  realtime_pixels.assign(pixel_count, off_state);
  realtime_current.assign(pixel_count * BYTES_PER_PIXEL, 0);
  sockets_open = true;
}

// The TV broadcasts "AMBILIGHT_DISCOVER" and streams frames to every host that answers
void NeoPixelRgbwc::tizen_discovery() {
  char message[64];
  struct sockaddr_in from;
  socklen_t from_len = sizeof(from);
  ssize_t len;
  while ((len = recvfrom(discovery_socket, message, sizeof(message) - 1, 0, reinterpret_cast<struct sockaddr *>(&from),
                         &from_len)) > 0) {
    message[len] = '\0';
    // Replies from other receivers contain ':', only answer the request itself
    if (strncmp(message, TIZEN_DISCOVER, strlen(TIZEN_DISCOVER)) != 0 || strchr(message, ':') != nullptr) {
      from_len = sizeof(from);
      continue;
    }

    char ip[64] = "";
#ifdef USE_NETWORK
    for (auto &address : network::get_ip_addresses()) {
      if (address.is_ip4()) {
        address.str_to(ip);
        break;
      }
    }
#endif
    char reply[96];
    int reply_len = snprintf(reply, sizeof(reply), "%s:%s", TIZEN_DISCOVER, ip);
    sendto(discovery_socket, reply, reply_len, 0, reinterpret_cast<struct sockaddr *>(&from), from_len);

    char from_ip[INET_ADDRSTRLEN];
    inet_ntoa_r(from.sin_addr, from_ip, sizeof(from_ip));
    ESP_LOGD(TAG, "Answered ambilight discovery from %s", from_ip);
    from_len = sizeof(from);
  }
}

// Frame: hCount, vCount, then RGB samples clockwise from the top left corner:
// top (left -> right), right (top -> bottom), bottom (right -> left), left (bottom -> top)
bool NeoPixelRgbwc::tizen_parse(const uint8_t *data, size_t size) {
  if (size < 2) {
    return false;
  }
  size_t h = data[0];
  size_t v = data[1];
  if (h == 0 || size < 2 + (h + v) * 6) {
    return false;
  }
  const uint8_t *edge = data + 2 + (tizen_bottom ? (h + v) * 3 : 0);
  // The bottom edge runs right -> left in the frame
  bool flip = tizen_bottom != tizen_reversed;

  // Spread the edge samples over the whole strip with linear interpolation
  uint16_t scaled_brightness = tizen.brightness + 1;
  for (size_t i = 0; i < pixel_count; i++) {
    float pos = (i + 0.5f) * h / pixel_count - 0.5f;
    pos = std::clamp(pos, 0.0f, static_cast<float>(h - 1));
    size_t lo = static_cast<size_t>(pos);
    size_t hi = std::min(lo + 1, h - 1);
    float f = pos - lo;
    float color[3];
    for (size_t c = 0; c < 3; c++) {
      color[c] = edge[lo * 3 + c] * (1 - f) + edge[hi * 3 + c] * f;
    }
    // Saturation around luma, then white balance, gamma and brightness
    float luma = 0.299f * color[0] + 0.587f * color[1] + 0.114f * color[2];
    uint8_t rgb[3];
    for (size_t c = 0; c < 3; c++) {
      float value = (luma + (color[c] - luma) * tizen.saturation) * tizen.wb[c] / 255.0f;
      uint8_t corrected = gamma_table[static_cast<uint8_t>(std::clamp(value, 0.0f, 255.0f) + 0.5f)];
      rgb[c] = (corrected * scaled_brightness) >> 8;
    }
    set_realtime_pixel(flip ? pixel_count - 1 - i : i, rgb[0], rgb[1], rgb[2], 0);
  }

  realtime_last = millis();
  realtime_timeout = tizen_timeout;
  realtime_smoothing = tizen.smoothing;
  return true;
}

// Protocols: https://kno.wled.ge/interfaces/udp-realtime/
bool NeoPixelRgbwc::wled_parse(const uint8_t *data, size_t size) {
  enum { WARLS = 1, DRGB = 2, DRGBW = 3, DNRGB = 4 };
  if (size < 2) {
    return false;
  }
  uint8_t protocol = data[0];
  uint8_t timeout = data[1];
  data += 2;
  size -= 2;

  switch (protocol) {
    case WARLS:
      for (size_t i = 0; i + 4 <= size; i += 4) {
        set_realtime_pixel(data[i], data[i + 1], data[i + 2], data[i + 3], 0);
      }
      break;
    case DRGB:
      for (size_t i = 0; i + 3 <= size; i += 3) {
        set_realtime_pixel(i / 3, data[i], data[i + 1], data[i + 2], 0);
      }
      break;
    case DRGBW:
      for (size_t i = 0; i + 4 <= size; i += 4) {
        set_realtime_pixel(i / 4, data[i], data[i + 1], data[i + 2], data[i + 3]);
      }
      break;
    case DNRGB: {
      if (size < 2) {
        return false;
      }
      size_t start = (data[0] << 8) | data[1];
      for (size_t i = 2; i + 3 <= size; i += 3) {
        set_realtime_pixel(start + (i - 2) / 3, data[i], data[i + 1], data[i + 2], 0);
      }
      break;
    }
    default:
      return false;
  }

  // Timeout is in seconds, 255 keeps realtime mode on until the next restart
  realtime_last = millis();
  realtime_timeout = timeout == UINT8_MAX ? 0 : std::max<uint32_t>(timeout, 1) * 1000;
  realtime_smoothing = 0;
  return true;
}

void NeoPixelRgbwc::set_realtime_pixel(size_t index, uint8_t red, uint8_t green, uint8_t blue, uint8_t white) {
  if (index >= realtime_pixels.size()) {
    return;
  }
  // Strip color order is GRB, white is split evenly between warm and cold white
  realtime_pixels[index] = PixelColor{green, red, blue, static_cast<uint8_t>(white / 2),
                                      static_cast<uint8_t>(white - white / 2)};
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
  const auto &values = state->current_values;
  light_on = values.is_on();
  // WLED realtime data uses the brightness setting even when the light is off
  realtime_brightness = static_cast<uint8_t>(values.get_brightness() * 255);

  if(!light_on){
    current_state = off_state;
    // Force the next turn on to rewrite the strip
    force_update = true;
    if (realtime_active && wled_only_when_on) {
      realtime_active = false;
    }
    if (realtime_active) {
      show_realtime();
    } else {
      set_color(off_state);
    }
    return;
  }

  // Get values from HA. State goes 0 -> 1 during turn on/off transitions,
  // so it has to be included or the light jumps straight to full brightness
  brightness = static_cast<uint8_t>(values.get_state() * values.get_brightness() * 255);
  r = static_cast<uint8_t>(values.get_red()*255);
  g = static_cast<uint8_t>(values.get_green()*255);
  b = static_cast<uint8_t>(values.get_blue()*255);
  temperature_kelvins = static_cast<uint16_t>(values.get_color_temperature_kelvin());

  // Color mode decides which leds are used, brightness only mode keeps the previous one
  if (values.get_color_mode() == light::ColorMode::RGB) {
    rgb_mode = true;
  } else if (values.get_color_mode() == light::ColorMode::COLOR_TEMPERATURE) {
    rgb_mode = false;
  }

  //ESP_LOGCONFIG(TAG, "RGB: (%d, %d, %d) CCT: (%d), Brightness: %d", r, g, b, temperature_kelvins, brightness);

  bool rgbChanged = (r != last_r || g != last_g || b != last_b);
  bool temperatureChanged = (temperature_kelvins != last_temperature);
  bool brightnessChanged = (brightness != last_brightness);
  bool modeChanged = (rgb_mode != last_rgb_mode);

  // Dont do anything if nothing has changed
  if (force_update || rgbChanged || temperatureChanged || brightnessChanged || modeChanged) {
    current_state = rgb_mode ? calculate_rgb_values() : calculate_cct_values();
    if (realtime_active) {
      show_realtime();
    } else {
      set_color(current_state);
    }
    last_r = r;
    last_g = g;
    last_b = b;
    last_temperature = temperature_kelvins;
    last_brightness = brightness;
    last_rgb_mode = rgb_mode;
    force_update = false;
  }
}

PixelColor NeoPixelRgbwc::calculate_rgb_values() {
    // Brightness is 0-255, +1 makes full brightness keep the full color value
    uint16_t scaled_brightness = brightness + 1;

    // Scale r, g, b based on the brightness
    uint8_t scaled_r = (r * scaled_brightness) >> 8;
    uint8_t scaled_g = (g * scaled_brightness) >> 8;
    uint8_t scaled_b = (b * scaled_brightness) >> 8;

    // Strip color order is GRB
    return PixelColor{scaled_g, scaled_r, scaled_b, 0, 0};
}

PixelColor NeoPixelRgbwc::calculate_cct_values() {
    // Brightness is 0-255, +1 makes full brightness keep the full color value
    uint16_t scaled_brightness = brightness + 1;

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
  if (wled_port != 0) {
    ESP_LOGCONFIG(TAG, "  WLED UDP port: %d%s", wled_port, wled_only_when_on ? " (only when on)" : "");
  }
  if (tizen_enabled) {
    ESP_LOGCONFIG(TAG, "  Tizen ambilight: %s edge%s, smoothing %" PRIu32 " ms%s", tizen_bottom ? "bottom" : "top",
                  tizen_reversed ? " reversed" : "", tizen.smoothing, tizen_only_when_on ? " (only when on)" : "");
  }
}

bool NeoPixelRgbwc::wait_idle() {
    if (rmt_channel == nullptr || rmt_encoder == nullptr) {
        return false;
    }
    // Previous frame must be fully sent before the buffer is touched
    if (rmt_tx_wait_all_done(rmt_channel, 1000) != ESP_OK) {
        ESP_LOGE(TAG, "RMT TX timeout");
        status_set_warning();
        return false;
    }
    status_clear_warning();
    return true;
}

void NeoPixelRgbwc::transmit() {
    rmt_transmit_config_t config;
    memset(&config, 0, sizeof(config));
    if (rmt_transmit(rmt_channel, rmt_encoder, buf, pixel_count * BYTES_PER_PIXEL, &config) != ESP_OK) {
        ESP_LOGE(TAG, "RMT transmit failed");
        status_set_warning();
    }
}

void NeoPixelRgbwc::set_color(PixelColor color_state) {
    if (!wait_idle()) {
        return;
    }
    for (int i = 0; i < pixel_count; i++) {
        memcpy(buf + i * BYTES_PER_PIXEL, &color_state, BYTES_PER_PIXEL);
    }
    transmit();
}

void NeoPixelRgbwc::show_realtime() {
    if (!wait_idle()) {
        return;
    }
    uint32_t now = millis();
    float alpha = realtime_smoothing == 0 ? 1.0f : std::min(1.0f, static_cast<float>(now - last_show) / realtime_smoothing);
    last_show = now;

    uint16_t scaled_brightness = realtime_brightness + 1;
    realtime_moving = false;
    for (int i = 0; i < pixel_count; i++) {
        const uint8_t *src = reinterpret_cast<const uint8_t *>(&realtime_pixels[i]);
        uint16_t *current = &realtime_current[i * BYTES_PER_PIXEL];
        uint8_t *dst = buf + i * BYTES_PER_PIXEL;
        for (size_t c = 0; c < BYTES_PER_PIXEL; c++) {
            // Exponential smoothing in 8.8 fixed point, always moves at least one step
            int32_t diff = (src[c] << 8) - current[c];
            int32_t step = static_cast<int32_t>(diff * alpha);
            if (step == 0 && diff != 0) {
                step = diff > 0 ? 1 : -1;
            }
            current[c] += step;
            if (current[c] != (src[c] << 8)) {
                realtime_moving = true;
            }
            dst[c] = ((current[c] >> 8) * scaled_brightness) >> 8;
        }
    }
    transmit();
}

}  // namespace rgbwc_neopixelbus
}  // namespace esphome

#endif  // USE_ESP32
