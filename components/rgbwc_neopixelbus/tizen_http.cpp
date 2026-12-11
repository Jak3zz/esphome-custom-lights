#include "tizen_http.h"

#ifdef USE_RGBWC_TIZEN_HTTP

#include "rgbwc_neopixelbus.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#ifdef USE_NETWORK
#include "esphome/components/network/util.h"
#endif
#include <esp_heap_caps.h>
#include <esp_netif.h>
#include <esp_system.h>
#ifdef USE_WIFI
#include <esp_wifi.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <string>

namespace esphome {
namespace rgbwc_neopixelbus {

static const char *const TAG = "rgbwc_neopixelbus.tizen_http";

static const char *const GET_PATHS[] = {"/status", "/config", "/metrics"};
static const char *const POST_PATHS[] = {"/save/leds",          "/save/mode", "/save/power", "/save/calibration",
                                         "/preview/calibration", "/save/network", "/identify",  "/restart"};

static bool path_in(const StringRef &url, const char *const *paths, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (url == paths[i]) {
      return true;
    }
  }
  return false;
}

static std::string json_escape(const char *value) {
  std::string out;
  for (const char *p = value; *p != '\0'; p++) {
    if (*p == '"' || *p == '\\') {
      out += '\\';
    }
    if (static_cast<unsigned char>(*p) >= 0x20) {
      out += *p;
    }
  }
  return out;
}

static void send_json(AsyncWebServerRequest *request, int code, const std::string &json) {
  request->send(code, "application/json", json.c_str());
}

static void send_message(AsyncWebServerRequest *request, int code, const char *message) {
  send_json(request, code, std::string("{\"message\":\"") + json_escape(message) + "\"}");
}

// Parses an optional form field, returns false if it is missing or not a number in range
static bool arg_number(AsyncWebServerRequest *request, const char *name, float min, float max, float &out) {
  if (!request->hasArg(name)) {
    return false;
  }
  std::string value = request->arg(name);
  char *end;
  float number = strtof(value.c_str(), &end);
  if (end == value.c_str() || number < min || number > max) {
    return false;
  }
  out = number;
  return true;
}

static void wifi_info(std::string &ssid, int &rssi) {
#ifdef USE_WIFI
  wifi_ap_record_t ap;
  if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
    ssid = reinterpret_cast<const char *>(ap.ssid);
    rssi = ap.rssi;
    return;
  }
#endif
  ssid = "";
  rssi = 0;
}

bool TizenHttpApi::canHandle(AsyncWebServerRequest *request) const {
  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  bool get = path_in(url, GET_PATHS, sizeof(GET_PATHS) / sizeof(GET_PATHS[0]));
  bool post = path_in(url, POST_PATHS, sizeof(POST_PATHS) / sizeof(POST_PATHS[0]));
  switch (request->method()) {
    case HTTP_GET:
      return get;
    case HTTP_POST:
      return post;
    case HTTP_OPTIONS:
      return get || post;
    default:
      return false;
  }
}

void TizenHttpApi::handleRequest(AsyncWebServerRequest *request) {
  if (request->method() == HTTP_OPTIONS) {
    auto *response = request->beginResponse(204, "text/plain");
    response->addHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
    response->addHeader("Access-Control-Allow-Headers", "Content-Type");
    // Chromium based browsers ask this before requests to local network addresses
    response->addHeader("Access-Control-Allow-Private-Network", "true");
    request->send(response);
    return;
  }

  char buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request->url_to(buf);
  ESP_LOGV(TAG, "%s", url.c_str());

  if (url == "/status") {
    send_status(request);
  } else if (url == "/config") {
    send_config(request);
  } else if (url == "/metrics") {
    send_metrics(request);
  } else if (url == "/save/leds") {
    save_leds(request);
  } else if (url == "/save/mode") {
    save_mode(request);
  } else if (url == "/save/power") {
    save_power(request);
  } else if (url == "/save/calibration") {
    send_message(request, 200, "Layout is set in the ESPHome YAML (edge, reversed).");
  } else if (url == "/preview/calibration") {
    send_message(request, 200, "Layout is set in the ESPHome YAML (edge, reversed).");
  } else if (url == "/save/network") {
    send_message(request, 400, "Network settings are managed by ESPHome.");
  } else if (url == "/identify") {
    identify(request);
  } else if (url == "/restart") {
    send_message(request, 200, "Restarting...");
    parent->defer([]() { App.safe_reboot(); });
  }
}

void TizenHttpApi::send_status(AsyncWebServerRequest *request) {
  char ip[64] = "";
#ifdef USE_NETWORK
  for (auto &address : network::get_ip_addresses()) {
    if (address.is_ip4()) {
      address.str_to(ip);
      break;
    }
  }
#endif
  char gateway[16] = "";
  esp_netif_t *netif = esp_netif_get_default_netif();
  esp_netif_ip_info_t ip_info;
  if (netif != nullptr && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK) {
    snprintf(gateway, sizeof(gateway), IPSTR, IP2STR(&ip_info.gw));
  }
  std::string ssid;
  int rssi;
  wifi_info(ssid, rssi);
#ifdef USE_NETWORK
  bool connected = network::is_connected();
#else
  bool connected = false;
#endif

  char json[384];
  snprintf(json, sizeof(json),
           "{\"version\":\"esphome-rgbwc\",\"ip\":\"%s\",\"mode\":\"STA\",\"ssid\":\"%s\",\"rssi\":%d,"
           "\"connected\":%s,\"gateway\":\"%s\"}",
           ip, json_escape(ssid.c_str()).c_str(), rssi, connected ? "true" : "false", gateway);
  send_json(request, 200, json);
}

