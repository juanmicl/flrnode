# STATUS

Living state. Update after each session (AGENTS.md).

## Milestones

- [x] M1 ESP-NOW ping-pong — CLOSED 2026-09-23, amended acceptance (see
      hardware results below)
- [x] M2 HDLC bridge — CLOSED 2026-09-28, amended acceptance (see
      hardware results below)
- [ ] M3 flrn CLI + host installer — CODE COMPLETE; awaiting gates
      (TEST-CHECKLIST.md phases; owner twine upload)
- [ ] M4 FLRC transport + benchmarks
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
