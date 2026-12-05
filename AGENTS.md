# AGENTS.md: FLRNode

You are an AI coding agent working on FLRNode. This file is your single source
of truth. Read it fully before touching code, and keep it current: when a
change makes a statement here false, or the bench teaches you something
the next agent needs, fix or add it in the same session. Human handles
all hardware by default (see Bench rules); you handle code, tests, docs,
and automation.

## Project status (2026-12-05)

FLRNode is a maintenance project. A market study of 2026-12-05 found no
gap for it as an independent product: WiFi on an ESP32 covers a fast
licence-free link at a lower price, and LoRa covers range. The code stays
as a working reference with its tests and its bench numbers. An agent
adds no new features, keeps the tests green, and keeps every statement in
the docs true to a dated run in STATUS.md.

## Mission

FLRNode is a working reference implementation of a point-to-point 2.4
GHz radio link with guaranteed delivery (a transport-agnostic link
layer; ESP-NOW and FLRC transports; an HDLC bridge for RNS; the host CLI
`flrn`).

Tagline: "A point-to-point 2.4 GHz radio link with guaranteed delivery:
an interface for Reticulum, or a transparent serial pipe. Maintenance
project."

Two transports, one core:

- **ESP-NOW tier** (zero extra hardware): any ESP32/ESP8266. Closed M1
  and M2 on the D1 mini pair; not re-verified after protocol v2.
- **FLRC tier** (SX1280 via SPI/RadioLib): 260/520/1040 kbps on air;
  delivered 104-210 kbit/s on the T3S3 pair at about 2 m indoors; range
  not measured beyond the bench.

Uses: an interface for Reticulum, or a transparent serial pipe. The FLRC
link has no encryption of its own; Reticulum encrypts end to end.

## Maintenance rules

1. Tests stay green: `pio test -e native`, `pio test -e native_flrc`,
   every `pio run` environment, flrn's pytest.
2. Docs stay true: every published number comes from a dated bench run in
   STATUS.md; a claim that was never measured is not made.
3. Nothing new without a dated need: an issue or a request from someone
   who will use it.

## Repo layout (target)

```
flrnode/
├── firmware/            # PlatformIO workspace (Arduino framework)
│   ├── src/             # main.cpp entry, apps (bridge, ping/pong, diag_app)
│   ├── src/core/        # transport-agnostic: HDLC, L2/ARQ, buffers, stats, LBT
│   ├── src/transport/   # espnow_transport.cpp / flrc_transport.cpp
│   ├── test/            # native tests: pio test -e native, -e native_flrc
│   └── platformio.ini   # envs: d1_mini, esp32_dev, t3s3 (bridge/pinger/
│                        #   ponger/diag), native, native_flrc
├── host/
│   ├── flrn/            # Python CLI: config, stats, link test, installer
│   └── reticulum.conf.example
├── flasher/             # web flasher (esptool-js) — static site (M5; empty today)
├── docs/                # protocol.md (normative), wiring.md, compliance.md,
│                        #   host-setup.md; benchmarks.md was never written
├── scripts/             # bridge_gate2.py, flrpong.py, bench_monitor.sh, install.sh
├── STATUS.md            # living state — UPDATE THIS after each session
└── TEST-CHECKLIST.md    # hardware steps the human must run (you write these)
```

## Architecture (immutable decisions)

```
[USB serial 921600 8N1] ⇄ [HDLC framer] ⇄ [Transport interface]
                                                ├── EspNowTransport
                                                └── FlrcTransport (SX1280)
```

- **Core is transport-agnostic.** Never leak transport specifics above the
  `Transport` interface (pure virtual: `begin`, `send(frame)`, `onFrame(cb)`,
  `pump()`, `stats()`; hooks with a default: `takeSendFailed()`,
  `minFrameLen()`, `maxInFlight()`, `peerTurnaroundMs()` —
  `firmware/src/core/transport.h` is the normative definition).
- **HDLC framing** exactly as RNS `SerialInterface` expects:
  flag 0x7E, escape 0x7D (0x7E→0x7D 0x5E, 0x7D→0x7D 0x5D), NO FCS and no
  inner type byte (amended at the M2 bench, 2026-09-28: RNS carries no
  CRC here; integrity is RNS's end-to-end, reliability is the ARQ
  layer). One L3 frame is 0-512 B, and a bridge must take a full frame
  written in one serial burst (ESP32: size the driver RX buffer, 2048 B).
  Protocol v2 (owner-approved 2026-12-05, after 8 bytes of a 246-byte
  frame reached the host altered at 1040 kbps): every L2 PDU and every
  frame on the air carry a CRC-16, so a frame altered inside the link is
  rejected (`rx_crc_fail` at decode, `rx_frame_fail` at reassembly) and
  recovered by the ARQ. Documented residual: the substitution of a whole
  valid leftover frame for another cannot be caught by any CRC. The
  serial framing itself still carries no FCS (RNS format).
