# Radio & regulatory compliance

Normative for any RF change (AGENTS.md). Band: 2400-2483.5 MHz,
ETSI EN 300 328 / EU decision 2021/1067.

## EIRP

- Max 20 dBm (100 mW) including antenna gain.
- Firmware defaults: ESP-NOW tier TX power is pinned at 17.5 dBm in
  firmware (per transport begin); with a 2 dBi antenna EIRP =
  19.5 dBm, within the 20 dBm envelope. FLRC tier (M4): RadioLib's
  power API is integer-only and the chip ceiling is 13 dBm; the
  firmware clamp is **12 dBm** conducted (`flr::kFlrcMaxPower`,
  ConfigStore caps FLRC builds at 12), so 12 dBm + 2 dBi =
  14 dBm EIRP, inside the envelope with 6 dB of margin.
- M3 bridge firmware: `tx_power` is settable over the CTRL channel.
  ConfigStore clamps to 17 dBm conducted on BOTH the set path and the
  boot-load path (the set reply carries the effective value); the
  loaded value is applied at `esp_now_init`, before the first
  transmit. A stored config therefore never exceeds 17 dBm + 2 dBi =
  19 dBm EIRP, inside the envelope. The 17.5 dBm pin above remains
  the M1 ping-pong firmware default. An antenna-gain key (for
  antennas above 2 dBi) is deferred past M4 Part 1: Part 1 ships on
  the documented 2 dBi basis (wiring.md states the limit and the
  manual derating rule); the key arrives when antennas above 2 dBi
  actually enter the bench.
- If antenna gain > 7.5 dBi is configured, firmware must auto-reduce TX
  power and warn. Configuration surfaces must never offer settings that
  exceed EIRP.

## Link encryption keys

- ESP-NOW CCMP keys come from the config store: `flrn config set pmk
  <32 hex>` persists a 16-byte key applied to the radio at boot (as
  PMK and, in the current single-peer model, as the peer LMK). A
  stored zero key falls back to the compiled-in development
  placeholders, and the boot line warns while that is the case.
- The placeholders are public (in this repository). L1
  confidentiality with default keys is therefore nil; the
  confidentiality guarantee is Reticulum's end-to-end crypto, which
  CCMP only complements.
- Rotation: set the same pmk on both bridges (`--all-bridges`) and
  reboot each once.

## Listen-before-talk

- ESP-NOW tier: transmissions are ordinary IEEE 802.11 frames; the WiFi
  MAC performs CSMA/CCA before every transmission. This inherited
  adaptivity is the EN 300 328 (broadband modulation equipment)
  compliance basis for the ESP-NOW tier. No separate firmware LBT module
  exists on this tier.
- FLRC tier (SX1280, from M4): explicit LBT before every TX: instant
  RSSI while the chip is in RX (`getRSSI(false)`; CAD does not exist
  in FLRC), threshold **−66 dBm**, random backoff 1-15 slots of 1 ms
  (ESP32 RNG; RadioLib `randomByte()` returns 0 on SX128x), give up
  after 8 attempts and requeue without consuming an ARQ retry
  (protocol.md section 7.2). Threshold derivation (ExpressLRS LBT
  interpolation, EN 300 328 adaptive-equipment basis): −63 dBm @
  10 mW, −67 @ 25 mW, −70 @ 50 mW, −73 @ 100 mW; our 12 dBm ≈
  17.8 mW EIRP basis lands between the 10 and 25 mW points → −66 dBm.
- Exception, bench only: the `t3s3_diag` PlatformIO env
  (`firmware/src/diag_app.cpp`) transmits without the LBT check, so
  radio defects can be measured in isolation (TX test, back-to-back
  burst, echo). It is not a product build: never put it in a release
  image or in the web flasher manifest. Power stays clamped to 0-12 dBm
  and frequency to 2400-2483 MHz; use it only on the bench, with
  antennas fitted.
- FLRC hardware basis (M4, owner-confirmed): bench pair is the
  LilyGO T3S3 "SX1280 2.4G Without PA" variant — no RF switch on the
  board, no `setRfSwitchPins` in firmware (that call belongs to the
  PA variant only, RadioLib issue #1488). TX power stays ≤ 12 dBm
  conducted; the variant is chosen at build time, not auto-detected
  (TEST-CHECKLIST M4 step 0 verifies the board marking).
- FLRC policy constants (bench 2026-11-24/25, two T3S3). Not
  RF-affecting under the review rule below; recorded here because they
  live in `core/flrc_policy.h`. Preamble 32 bits: 16 bits lost about 1%
  of the packets at a freshly re-armed receiver. Minimum frame 6 bytes:
  the SX1280 stores no shorter FLRC payload, so L2 pads its short PDUs
  on this tier (protocol.md sections 5-6). Turnaround hold 2 ms between
  the fragments of a frame, plus one frame in transit at a time and a
  3 ms wait after an ACK or NAK: the far end is deaf while it processes
  a packet and re-arms its receiver (protocol.md section 7.2).

## Channel plan

- FLRC default 2440 MHz (clear of busy WiFi ch1/ch13 edges).
- ESP-NOW default WiFi channel 1, fixed at boot from config and printed
  on the boot line so operators can verify both nodes agree
  (stored-credential drift shows up here; see TEST-CHECKLIST.md).

## Review rule

Any RF-affecting change (power, rate, channel, LBT behavior) requires a
commit updating this file in the same change set.
