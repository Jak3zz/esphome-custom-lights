#pragma once

#ifdef USE_RGBWC_TIZEN_HTTP

#include "esphome/components/web_server_base/web_server_base.h"

namespace esphome {
namespace rgbwc_neopixelbus {

class NeoPixelRgbwc;

/// The HTTP API of the original tizen-os-ambilight ESP32 firmware (port 80) that the TV app
/// uses to show the controller state and change its settings. Requests run in the HTTP server
/// task, so every change is deferred to the main loop.
class TizenHttpApi : public AsyncWebHandler {
 public:
  explicit TizenHttpApi(NeoPixelRgbwc *parent) : parent(parent) {}

  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;

 private:
  NeoPixelRgbwc *parent;

  void send_status(AsyncWebServerRequest *request);
  void send_config(AsyncWebServerRequest *request);
  void send_metrics(AsyncWebServerRequest *request);
  void save_leds(AsyncWebServerRequest *request);
  void save_mode(AsyncWebServerRequest *request);
  void save_power(AsyncWebServerRequest *request);
  void identify(AsyncWebServerRequest *request);
};

}  // namespace rgbwc_neopixelbus
}  // namespace esphome

#endif  // USE_RGBWC_TIZEN_HTTP
