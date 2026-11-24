# TEST-CHECKLIST: M3 acceptance (flrn CLI + config + persistence)

The human runs this on the bench and pastes results into STATUS.md.
Time: ~30 min (plus one clean-OS installer run). M3 closes only when
the gate results are pasted.

## Phase 0: prerequisites

- The M2 bridge firmware still flashes and boots (M2 gate 2 already
  proved the pair talks).
- flrn installed on the bench host from this checkout:
  `pipx install --force host/flrn` (or `sh scripts/install.sh`).
- Both D1 minis (A = E8:DB:84:DC:63:E1, B = E8:DB:84:DC:65:8C), each
  flashed with the bridge firmware pointing at the OTHER board:

      Plug A only:
      PLATFORMIO_BUILD_FLAGS='-DFLR_PEER_MAC=\"E8DB84DC658C\"' pio run -e d1_mini_bridge -t upload
      Plug B only:
      PLATFORMIO_BUILD_FLAGS='-DFLR_PEER_MAC=\"E8DB84DC63E1\"' pio run -e d1_mini_bridge -t upload

  (escaped quotes mandatory — SCons strips bare quotes; both plugs
  back in for the gates)

## Gate 1: suites green (pre-handoff, re-run to confirm)

    cd firmware && pio test -e native          # 96/96 in 11 suites
    pio run -e d1_mini_pinger -e d1_mini_ponger -e d1_mini_bridge \
        -e esp32_dev_pinger -e esp32_dev_ponger -e esp32_dev_bridge
                                             # 6x SUCCESS
    cd ../host/flrn && python -m pytest      # 58 passed

## Gate 2: flrn smoke over the air

1. `flrn scan` — BOTH bridges listed, fw `m3`, mode `bridge`,
   channel 1, correct MACs.
2. `flrn stats /dev/ttyUSB0` — the 14-key table prints (all counters
   visible).
3. `flrn config set stats_period 2 --all-bridges` — reply carries
   `"effective":2` on both ports; NO reset drop (immediate effect).
4. `flrn config set tx_power 30 --all-bridges` — reply carries
   `"effective":17` on both (EIRP clamp; 17, not 17.5 — the config
   store caps at integer 17 dBm). Then `flrn config get tx_power
   --port /dev/ttyUSB0` → `{"tx_power":17}`.
5. **Reboot BOTH bridges** (unplug/replug). Boot lines show the
   PERSISTED values and NO `"cfg":"default"` field (tx_power 17 now
   survives in EEPROM). `flrn config get tx_power --port …` still
   returns 17 — persistence proven.
6. `flrn config set channel 6 --all-bridges` — `"effective":6` both;
   power-cycle both; boot lines show `"channel":6`;
   `flrn test /dev/ttyUSB0 /dev/ttyUSB1` → PASS on the new channel.
7. **PMK rotation** (keys apply to the radio at boot — one reboot per
   change; the radio never re-keys live):
   a. `flrn config set pmk 00112233445566778899AABBCCDDEEFF --port
      /dev/ttyUSB0` (bridge A ONLY) — bare `{"ok":true}` (never echoes
      the key). **Reboot A.** `flrn test …` → **FAIL** is expected
      (A runs the configured key, B still runs the public dev keys —
      this proves the key is actually applied, not dead config).
   b. Set the SAME pmk on B (`--port /dev/ttyUSB1`), **reboot B** →
      `flrn test …` → PASS (both bridges now on the configured key).
   c. **Reset A again** (unplug/replug) → `flrn test …` → PASS
      (A reloaded the pmk from EEPROM — the persistence
      discriminator; a non-persisted key would come back as dev
      keys and FAIL).
8. `flrn setup` — writes/validates `~/.reticulum/config` (an existing
    config is kept). Do this before the doctor step: rnsd is stopped
    during these gates, so the topology row is OK only via a valid
    config dir.
9. `flrn doctor` — every row OK (ports attached, fw m3, config valid,
    topology healthy).
10. Roll back: `flrn config set channel 1 --all-bridges` (leave the
    bench on channel 1 for the next session).

## Gate 3: installer clean-environment run

In a fresh Debian 12 container or VM (podman: `podman run -it --rm
--device=/dev/ttyUSB0 debian:12`):

    apt update && apt install -y python3 python3-pip git usbutils psmisc
    git clone https://github.com/juanmicl/flrnode && cd flrnode
    sh scripts/install.sh            # twice — second run must say
                                     # "rns already installed"

Owner-only (not the bench gate): publish the package with
`cd host/flrn && python -m build && python -m twine upload dist/*`,
then `sh scripts/install.sh --from-pypi` in another clean env.

## Troubleshooting

- `OldFirmwareError` / "predates get/set": the bridge runs pre-M3
  firmware — reflash Phase 0.
- "BUSY … rnsd is using": stop rnsd (`systemctl --user stop rnsd`) or
  pass the port explicitly; flrn never fights rnsd.
- Channel change lost after reboot: boot line shows `"cfg":"default"`
  → the EEPROM image was corrupt at boot; re-run the set.
- Pair DESYNCED after a partial set: re-run the SAME set on both
  bridges (the error names what applied where).
- flrn test FAIL after a channel move: both boot lines must show the
  SAME channel; mismatch = stored-credential drift → power-cycle both.

## Verdict rule

M3 passes only with Gate 2 all-PASS (incl. the PMK reset
discriminator) + Gate 3 installer run recorded in STATUS.md by the
human (AGENTS hard rule: no simulated results).

---

