import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import uart
from esphome.const import CONF_ID, CONF_PORT, CONF_BUFFER_SIZE
from esphome.util import parse_esphome_version

# ESPHome doesn't know the Stream abstraction yet, so hardcode to use a UART for now.

AUTO_LOAD = ["socket"]

DEPENDENCIES = ["uart", "network"]

MULTI_CONF = True

CONF_BIND_ADDRESS = "bind_address"
CONF_ALLOWED_CLIENTS = "allowed_clients"

ns = cg.global_ns
StreamServerComponent = ns.class_("StreamServerComponent", cg.Component)


def validate_buffer_size(buffer_size):
    if buffer_size & (buffer_size - 1) != 0:
        raise cv.Invalid("Buffer size must be a power of two.")
    return buffer_size


CONFIG_SCHEMA = cv.All(
    cv.require_esphome_version(2022, 3, 0),
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(StreamServerComponent),
            cv.Optional(CONF_PORT, default=6638): cv.port,
            cv.Optional(CONF_BUFFER_SIZE, default=128): cv.All(
                cv.positive_int, validate_buffer_size
            ),
            cv.Optional(CONF_BIND_ADDRESS): cv.ipv4address,
            cv.Optional(CONF_ALLOWED_CLIENTS, default=[]): cv.ensure_list(
                cv.ipv4address
            ),
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
    .extend(uart.UART_DEVICE_SCHEMA),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    cg.add(var.set_port(config[CONF_PORT]))
    cg.add(var.set_buffer_size(config[CONF_BUFFER_SIZE]))

    if CONF_BIND_ADDRESS in config:
        cg.add(var.set_bind_address(str(config[CONF_BIND_ADDRESS])))
    for client in config[CONF_ALLOWED_CLIENTS]:
        cg.add(var.add_allowed_client(str(client)))

    await cg.register_component(var, config)
    await uart.register_uart_device(var, config)

    esphome_version = parse_esphome_version()
    if (2025, 12, 0) <= esphome_version < (2026, 3, 0):
        uart.request_wake_loop_on_rx()
