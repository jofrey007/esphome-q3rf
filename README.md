# esphome-q3rf

ESPHome component that controls a **Computherm Q3RF** boiler receiver from an
ESP8266/ESP32 with a CC1101 868 MHz module. The boiler appears in Home
Assistant as a plain `switch`.

The Q3RF wireless thermostat becomes unnecessary — the receiver cannot tell
the difference.

## Why not esphome-q7rf?

[`nistvan86/esphome-q7rf`](https://github.com/nistvan86/esphome-q7rf) works
with Q7RF/Q8RF receivers. **Q3RF speaks a different protocol**: a single
session uses three different symbol rates and two different chip encodings,
which a conventional CC1101 driver cannot produce.

Verified the hard way: 5 pairing packets from 0.5 m, the receiver never
reacted.

This component rewrites `MDMCFG4`/`MDMCFG3` and `PKTLEN` before every phase of
the session, which is what makes it work.

Full measurements are in [`docs/protocol.md`](docs/protocol.md).

## Hardware

Any ESP8266/ESP32 plus a CC1101 868 MHz module on SPI. Tested on a Wemos
D1 mini.

```
CC1101        D1 mini
--------      -------
SCK           D5
MISO (SO)     D6
MOSI (SI)     D7
CSN           D8
VCC           3.3 V   (NOT 5 V)
GND           GND
```

`GDO0`/`GDO2` are not used — the component polls `MARCSTATE` over SPI.

## Configuration

See [`example.yaml`](example.yaml) for a complete file.

```yaml
external_components:
  - source:
      type: git
      url: https://github.com/jofrey007/esphome-q3rf
    components: [q3rf]

spi:
  clk_pin: D5
  miso_pin: D6
  mosi_pin: D7

switch:
  - platform: q3rf
    name: "Boiler"
    cs_pin: D8
    frequency: 868.35MHz
    resend_interval: 60s
    turn_on_watchdog_interval: 15min
    cmd_on:   [0x7A, 0x33, 0x80, 0x80, 0x49]   # example ID, use your own
    cmd_off:  [0x7A, 0x33, 0x80, 0x00, 0xC9]
    ccmd_on:  [0x58, 0xCC, 0x70, 0x05, 0x8C, 0xC7, 0x00]
    ccmd_off: [0x58, 0xCC, 0x7F, 0x05, 0x8C, 0xC7, 0xF0]
```

| Option | Default | Meaning |
|---|---|---|
| `cs_pin` | required | CC1101 chip select |
| `frequency` | `868.35MHz` | 779–928 MHz accepted |
| `resend_interval` | `60s` | how often the current state is retransmitted |
| `turn_on_watchdog_interval` | `0s` (off) | turn off if nothing refreshes "on" |
| `cmd_on` / `cmd_off` | required | 5 bytes each |
| `ccmd_on` / `ccmd_off` | required | 7 bytes each |

> **The receiver has no timeout of its own.** It holds the last state
> indefinitely, so a crashed or unpowered ESP can leave the boiler running.
> Keep `resend_interval` short enough for your controller to notice the device
> went offline, set `turn_on_watchdog_interval`, and switch the entity off
> before disconnecting the board.

## Getting your IDs

Two ways.

### A. Pick your own ID and pair it

There is **no dedicated pairing frame** — the receiver in learning mode simply
adopts the ID of the first valid command it hears. So:

1. Choose any ID and fill in all four byte arrays. The CMD checksum (byte 5)
   is the **XOR of the first four bytes**; CCMD holds the 20-bit ID plus a
   nibble (`0` = ON, `F` = OFF), repeated twice and terminated by `0`.
2. Put the receiver into learning mode (hold `M/A`, roughly 10 s, until the
   green LED blinks).
3. Toggle the switch in Home Assistant. The receiver adopts your ID.

### B. Capture the ID of your existing thermostat

Useful if you want the ESP to impersonate the thermostat without re-pairing.

```bash
tools/capture.sh on 8     # raise the setpoint above room temperature
tools/capture.sh off 8    # lower it below room temperature
```

`capture.sh` needs `sigrok-cli` and an fx2lafw logic analyzer, attaches the
device under WSL if needed, records, and pipes the result through the decoder:

```
CMD   unit   395 us  preamble  0  bits  40  E6 28 80 80 CE XOR-ok
CCMD  unit   215 us  preamble  2  bits  56  91 7D 70 09 17 D7 00
=> CMD  ×4 consistent: E6 28 80 80 CE
=> CCMD ×4 consistent: 91 7D 70 09 17 D7 00
```

Decode an existing capture directly:

```bash
python3 tools/decode.py docs/captures/q3rf-ON.sr
```

> If you press `LEARN`, **hold it** — a short tap makes the thermostat emit a
> malformed frame (CMD byte 3 becomes `00`/`01` instead of `0x80`, and CMD is
> repeated 3x instead of 4x). Those frames decode cleanly and even pass the
> checksum, but no receiver accepts them.

> `LEARN` assigns a **new** ID every time it is pressed, so any previously
> captured bytes stop working.

## Security

The protocol has no encryption and no rolling code. The 20-bit "security code"
only prevents collisions between neighbours; anyone within radio range with an
SDR can record and replay a command. Do not treat the ID as a secret, and do
not rely on this link for anything safety-critical — the boiler's own limit
thermostat remains the safety device.

## Credits

* [`nistvan86/esphome-q7rf`](https://github.com/nistvan86/esphome-q7rf) — the
  structure of the CC1101 driver.
* [`DPTPSystem/Q3RF_SignalMonitoring`](https://github.com/DPTPSystem/Q3RF_SignalMonitoring)
  — first analysis of the frame format.

## License

MIT, see [`LICENSE`](LICENSE).
