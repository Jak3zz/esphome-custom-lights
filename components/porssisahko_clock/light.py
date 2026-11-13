import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.components import esp32, light, number, switch, text_sensor, time
from esphome.const import (
    CONF_DEFAULT_TRANSITION_LENGTH,
    CONF_NUM_LEDS,
    CONF_OUTPUT_ID,
    CONF_PIN,
    CONF_TIME_ID,
    CONF_TYPE,
    CONF_UPDATE_INTERVAL,
    CONF_URL,
)

DEPENDENCIES = ["esp32", "time"]

CONF_PRICE_SOURCE = "price_source"
CONF_PRICE_RESOLUTION = "price_resolution"
CONF_HTTP_REQUEST_ID = "http_request_id"
CONF_TEXT_SENSOR_ID = "text_sensor_id"
CONF_ROTATION = "rotation"
CONF_REVERSED = "reversed"
CONF_THRESHOLDS = "thresholds"
CONF_THRESHOLD_IDS = "threshold_ids"
CONF_FADE_FACTOR = "fade_factor"
CONF_FADE_FACTOR_ID = "fade_factor_id"
CONF_HOUR_MARKER = "hour_marker"
CONF_HOUR_MARKER_ID = "hour_marker_id"
CONF_FADE = "fade"
CONF_FADE_ID = "fade_id"

SOURCE_PORSSISAHKO = "porssisahko"
SOURCE_SPOT_HINTA = "spot_hinta"
SOURCE_TEXT_SENSOR = "text_sensor"

DEFAULT_URLS = {
    SOURCE_PORSSISAHKO: "https://api.porssisahko.net/v2/latest-prices.json",
    SOURCE_SPOT_HINTA: "https://api.spot-hinta.fi/TodayAndDayForward",
}

porssisahko_clock_ns = cg.esphome_ns.namespace("porssisahko_clock")
PorssisahkoClock = porssisahko_clock_ns.class_(
    "PorssisahkoClock", light.LightOutput, cg.Component
)
PriceSource = porssisahko_clock_ns.enum("PriceSource")
PRICE_SOURCES = {
    SOURCE_PORSSISAHKO: PriceSource.SOURCE_PORSSISAHKO,
    SOURCE_SPOT_HINTA: PriceSource.SOURCE_SPOT_HINTA,
}

http_request_ns = cg.esphome_ns.namespace("http_request")
HttpRequestComponent = http_request_ns.class_("HttpRequestComponent", cg.Component)


def _api_schema(source):
    return cv.Schema(
        {
            cv.GenerateID(CONF_HTTP_REQUEST_ID): cv.use_id(HttpRequestComponent),
            cv.Optional(CONF_URL, default=DEFAULT_URLS[source]): cv.url,
            cv.Optional(
                CONF_UPDATE_INTERVAL, default="30min"
            ): cv.positive_time_period_milliseconds,
        }
    )


PRICE_SOURCE_SCHEMA = cv.typed_schema(
    {
        SOURCE_PORSSISAHKO: _api_schema(SOURCE_PORSSISAHKO),
        SOURCE_SPOT_HINTA: _api_schema(SOURCE_SPOT_HINTA),
        SOURCE_TEXT_SENSOR: cv.Schema(
            {
                cv.Required(CONF_TEXT_SENSOR_ID): cv.use_id(text_sensor.TextSensor),
            }
        ),
    },
    default_type=SOURCE_PORSSISAHKO,
)


def _validate_num_leds(value):
    value = cv.positive_not_null_int(value)
    if value % 12 != 0:
        raise cv.Invalid("num_leds must be divisible by 12 (one segment per hour)")
    return value


def _validate_thresholds(value):
    if value != sorted(value) or len(set(value)) != len(value):
        raise cv.Invalid("thresholds must be in ascending order")
    return value


