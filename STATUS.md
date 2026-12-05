# STATUS

Living state. Update after each session (AGENTS.md).

## 2026-12-05: closed in order

The owner closed FLRNode as a product after a market study of the same
date: no gap as an independent product — WiFi on an ESP32 covers a fast
licence-free link at a lower price, and LoRa covers range. The project
stays as a working reference with its tests and its bench numbers, in
maintenance (AGENTS.md, "Project status").

State at closing:

- Verified on the bench (LilyGO T3S3 pair without PA, about 2 m indoors,
  2026-12-04 and 2026-12-05): two bridges facing each other pass at 260,
  520 and 1040 kbps on air; delivered rate for the 255-frame set, median
  104, 163 and 210 kbit/s; a CRC-16 on every L2 PDU and every L3 frame
  (protocol v2), with faults injected on purpose and recovered; a node
  that reboots alone resynchronises (20 of 20). Tests: 207 native cases,
  12 build environments, 69 tests for the host CLI.
- Not verified: range beyond 2 m; the ESP-NOW tier on hardware after
  protocol v2; the ping-pong acceptance (98.8% on 2026-12-04 against
  99%); a pair mixing protocol v1 and v2; the host installer and
  `flrn doctor` on a clean machine.

If someone picks it up, in order:

1. Re-verify the ESP-NOW tier on the D1 mini and ESP32 boards.
2. The range walk test at 260 and 1040 kbps (TEST-CHECKLIST step 4).
3. The ping-pong acceptance (TEST-CHECKLIST step 2).
4. The host installer gate (TEST-CHECKLIST Gate 3).

Repository, public, on 2026-12-05: 3 stars, 0 forks, 0 issues; 40 local
commits ahead of origin/master before the closing commits. Research
notes of the market study, untracked:
docs/internal/research/2026-12-05-landscape.md.

## Milestones

M3 to M5: not reached, not planned (2026-12-05).

- [x] M1 ESP-NOW ping-pong — CLOSED 2026-09-23, amended acceptance (see
      hardware results below)
- [x] M2 HDLC bridge — CLOSED 2026-09-28, amended acceptance (see
      hardware results below)
- [ ] M3 flrn CLI + host installer — CODE COMPLETE; awaiting gates
      (TEST-CHECKLIST.md phases; owner twine upload)
- [ ] M4 FLRC transport + benchmarks (bridge pair gate PASS
       2026-12-04; ping-pong acceptance not met on the 2026-12-04 run;
       walk test and benchmark matrix pending)
- [ ] M5 Web flasher + launch

## M1 amendments

These amendments stand on their own as the binding M1 scope decisions.

- Acceptance runs unicast + CCMP on the D1 mini pair. Broadcast was
  dropped: no MAC ACK made 0%-loss environment-dependent, and unencrypted
  broadcast deviated from the encryption-default rule.