# TEST-CHECKLIST: M4 FLRC bring-up (T3S3 pair, Part 1)

The human runs these on the bench and pastes results into STATUS.md
(same hard rule: no simulated results; M4 Part 1's bring-up gate
closes only on pasted numbers). Time: ~30 min plus the walk.

Hardware: 2x LILYGO T3S3 "SX1280 2.4G **Without PA**" [H594] + a
2.4 GHz antenna on BOTH boards before any transmit (wiring.md).
Host: `pipx install --force host/flrn` first (the 18-key stats table
and rate/freq config are new).

CDC note: the T3S3 enumerates as native USB CDC (`/dev/ttyACM*`,
Espressif VID) — NOT a CH340 — so bare `flrn scan` will not list it
today (deferred gap, STATUS.md). Pass explicit ports everywhere, as
the steps below do.

## Step 0: variant check (STOP if it fails)

Check the silkscreen / the order reference: both boards must be
"SX1280 2.4G **Without PA**" [H594]. If a board is the PA variant
(or has RXEN/TXEN pins near the antenna), STOP and tell the agent —
the firmware build, the 12 dBm ceiling and the RF-switch handling all
differ (wiring.md variant table).

## Step 1: radio sanity (one board)

Plug board A only (antenna on). Flash the ponger:

    cd firmware && pio run -e t3s3_ponger -t upload
    pio device monitor          # any baud: CDC ignores it

Expected boot line:

    {"t":"boot","fw":"m1","tp":"flrc"}

and NO `{"t":"error","init":"flrc",...}` line. An error line names
the failing RadioLib stage (`"stage":"beginFLRC"`, `"setSyncWord"`,
...) — paste it verbatim into STATUS.md; the bridge stays in the
error loop answering nothing.

## Step 2: FLRC ping-pong @ 260 kbps (M1-style acceptance)

Plug board B (antenna on); flash the pinger (B only):

    pio run -e t3s3_pinger -t upload

Keep both connected; monitor the pinger's port. Defaults on air:
2440 MHz, 260 kbps, CR 3/4, 12 dBm. The M1 amended criteria apply:
0 send failures, 100% forward delivery, >= 99% round-trip unique.
(The M1 apps discard RSSI — it is observed in step 3 through
`flrn stats`.) Paste the pinger's final stats line (tx, rx, loss,
rtt p50/p95, send_fail, ring_overflow) into STATUS.md.

## Step 3: bridge pair over FLRC

Flash BOTH boards with the bridge (one at a time):

    pio run -e t3s3_bridge -t upload

Per board, expected boot line:

    {"t":"boot","fw":"m3","mode":"bridge","tp":"flrc","freq":2440,
     "rate":260,"sid":<n>,"warn":"flrc"}

First boot after the M3-era image shows `"cfg":"v1_migrated"` exactly
once (then never again). `"warn":"sync word repaired"` is unexpected
(the default passes the §16.4 trap clean) — paste it if it appears.

Then, with rnsd stopped (M3 gate 2 rules):

    flrn stats /dev/ttyACM0        # 18-key table: o_dropped,
                                   # lbt_giveup, airtime_ms, rssi
    flrn test /dev/ttyACM0 /dev/ttyACM1     # PASS over FLRC

Rate move + restore (boot-apply keys; CDC DTR reset may not reboot
the board — if no fresh boot line follows a set, power-cycle that
board manually):

    flrn config set rate 520 --port /dev/ttyACM0 --force
    flrn config set rate 520 --port /dev/ttyACM1 --force
    # both boot lines must now show "rate":520; then:
    flrn test /dev/ttyACM0 /dev/ttyACM1     # PASS @520
    flrn config set rate 260 --port /dev/ttyACM0 --force
    flrn config set rate 260 --port /dev/ttyACM1 --force

Paste: both boot lines, the 18-key stats table, both flrn test
verdicts, and `lbt_giveup` after a busy-room run (any nonzero value
is FINE — it means LBT saw a busy channel and protected the frame).

## Step 4: 10 m + 50 m walk sanity (before the full matrix)

Bridge pair, line of sight: walk one board to ~10 m, then ~50 m.
Record `rssi` from `flrn stats` and one `flrn test -n 50` verdict at
each distance. Expectation: RSSI decreases monotonically-ish, no loss
cliff (a working link at 50 m @ 260 kbps is enough to green-light the
Part 3 matrix; anomalies shape Part 2 instead).

## Troubleshooting (M4)

- Boot loop with `Detected size(4096k) smaller than the size in the
  binary image header(8192k)` and `assert failed: do_core_init` → the
  board carries a 4 MB flash chip and was flashed with a pre-fix 8 MB
  build. Reflash from the current platformio.ini (the t3s3 envs are
  4 MB; that image also boots on 8 MB boards).
- Board freezes/wedges under traffic → suspect an ISR/loop SPI
  collision on DIO1 (both contexts talk to the radio). The shipped
  firmware clears TX flags inside the ISR (fc1956b); if a board was
  flashed before that commit, reflash first. If it persists, paste
  the last boot + stats lines into STATUS.md.
- Boot error with `"stage":"beginFLRC"` → wiring/pin or variant
  issue: re-check step 0 and the pin table (wiring.md).

## Verdict rule (M4 Part 1)

M4 Part 1 bring-up passes with steps 0-2 PASS minimum (the owner tags
v0.5.0 there); steps 3-4 recorded. Part 2 (fast-path) and Part 3
(benchmark matrix) are planned only after these numbers exist in
STATUS.md.