CONFIG_SCHEMA = light.BRIGHTNESS_ONLY_LIGHT_SCHEMA.extend(
    {
        cv.GenerateID(CONF_OUTPUT_ID): cv.declare_id(PorssisahkoClock),
        cv.Required(CONF_PIN): pins.internal_gpio_output_pin_number,
        cv.Optional(CONF_NUM_LEDS, default=84): _validate_num_leds,
        cv.GenerateID(CONF_TIME_ID): cv.use_id(time.RealTimeClock),
        cv.Optional(CONF_PRICE_SOURCE, default={}): PRICE_SOURCE_SCHEMA,
        cv.Optional(CONF_PRICE_RESOLUTION, default="15min"): cv.one_of(
            "15min", "60min", lower=True
        ),
        cv.Optional(CONF_ROTATION, default=7): cv.int_range(0, 11),
        cv.Optional(CONF_REVERSED, default=True): cv.boolean,
        cv.Optional(CONF_THRESHOLDS, default=[0.02, 0.05, 0.10, 0.20]): cv.All(
            cv.ensure_list(cv.float_), cv.Length(min=4, max=4), _validate_thresholds
        ),
        cv.Optional(CONF_THRESHOLD_IDS): cv.All(
            cv.ensure_list(cv.use_id(number.Number)), cv.Length(min=4, max=4)
        ),
        cv.Optional(CONF_FADE_FACTOR, default=0.2): cv.float_range(min=0, max=0.3),
        cv.Optional(CONF_FADE_FACTOR_ID): cv.use_id(number.Number),
        cv.Optional(CONF_HOUR_MARKER, default=False): cv.boolean,
        cv.Optional(CONF_HOUR_MARKER_ID): cv.use_id(switch.Switch),
        cv.Optional(CONF_FADE, default=False): cv.boolean,
        cv.Optional(CONF_FADE_ID): cv.use_id(switch.Switch),
        cv.Optional(
            CONF_DEFAULT_TRANSITION_LENGTH, default="0s"
        ): cv.positive_time_period_milliseconds,
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    # ESPHome excludes the RMT driver from the build by default
    if hasattr(esp32, "include_builtin_idf_component"):
        esp32.include_builtin_idf_component("esp_driver_rmt")

    var = cg.new_Pvariable(config[CONF_OUTPUT_ID], config[CONF_NUM_LEDS], config[CONF_PIN])
    await cg.register_component(var, config)
    await light.register_light(var, config)

    clock = await cg.get_variable(config[CONF_TIME_ID])
    cg.add(var.set_time(clock))
    cg.add(var.set_quarter_resolution(config[CONF_PRICE_RESOLUTION] == "15min"))
    cg.add(var.set_layout(config[CONF_ROTATION], config[CONF_REVERSED]))
    cg.add(var.set_thresholds(*config[CONF_THRESHOLDS]))
    cg.add(var.set_fade_factor(config[CONF_FADE_FACTOR]))
    cg.add(var.set_hour_marker(config[CONF_HOUR_MARKER]))
    cg.add(var.set_fade(config[CONF_FADE]))

    for index, threshold_id in enumerate(config.get(CONF_THRESHOLD_IDS, [])):
        num = await cg.get_variable(threshold_id)
        cg.add(var.set_threshold_number(index, num))
    if CONF_FADE_FACTOR_ID in config:
        num = await cg.get_variable(config[CONF_FADE_FACTOR_ID])
        cg.add(var.set_fade_factor_number(num))
    if CONF_HOUR_MARKER_ID in config:
        sw = await cg.get_variable(config[CONF_HOUR_MARKER_ID])
        cg.add(var.set_hour_marker_switch(sw))
    if CONF_FADE_ID in config:
        sw = await cg.get_variable(config[CONF_FADE_ID])
        cg.add(var.set_fade_switch(sw))

    source = config[CONF_PRICE_SOURCE]
    if source[CONF_TYPE] == SOURCE_TEXT_SENSOR:
        sens = await cg.get_variable(source[CONF_TEXT_SENSOR_ID])
        cg.add(var.set_price_text_sensor(sens))
    else:
        cg.add_define("USE_PORSSISAHKO_CLOCK_HTTP")
        http = await cg.get_variable(source[CONF_HTTP_REQUEST_ID])
        cg.add(
            var.set_http_source(
                http,
                PRICE_SOURCES[source[CONF_TYPE]],
                source[CONF_URL],
                source[CONF_UPDATE_INTERVAL],
            )
        )