- RSSI is not available on ESP8266, and the pinned ESP32 core (2.x)
  callback does not expose it either; ESP32 prints RSSI once the project
  moves to core 3.x (transport branch ready, ifdef'd). "rssi" omitted on
  d1_mini for M1.
- ESP-NOW LBT basis: inherited 802.11 MAC CSMA/CCA (docs/compliance.md).
  The blanket "LBT before every TX" wording in AGENTS.md applies to the
  FLRC tier from M4.
- esp32_dev envs are build-only until a DevKit exists.

## M1 hardware results (2026-09-23, bench)

2x WEMOS D1 mini (A ponger E8:DB:84:DC:63:E1, B pinger
E8:DB:84:DC:65:8C), stock PCB antennas, channel 1 (site scan: no APs on
1; nearby APs on 10/11), CCMP unicast, TX 17.5 dBm firmware-pinned
(EIRP 19.5 dBm). Runs 1-2 at ~0.3 m on the desk, run 3 ~1 m apart and
perpendicular. Full logs: firmware/logs/.

| Run | Forward delivery | Round-trip unique | Loss | RTT p50/p95/max | send_fail |
|---|---|---|---|---|---|
| 1 | 1000/1000 (highest_seq 1000) | 994/1000 | 6 | 0/3/42 ms | 0 |
| 2 | 1000/1000 (highest_seq 1000) | 996/1000 | 4 | 0/3/- ms | 0 |
| 3 | 1000/1000 (highest_seq 1000) | 995/1000 | 5 | 0/3/48 ms | 0 |

The ponger received every PING in all runs (15-17 MAC-retransmit
duplicates per run, absorbed correctly). The residual ~0.5% loss lives
exclusively in the unrecovered echo (return) path.

Amendment (owner-approved 2026-09-23): the original "0 packet loss"
criterion assumed a protected return path; M1's one-shot echo has none
by design. Amended acceptance: zero send failures AND 100% forward
delivery AND >= 99% round-trip delivery — met in all three runs. The
remaining ~0.5% is exactly the M2 ARQ work (protocol.md sections 5-6).

Bench findings fixed during the session:

- esp_now_send returned -3 on ESP8266: missing esp_now_set_self_role.
  Fixed in 654bb63 and validated by three full runs.
- PLATFORMIO_BUILD_FLAGS string literals need escaped quotes (\");
  TEST-CHECKLIST.md corrected.

## M2 hardware results (2026-09-28, bench)

Same D1 mini pair (A ponger→bridge E8:DB:84:DC:63:E1, B pinger→bridge
E8:DB:84:DC:65:8C), channel 1, CCMP unicast, TX 17.5 dBm firmware-pinned.
Hosts: single bench PC running two isolated RNS instances (see amendment).

| Gate | Result | Evidence |
|---|---|---|
| G1 native | PASS | 70/70 in 10 suites (post wire-format fix), 6/6 embedded envs |
| G2 bridge bench | PASS (re-run) | 9/9 frames A->B in-order, 3/3 B->A; ARQ stats: 8 retries, 6 NAKs, 0 dropped — the M1 ~0.5% return-path loss recovered as designed |
| G3 Reticulum E2E | PASS | flrpong (scripts/flrpong.py): two E2E encrypted RNS links over the radio; "PING sent / RECV 'ping from X' / PONG (proof) received — ROUND TRIP COMPLETE" on BOTH sides (4.94 s RTT each direction) |

Amendment (owner-approved 2026-09-28): gate 3 ran on a single PC with two
isolated RNS instances (separate config dirs, SerialInterface-only, no
AutoInterface — announces cross the radio only) instead of two Raspberry
Pi hosts. Cause: rpi-imager bug raspberrypi/rpi-imager#1439 (OS
customisations silently not applied on reflash) plus Pi WiFi provisioning
friction (rfkill persistence, wizard errors). The two Pi 3B+ remain the
target for the permanent deployment; nothing in the firmware depends on
the host choice.

Bench-found defects fixed during the session (each invisible without
hardware):

- RNS serial wire format: no FCS, no inner type byte (contrary to
  protocol.md section 2 as written). Protocol amended; firmware fixed in
  725a890 (hdlc + bridge_app + tests + golden regeneration + harness).
- RNS config format (2025-12 images): file must be named `config`
  (not `reticulum.conf`), interfaces under `[interfaces]`, keys
  `port`/`speed` (not `serial_port`/`serial_speed`). conf.example and
  host-setup.md corrected.
- rpi-imager #1439 workaround: cloud-init NoCloud `user-data` provisioning
  (scripts/fix-pi-sd-wifi.sh for card-side WiFi repair; sd provisioning
  notes in host-setup.md).
- RNS announce-handler API: handlers are objects with `aspect_filter`
  and a `received_announce` method — plain functions are silently
  ignored. flrpong implements the object form.

## Session log

- 2026-09-23: market study (internal), README/AGENTS/protocol cleanup,
  M1 design spec (independently reviewed, v2), implementation plan. All plan
  tasks implemented; every task went through the review gate: native
  suite 21/21 across 6 suites, embedded gate 4/4 [SUCCESS], EIRP pinned
  at 17.5 dBm. Awaiting the hardware acceptance run
  (TEST-CHECKLIST.md); M1 closes when its results are pasted here.
- 2026-09-23 (later): hardware acceptance session on the D1 mini pair.
  Bench-found and fixed: missing esp_now_set_self_role (esp_now_send -3),
  build-flag quoting. Three acceptance runs recorded above; M1 closed
  with the owner-approved amended acceptance.
- 2026-09-24 (M2 build): full L2 per protocol.md (pdu codec, fragmenter,
  ARQ window/backlog/NAK) + bridge app + host artifacts implemented via
  the 12-task reviewed plan. Native suite 68/68 in 10 suites, six embedded
  envs green. Awaiting TEST-CHECKLIST gates 2 and 3.
- 2026-09-28 (M2 close): gates 1-3 PASS. Wire-format fix wave (725a890:
  RNS serial = flag+escape+flag, no FCS/type — protocol section 2 amended);
  gate 3 on single PC w/ two isolated RNS instances (amendment, rpi-imager
  bug #1439); conf.example + host-setup corrected to RNS 2025-12 format;
  flrpong added to scripts/. M2 CLOSED.
- 2026-09-28 (M3 build): flrn package + installer + docs via the
  12-task reviewed plan. link (RNS framing + CTRL client), detect
  (CH340 sysfs + boot probe), commands (scan/stats/config/test/doctor/
  setup), cli entry, FakeBridge integration suite. Tasks 1-12 closed
  at HEAD 71522fa — key commits: 5dc729a link, 39b2ad9 detect,
  06c37b1 scan/stats, 7d6c53e+a2f81e7 config (+wave), 9cb13fe
  test/doctor/setup/cli, ca8571e+28c3333 cli waves, b94c814 FakeBridge,
  ee72a78+51089e3 test waves, 71522fa packaging. Counts: native
  89/89 in 11 suites (grown from 68), pytest 43/43 (9 link + 1 detect
  + 2 scan_stats + 5 config + 7 test_doctor + 19 integration), six
  embedded envs green. Packaging: wheel builds clean, twine PASSED,
  fresh-venv install smoke OK; README bilingual with quick start.
  Review adjudications recorded: set replies carry the effective
  post-clamp value (§8); node_id get plumbed from the boot MAC;
  client-side channel range check removed — firmware bad_value is the
  single authority; partial applies raise a DESYNCED error naming
  applied/failed ports; FakeBridge mirrors the firmware classifier
  incl. the one-trailing-\n exemption and strict numerics.
  STOP: the human runs TEST-CHECKLIST.md gates 1-3 (incl. the PMK
  single-reset persistence discriminator and the owner twine upload)
  and pastes results here; M3 closes only then.
- 2026-09-30 (pre-release review): full-repo review wave before public
  GitHub upload (independent firmware + host review lanes, then fix
  lanes; nothing committed — owner reviews the tree). Firmware:
  configured pmk now actually reaches the radio (setKeys, applied in
  begin() as PMK and — single-peer model — peer LMK; zero key keeps
  the dev-key fallback, boot "warn" reports which); ARQ spurious-NAK
  storm fixed to the §5.3 trigger (+25 ms aged latch, edge-latched);
  receiver reboot baselines mid-stream (kills the one-way dead link
  until seq wrap); sender parks seq allocation beyond cum+W (§5.1
  MUST); ACK on any slot completion + tick/GC path; modular millis
  deltas; bridge txFail wired; stats line 512. Host: install.sh PEP
  668 cascade + root guard + ~/.local/bin probe; flrn OSError/dialout
  hint, zero-bridges clean error, ctrl() drain + event skip,
  exclusive=True→PortBusy, Ctrl-C exit 0, -n 1-255, doctor via
  configparser, conf.example key fixes, LICENSE ships in sdist+wheel,
  [test] extra, script nits. Docs: protocol.md §5.2 B3 bitmap header
  (pre-amendment leftover), §5.5 aligned to the 14-key schema, §2 raw
  boot-lines decision, §3 single-peer known limitation, §8
  stats_period honest semantics (emitter deferred); compliance.md
  link-keys section; README EN/ES checkbox sync + known limitation;
  host-setup.md systemd mislabel. TEST-CHECKLIST gate 1 counts
  updated; gate 2.7 rewritten as apply/pair/persist with a negative
  control (the old discriminator passed vacuously while pmk was dead
  config). Counts: native 96/96 in 11 suites (test_p08 rewritten, 7
  new ARQ tests), pytest 58/58 (15 new), 7/7 envs green. Deferred
  (owner decisions): oDropped_ not in the stats schema (coordinated
  fw+host wave, post-gates), fw version scheme, native-env transport
  compile check (CI gap), fix-pi-sd-wifi.sh placement, ESP8266 UART
  ring soak → M4 checklist.
- 2026-11-16 (M4 kickoff): owner decision — the D1 mini tier reached its
  practical ceiling; M3 bench gates and the twine upload stay deferred
  (not dropped). Both LilyGO T3S3 (ESP32-S3 + SX1280) arrived. M4
  design starts at a hardware bring-up gate (FLRC ping-pong on the T3S3
  pair) before the full transport.
- 2026-11-16 (M4 spec): frozen pre-spec resumed per its own resume
  procedure (hardware in hand + M3 deferral lifted the pause). Research
  deltas owner-approved same day: RadioLib 8.0.0 pin (beginFLRC config
  structs, #1644 fixed) and Without-PA variant (NO setRfSwitchPins —
  frozen doc over-generalized the PA-variant issue #1488). Formal spec
  written: docs/internal/specs/2026-11-16-m4-flrc-transport-design.md
  (Part 1 = transport + flrc_policy + native_flrc stub env + config
  image v2 + wiring.md/compliance/protocol §7.2 amendments + M4
  checklist; Parts 2-3 framed only). Awaiting owner spec review, then
  writing-plans.
- 2026-11-16 (M4 Part 1 build): FLRC transport implemented inline from
  the 11-task plan (executing-plans, native execution, master direct
  per owner; spec TX-path amendment: 8-frame TX FIFO replaces the
  single-pending_ model — sendFragment_ ignores send() refusal by
  design and RadioLib has no driver queue). Commits 0bc686d..HEAD:
  flrc_policy (LBT -66 dBm/8 attempts, §16.4 sync validation, rate map
  1040→1000, own ToA math) + compliance.md FLRC section; ARQ parametric
  MTU (123 for FLRC, P-16 saturation pin); RadioLib 8.0.0 stub +
  native_flrc env (in CI); FlrcTransport (init order with first-failure
  stage, TX FIFO + LBT pump one-radio-op-per-tick, RX DIO1 ISR with
  CRC gating + finishTransmit→startReceive re-arm — clearIrqStatus is
  protected in 8.0.0, caught by the first real t3s3 build); config
  image v2 29 B (rate u16/freq/sender_id + v1 migration — plan slip:
  rate does not fit u8, spec amended in place); CTRL runtime caps +
  18-key stats schema (oDropped_ owner-approved into the wave); t3s3
  envs + main wiring (USB CDC, sender_id generated once, efuse
  node_id, radio-fail → CTRL-only loop, no SOS halt); flrn wave
  (18-key table, rate/freq config with pair-desync gate, tp/freq/rate
  boot fields, FakeBridge caps mirror); wiring.md NEW; protocol.md
  §7.2 rewritten (sync 14 24 C5 A9 + trap rule, LBT constants) + §8
  (rate/freq/sender_id semantics, 18 keys, read_only) + P-16 wording;
  AGENTS.md transport line caught up to transport.h. Counts: native
  111/111 in 12 suites, native_flrc 20/20 in 4 suites, embedded 11/11
  envs green (RadioLib 8.0.0 pinned — the repo's first lib_deps),
  pytest 62/62. M4 bring-up checklist in TEST-CHECKLIST.md. Deferred
  (owner-visible): antenna-gain config key (documented 2 dBi basis +
  manual derating rule in wiring.md), CDC port enumeration in flrn
  scan/doctor (CH340-only today — pass --port), ESP8266 UART ring soak
  (unchanged). STOP: the human runs TEST-CHECKLIST M4 steps 0-4 and
  pastes results here; v0.5.0 tags at step 2 PASS minimum (owner call).
- 2026-11-16 (M4 Part 1 review): independent whole-branch review
  (fresh oracle lane over 0bc686d..c8f7141): 0 Critical / 3 Important
  / 5 Minor; all five plan Review Focus hazards verified as genuinely
  pinned. Fixed in one TDD pass: TX_DONE cleared inside the DIO1 ISR
  (level-storm + loop-SPI collision guard, fc1956b); config defaults
  clamped to the transport power ceiling on every load failure path —
  no more phantom tx_power 17 on fresh FLRC boots, FakeBridge aligned
  (67c5d76); wiring.md corrected (flrn scan is CH340-only — explicit
  ports on the T3S3 tier) + M4 troubleshooting block. Counts after
  the pass: native 112/112 in 12 suites, native_flrc 20/20 in 4
  suites, 11/11 embedded envs, pytest 62/62. Deferred minors
  (owner-visible, none blocking the bench): boot "fw" stays "m3" on
  M4 builds (version gate passes; bump with the v0.5.0 tag decision),
  clean v2 image boots print no "cfg" key (spec wording said v2),
  stats.py docstrings still say "14 keys", ping-pong TX-error requeue
  can drop a frame if the FIFO refilled mid-flight (unreachable at
  ping cadence), LBT settle is one loop tick rather than a measured
  >=100 us since last radio op (first suspect if phantom lbt_giveup
  appears at bench). STOP stands: the human runs TEST-CHECKLIST M4
  steps 0-4.
- 2026-11-24 (M4 bench, board A only; agent-run on real hardware at
  the owner's request, owner present, one USB-C cable): hardware
  finding — the bench T3S3 carries a 4 MB flash chip, and the 8 MB
  image (board JSON default) boot-looped: "Detected size(4096k)
  smaller than the size in the binary image header(8192k)" →
  `assert failed: do_core_init`. Fixed in platformio.ini: the t3s3
  envs now interpolate `flash_size = 4MB` + `default.csv` (4 MB
  images also boot on 8 MB boards). Note: the envs inherit only the
  `${t3s3.*}` keys they name — an override written in the base section
  alone was silently ignored on the first attempt. Step 1 PASS:
  ponger boots `{"t":"boot","fw":"m1","tp":"flrc"}` plus the role
  line, no radio error. Step 3, single-board portion: bridge boots
  `{"t":"boot","fw":"m3","mode":"bridge","tp":"flrc","freq":2440,
  "rate":260,"sid":62004,"warn":"flrc"}`; flrn over native USB CDC
  works with explicit ports — 18-key stats table (all zero at idle,
  lbt_giveup 0, no phantom), config get rate/freq/tx_power (default
  tx_power 12 on a clean FLRC boot), set rate 520 → survives a real
  hardware reset (boot line rate 520, same sid) → restored 260;
  tx_power 30 clamps to 12; rate 9999 rejected `bad_value` with state
  intact. DTR/RTS reset does reboot this CDC board and the same
  handle keeps reading. No radio TX happened in this session (no
  peer; `FlrcTransport::send()` is the only TX path). Still pending:
  board B sanity, step 2 ping-pong, the pair half of step 3 and
  step 4 (second USB-C data cable or a battery).
- 2026-11-24 (M4 bench, board B; agent-run on real hardware at the
  owner's request, owner present): board B (USB serial
  AC:27:6E:CD:5B:D0) passes the same single-board set — ponger boots
  `{"t":"boot","fw":"m1","tp":"flrc"}` with no radio error; bridge
  boots `{"t":"boot","fw":"m3","mode":"bridge","tp":"flrc",
  "freq":2440,"rate":260,"sid":20846,"warn":"flrc"}` (sender_id
  differs from board A's 62004; no "sync word repaired"; no "cfg" key
  on the clean v2 image); flrn stats 18-key table all zero at idle;
  get rate/freq/tx_power = 260/2440/12. Bench notes: a board only
  enumerates once switched on (board B sat connected but off through
  the first attempt and a 4-minute port watch); after a DTR/RTS reset
  the CDC port can drop a few ms late, so a boot-line reader must
  reopen on EIO (flrn's own probe path was unaffected on both
  boards). Both boards now carry the bridge firmware at defaults
  (260 kbps, 12 dBm, 2440 MHz). Still pending: step 2 ping-pong (one
  board needs the pinger reflashed), the pair half of step 3 and
  step 4 — second USB-C data cable or a battery; antennas on both
  boards before any TX; with two CDC boards attached, tell them apart
  by the boot-line sid (bare `flrn scan` lists CH340 ports only).
- 2026-11-24/25 (M4 bench, the pair; agent-run on real hardware at the
  owner's request, owner present): two T3S3 "Without PA" (A
  AC:27:6E:CD:5A:C4, B AC:27:6E:CD:5B:D0) at least 2 m apart, antennas
  on both, 12 dBm, 2440 MHz, 260 kbps unless noted, RSSI -49..-58 dBm.
  The session crossed midnight: a date in a code comment is the day of
  that measurement. Each finding was isolated on the hardware before
  its fix (diag app `t3s3_diag`, then one frame at a time):
  1. The DIO1 ISR called RadioLib: its SPI busy-waits call yield() =
     vPortYield() and panic from an ISR ("stack overflow in task
     loopTask" on the first TX_DONE). The ISR now only latches a flag
     and pump() does the radio work (b2b694e).
  2. A good FLRC packet raises RX_DONE alone (flags 0x0002);
     HEADER_VALID never appears. Requiring it dropped every valid
     frame in silence (b2b694e).
  3. Preamble 16 -> 32 bits (de71719): pong loss went from 8-15 per
     1000 pings to 0 and 7 in two runs. Ping-pong after 1-3: pings
     1000/1000, pongs 1000/1000 and 993/1000, RTT p50 4 ms, send_fail
     0.
  4. Bridge pair: `flrn test` delivered 1 of 50. Two RadioLib/SX1280
     behaviours, both read out of the chip's data buffer with the diag
     app: (a) TX staging writes the sent length into the packet-length
     field and startReceive() leaves it, so a frame longer than the
     last TX was announced (RX_DONE, right length, RSSI) but never
     stored; (b) FLRC payloads under 6 bytes are never stored, and the
     ACK, the empty NAK and a 1-byte last fragment are 4, 4 and 5
     bytes. Fixes: RX length restored on every re-arm and
     `kFlrcMinFrame` (088cc2a); L2 pads the ACK and the empty NAK to
     6 B and reshapes a 1-byte tail on transports whose
     `minFrameLen()` is above 4 (4df2831). ESP-NOW on-air bytes are
     unchanged (pinned by tests); its bridge was not re-run on
     hardware.
  5. `flrn test` printed PASS with exit 0 on that 1 of 50: the verdict
     allowed losses. It now requires every frame back, in order and
     unchanged (29203ad).
  6. ESP32 serial RX buffer (driver default 256 B): a 300 B frame never
     reached ARQ and a 400 B frame arrived as 286 B. Now 2048 B
     (e30c06e); frames of 124..512 B arrive intact.
  7. Turnaround race: the receiver is deaf for about 2-2.5 ms after a
     frame (packet read + RX re-arm in loop context) and the sender
     started its next frame about 2 ms after its TX_DONE. Sweep over
     21 multi-fragment frames (46 fragment transitions), one frame at
     a time, hold after TX 0 / 1 / 2 / 4 ms: frames needing a NAK
     round 8 / 0 / 0 / 0, tx_retries 26 / 0 / 0 / 0. With no hold one
     frame was lost for more than 10 s in one run (a retransmitted
     fragment is lost the same way). Hold set to 2 ms, TX start only
     (b3b0f93). After it, 36 frames one at a time (18 each direction):
     36/36 delivered, medians 124 B 12.6 ms, 246 B 19.2, 247 B 22.7,
     300 B 25.3, 400 B 34.0, 493 B 44, 512 B 43; one NAK round. A
     longer run of the same kind, 180 frames each direction (840
     fragment transitions): 360/360 delivered, medians unchanged (124 B
     12.6 ms to 512 B 42.8 ms), 3 frames needed a recovery round, 0.4%
     per transition, consistent with the residual loss ping-pong showed
     (not separated from a frame-boundary race of the one-at-a-time
     host). Before the hold 8 of these 21 frames (38%) needed one.
  8. Bench notes: both boards share VID/PID, so flash by the
     /dev/serial/by-id path and with
     PLATFORMIO_UPLOAD_FLAGS="--no-stub"; the trace lines of an
     FLR_M1_VERBOSE build share the port with the HDLC output, so
     latency is measured with the normal build. The local bench tools
     (not versioned) are in docs/internal/bench/: `m4_bench.py` runs
     the whole pass (flash, gate both ways, soak of 255, rates 520 and
     1040, restore 260, sender-alone reboot); it needs a venv with
     flrn installed editable and pyserial.
  9. Flows, not only frames: with up to 8 frames in flight the same
     pair delivered 47 of 50 with tx_retries 150-202 and the run never
     finishing in 60 s (a lean host reader gave the same, so not the
     host). Cause, from the code: the ARQ hands every fragment of every
     frame to the radio queue at once and stamps the 60 ms retry timer
     at queueing; the FLRC queue holds 8 PDUs and each occupies the
     radio for 8-13 ms, so fragments beyond the queue were never sent
     until a retry and the
     rest went on air after their timer. With one frame in transit
     (host-paced): 50/50, 0 retries, 0 NAKs, 1.15 s. ESP-NOW (1-2 ms
     per PDU) never showed it. Fix: ArqSession keeps frames pending
     until the transport may take them (`maxInFlight()`, FLRC 1) and
     waits `peerTurnaroundMs()` (FLRC 3 ms) after an ACK or NAK, the
     receiver being deaf right after it transmits (3cbd822 declares
     the two limits, 3111dc9 implements the pacing). Native tests only
     so far: the pipelined gate on the pair is PENDING
     (TEST-CHECKLIST step 3).
  10. Frame boundary, measured with pairs of frames: at a 2 ms
     transport hold the second frame needed a retry in 27 of 40 pairs
     of 100 B (1 of 40 at 3 ms, none from 4 ms); two 246 B frames: 10
     of 10 at 2 ms, none from 3 ms. Trace: the receiver finishes its
     ACK about 3 ms after the frame and is deaf again right after it;
     the sender started the next frame at about 3 ms. Hence the pacing
     in item 9 lives in the ARQ and the transport hold stays at 2 ms
     (fragment to fragment).
  11. Serial output: the CDC TX buffer was 256 B too. Periodic stats
     lines on a port nobody read made Serial.write() wait up to 100 ms
     with the radio loop stopped, and frames the ARQ had delivered were
     dropped in the bridge output ring (`o_dropped` 1036 and 518 bytes
     in one gate run). TX buffer 2048 B (d6bf214); `flrn test` drains
     the sender's port (29fdfac); since 4673ec8 a short serial write is
     counted as dropped output.
  12. Independent review of 8c72279..b3b0f93 plus the working tree
     (read-only oracle lane): no Critical defect from the diff; L2
     budget math, padding, IRQ latch and the regulatory constants
     checked correct. Found: the pre-existing wedge on both tiers (a
     sender that reboots alone restarts its sequence numbers, the
     receiver discards the frames as stale, and that direction stays
     wedged until the receiver is reset and then the sender; reproduced
     natively; every bench procedure resets both boards, so it never
     showed), the frame-boundary collision of item 10, four small
     transport defects (RX lengths 1..5 pushed although never stored, a
     failed startTransmit left RX un-armed, airtime truncated per TX,
     short sink writes uncounted) and that t3s3_diag transmits without
     LBT (now a bench-only exception in compliance.md).
  Environment during the runs: Bluetooth headphones connected to the
  PC and a WiFi network on channel 1 nearby.
- 2026-12-04 (resumed, boards disconnected): committed what the
  2026-11-25 session left in the tree: the transport side of the
  pacing and the four review fixes (3cbd822, 4673ec8) and the ARQ
  sender pacing (3111dc9). Counts: native 136 in 13 suites,
  native_flrc 40 in 4 suites, 12 envs build, pytest 69. Two more
  findings from that session's work: a transport hold of 4 ms or more
  was needed at a frame boundary when the next frame was already
  queued (the receiver is deaf again right after its ACK), which is
  why the pacing lives in the ARQ; and a lost final ACK made the
  sender mark a delivered frame DROPPED (its retransmissions are
  stale and stayed silent). An independent design review rejected a
  first proposal for the sender-reboot wedge of item 12 (it fired on
  every normal full ACK and covered half the SEQ space) and produced a
  corrected one; that fix also answers a RETRY retransmission of a
  frame the receiver already has, which closes the lost-ACK case. It
  is being implemented with native tests. The pipelined gate passed
  later the same day (next entry); the bench tools are in
  docs/internal/bench/ (`m4_bench.py`, `rates.py`).
- 2026-12-04 (bench, the pair; agent-run on real hardware, owner
  present, antennas on both, about 2 m indoors, firmware 3111dc9): the
  pipelined gate PASSES. `flrn test`: 50/50 in order and unchanged in
  each direction at 260, 520 and 1040 kbps. `flrn test -n 255`:
  255/255 in each direction at 260. `tx_window_overflow`,
  `o_dropped` and `nak_sent` are 0 in every run. Airtime for the 110
  fragments of 50 frames: 506 ms at 260 kbps, 253 at 520, 130 at 1040.
  RSSI -48..-56 dBm. Residual, once per run of 50 frames in one
  direction: a lost final ACK leaves `tx_retries 5`, `tx_dropped 1`
  and `rx_stale 5` although the frame arrived, because the
  retransmissions are stale and stay silent: about 1 send in 100
  stalls for 1.4 s and is counted as dropped. The sender-reboot fix
  being implemented answers a RETRY retransmission of a frame the
  receiver already has, which is this case.
  Throughput and latency with 3111dc9 (same bench, A -> B, the
  255-frame set of `flrn test`, 50780 bytes, 8 frames in flight):

  | rate kbps | 255 frames in | goodput  | tx_retries | tx_dropped | airtime  |
  | 260       | 8.87 s        | 45.8 kb/s| 45         | 3          | 2654 ms  |
  | 520       | 5.50 s        | 73.8 kb/s| 17         | 1          | 1256 ms  |
  | 1040      | 7.85 s        | 51.8 kb/s| 46         | 3          | 687 ms   |

  Delivered 255/255 at each rate. One frame at a time, median latency
  for 8 B / 123 B / 246 B / 512 B: 3.5 / 9.4 / 19.1 / 42.3 ms at 260;
  3.0 / 6.5 / 12.6 / 29.3 ms at 520; 2.5 / 4.8 / 10.1 / 24.6 ms at
  1040. The slow outliers (up to 1.2 s) are the lost-ACK stalls. Air
  time is 30%, 23% and 9% of the capture: the rest is turnaround
  (about 4-5 ms per fragment and 3 ms per frame) and the stalls, which
  is what holds 1040 kbps below 520 here. Bench numbers for STATUS,
  not docs/benchmarks.md rows (no distance, LOS or p95 yet).
  Boards left at 260 kbps, both reset. Still to run on the pair: the
  sender-alone reboot test.
- 2026-12-04 (bench, ping-pong; firmware 3111dc9, pinger on A, ponger
  on B, 1000 pings at 100 ms, 260 kbps, about 2 m): pinger
  `{"t":"m1_result","tx":1000,"rx":988,"loss":12,"send_fail":0,
  "ring_overflow":0,"rtt_p50_ms":4,"rtt_p95_ms":5,"rtt_max_ms":24,
  "verdict":"FAIL"}`; ponger `{"t":"pong_final","rx":999,"tx":999,
  "highest_seq":1000}`. Against the M1 amended criteria: send failures
  0, forward delivery 1000/1000 (highest_seq), round trip 988/1000 =
  98.8%, under the 99% line: TEST-CHECKLIST step 2 FAILS on this run.
  On 2026-11-24 the same pair gave 1000/1000 and 993/1000 after the
  preamble change. 11 of the 999 pongs were lost against 1 ping
  forward: the loss sits on the reply that follows a reception within
  a few ms, not on the air in general. Not root-caused. Candidates:
  the original sender's receiver not being settled that soon after its
  own transmission, or the quick RX-to-TX switch at the replier. The
  bridge has the same signature (about 1 lost final ACK in 100 sends).
- 2026-12-04 (bench, the final firmware ba6b9b4; same setup): the
  whole pass PASSES. `flrn test`: 50/50 each way at 260, 520 and 1040
  kbps; `-n 255`: 255/255 each way at 260. Sender-alone reboot (the
  receiver left untouched with its port held open; 20 frames before
  and 20 after): PASS in both directions; the receiver's `rx_stale`
  (8 and 5) shows it kept its state, sender `tx_dropped` 0. `tx_dropped`
  is 0 in every run: a lost final ACK no longer ends in a drop. Gate
  counters, sender and receiver side of the first run: tx_retries
  12/5 at 260, 9/2 at 520, 5/10 at 1040; `tx_window_overflow` and
  `o_dropped` 0.
  Throughput with ba6b9b4 (same frame set, A -> B, 8 in flight), the
  3111dc9 reference in brackets:

  | rate kbps | 255 frames in | goodput            | tx_retries | tx_dropped | airtime  |
  | 260       | 7.87 s [8.87] | 51.6 [45.8] kb/s   | 103 [45]   | 0 [3]      | 2904 ms  |
  | 520       | 4.28 s [5.50] | 94.9 [73.8] kb/s   | 20 [17]    | 0 [1]      | 1272 ms  |
  | 1040      | 3.39 s [7.85] | 119.9 [51.8] kb/s  | 6 [46]     | 0 [3]      | 647 ms   |

  Delivered 255/255 at each rate, and goodput now grows with the rate.
  Median latency per frame is unchanged (8 B 3.5 ms to 512 B 49 ms at
  260; 3.0 to 29.5 ms at 520; 2.9 to 24.8 ms at 1040); the slow
  outliers are at most 157 ms, no longer 1.2 s. Air time is 37%, 30%
  and 19% of the capture: the rest is turnaround. At 260 kbps this
  run retransmitted more than the reference (103 against 45;
  `rx_stale` 67, `ack_sent` 327): a frame whose final ACK is lost is
  now sent once more and answered, so the count follows the reply loss
  of the moment, which the ping-pong entry above shows is not
  settled. Boards left at 260 kbps with the bridge firmware.
- 2026-12-04 (review follow-ups; native only): an independent review
  of ba6b9b4 found no Critical defect and two gaps at a lone reboot,
  both outside the bench's 20/20. (1) With the peer's cum at 65529 to
  65534 and more frames queued than the window had room, the wrap
  band wedged again (reproduced natively: 0 of 8 delivered, the next
  frame parked for good): a window frame is now never started beyond
  `lastCum_ + W`, the tail waits for the cum to advance. (2) With a
  young receiver (cum below about 16) and frames half received, a
  lone sender reboot can merge frames with no counter moving: no fix
  without sender identity in the PDU; pinned by a characterisation
  test and listed in protocol.md 5.4 among four residuals. Also: the
  rule that ignores ACKs before the first allocation and the cost of a
  lost final ACK are pinned, the base stale and overflow rules carry
  the RETRY exception, and `tx_frags` is no longer counted twice on a
  re-key. Not on the bench: the wrap band needs a cum near 65535.
- 2026-12-04 (bench, where the milliseconds go; profiler build
  `FLR_M1_PROFILE` on ba6b9b4, one frame at a time, 20 reps per size,
  at 260, 520 and 1040 kbps; the numbers are the same at every rate
  because none of this is air time): each RadioLib SPI transaction
  costs about 50-70 us fixed plus 2.5 us per byte. Staging a TX (LBT
  probe, standby, startTransmit): 736 us for an 8-byte frame, 1021 us
  for 123 bytes. After TX_DONE the radio listens again after 648 us.
  After a good RX it listens again after 1213 us (8 bytes) to 1510 us
  (123 bytes or more): readData 400-694 us because it goes through
  standby, startReceive 338 us, finishTransmit 130 us,
  variablePacketLengthMode 114 us. Interrupt to service 6-15 us; loop
  tick 20 us. So the deaf windows are 0.65 ms after a TX and 1.2-1.5
  ms after an RX, not the 2-2.5 ms the turnaround holds were sized
  for, and the staging time already covers part of them. RadioLib
  8.0.0 issues 11 SPI sessions to start a TX, 11 to re-arm after
  TX_DONE and 23 to read a frame and re-arm: that is where the 4-5 ms
  per fragment goes. The fast path (read and write the data buffer
  without standby or re-staging) is designed against these numbers.
- 2026-12-04 (bench, holds cut to what the measured deaf windows need:
  `kFlrcTurnaroundMs` 2 -> 1 ms and `kFlrcPeerTurnaroundMs` 3 -> 1
  ms, on ba6b9b4): the gate passes at 260, 520 and 1040 kbps (50/50
  each way), soaks 255/255 each way. The 255-frame set, A -> B, 8 in
  flight, with the ba6b9b4 reference in brackets: 4.70 s [7.87] =
  86.4 [51.6] kb/s at 260 with 2 [103] tx retries; 4.16 s [4.28] =
  97.6 [94.9] at 520 with 34 [20]; 3.00 s [3.39] = 135.5 [119.9] at
  1040 with 17 [6]. Median latency of a 512-byte frame: 38.6 ms at
  260 (was 49.4), 25.7 at 520 (29.5), 20.5 at 1040 (24.8). One pass
  per rate, and the retransmission counts move a lot from pass to
  pass: read the 260 kbps jump with care. Air time is now 52%, 31% and
  22% of the capture.
- 2026-12-04 (bench, run-to-run spread; 1 ms holds on ba6b9b4; ten
  passes of the 255-frame set per rate, A -> B, 8 in flight, both
  boards reset before each pass): at 1040 kbps the capture took 2.75 s
  at best, 2.89 s median and 6.71 s at worst (185, 140 and 61 kb/s);
  at 260 kbps 4.69 s, 5.11 s and 6.47 s (86, 80 and 63 kb/s). Every
  pass delivered 255/255 intact. The slow passes are loss bursts: the
  worst 1040 pass had 32 NAKs, 101 retransmitted fragments and 27
  duplicate frames, against 0 NAKs in the best; at 260 kbps half the
  passes had 7 to 17 NAKs and 30 to 57 retries. Four passes in all
  counted one frame `tx_dropped` although it had been delivered. The
  clean pass is the protocol's own cost: about 4 ms per fragment, of
  which 1.4 ms on air at 1040 kbps. The bursts are not explained: LBT
  samples the channel once before a TX, so short WiFi bursts on
  2440 MHz would not be avoided.
- 2026-12-04 (bench, the fast radio path cb4e925 with 1 ms holds;
  profiler build, one frame at a time, 20 reps per size, the same at
  every rate): staging a TX takes 391 us for an 8-byte frame and 678 us
  for 123 bytes (was 736 and 1021); the radio listens again 365 us
  after TX_DONE (was 648); reading a frame takes 240 us (8 bytes) to
  543 us (123 bytes), was 1213 to 1510, and the chip keeps listening
  meanwhile. Per call: writeBuffer 350 us for 127 bytes and readBuffer
  354 us (RadioLib transfers byte by byte, 2.5 us per byte), setTx
  84 us, setRx 138 us, variablePacketLengthMode 114 us, the status
  reads 38-55 us. Gate with the normal build: PASS at 260, 520 and
  1040 kbps, soaks 255/255 each way, sender-alone reboot 20/20 after
  in both directions. The 255-frame set: 3.82 s at 260 (106 kb/s, one
  retry), 2.90 s at 520 (140 kb/s), 3.89 s at 1040 in a pass hit by a
  loss burst (37 retries, 30 stale).
  RX buffer offset (verbose build; 8, 64, 123, 127 and 13-byte frames,
  30 reps, 180 PDUs): the chip reports offset 0 for most frames and
  127 for the fragment that follows a 127-byte one, so in continuous
  RX its data pointer does not sit still. The fast path reads at the
  offset the chip reports, which is why everything arrives. The rule
  the chip follows is not determined; the worst case is 127 + 127 =
  254 bytes of the 256-byte buffer. A first attempt at this
  measurement was void: a separate upload step rebuilt without the
  build flag.
- 2026-12-04 (review of the fast path, no bench time): the
  corrupt-frame path is unchanged by the fast path and has never run
  on the bench. At 2 m no frame has arrived with the CRC or header
  error flag, so the drop path is untested on real hardware. Only
  RX_DONE and TX_DONE raise DIO1 (the same as RadioLib's high-level
  calls did); whether the chip raises RX_DONE together with the CRC
  error is not known. If it does not, the error flag stays latched
  until the next flags clear and that clear costs one good frame.
- 2026-12-04 (bench, no holds at all: both turnaround constants at
  0 ms on cb4e925, throwaway worktree): pairs of 100-byte frames
  written back-to-back needed no retry in 20 of 20 pairs at host gaps
  of 0, 2 and 4 ms (246 bytes: 19 of 20 at gap 0, 20 of 20 at gap 4).
  Ten passes of the 255-frame set per rate, all 255/255: at 260 kbps
  3.72 s at best, 3.80 s median, 4.05 s at worst (109, 107 and
  100 kb/s); at 1040 kbps, over nine passes (one skipped: a board did
  not report the rate on its boot line), 3.41 s, 3.47 s and 5.04 s
  (119, 117 and 81 kb/s). Gate PASS at the three rates, soaks 255/255
  each way, sender-alone reboot 20/20 after, both directions. Against
  the 1 ms holds (3.82 s in one pass at 260) this gains nothing worth
  a thinner margin: the 1 ms holds stay.
  The same runs show what limits 1040 kbps: every pass there, with 1 ms
  holds (37 retries, 30 stale) or without, retransmits 30 to 50
  fragments the receiver already had (rx_stale 30-37, ack_sent 285-292
  against 256 in a clean pass). With the old radio path a clean pass
  had 1 to 9. Each one waits out the 60 ms retry timer: about 1.9 s of
  a 3.5 s pass. At 260 kbps 1 to 2, at 520 kbps 7 in one pass.
- 2026-12-05 (investigation of the ACK loss at 1040 kbps with the fast
  path; open). Bench, throwaway builds in a separate worktree:
  - Not a collision with new data: the ARQ starts the next frame only
    after the ACK. Not the TX start either: standby before every TX
    left 33 and 21 stale and raised the NAKs to 33 and 16.
  - Timing matters. A 2 ms wait after every reception gave 12 stale in
    one pass (3.36 s, the best so far) and 8 frames dropped in the
    next. A 500 us wait after every reception was worse (30-40 stale,
    37-51 NAK): it delays the NAKs too, which then meet the sender's
    next fragment.
  - Re-arming through standby is worse (41-67 stale, 32-53 NAK), and
    without a second flags clear the link stalled in two passes of two.
  - A 64-bit preamble is not an option: RadioLib rejects it and the
    radio does not start.
  - The verbose build cannot count this (137 and 194 of 255 delivered).
    Its trace still shows the shapes: corrupt frames arrive as RX_DONE
    with CRC_ERROR (0x0042), 10 to 13 per pass at the receiver, and B
    stages its ACK before A has serviced its own TX_DONE.
  - Datasheet Rev 3.3: TX to RX in 60 us with no standby needed; FLRC
    AGC preamble 32 bits at most; sensitivity -100, -104 and -105 dBm
    at 1040, 520 and 260 kbps with CR 3/4; errata 16.1 (BUSY can hang
    in continuous RX above about 220 packets/s) and 16.3.
  Open: why one ACK in eight is lost at 1040 kbps (3% at 520, 1% at
  260) when the sender has been back in RX for 0.25-0.55 ms; why the 8
  frames in flight exhausted their retries in six experimental passes
  (never with the normal build); and whether a frame can reach the
  host altered (two passes with the 500 us wait delivered 254 and 253
  of 255 with nothing dropped by the ARQ).
- 2026-12-05 (bench, third round at 1040 kbps, three passes per
  variant, all in the throwaway worktree, with a trace that prints one
  line per corrupt frame and nothing else; captures in
  docs/internal/bench/traces/round3):
  - Base, the main tree's code: stale 51, 36, 39; NAK 20, 7, 5; 6.18 s
    in a stalled pass and 4.86 s; one frame dropped by the ARQ in two
    passes. At the sender 3, 7 and 6 corrupt frames arrived, almost
    none of them 6 bytes long: the lost ACKs (36 to 51 per pass) do not
    arrive at all, not even corrupt.
  - A 600 us hold on the ACK alone: 2.62 s with 6 stale, 3 NAKs and no
    corrupt frame (155 kb/s, the best pass so far), then 6.01 s (39
    stale, 26 NAKs) and 5.98 s (19 stale, 2 frames dropped). Not
    consistent.
  - 500 us after every reception: stale 23, 3, 11; NAK 32, 18, 29.
  The room moved between passes: 0 to 12 corrupt frames per pass at
  the receiver, and the bad passes are those with corruption on the
  data channel. Single passes cannot separate variants; interleave
  them.
  Frame by frame at the host (content match): every pass delivered
  what the host waited for, with one exception. With the ACK hold,
  pass 2 delivered frame 50 (246 bytes) with 8 consecutive bytes
  altered (positions 2 to 9) and the ARQ counted it as delivered.
  Nothing inside the link checks a payload (no CRC in the L2 PDU, none
  in HDLC). Two passes of the second round with a 500 us wait delivered
  254 and 253 of 255 intact with the port open and nothing dropped:
  most likely the same thing. Not seen with the main firmware in 23
  passes with a content check, heavy-loss passes included.
  Correction to an earlier reading: `o_dropped` (bytes) at 77 in a pass
  that gave up at its 60 s cap is an 8-byte and a 64-byte frame
  delivered after the host had closed the port (10 and 67 bytes on the
  wire), the designed behaviour.
  Boards left on the main build at 260 kbps; gate PASS at the end of
  the round.
- 2026-12-05 (protocol v2: CRC-16 on every PDU and on every frame; the
  owner approved it after the altered frame of the entry above).
  Design, normative in docs/protocol.md v2 and reviewed before it was
  written: CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, check value
  0x29B1, bitwise `l2Crc16`) as a 2-byte big-endian trailer on every
  PDU (DATA 6+n, ACK 6, NAK 6+3k) and as the last 2 bytes of every L3
  frame before fragmentation (wire frame L+2; budget = MTU - 6: FLRC
  121, ESP-NOW 244; a 512-byte frame is 5 fragments on FLRC and 3 on
  ESP-NOW; about 2.3% more bytes on air for RNS-sized frames). ver = 2
  with no dual path: a v1 node and a v2 node never talk and never
  corrupt each other, so both ends are flashed together (signature of a
  mixed pair: the v2 side counts rx_crc_fail while rx_frags stays 0).
  The reassembler verifies the trailer the moment the last fragment
  lands, before anything reports the frame: a failure delivers nothing,
  never enters the ACK bitmap, counts rx_frame_fail and restarts the
  slot empty; the existing gap and aged NAKs bring the fragments back,
  with no new ARQ state. On delivery the host gets exactly L bytes.
  Two counters join the stats schema after rx_window_overflow:
  rx_crc_fail and rx_frame_fail (20 keys). Withdrawn with v2: the
  padded ACK and empty NAK, both L2 minimum-frame rules, and matrix row
  P-30 (the two v1 budgets it interleaved no longer exist). Rows P-03,
  P-15, P-21, P-23 rewritten, P-22 withdrawn, P-33 to P-38 added.
  The first design verified the trailer only when a frame reached the
  head of the window. The review found that a frame completing out of
  order is already in the ACK bitmap at that point and retired by the
  sender, so a rejection at the head could never be retransmitted: the
  check moved to completion.
  Implemented with the tests written first. Native: 206 cases in the
  two native environments, all green; the 12 environments build; the
  host suite passes 69 tests. Two bench-only build flags inject faults
  for the hardware check (TEST-CHECKLIST step 5):
  -DFLR_FAULT_PDU_CRC_EVERY and -DFLR_FAULT_FRAME_CRC_EVERY. Bench
  results in the next entry.
- 2026-12-05 (bench, protocol v2 on the T3S3 pair, both boards on the
  same build; TEST-CHECKLIST step 5; log in
  docs/internal/bench/v2bench-17e99cd.log):
  - Gate: PASS at 260, 520 and 1040 kbps (50/50 each way), soaks 255/255
    each way, sender-alone reboot 20/20 after it in both directions,
    final gate PASS. Every run content-checked at the host: nothing
    altered.
  - Counters, normal build: rx_frame_fail 0 in every run; rx_crc_fail 0
    in ten passes at 260 kbps and 0 to 1 per pass at 1040 kbps.
  - Fault injection, both boards each time.
    -DFLR_FAULT_PDU_CRC_EVERY=40: soaks 255/255 each way, rx_crc_fail 15
    on each receiver (one in 40 of 607 PDUs), 29 retries, nothing
    dropped by the ARQ.
    -DFLR_FAULT_FRAME_CRC_EVERY=16: soaks 255/255 each way, rx_frame_fail
    16 on each receiver (one frame in 16), 53 retries (about 3.3 per
    rejected frame), nothing dropped.
  - Throughput, 255-frame set, 8 in flight. 260 kbps: 4.20 s = 96.7
    kb/s in one pass; ten passes 3.99 s best, 4.01 s median, 4.05 s
    worst = 101.3 kb/s, with one retry and one stale fragment in every
    pass. 520 kbps: 3.94 s = 103.2 kb/s in one pass, 24 stale. 1040
    kbps: 2.31 s = 175.5 kb/s in one pass; ten passes 2.03 s best, 2.26
    s median, 2.36 s worst = 179.5 kb/s, 1 to 8 stale. Against the v1
    firmware about 5% slower at 260 kbps (3.82 s in one pass with the
    same holds): the price of the extra bytes and fragments.
  - Latency of one frame sent alone: at 260 kbps 2.5 ms for 8 bytes and
    34.4 ms for 512; at 1040 kbps 1.3 ms and 16.5 ms.
  Not explained by this: the stale fragments (a lost ACK costs one) did
  not follow yesterday's pattern. Today 0.4% of the frames at 260 kbps,
  9% at 520 in one pass and 2.4% at 1040 (median); yesterday 1040 was
  the bad rate at 12-15%. An A/B with yesterday's firmware under today's
  conditions: next entry.
- 2026-12-05 (bench, A/B under the same conditions: the firmware
  before v2 (cb4e925's radio path) against v2, ten passes at 1040 kbps
  and five at 520, every one 255/255 intact; log in
  docs/internal/bench/ab-v1-v2-2026-12-05.log):
  - 1040 kbps: stale fragments per pass 30 to 37 (median 32) with the
    old firmware, 1 to 8 (median 4.5) with v2; capture 3.67 s median
    (110.7 kb/s) against 2.26 s (179.8 kb/s).
  - 520 kbps: stale 7 to 12 (median 9) against 19 to 30 (median 25);
    capture 3.04 s median (133.6 kb/s) against 3.98 s (102.1 kb/s).
  So the share of lost ACKs follows the firmware, not the moment, and
  it moves in opposite directions at the two rates. One count explains
  yesterday's 1040 figure: 255/8 = 31.9 is the number of 246-byte
  frames in the set, and in v1 that was the only shape ending in a
  127-byte fragment (123 + 123); with v2 it is 121 + 121 + 6 and its
  ACK is no longer lost. Nothing in the v2 set ends in a full fragment,
  so the 520 figure of v2 (one frame in ten) has no such candidate
  yet. Measured per size: next entry.
- 2026-12-05 (bench, v2, ACK loss by frame size, one frame at a time
  150 ms apart, 40 frames per size; docs/internal/bench/ackloss-v2.log):
  no ACK lost at any size at any rate. Sizes 8 to 512 bytes, last
  fragment 1, 7, 10, 30, 66, 81, 102, 120 or 121 bytes: retries 0 in 29
  of the 31 runs; the other two have one retry and one NAK each, a data
  fragment lost and recovered, not an ACK. The 240-byte frame (121 +
  121, the shape that lost every ACK at 1040 kbps in v1's flow) lost
  none of 40 at 520 or 1040 kbps. So neither the shape of a frame nor
  the rate alone loses the ACK: the flow does, with 8 frames in flight
  and the host writing as frames are delivered. The host window swept:
  next entry.
- 2026-12-05 (bench, v2, lost ACKs against the host window, three
  passes each; docs/internal/bench/inflight.log):
  - 520 kbps. 1 frame in flight: 0 and 0 stale (the third pass stalled,
    see below), 2.56 s = 159 kb/s. 2 in flight: 0, 0, 0, 2.57 s =
    158 kb/s. 4 in flight: 4, 1, 1, 2.64 s = 154 kb/s. 8 in flight: 26,
    23, 23 (9%), 3.96 s = 102.5 kb/s.
  - 1040 kbps. 1 in flight: 0, 3, 0, 1.96 s = 208 kb/s. 8 in flight:
    4, 6, 2, 2.16 s = 188 kb/s.
  The ACK loss grows with the host window, and a smaller window is
  better both ways: fewer lost ACKs and more throughput, because every
  lost ACK costs a 60 ms wait.
  Hypothesis, to be measured before any fix: with a window of 8 the
  host writes into the sender the frame 8 places after each delivered
  one, which in this set has the same size (the cycle has 8 sizes). When
  a 512-byte frame is delivered, the radio sends the 13-byte frame that
  follows it while the sender's loop takes a 512-byte burst from its
  serial port: HDLC framing, then ARQ tx with the bitwise CRC. If that
  work overlaps the end of the transmission, pump() runs late, the
  receiver is re-armed late, and the ACK, which arrives 0.25-0.4 ms
  after TX_DONE, is missed.
  One pass with 1 frame in flight stalled at 69 of 255 with nothing
  left to retransmit on the sender (retries 0, ack_sent 70): either the
  bench script's window logic waited for a flag it never counted, or
  the bridge dropped a frame at its output (o_dropped was not recorded
  in that run). To be checked with a raw capture before it is called
  either.
- 2026-12-05 (bench, the loop fix; docs/internal/bench/loopfix.log).
  The bridge loop read the whole serial port before pumping the radio,
  one byte at a time, so a 512-byte frame from the host kept pump()
  away for about 1 ms. The receiver is re-armed from pump() after a TX
  and the peer's ACK arrives 0.25-0.4 ms later: a TX_DONE that fell
  inside such a pass lost its ACK. With 8 frames in flight the host
  writes the frame 8 places ahead whenever one is delivered (the same
  size in this set), and when a 512-byte frame was delivered the burst
  landed on the end of the 13-byte frame that follows it. Evidence
  from the profiler build: 9 late TX_DONE services against 8 lost ACKs
  with 8 in flight, none of either with 1 in flight. The loop now takes
  at most 16 bytes per pass (flr::feedSerial; the test was written
  first and seen red).
  - 520 kbps, 8 in flight: 0 stale fragments in four passes (were 19 to
    30); 2.49 s median = 163 kb/s (3.96 s, 102.5).
  - 1040 kbps: 0 to 4 stale (were 1 to 8); 1.94 s median = 210 kb/s
    (2.26 s, 180).
  - 260 kbps: 0 stale (was 1 in every pass); 3.91 s median = 104 kb/s
    (4.01 s).
  - Gate with both lone-reboot tests: PASS. Native 207 cases, 12
    environments.
  Open: with 1 frame in flight two passes of nine stopped at frame 69.
  The receiver's bridge delivered all 70 frames it received and
  dropped no output byte; the host's capture ends 450 bytes into the
  512-byte frame 69 and nothing more arrived in 60 s. The bytes stopped
  between the bridge's output write and the host. Whether the device's
  USB CDC or the bench script's reader is to blame is not known; it
  has never shown with 8 in flight or in a `flrn test` soak.
- 2026-12-05 (bench, the stall with 1 frame in flight: understood, not
  fixed). Reproduced at will: `repeat.py --inflight 1` at 520 kbps
  stalled in its third pass in four runs of twelve, at frame 69, never
  in another pass. With the probe (a CTRL request written to the
  receiver after 3 s without bytes; capture in
  docs/internal/bench/traces/): the receiver's bridge had delivered
  every frame and dropped no output byte; the host's kernel buffer was
  empty and its reader alive; the stream had stopped 450 bytes into
  the 512-byte frame 69. The bridge had written 14,427 bytes by then
  and 14,363 had reached the host: exactly 64 bytes, one full-size USB
  packet, were held. The reply to the probe followed the held packet
  and everything arrived: frame 69 intact, nothing lost. The 254 of 255
  of the first probe run was the script counting the reply's two flags
  as a frame and closing the port early.
  Correction to the entry above: the frame in flight is delayed, not
  damaged.
  Cause, documented by Espressif (ESP-IDF guide, USB Serial/JTAG
  Controller Console, Data Buffering): data sent from the ESP32-S3 to
  the host can get stuck in host memory, and more data unsticks it. A
  bulk packet of exactly 64 bytes is taken as part of a longer
  transfer and held until a short packet ends it. The Arduino core in
  use (3.0.7) never sends that terminating packet: its ISR sends what
  the ring holds, 64 bytes at a time, and `Serial.flush()` only re-arms
  the ISR and waits (read in the installed framework). Upstream: PR
  #12606 (core 3.3.9) fixes a TX hang and data loss under sustained
  writes; the terminating packet arrives in 4.0.0.
  What it means: with traffic flowing, the next frame carries the held
  one, a delay of milliseconds. A host that waits for one frame before
  sending the next can wait forever for a frame whose tail sits in
  that packet, as the bench script did with 1 in flight. `flrn test`
  and a busy RNS node send more before they wait, which is why the
  soaks never showed it. Why it lands on the third pass and frame 69
  is not known.
  Options, none done: move the core to 4.x (every board env needs the
  bench again); send the terminating packet from the T3S3 sink with
  the IDF register call (to be proven on the bench); or document it
  for hosts and have `flrn test` nudge the board after a long wait.
- 2026-12-05: every bench run of this date above was agent-run at the
  owner's request, on the T3S3 pair about 2 m apart, antennas on both
  boards, TX power at its default.
