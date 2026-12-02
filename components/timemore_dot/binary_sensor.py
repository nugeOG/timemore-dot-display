import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import binary_sensor
from esphome.const import DEVICE_CLASS_CONNECTIVITY, ENTITY_CATEGORY_DIAGNOSTIC

from . import CONF_TIMEMORE_DOT_ID, TimemoreDot

DEPENDENCIES = ["timemore_dot"]

CONF_CONNECTED = "connected"
CONF_BLE_SCANNING = "ble_scanning"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_TIMEMORE_DOT_ID): cv.use_id(TimemoreDot),
        cv.Optional(CONF_CONNECTED): binary_sensor.binary_sensor_schema(
            device_class=DEVICE_CLASS_CONNECTIVITY,
        ),
        cv.Optional(CONF_BLE_SCANNING): binary_sensor.binary_sensor_schema(
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
            icon="mdi:radar",
        ),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_TIMEMORE_DOT_ID])
    if CONF_CONNECTED in config:
        sens = await binary_sensor.new_binary_sensor(config[CONF_CONNECTED])
        cg.add(parent.set_connected_sensor(sens))
    if CONF_BLE_SCANNING in config:
        sens = await binary_sensor.new_binary_sensor(config[CONF_BLE_SCANNING])
        cg.add(parent.set_scanning_sensor(sens))
