# FLRNode

**A point-to-point 2.4 GHz radio link with guaranteed delivery: an
interface for Reticulum, or a transparent serial pipe. Maintenance
project.**

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg?style=for-the-badge)](LICENSE)
[![CI](https://img.shields.io/github/actions/workflow/status/juanmicl/flrnode/ci.yml?style=for-the-badge&label=CI)](https://github.com/juanmicl/flrnode/actions/workflows/ci.yml)

[README en español](README.es.md)

## Status

FLRNode is kept as a working reference and is no longer developed as a
product. A market study in December 2026 found no gap for it as an
independent product: WiFi on an ESP32 covers a fast licence-free link
at a lower price, and LoRa covers range.

### Verified on the bench

LilyGO T3S3 pair, about 2 m indoors, 2026-12-04 and 2026-12-05:

- A pair of bridges passes `flrn test` at 260, 520 and 1040 kbps on air.
- Delivered rate for a 255-frame set, median: 104 kbit/s at 260 kbps,
  163 kbit/s at 520 kbps, 210 kbit/s at 1040 kbps.
- A CRC-16 on every L2 PDU and every L3 frame (protocol v2). Frames
  corrupted on purpose at both ends were rejected and recovered; a
  255-frame soak each way came out intact.
- A node that reboots alone resynchronises (20 of 20 frames after the
  reboot).
- Tests: 207 native cases, 12 build environments, 69 tests for the
  host CLI.

### Not verified

- Range beyond 2 m: everything was measured indoors on a bench.
- The ESP-NOW tier (WEMOS D1 mini, ESP32) on hardware after protocol
  v2.
- The ping-pong acceptance: 98.8% round trip on 2026-12-04 against a
  99% target.
- A pair mixing protocol v1 and v2.
- The host installer and `flrn doctor` on a clean machine.

### Known behaviour

A LilyGO T3S3 holds a full 64-byte USB packet until more output
follows, so a host that waits for one frame before it sends the next
can wait a few seconds; nothing is lost.

### Encryption

The FLRC link has none of its own. Reticulum encrypts end to end; the
serial pipe alone is not encrypted. ESP-NOW uses CCMP.

## Hardware

| Board | Status | Notes |
| --- | --- | --- |
| LilyGO T3S3 with SX1280 (no PA) | Verified on the bench | 23.65 US dollars at LilyGO on 2026-12-05; FLRC at up to 12 dBm |
| ESP32 DevKit | In the code, not verified on hardware after protocol v2 | wiring in `docs/wiring.md` |
| WEMOS D1 mini (ESP8266) | In the code, not verified on hardware after protocol v2 | wiring in `docs/wiring.md` |
| ESP32 with a bare SX1280 module | In the code, not verified on hardware after protocol v2 | wiring in `docs/wiring.md` |

Each bridge pairs with one peer; links are point to point.

## Quick start

For a LilyGO T3S3 pair.

Clone, and install the host CLI and Reticulum (the installer's
clean-machine check, TEST-CHECKLIST Gate 3, has not been run):

```sh
git clone https://github.com/juanmicl/flrnode && cd flrnode
sh scripts/install.sh            # installs flrn (host CLI) + rns, runs flrn setup
```

Flash both boards with the bridge firmware, one at a time:

```sh
PLATFORMIO_UPLOAD_FLAGS="--no-stub" \
    pio run -e t3s3_bridge -t upload --upload-port /dev/serial/by-id/<board-id>
```

The `/dev/serial/by-id/` path is the only stable name for a board:
both boards share VID/PID and the `ttyACM*` number swaps between
re-plugs. `--no-stub` works around an esptool stub handshake that
fails intermittently on one board. Each board prints a boot line with
its `sid`; that is how you tell them apart. `flrn scan` lists CH340
ports only; the T3S3 enumerates as native USB CDC, so pass its ports
explicitly.

With rnsd stopped:

```sh
flrn test /dev/ttyACM0 /dev/ttyACM1     # PASS over FLRC
flrn test /dev/ttyACM1 /dev/ttyACM0     # PASS the other way too
flrn test -n 255 /dev/ttyACM0 /dev/ttyACM1     # soak, same verdict
flrn stats /dev/ttyACM0                 # live ARQ counters
```

## How it works

```
[Host A]                                [Host B]
  rnsd ── SerialInterface (HDLC)          rnsd
    │ USB serial @ 921600                  ▲
    ▼                                       │
┌─────────────────────────────┐   ┌────────┴──────────┐
│ FLRNode firmware            │   │ FLRNode firmware  │
│  ┌─────────┐  ┌──────────┐  │   │                   │
│  │ HDLC    │◄─┤ Transport│◄─┼───┼─► radio ──────────┤
│  │ framer  │  │ ESP-NOW  │  │ 2.4 GHz ISM          │
│  │ + frag. │  │ or FLRC  │  │   └───────────────────┘
│  └─────────┘  └──────────┘  │
│  LBT CSMA · stats · config  │
└─────────────────────────────┘
```

The core is transport-agnostic: HDLC framing, fragmentation and
reassembly, an ARQ layer with CRC-16, and statistics, all behind one
transport interface. Two transports exist: ESP-NOW and FLRC (SX1280).
The normative specification is `docs/protocol.md`.

## Reuse the link layer

- The link layer lives in `firmware/src/core/`; the transport
  interface is `firmware/src/core/transport.h`.
- The specification, with its conformance matrix, is
  `docs/protocol.md`.
- The tests run exactly as CI runs them:

```sh
cd firmware
pio test -e native
pio test -e native_flrc
pio run

cd ../host/flrn
pip install -e ".[test]"
python -m pytest -q
```

## Radio and legal compliance

- Band 2400-2483.5 MHz.
- Maximum 20 dBm EIRP including antenna gain, per ETSI EN 300 328.
- Listen before talk is always on.
- Default frequency 2440 MHz.
- Transmit power on the SX1280: 12 dBm by default, which is also the
  firmware's ceiling (the chip can do 13 dBm).
- A higher configured power is clamped down to the ceiling, never
  rejected.

The defaults are chosen to stay inside ETSI EN 300 328. Check your
local rules before transmitting.

## Measured numbers

| Air rate | Delivered rate (median, 255-frame set) |
| --- | --- |
| 260 kbit/s | 104 kbit/s |
| 520 kbit/s | 163 kbit/s |
| 1040 kbit/s | 210 kbit/s |

Conditions: `flrn test` with 255 frames (50780 bytes) and 8 frames in
flight; two LilyGO T3S3 boards about 2 m apart indoors, antennas on both
boards, TX power at its default, protocol v2 firmware. Measured on
2026-12-05.

No simulated numbers. Every dated run is in `STATUS.md`.

## What is left

For whoever picks the project up:

- The range walk test at 260 and 1040 kbps (TEST-CHECKLIST step 4).
- The ESP-NOW tier on hardware.
- The ping-pong acceptance.
- The benchmark matrix: `docs/benchmarks.md` was never written.
- The host installer and `flrn doctor` gates.
- A newer Arduino core (4.x), which may end the held USB packet.
- Multi-peer support.
- The web flasher, never started.

Milestones: M1 and M2 closed; M3 to M5 not reached and not planned.

## Contributing

Issues and corrections are welcome. There is no roadmap.

## Credits

- [Mark Qvist](https://github.com/markqvist): Reticulum, LXMF, RNode
- [jgromes](https://github.com/jgromes/RadioLib): RadioLib

## License

MIT. See [LICENSE](LICENSE).