- **MTU chain**: RNS default MTU 500 B → firmware fragments frames >
  transport MTU. ESP-NOW MTU = 250 B; FLRC MTU = 127 B; per-fragment
  payload budget = MTU − 6 (244 / 121: every PDU carries a 2-byte CRC-16
  and every frame a 2-byte trailer). Reassembly + dedup on RX. A
  transport may declare a minimum frame length (`minFrameLen()`; FLRC
  6 B): protocol v2 removed the L2 padding and reshape — every PDU is
  6 B or more by construction (ACK and empty NAK exactly 6, smallest
  DATA 7); only the transport's own refusal of shorter frames remains
  (protocol.md sections 4-6). A slow half-duplex
  transport also declares how many frames may be in transit and how
  long the peer is deaf after transmitting (`maxInFlight()`,
  `peerTurnaroundMs()`; FLRC: 1 frame, 1 ms). The ARQ honours both:
  its retry timer counts from queueing, so a radio queue must never
  hold more than it can put on air within T_retry.
- **Fragmentation & ARQ**: `docs/protocol.md` is the normative spec (PDU
  format, window/ACK/NAK state machine, constants, conformance matrix
  P-01..P-38, with P-19 split into a and b and P-22 withdrawn in v2).
  Implement from that spec
  only; do not re-derive formats here. The native suites reference the
  matrix IDs; HDLC golden vectors live in
  firmware/test/test_hdlc_golden/golden/.
- **LBT before every TX** (RSSI threshold + random backoff 1-15 slots).
  This is a regulatory requirement (see compliance).
- **Stats counters** on every layer (tx/rx frames/bytes, airtime ms, RSSI,
  retransmits) exposed over serial as JSON lines + to `flrn`.

## Regulatory compliance (NON-NEGOTIABLE)

Band: 2400-2483.5 MHz, ETSI EN 300 328 / EU decision 2021/1067.

- Max EIRP **20 dBm (100 mW) including antenna gain**. Default TX power
  12 dBm, the firmware clamp (`flr::kFlrcMaxPower`; the chip ceiling is
  13 dBm), so 14 dBm EIRP with a 2 dBi antenna = OK.
- Config UI must NEVER offer settings that exceed EIRP. If user sets antenna
  gain > 7.5 dBi, firmware must auto-reduce TX power and warn.
- LBT/CSMA kept always-on (adaptive equipment requirement).
- Default frequency 2440 MHz (avoids WiFi ch1/ch13 edges).
- `docs/compliance.md` is normative: update it with any RF change.
- Never disable encryption defaults; never implement replay of foreign
  protocols.

## Board matrix & wiring (verify against docs/wiring.md)

Verified on the bench after protocol v2: the T3S3 pair only.

| Board | MCU | Transport | Notes |
| --- | --- | --- | --- |
| WEMOS D1 mini | ESP8266 | ESP-NOW | 5 € tier. No LR mode. espnow.h core API |
| ESP32 DevKit | ESP32 | ESP-NOW | LR mode available (802.11 LR, ESP32-to-ESP32 only) |
| LilyGO T3S3 | ESP32-S3 | FLRC | pins: SCK 5, MISO 3, MOSI 6, NSS 7, RST 8, BUSY 36, DIO1 9 |
| Generic + bare SX1280 | ESP32 | FLRC | SPI + BUSY + DIO1; see wiring.md |

ESP8266 quirks: single radio; fix WiFi channel before esp_now_init();
encryption via esp_now_set_kok (PMK/LMK same as ESP32).

SX1280 / RadioLib 8 quirks (bench-proven on the T3S3 pair, 2026-11-24/25;
protocol.md section 7.2 has the details):

- RadioLib is not ISR-safe on Arduino: its SPI busy-waits call `yield()`,
  which panics from an ISR, and each SPI transaction heap-allocates.
  The DIO1 ISR only latches a flag and `pump()` does the radio work.
- A good FLRC packet raises RX_DONE alone (flags 0x0002); HEADER_VALID
  never appears. A corrupt one raises RX_DONE together with CRC_ERROR
  (0x0042), seen on both boards (verbose trace, 2026-12-05); the
  transport drops it by the flags. Datasheet erratum 16.3 asks for the
  packet status to be checked as well; the transport does not do that
  yet.
