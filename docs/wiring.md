# Wiring

How to wire and power FLRNode boards. Values here are normative for the
firmware (pin numbers are compiled in); change both together or not at
all.

## FLRC tier: LilyGO T3S3 (ESP32-S3 + SX1280) — M4

### Board variant — check BEFORE flashing (TEST-CHECKLIST M4 step 0)

The T3S3 "SX1280 2.4G" family ships in two variants that are NOT
auto-detectable (LilyGO's own docs say so); the firmware picks one at
BUILD time:

| Variant | Radio | RF switch pins (RXEN/TXEN) | Max conducted power |
|---|---|---|---|
| **Without PA [H594] (this project's bench pair)** | bare SX1280 | **none — do not drive GPIO 21/10 as RF switch** | 13 dBm chip ceiling; firmware clamps to **12 dBm** |
| SX1280PA | SX1280 + external PA | 21 / 10 (`setRfSwitchPins(21,10)` in RadioLib) | radio capped ~3 dBm; PA adds the rest |

The M4 firmware builds are for the **Without-PA** variant. Driving RF
switch pins that do not exist, or missing them on a PA board, both
result in silent no-TX (RadioLib issue #1488 is the PA-variant case).

### Pin map (fixed in firmware, `firmware/src/transport/flrc_transport.cpp`)

| Signal | GPIO | Notes |
|---|---|---|
| SPI SCK | 5 | custom HSPI bus, 8 MHz |
| SPI MISO | 3 | |
| SPI MOSI | 6 | |
| NSS (radio CS) | 7 | also passed to `SPI.begin()` |
| RST (radio) | 8 | |
| BUSY | 36 | SX1280 flow control |
| DIO1 | 9 | TX/RX interrupt, `setDio1Action` |
| USB | — | USB-C, native S3 USB-CDC |

Matches LilyGO's official T3-S3 SX1280 map (v1.2/v1.3 identical) and
the Meshtastic `tlora_t3s3_v1` variant.

### Antenna — REQUIRED before any transmit

- Always attach a **2.4 GHz** antenna before flashing/running bridge
  firmware. Transmitting into no antenna stresses the PA and voids the
  compliance basis.
- EIRP rule (docs/compliance.md): firmware clamps TX to 12 dBm
  conducted; with the supplied **2 dBi** antenna EIRP = 14 dBm, inside
  the 20 dBm ETSI envelope. With any higher-gain antenna, manually
  reduce `tx_power` by the excess gain (an antenna-gain config key is
  deferred; until it lands the 2 dBi basis is the documented default).

### USB serial

- The USB-C port enumerates as **USB CDC** (`/dev/ttyACM*`, baud rate
  nominal — CDC ignores it). Host config keeps `speed = 921600`; the
  value is cosmetic on this tier.
- RadioLib warns that USB CDC debug output can stop after a light-sleep
  event. This firmware never sleeps; if a future feature adds sleep,
  use the UART0 header pins instead.

### Host hookup

`flrn scan` enumerates CH340 USB-serial adapters only (the ESP-NOW
tier's D1 minis) — the T3S3's native CDC ports (`/dev/ttyACM*`,
Espressif VID) are NOT auto-discovered today (deferred gap, see
STATUS.md). On this tier pass explicit ports everywhere: `flrn stats
/dev/ttyACM0`, `flrn test /dev/ttyACM0 /dev/ttyACM1`,
`flrn config … --port /dev/ttyACM0` (exactly as TEST-CHECKLIST M4
does). `flrn setup` writes the Reticulum SerialInterface block for
the given port (see host-setup.md).

## ESP-NOW tier: WEMOS D1 mini / ESP32 DevKit

No external wiring: the on-board 2.4 GHz WiFi antenna is the radio.
Peer MAC provisioning (`-DFLR_PEER_MAC`) is described in
TEST-CHECKLIST.md (M1/M3 sections); the D1 mini's USB-serial chip is a
CH340 (VID 1a86:7523) — that is what `flrn scan` matches on.
