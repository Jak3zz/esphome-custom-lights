import logging

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.components import esp32, light
from esphome.const import (
    CONF_NUM_LEDS,
    CONF_PIN,
    CONF_PORT,
    CONF_OUTPUT_ID,
)

_LOGGER = logging.getLogger(__name__)

DEPENDENCIES = ["esp32"]

CONF_RMT = "rmt_channel"
CONF_WLED = "wled"
CONF_ONLY_WHEN_ON = "only_when_on"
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


CONFIG_SCHEMA = light.BRIGHTNESS_ONLY_LIGHT_SCHEMA.extend(
    {
        cv.GenerateID(CONF_OUTPUT_ID): cv.declare_id(NeoPixelRgbwc),
        cv.Required(CONF_PIN): pins.internal_gpio_output_pin_number,
        cv.Required(CONF_NUM_LEDS): cv.positive_not_null_int,
        cv.Optional(CONF_RMT): cv.All(cv.int_range(0, 7), _deprecated_rmt_channel),
        cv.Optional(CONF_WLED): WLED_SCHEMA,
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
