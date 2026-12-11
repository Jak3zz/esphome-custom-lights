import logging

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.components import esp32, light, web_server_base
from esphome.components.web_server_base import CONF_WEB_SERVER_BASE_ID
from esphome.const import (
    CONF_NUM_LEDS,
    CONF_REVERSED,
    CONF_TIMEOUT,
    CONF_PIN,
    CONF_PORT,
    CONF_OUTPUT_ID,
)

_LOGGER = logging.getLogger(__name__)

DEPENDENCIES = ["esp32"]


def AUTO_LOAD(config):
    # The Tizen ambilight app talks to the controller over HTTP
    if config and CONF_TIZEN_AMBILIGHT in config:
        return ["web_server_base"]
    return []


CONF_RMT = "rmt_channel"
CONF_WLED = "wled"
CONF_ONLY_WHEN_ON = "only_when_on"
CONF_TIZEN_AMBILIGHT = "tizen_ambilight"
CONF_EDGE = "edge"
CONF_GAMMA = "gamma"
CONF_SMOOTHING = "smoothing"
rgbwc_neopixelbus_ns = cg.esphome_ns.namespace("rgbwc_neopixelbus")
NeoPixelRgbwc = rgbwc_neopixelbus_ns.class_("NeoPixelRgbwc", light.LightOutput, cg.Component)


def _deprecated_rmt_channel(value):
    _LOGGER.warning(
        "'%s' is deprecated and ignored, the RMT channel is allocated automatically", CONF_RMT
    )
    return value


WLED_SCHEMA = cv.All(
    # Allow plain "wled:" without options
    lambda value: {} if value is None else value,
    cv.Schema(
        {
            cv.Optional(CONF_PORT, default=21324): cv.port,
            cv.Optional(CONF_ONLY_WHEN_ON, default=False): cv.boolean,
        }
    ),
)


def _register_http_clients(config):
    # Connections the TV app keeps open to the HTTP API
    web_server_base.add_httpd_clients(2, "rgbwc_neopixelbus")
    return config


TIZEN_AMBILIGHT_SCHEMA = cv.All(
    lambda value: {} if value is None else value,
    cv.Schema(
        {
            cv.GenerateID(CONF_WEB_SERVER_BASE_ID): cv.use_id(
                web_server_base.WebServerBase
            ),
            cv.Optional(CONF_EDGE, default="top"): cv.one_of("top", "bottom", lower=True),
            cv.Optional(CONF_REVERSED, default=False): cv.boolean,
            cv.Optional(
                CONF_SMOOTHING, default="200ms"
            ): cv.positive_time_period_milliseconds,
            cv.Optional(CONF_GAMMA, default=2.2): cv.float_range(min=0.5, max=3.0),
            cv.Optional(CONF_TIMEOUT, default="3s"): cv.positive_time_period_milliseconds,
            cv.Optional(CONF_ONLY_WHEN_ON, default=False): cv.boolean,
        }
    ),
    _register_http_clients,
)


CONFIG_SCHEMA = light.BRIGHTNESS_ONLY_LIGHT_SCHEMA.extend(
    {
        cv.GenerateID(CONF_OUTPUT_ID): cv.declare_id(NeoPixelRgbwc),
        cv.Required(CONF_PIN): pins.internal_gpio_output_pin_number,
        cv.Required(CONF_NUM_LEDS): cv.positive_not_null_int,
        cv.Optional(CONF_RMT): cv.All(cv.int_range(0, 7), _deprecated_rmt_channel),
        cv.Optional(CONF_WLED): WLED_SCHEMA,
        cv.Optional(CONF_TIZEN_AMBILIGHT): TIZEN_AMBILIGHT_SCHEMA,
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    # ESPHome excludes the RMT driver from the build by default
    if hasattr(esp32, "include_builtin_idf_component"):
        esp32.include_builtin_idf_component("esp_driver_rmt")

    var = cg.new_Pvariable(config[CONF_OUTPUT_ID], config[CONF_NUM_LEDS], config[CONF_PIN])
    await cg.register_component(var, config)
    await light.register_light(var, config)

    if CONF_WLED in config:
        wled = config[CONF_WLED]
        cg.add(var.set_wled(wled[CONF_PORT], wled[CONF_ONLY_WHEN_ON]))

    if CONF_TIZEN_AMBILIGHT in config:
        tizen = config[CONF_TIZEN_AMBILIGHT]
        cg.add_define("USE_RGBWC_TIZEN_HTTP")
        base = await cg.get_variable(tizen[CONF_WEB_SERVER_BASE_ID])
        cg.add(var.set_web_server_base(base))
        cg.add(
            var.set_tizen_ambilight(
                tizen[CONF_EDGE] == "bottom",
                tizen[CONF_REVERSED],
                tizen[CONF_SMOOTHING],
                tizen[CONF_GAMMA],
                tizen[CONF_TIMEOUT],
                tizen[CONF_ONLY_WHEN_ON],
            )
        )
