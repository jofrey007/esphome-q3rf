# Computherm Q3RF — decoded RF protocol

Captured with an `fx2lafw` logic analyzer directly on the data pin of the RF
module inside the thermostat (PCB marking `Q3/Q3RF PCB-21011301 REV1`),
868.35 MHz OOK.

Everything below was measured, not inferred. The raw captures are in
`captures/` and can be re-decoded with `tools/decode.py`.

## Probing

The RF part is a separate daughterboard with a **26.000 MHz** crystal and a
chip under black epoxy (COB). It exposes **4 pins** along its bottom edge:

| Pin (left to right) | Function | Measured |
|---|---|---|
| 1 | `GND` | 0 V |
| 2 + 3 | `VCC` (tied together on the board) | 3.15 V (straight from 2x AA) |
| 4 | **`DATA`** | logic ~3.1 V |

Probe: `CH0` to pin 4, `GND` to pin 1. 200 kS/s is plenty — the shortest
pulse is 215 us.

The thermostat MCU is a house-marked `C001G2` (44-pin LQFP), so published pin
numbers for other units do not apply. Probing the RF module avoids the issue.

## Session structure

One session takes **392 ms**:

| # | Phase | Unit | Repeats |
|---|---|---|---|
| 1 | Wake-up: 26 pulses, 50 % duty | HIGH 435 us / LOW 438 us | — |
| 2 | **CMD** (5 bytes) | 395–403 us (2480 Bd) | 4x |
| 3 | **CCMD** (7 bytes) | 215–228 us (4389 Bd) | 4x |

**Three different symbol rates inside a single session** is what makes Q3RF
incompatible with the existing `esphome-q7rf` component — a conventional
driver cannot switch the modem rate mid-session.

### Block boundaries

Blocks are separated by **LOW >= 1.2 ms** (between repeats) and ~2.0 ms
(wake-up to CMD).

> A LOW of 2 units (805 us) occurs *inside* CMD as a normal part of the
> encoding. Splitting blocks at 800 us therefore shreds every CMD frame.

### Preambles

* `CMD` starts with `1111100000` (5 units HIGH, 5 units LOW).
* `CCMD` starts with `111000111` — two HIGH pulses of 3 units each.
* Some frames carry a preamble made of one-bits, indistinguishable from data
  by duration; strip them down to the known frame size (40 or 56 bits).

## Bit encoding

Measured on the HIGH pulse width:

| HIGH | Bit |
|---|---|
| 1 unit | `0` |
| 2 units | `1` |

As chip patterns: CMD uses `0 = 100`, `1 = 110`; CCMD uses `0 = 001`,
`1 = 011`.

## Frame layout

```
CMD   [ID hi] [ID lo] [0x80] [flag] [checksum]
                              0x80 = ON
                              0x00 = OFF

CCMD  20-bit ID + nibble (0 = ON, F = OFF), the whole thing repeated
      twice, terminated by a 0 nibble
```

**The CMD checksum is the XOR of the first four bytes.** Verified against five
frames from three different transmitter IDs.

Example, one unit:

| Command | CMD | CCMD |
|---|---|---|
| ON | `E6 28 80 80 CE` | `91 7D 70 09 17 D7 00` |
| OFF | `E6 28 80 00 4E` | `91 7D 7F 09 17 D7 F0` |

Another unit (from third-party research) shows an identical structure with a
different ID, which confirms the protocol is stable across units:

| Command | CMD | CCMD |
|---|---|---|
| ON | `7A 33 80 80 49` | `58 CC 70 05 8C C7 00` |
| OFF | `7A 33 80 00 C9` | `58 CC 7F 05 8C C7 F0` |

## Pairing

There is **no dedicated pairing frame**. Pressing `LEARN` inside the
thermostat generates a new ID; from then on the thermostat simply transmits
ordinary ON/OFF frames carrying it. A receiver in learning mode adopts the ID
of the first valid frame it hears.

For this component that means pairing needs no special support: pick an ID,
put the receiver into learning mode, and send a normal command.

Two things that cost an evening of debugging:

* **`LEARN` must be held, not tapped.** A short press leaves the thermostat
  transmitting a malformed frame — byte 3 of CMD becomes `00`/`01` instead of
  `0x80`, and CMD is repeated 3x instead of 4x. Such frames decode cleanly and
  even have a valid XOR checksum, but the receiver ignores them.
* **Learning mode times out quickly.** Starting it at the boiler and then
  walking to the thermostat is usually too slow.

## CC1101 register settings

| Phase | MDMCFG4 | MDMCFG3 | Rate | PKTLEN |
|---|---|---|---|---|
| WAKE | `0xF6` | `0x71` | 2287 Bd (437 us) | 7 |
| CMD | `0xF6` | `0x90` | 2480 Bd (403 us) | 17 |
| CCMD | `0xF7` | `0x62` | 4389 Bd (228 us) | 23 |

Common: `PKTCTRL0 = 0x00` (**fixed length**, no CRC, no whitening),
`MDMCFG2 = 0x30` (ASK/OOK, no preamble/sync), `FREQ = 0x2165E8`
(868.350 MHz), `PATABLE[1] = 0xC0` (maximum power).

### The gotcha that eats packets

After the `STX` strobe the modem is in state **`0x08` (STARTCAL)** —
calibrating the synthesizer. Checking `MARCSTATE` immediately after the strobe
reports a false error and the packet is never sent; the session then takes
60 ms instead of 400 ms. Wait for the state to reach TX (`0x13`) and return to
IDLE (`0x01`) instead.

## Captures

| File | Contents |
|---|---|
| `captures/q3rf-ON.sr` | 32.5 s at 200 kS/s; ON session at 17.94 s |
| `captures/q3rf-OFF.sr` | 2 s at 200 kS/s, triggered; OFF session at 0.00 s |

Both belong to a transmitter ID that has since been retired by re-pairing, so
they are safe to publish and useful as decoder test data.

Open with `sigrok-cli -i q3rf-ON.sr -O ascii`, in PulseView, or decode with:

```bash
python3 tools/decode.py docs/captures/q3rf-ON.sr
```