void TizenHttpApi::send_config(AsyncWebServerRequest *request) {
  const TizenSettings &s = parent->tizen;
  uint16_t leds = parent->pixel_count;
  bool bottom = parent->tizen_bottom;
  bool reversed = parent->tizen_reversed;
  // Strip index 0 position on the TV, clockwise from the top left corner
  int start_corner = bottom ? (reversed ? 2 : 3) : (reversed ? 1 : 0);
  bool clockwise = bottom == reversed;
  std::string ssid;
  int rssi;
  wifi_info(ssid, rssi);

  char json[768];
  snprintf(json, sizeof(json),
           "{\"wifi_ssid\":\"%s\",\"ota_host\":\"\",\"ip_octet\":0,\"num_leds\":%d,\"max_leds\":1500,"
           "\"brightness\":%d,\"color\":\"#ffffff\",\"led_mode\":%d,\"power\":%s,"
           "\"led_top\":%d,\"led_right\":0,\"led_bottom\":%d,\"led_left\":0,\"start_corner\":%d,\"clockwise\":%s,"
           "\"gamma\":%.2f,\"saturation\":%.2f,\"wb_r\":%d,\"wb_g\":%d,\"wb_b\":%d,\"smoothing_ms\":%u,"
           "\"power_limit_w\":0,\"pixel_watts\":0.72}",
           json_escape(ssid.c_str()).c_str(), leds, s.brightness, s.led_mode, s.power ? "true" : "false",
           bottom ? 0 : leds, bottom ? leds : 0, start_corner, clockwise ? "true" : "false", s.gamma, s.saturation,
           s.wb[0], s.wb[1], s.wb[2], static_cast<unsigned>(s.smoothing));
  send_json(request, 200, json);
}

void TizenHttpApi::send_metrics(AsyncWebServerRequest *request) {
  uint32_t frames = parent->frames_rx;
  int32_t last_frame = frames == 0 ? -1 : static_cast<int32_t>(millis() - parent->last_frame);
#ifdef USE_NETWORK
  int wifi_status = network::is_connected() ? 3 : 6;  // Arduino WL_CONNECTED / WL_DISCONNECTED
#else
  int wifi_status = 6;
#endif

  char json[384];
  snprintf(json, sizeof(json),
           "{\"heap_free\":%u,\"heap_total\":%u,\"heap_min\":%u,\"uptime_s\":%u,\"cpu_mhz\":%d,"
           "\"power_w\":0,\"power_limited\":false,\"frames_rx\":%u,\"last_frame_ms\":%d,\"config_rev\":%u,"
           "\"reset_reason\":\"%d\",\"wifi_status\":%d}",
           static_cast<unsigned>(esp_get_free_heap_size()),
           static_cast<unsigned>(heap_caps_get_total_size(MALLOC_CAP_DEFAULT)),
           static_cast<unsigned>(esp_get_minimum_free_heap_size()), static_cast<unsigned>(millis() / 1000),
           CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, static_cast<unsigned>(frames), static_cast<int>(last_frame),
           static_cast<unsigned>(parent->config_rev), static_cast<int>(esp_reset_reason()), wifi_status);
  send_json(request, 200, json);
}

void TizenHttpApi::save_leds(AsyncWebServerRequest *request) {
  // Missing or invalid fields keep their value, like the original firmware
  TizenSettings s = parent->tizen;
  float value;
  if (arg_number(request, "brightness", 0, 255, value))
    s.brightness = static_cast<uint8_t>(value);
  if (arg_number(request, "gamma", 0.5f, 3.0f, value))
    s.gamma = value;
  if (arg_number(request, "saturation", 0, 2, value))
    s.saturation = value;
  if (arg_number(request, "wb_r", 0, 255, value))
    s.wb[0] = static_cast<uint8_t>(value);
  if (arg_number(request, "wb_g", 0, 255, value))
    s.wb[1] = static_cast<uint8_t>(value);
  if (arg_number(request, "wb_b", 0, 255, value))
    s.wb[2] = static_cast<uint8_t>(value);
  if (arg_number(request, "smoothing_ms", 0, 10000, value))
    s.smoothing = static_cast<uint32_t>(value);

  NeoPixelRgbwc *p = parent;
  parent->defer([p, s]() { p->apply_tizen_settings(s); });
  send_message(request, 200, "Applied.");
}

void TizenHttpApi::save_mode(AsyncWebServerRequest *request) {
  std::string mode = request->arg("led_mode");
  if (mode != "0" && mode != "1") {
    send_message(request, 400, "led_mode must be 0 or 1");
    return;
  }
  TizenSettings s = parent->tizen;
  s.led_mode = mode == "1" ? 1 : 0;
  NeoPixelRgbwc *p = parent;
  parent->defer([p, s]() { p->apply_tizen_settings(s); });
  send_message(request, 200, "Mode saved.");
}

void TizenHttpApi::save_power(AsyncWebServerRequest *request) {
  std::string power = request->arg("power");
  if (power != "0" && power != "1") {
    send_message(request, 400, "power must be 0 or 1");
    return;
  }
  TizenSettings s = parent->tizen;
  s.power = power == "1";
  NeoPixelRgbwc *p = parent;
  parent->defer([p, s]() { p->apply_tizen_settings(s); });
  send_message(request, 200, s.power ? "Lighting on." : "Lighting off.");
}

void TizenHttpApi::identify(AsyncWebServerRequest *request) {
  NeoPixelRgbwc *p = parent;
  parent->defer([p]() { p->identify_until = millis() + 3000; });
  send_message(request, 200, "Blinking the strip.");
}

}  // namespace rgbwc_neopixelbus
}  // namespace esphome

#endif  // USE_RGBWC_TIZEN_HTTP
