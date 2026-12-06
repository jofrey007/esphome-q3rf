import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import spi, switch
from esphome.const import CONF_FREQUENCY, CONF_ID

DEPENDENCIES = ["spi"]

CONF_RESEND_INTERVAL = "resend_interval"
CONF_TURN_ON_WATCHDOG_INTERVAL = "turn_on_watchdog_interval"
CONF_CMD_ON = "cmd_on"
CONF_CMD_OFF = "cmd_off"
CONF_CCMD_ON = "ccmd_on"
CONF_CCMD_OFF = "ccmd_off"

q3rf_ns = cg.esphome_ns.namespace("q3rf")
Q3RFSwitch = q3rf_ns.class_(
    "Q3RFSwitch", switch.Switch, cg.PollingComponent, spi.SPIDevice
)

XTAL = 26_000_000


def _freq_to_reg(value):
    """Converts a frequency in Hz to the 24-bit FREQ2/1/0 register value."""
    hz = cv.frequency(value)
    if not 779_000_000 <= hz <= 928_000_000:
        raise cv.Invalid("Frequency must be within 779-928 MHz")
    return int(round(hz / (XTAL / 2**16)))


def _bytes_of(length):
    def validator(value):
        value = cv.ensure_list(cv.hex_uint8_t)(value)
        if len(value) != length:
            raise cv.Invalid(f"Expected exactly {length} bytes, got {len(value)}")
        return value

    return validator


CONFIG_SCHEMA = (
    switch.switch_schema(Q3RFSwitch)
    .extend(cv.polling_component_schema("1s"))
    .extend(spi.spi_device_schema(cs_pin_required=True))
    .extend(
        cv.Schema(
            {
                cv.Optional(CONF_FREQUENCY, default="868.35MHz"): _freq_to_reg,
                cv.Optional(
                    CONF_RESEND_INTERVAL, default="60s"
                ): cv.positive_time_period_milliseconds,
                cv.Optional(
                    CONF_TURN_ON_WATCHDOG_INTERVAL, default="0s"
                ): cv.positive_time_period_milliseconds,
                cv.Required(CONF_CMD_ON): _bytes_of(5),
                cv.Required(CONF_CMD_OFF): _bytes_of(5),
                cv.Required(CONF_CCMD_ON): _bytes_of(7),
                cv.Required(CONF_CCMD_OFF): _bytes_of(7),
            }
        )
    )
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await switch.register_switch(var, config)
    await spi.register_spi_device(var, config)

    cg.add(var.set_frequency(config[CONF_FREQUENCY]))
    cg.add(var.set_resend_interval(config[CONF_RESEND_INTERVAL]))
    cg.add(var.set_turn_on_watchdog_interval(config[CONF_TURN_ON_WATCHDOG_INTERVAL]))
    cg.add(var.set_cmd_on(cg.ArrayInitializer(*config[CONF_CMD_ON])))
    cg.add(var.set_cmd_off(cg.ArrayInitializer(*config[CONF_CMD_OFF])))
    cg.add(var.set_ccmd_on(cg.ArrayInitializer(*config[CONF_CCMD_ON])))
    cg.add(var.set_ccmd_off(cg.ArrayInitializer(*config[CONF_CCMD_OFF])))