- TX staging writes the sent length into the chip's packet-length field
  and `startReceive()` leaves it there: restore variable length before
  every RX re-arm, or frames longer than the last TX are announced but
  never stored.
- Payloads shorter than 6 bytes are never stored (hence
  `kFlrcMinFrame`; the ACK is 6 bytes in protocol v2, which is why no
  padding is needed any more).
- The far end is deaf for 1.2-1.5 ms after each frame (it reads the
  packet and re-arms RX in loop context) and for 0.65 ms right after it
  transmits an ACK or NAK (profiler build, 2026-12-04; each RadioLib
  SPI transaction costs 50-70 us). Hence the 1 ms hold between two
  fragments (`kFlrcTurnaroundMs`) and the ARQ pacing above.
- The ping-pong (13-byte frames both ways) hides every length problem:
  prove radio behaviour with `t3s3_diag` and mixed frame lengths.
- RadioLib's high-level calls cost about 50-70 us per SPI transaction
  plus 2.5 us per byte (byte-at-a-time transfer): 11 transactions to
  start a TX, 11 to listen again after TX_DONE and 23 to read a frame
  and listen again. The transport therefore uses RadioLib's
  chip-level primitives after `begin()` (a subclass lifts the
  protected ones): 4 transactions per step, no standby.
- A TX can start straight from RX, and `SetRx` straight after TX_DONE
  (bench 2026-12-04, full pair gate; datasheet table 10-2 gives 60 us
  for TX to RX, and RadioLib's `setRx` returns once BUSY falls). The
  gate hides loss: see the loop rule two bullets down.
- After a TX ends the receiver is re-armed from `pump()`, and the
  peer's ACK arrives 0.25-0.4 ms after TX_DONE: the loop must call
  `pump()` within about 250 us of TX_DONE or that ACK is lost. The
  bridge therefore reads at most `kSerialBytesPerPass` (16) bytes from
  the serial port per pass (`flr::feedSerial`). Drained byte by byte
  in one pass, a 512-byte frame from the host kept `pump()` away for
  about 1 ms: with 8 frames in flight that cost one ACK in ten at
  520 kbps, each a 60 ms wait (bench 2026-12-05). Measure the loop,
  not only the radio: an isolated frame never loses its ACK.
- In continuous RX the chip's data pointer moves: a frame lands at
  offset 0 or 127 (the fragment after a 127-byte one). Always read at
  the offset `GetRxBufferStatus` reports.
- FLRC preamble: 32 bits is the chip's maximum AGC preamble (datasheet
  table 14-34), on top of a fixed 21-bit one. RadioLib rejects more, so
  a longer value stops the radio at init and the board prints no boot
  line.
- Datasheet erratum 16.1: in continuous RX (`SetRx` without a timeout)
  the chip can hang BUSY above about 220 packets/s; the workaround is
  single-packet RX with a re-arm after each packet. A five-fragment
  frame at 1040 kbps puts 350-400 fragments/s through the receiver.
- FLRC sensitivity, CR 3/4, PER 1% (datasheet table 6-5): -100 dBm at
  1040 kbps, -104 at 520, -105 at 260.
- Measure before optimising: a `-DFLR_M1_PROFILE` build and
  `profile.py` give the microseconds of every RadioLib call. The bench
  scripts (`m4_bench.py`, `gate.py`, `rates.py`, `repeat.py`,
  `profile.py`, `offsets.py`, `pairs.py`, `v2check.sh`, `ab_v1_v2.sh`,
  `ackanalyze.py`, `lostframes.py`) live in
  `docs/internal/bench/`, which is git-ignored: they exist on the bench
  machine only.

## Code conventions

- C++11 on the boards, C++17 in the native suites, PlatformIO. The
  Arduino cores compile the firmware as gnu++11: no generic lambdas, no
  return-type deduction. One .h/.cpp per module under src/core or
  src/transport.
- No dynamic allocation in steady state (pre-allocated ring buffers,
  static pools). No String class in core. millis()-based scheduling,
  no delay() in tasks.
- Every public function has a doc comment stating: thread/task context,
  max blocking time, failure mode.
- Unit tests (native env) mandatory for: HDLC roundtrip, escaping edge
  cases, fragmentation/reassembly, dedup window, and every fix. Golden
  vectors live in test/test_hdlc_golden/golden/. Transport code that
  talks to the radio is tested in `native_flrc` against the RadioLib
  stub (test/support/RadioLib.h): model in the stub the chip behaviour a
  test depends on, and watch each new test fail first.
