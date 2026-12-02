import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import text_sensor
from esphome.const import ENTITY_CATEGORY_DIAGNOSTIC

from . import CONF_TIMEMORE_DOT_ID, TimemoreDot

DEPENDENCIES = ["timemore_dot"]

CONF_STATUS = "status"
CONF_LAST_DISCONNECT = "last_disconnect"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_TIMEMORE_DOT_ID): cv.use_id(TimemoreDot),
        cv.Optional(CONF_STATUS): text_sensor.text_sensor_schema(
            icon="mdi:bluetooth",
        ),
        cv.Optional(CONF_LAST_DISCONNECT): text_sensor.text_sensor_schema(
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            icon="mdi:bluetooth-off",
        ),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_TIMEMORE_DOT_ID])
    if CONF_STATUS in config:
        sens = await text_sensor.new_text_sensor(config[CONF_STATUS])
        cg.add(parent.set_status_sensor(sens))
    if CONF_LAST_DISCONNECT in config:
        sens = await text_sensor.new_text_sensor(config[CONF_LAST_DISCONNECT])
        cg.add(parent.set_last_disconnect_sensor(sens))
