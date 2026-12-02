import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import sensor
from esphome.const import (
    DEVICE_CLASS_BATTERY,
    DEVICE_CLASS_DURATION,
    ENTITY_CATEGORY_DIAGNOSTIC,
    STATE_CLASS_MEASUREMENT,
    STATE_CLASS_TOTAL_INCREASING,
)

from . import CONF_TIMEMORE_DOT_ID, TimemoreDot

DEPENDENCIES = ["timemore_dot"]

CONF_WEIGHT = "weight"
CONF_BATTERY_LEVEL = "battery_level"
CONF_DISCONNECT_COUNT = "disconnect_count"
CONF_SCALE_LAST_SEEN = "scale_last_seen"
CONF_ADVERTS_SEEN = "adverts_seen"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_TIMEMORE_DOT_ID): cv.use_id(TimemoreDot),
        cv.Optional(CONF_WEIGHT): sensor.sensor_schema(
            unit_of_measurement="g",
            accuracy_decimals=1,
            state_class=STATE_CLASS_MEASUREMENT,
            icon="mdi:scale",
        ),
        cv.Optional(CONF_BATTERY_LEVEL): sensor.sensor_schema(
            unit_of_measurement="%",
            accuracy_decimals=0,
            device_class=DEVICE_CLASS_BATTERY,
            state_class=STATE_CLASS_MEASUREMENT,
        ),
        cv.Optional(CONF_DISCONNECT_COUNT): sensor.sensor_schema(
            accuracy_decimals=0,
            state_class=STATE_CLASS_TOTAL_INCREASING,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            icon="mdi:bluetooth-off",
        ),
        cv.Optional(CONF_SCALE_LAST_SEEN): sensor.sensor_schema(
            unit_of_measurement="s",
            accuracy_decimals=0,
            device_class=DEVICE_CLASS_DURATION,
            state_class=STATE_CLASS_MEASUREMENT,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            icon="mdi:timer-sand",
        ),
        cv.Optional(CONF_ADVERTS_SEEN): sensor.sensor_schema(
            accuracy_decimals=0,
            state_class=STATE_CLASS_TOTAL_INCREASING,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            icon="mdi:radar",
        ),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_TIMEMORE_DOT_ID])
    if CONF_WEIGHT in config:
        sens = await sensor.new_sensor(config[CONF_WEIGHT])
        cg.add(parent.set_weight_sensor(sens))
    if CONF_BATTERY_LEVEL in config:
        sens = await sensor.new_sensor(config[CONF_BATTERY_LEVEL])
        cg.add(parent.set_battery_sensor(sens))
    if CONF_DISCONNECT_COUNT in config:
        sens = await sensor.new_sensor(config[CONF_DISCONNECT_COUNT])
        cg.add(parent.set_disconnect_count_sensor(sens))
    if CONF_SCALE_LAST_SEEN in config:
        sens = await sensor.new_sensor(config[CONF_SCALE_LAST_SEEN])
        cg.add(parent.set_scale_last_seen_sensor(sens))
    if CONF_ADVERTS_SEEN in config:
        sens = await sensor.new_sensor(config[CONF_ADVERTS_SEEN])
        cg.add(parent.set_adverts_seen_sensor(sens))