- CI (`.github/workflows/ci.yml`) runs `pio test -e native`, `pio test -e
  native_flrc`, `pio run` (every env) and flrn's pytest, build and twine
  check. There is no lint step.
- Commits: conventional (feat:/fix:/docs:/test:), present tense, one
  logical change. No secrets, no personal data, no .env files.

## Host side

- `flrn` = Python 3.10+, zero deps beyond stdlib + pyserial (keep it
  installable with `pipx install flrn`). Commands: `flrn scan`,
  `flrn config`, `flrn stats`, `flrn test`, `flrn doctor`,
  `flrn setup`.
- `flrn scan` lists CH340 ports only; the T3S3 is native USB CDC, so pass
  explicit ports there.
- `flrn test` is a strict delivery test: every frame back, in order and
  unchanged, otherwise FAIL with exit 1. It paces itself: the bridge's
  ARQ window is 8 frames and the serial link has no flow control, so a
  burst beyond the window is refused (`tx_window_overflow`), never
  queued.
- Host installer (`curl -sSL flrnode.sh | sh`): installs rns (`pip install
  rns`), writes a reticulum.conf with the SerialInterface block for the
  detected port, starts rnsd, prints the Sideband next step. The
  clean-machine gate never ran (M3).
- SerialInterface block must set port speed 921600.

## Web flasher

Not started (M5). Intended design: static site in /flasher using
esptool-js (browser WebSerial). Board auto-detect via USB VID/PID,
firmware selection, progress UI, works on Chrome/Edge over WebSerial.
No build step required to serve (plain static files). Add boards to the
manifest, not to the code.

## Milestones (closed as a product 2026-12-05; update STATUS.md)

- [x] M1 ESP-NOW ping-pong — closed 2026-09-23 on the D1 mini pair with
      amended acceptance (0 send failures, 100% forward delivery, >= 99%
      round-trip; measured runs in STATUS.md). RSSI printing and the
      esp32 env hardware run move to M2 entry.
- [x] M2 HDLC bridge — closed 2026-09-28 with amended acceptance (gate 3
      ran on one bench PC with two isolated RNS instances; results in
      STATUS.md).
- [ ] M3 flrn CLI complete + host installer + doctor (code complete,
      gates pending: TEST-CHECKLIST.md). Not reached, not planned.
- [ ] M4 FLRC transport (needs SX1280 hardware): fragmentation/ARQ,
      benchmarks 260/520/1040 kbps at 10/50/100/500/1000 m. Bench
      2026-12-04: the bridge pair gate PASSES at 260, 520 and 1040
      kbps (about 2 m indoors) and a sender that reboots alone
      resyncs (20/20 after the reboot); the ping-pong acceptance
      (>= 99% round trip) FAILED that day with 98.8%, after 1000/1000
      and 993/1000 on 2026-11-24. Open: that loss on quick replies,
      the walk test and the benchmark matrix (STATUS.md). Not reached,
      not planned.
- [ ] M5 Web flasher + launch assets (README ES/EN, GIF, benchmark
      table). Not reached, not planned.

When a milestone needs physical hardware, write the exact steps in
TEST-CHECKLIST.md (flash commands, what to observe, what numbers to
write down and where) and stop. The human runs it and pastes results
into STATUS.md.

## Bench rules (real hardware)

- By default the human runs the bench. Only when the owner asks, you
  drive it yourself with the owner present; record such runs in
  STATUS.md as agent-run, with the same numbers and the same honesty.
- Antennas on every board before any transmit. Never raise TX power or
  disable LBT to make a measurement pass.
- Two identical USB boards: flash by the `/dev/serial/by-id/...` path
  (the `ttyACM*` number swaps between re-plugs) and tell them apart by
  the boot-line `sid`.
- Upload with `PLATFORMIO_UPLOAD_FLAGS="--no-stub"`: the esptool stub
  handshake fails intermittently on one board. A board that stays silent
  after a re-flash needs manual download mode (hold BOOT while plugging
  in, flash, then press RST).
- The t3s3 envs build 4 MB images (a bench unit carries a 4 MB chip and
  an 8 MB image boot-loops). An env inherits only the `${t3s3.*}` keys
  it names.
- A build flag must be in the same command as the upload
  (`PLATFORMIO_BUILD_FLAGS="-DFLR_M1_PROFILE" pio run -e t3s3_bridge
  -t upload --upload-port ...`): a separate `-t upload` rebuilds without
  it and flashes the normal firmware (bench 2026-12-04, two void
  measurements).
