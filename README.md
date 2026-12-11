# ESPHome custom light components

Custom light components for [ESPHome](https://esphome.io/). Both drive the leds directly with the
ESP-IDF RMT driver, so no external led library is needed and they work with current ESPHome versions
on both `esp-idf` and `arduino` frameworks. Requires an ESP32 variant with RMT.

Full example configs are in [examples/](examples/).

## rgbwc_neopixelbus
Light for WS2805 RGBWC (RGB + warm white + cold white) led strips.

RGB and color temperature are separate modes: changing the color uses only the RGB leds and
changing the color temperature uses only the white leds. Strip color order is GRB + WW + CW.

```yaml
external_components:
  - source: github://Jak3zz/esphome-custom-lights
    components: [rgbwc_neopixelbus]

light:
  - platform: rgbwc_neopixelbus
    name: Ambiance Light
    pin: 16
    num_leds: 10
```

`rmt_channel` is no longer needed because the RMT channel is allocated automatically.
The option is still accepted for old configs but ignored.

### WLED realtime (TV ambilight)
With the `wled` option the strip also listens for
[WLED UDP realtime](https://kno.wled.ge/interfaces/udp-realtime/) data (WARLS, DRGB, DRGBW and DNRGB),
so ambilight apps like [TizenAmbilight](https://github.com/RitwickVerma/TizenAmbilight) can drive it
per led. While data is coming the strip shows it, scaled by the light's brightness. When the data stops
(after the timeout byte in the packets) the strip returns to the normal light state.

```yaml
light:
  - platform: rgbwc_neopixelbus
    name: TV backlight
    pin: 16
    num_leds: 60
    wled:
      port: 21324          # default
      only_when_on: false  # true: ignore realtime data while the light is off
```

### Samsung TV ambilight (tizen-os-ambilight)
With the `tizen_ambilight` option the strip works as a receiver for
[tizen-os-ambilight](https://github.com/exzos28/tizen-os-ambilight), replacing its ESP32 firmware.
The TV finds the ESP automatically with a UDP broadcast (port 9003), so the ESP must be in the same
subnet as the TV. Frames arrive on UDP port 9001. The samples of one picture edge are spread over the
whole strip, so this suits a single strip along the top (or bottom) of the TV.

```yaml
light:
  - platform: rgbwc_neopixelbus
    name: TV backlight
    pin: 16
    num_leds: 60
    tizen_ambilight:
      edge: top            # top or bottom edge of the picture
      reversed: false      # true if the strip data input is at the right end (seen from the front)
      smoothing: 200ms     # the TV sends only 4-7 frames per second
      gamma: 2.2
      timeout: 3s          # return to the normal light state when frames stop
      only_when_on: false  # true: ignore the TV while the light is off
```

The ESP also serves the HTTP API of the original firmware on port 80 (`/status`, `/config`, `/metrics`,
`/save/...`), so the TV app shows the controller as connected and its picture settings work: brightness,
gamma, saturation, white balance, smoothing, lighting on/off and mode. Settings changed from the TV are saved
to flash, changing `gamma` or `smoothing` in the YAML resets them. The led layout is always taken from the
YAML (`edge`, `reversed`), and network settings are managed by ESPHome. If you also use `web_server:`, keep it
on port 80.

Test tools without a TV: `python3 tools/tizen_ambilight_test.py [esp-ip]` acts as the TV app, and
`python3 tools/wled_listen.py` prints the WLED packets a sender sends to your computer.

Examples: [examples/rgbwc_neopixelbus.yaml](examples/rgbwc_neopixelbus.yaml),
[examples/rgbwc_tv_ambilight.yaml](examples/rgbwc_tv_ambilight.yaml)

## porssisahko_clock
Electricity spot price clock (pörssisähkökello). A ring of WS2812 leds behind a 12 hour clock face
shows the price for the next 12 hours: each hour segment is colored by price from blue (cheap) through
green and yellow to red (expensive). Segments without price data are grey.

![Pörssisähkökello](images/porssisahkokello.jpg)

- **15 minute prices:** with `price_resolution: 15min` every led in a segment shows the price of the
  quarter its time slice falls in. With `60min` the whole segment shows the hourly average.
- **Prices straight from the internet:** the clock fetches prices itself from
  [porssisahko.net](https://porssisahko.net) or [spot-hinta.fi](https://spot-hinta.fi), so Home Assistant
  is not needed. Prices from a Home Assistant text sensor are still supported.
- The clock redraws itself every minute and whenever prices or settings change.

```yaml
external_components:
  - source: github://Jak3zz/esphome-custom-lights
    components: [porssisahko_clock]

http_request:

time:
  - platform: sntp
    id: home_time
    timezone: Europe/Helsinki

light:
  - platform: porssisahko_clock
    name: Pörssisähkökello
    pin: 13
    time_id: home_time
```

### Configuration variables
- **pin** (Required): Data pin of the led ring.
- **num_leds** (Optional, default `84`): Number of leds, must be divisible by 12.
- **time_id** (Optional): [Time](https://esphome.io/components/time/) source, needed for local time.
- **price_resolution** (Optional, default `15min`): `15min` or `60min`.
- **price_source** (Optional): Where prices come from.
  - **type** (default `porssisahko`):
    - `porssisahko`: `https://api.porssisahko.net/v2/latest-prices.json`. Needs `http_request:`.
    - `spot_hinta`: `https://api.spot-hinta.fi/TodayAndDayForward`. Needs `http_request:`.
    - `text_sensor`: a text sensor containing a list of entries with `PriceWithTax` (€/kWh) and
      `Timestamp` (unix time) or `DateTime` (ISO 8601), for example the `data` attribute of the
      spot-hinta.fi Home Assistant integration.
  - **update_interval** (API types, default `30min`): How often prices are fetched. A failed fetch
    is retried after one minute.
  - **url** (API types): Override the API url.
  - **text_sensor_id** (`text_sensor` type, Required): The text sensor with the price data.
- **thresholds** (Optional, default `[0.02, 0.05, 0.10, 0.20]`): Prices in €/kWh with VAT for blue, green,
  yellow and red. Colors are blended between thresholds.
- **threshold_ids** (Optional): Four `number` entities to use instead of `thresholds`.
- **fade** / **fade_id** (Optional, default `false`): Dim segments further in the future. Fixed value or
  `switch` entity.
- **fade_factor** / **fade_factor_id** (Optional, default `0.2`): How much each hour is dimmed. Fixed value
  or `number` entity.
- **hour_marker** / **hour_marker_id** (Optional, default `false`): Show the current minute as a white led
  in the current hour segment. Fixed value or `switch` entity.
- **rotation** (Optional, default `7`): Segment where the led strip starts, to match how the strip is mounted.
- **reversed** (Optional, default `true`): Led strip runs counterclockwise.
- All other options from [Light](https://esphome.io/components/light/#config-light).

Examples:
- [examples/porssisahko_clock.yaml](examples/porssisahko_clock.yaml): prices from porssisahko.net,
  settings as Home Assistant entities.
- [examples/porssisahko_clock_homeassistant.yaml](examples/porssisahko_clock_homeassistant.yaml):
  prices from Home Assistant.