- The verbose build prints inside the radio loop. At 1040 kbps that
  delays the sender past the ACK and causes the loss it is meant to
  show (137 and 194 of 255 frames delivered in two passes). Use it to
  see a sequence, never to count loss at that rate.
- `repeat.py` skips a pass when a board does not report the rate on its
  boot line, and prints the boot line and flrn's reply when it does:
  read them. A build that dies at radio init looks like a reset glitch.
- In a verbose capture, trace text can sit between a frame's payload
  and its closing flag. Match frames by content after cutting at
  `{"t":"` (`lostframes.py`).
- One pass misleads: the room has loss bursts (ten passes of the same
  255 frames took 2.75 s to 6.71 s at 1040 kbps, all delivered).
  Repeat ten times (`repeat.py` in `docs/internal/bench/`) and quote
  best, median and worst.
- `repeat.py`'s `delivered` count is by content; `exact=False` only
  says the received list holds other runs too (trace text between
  frames). `lostframes.py` gives the frame-by-frame truth.
- `o_dropped` counts output bytes the host did not take (port closed,
  or not draining). A pass that gives up at its time cap shows there
  the frames delivered after the host closed the port: not a loss.
- To isolate a radio defect: `pio run -e t3s3_diag` (interactive bench
  tool, commands at the top of firmware/src/diag_app.cpp; no transport,
  no HDLC) and the `FLR_M1_VERBOSE` build flag (JSON traces, off by
  default). Diag toggles persist across runs: hard-reset both boards
  before each measurement. Measure latency with the normal build: trace
  lines share the serial port with the HDLC output.
- The T3S3's USB CDC holds a packet of exactly 64 bytes until more
  output follows (ESP-IDF guide, USB Serial/JTAG console, Data
  Buffering; the Arduino core in use, 3.0.7, sends no terminating
  packet, and `Serial.flush()` only re-arms the ISR and waits). A host
  that waits for one frame before it sends the next can wait forever
  for a frame whose tail sits in that packet: `repeat.py --inflight 1`
  stalled in its third pass every time (2026-12-05, four runs). More
  output carries the held packet through and nothing is lost. When a
  flow stalls, read the receiver's `rx_delivered` and `o_dropped`
  before blaming the radio.
- `repeat.py`'s stall probe writes a CTRL request to the receiver after
  3 s without bytes and leaves that pass; the probe's reply is not
  counted as a frame.
- To prove an integrity or recovery path on hardware, use the fault
  flags of TEST-CHECKLIST step 5 instead: `-DFLR_FAULT_PDU_CRC_EVERY=n`
  corrupts one PDU in n at the sender and
  `-DFLR_FAULT_FRAME_CRC_EVERY=n` one frame in n at the receiver (board
  builds only). With n = 40 and 16 a 255-frame soak each way came out
  intact, with rx_crc_fail 15 and rx_frame_fail 16 on each receiver
  (2026-12-05).
- Measure with mixed frame lengths, one frame at a time, before blaming
  the protocol: equal-length frames hide the length bugs above, and a
  burst hides them behind ARQ retries. Then repeat with several frames
  in flight: single frames hide queueing bugs (bench 2026-11-25: 360 of
  360 one at a time, 47 of 50 with eight in flight).
- Every bench procedure used to reset both boards, which hid a wedge:
  a node that rebooted alone on the sending side wedged that direction
  until the receiver was reset and then the sender (fixed 2026-12-04,
  protocol.md section 5.4; four residuals are documented there, the
  worst being a merged frame, with no counter for it, when the reboot
  hits a receiver that has delivered fewer than about 16 frames).
  Exercise a lone reboot on purpose before calling a flow robust
  (TEST-CHECKLIST step 3 has the procedure).

## Benchmarks format (docs/benchmarks.md; never written)

Table per rate: distance, LOS/urban, RSSI avg/min, throughput UDP,
latency p50/p95, frame loss %. Every row = one real measurement session,
dated, with board + antenna noted. No simulated numbers, ever.

## Language & docs

Code/comments/issues in English. README bilingual (README.md EN with
ES link, README.es.md). Docs are a product: screenshots, wiring photos,
and GIFs are features. Keep both languages in sync: update both or
neither.

## Hard don'ts

- Don't vendor RadioLib; declare it as a lib_deps dependency.
- Don't touch vendor/, flasher deps, or lockfiles unless the task demands it.
- Don't increase TX power defaults or remove LBT to "make tests pass".
- Don't fake benchmark rows or mark hardware milestones complete
  without real checklist results recorded in STATUS.md (human-run, or
  agent-run at the owner's request with the owner present).
- Don't refactor across layers in the same commit as a feature.
