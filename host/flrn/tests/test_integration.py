import json

import pytest
from tests.fakebridge import FakeBridgePair


@pytest.fixture(autouse=True)
def _no_rnsd(monkeypatch):
    """The FakeBridge world has no rnsd and no DTR-reset: on a pty,
    fuser/lsof report the test process itself as the holder (master and
    slave are one object) and the slave rejects TIOCMSET (ENOTTY), so
    the busy pre-check is pinned to free (both module bindings — detect
    imports port_holder by name) and reset_pulse is a no-op (the boot
    line comes from the fake's periodic emitter instead)."""
    import flrn.detect
    import flrn.link
    monkeypatch.setattr(flrn.link, "port_holder", lambda port: None)
    monkeypatch.setattr(flrn.detect, "port_holder", lambda port: None)
    monkeypatch.setattr(flrn.link.BridgeLink, "reset_pulse",
                        lambda self: None)


def test_scan_stats_roundtrip():
    pair = FakeBridgePair()
    ports = pair.start()
    from flrn.commands.scan import probe
    a = probe(ports[0])
    assert a.fw == "m3" and a.mode == "bridge"
    from flrn.commands.stats import stats
    s = stats(ports[0])
    assert s["ack_sent"] == 0
    pair.stop()


def test_config_get_set_and_old_firmware():
    pair = FakeBridgePair(fw="m2")   # old firmware mode
    ports = pair.start()
    from flrn.commands.config import cmd_config_get, OldFirmwareError
    with pytest.raises(OldFirmwareError):
        cmd_config_get.__wrapped__(ports[0]) if hasattr(cmd_config_get, "__wrapped__") else _get_via_probe(ports[0])
    pair.stop()


def _get_via_probe(port):
    from flrn.detect import probe
    from flrn.commands.config import check_fw
    check_fw(probe(port))


def test_link_test_two_fake_bridges():
    pair = FakeBridgePair()
    ports = pair.start()
    from flrn.commands.test import run_link_test
    result = run_link_test(ports[0], ports[1], n=10)
    assert result["in_order"] is True and result["received"] == 10
    assert result["passed"] is True
    pair.stop()


# ---- Ledger coverage (Tasks 6-9 reviews) ----


def test_probe_m1_boot_and_short_boot_defaults():
    pair = FakeBridgePair(fw="m1")
    ports = pair.start()
    from flrn.commands.scan import probe
    b = probe(ports[0])
    assert b.fw == "m1" and b.mode == "unknown"   # m1 boot has no mode
    pair.stop()

    short = FakeBridgePair(short_boot=True)
    ports = short.start()
    from flrn.detect import Bridge
    b2 = probe(ports[0])
    assert b2 == Bridge(port=ports[0], fw="unknown", mac="", peer="",
                        channel=0, mode="unknown")
    short.stop()


def test_probe_silent_bridge_times_out():
    pair = FakeBridgePair(silent=True)
    ports = pair.start()
    from flrn.commands.scan import probe
    from flrn.link import LinkTimeout
    with pytest.raises(LinkTimeout):
        probe(ports[0])
    pair.stop()


def test_probe_busy_carries_holder_hint(monkeypatch):
    import flrn.detect
    from flrn.commands.scan import probe
    from flrn.link import PortBusyError
    monkeypatch.setattr(flrn.detect, "port_holder",
                        lambda port: "4242")
    with pytest.raises(PortBusyError) as e:
        probe("/dev/ttyUSB0")
    assert "rnsd" in e.value.holder_hint


def test_stats_closes_port_and_refills_boot_line():
    pair = FakeBridgePair()
    ports = pair.start()
    from flrn.commands.scan import probe
    from flrn.commands.stats import stats
    stats(ports[0])                      # open + close cycle one
    b = probe(ports[0])                  # second open gets a fresh boot
    assert b.fw == "m3"
    pair.stop()


def test_stats_missing_key_fills_dash():
    pair = FakeBridgePair(stats_omit=("ack_sent", "nak_sent"))
    ports = pair.start()
    from flrn.commands.stats import stats
    s = stats(ports[0])
    assert s["ack_sent"] == "-" and s["nak_sent"] == "-"
    assert s["tx_frames"] == 0
    pair.stop()


def test_stats_watch_max_polls_seam(capsys):
    pair = FakeBridgePair(stats_period=1)
    ports = pair.start()
    from flrn.commands.stats import stats
    d = stats(ports[0], watch=True, max_polls=2)
    assert d["tx_frames"] == 0
    lines = capsys.readouterr().out.strip().splitlines()
    assert len(lines) == 2
    assert all(json.loads(line)["tx_frames"] == 0 for line in lines)
    pair.stop()


def test_config_set_dual_apply_and_reprobe():
    pair = FakeBridgePair()
    ports = pair.start()
    from flrn.commands.config import cmd_config_set
    from flrn.commands.scan import probe
    bridges = [probe(ports[0]), probe(ports[1])]
    result = cmd_config_set(bridges, "channel", 6, force=True)
    assert result["applied"] == {ports[0]: 6, ports[1]: 6}
    assert all(r["channel"] == 6 for r in result["reprobe"].values())
    pair.stop()


def test_config_set_effective_clamp_and_bad_value():
    pair = FakeBridgePair()
    ports = pair.start()
    from flrn.commands.config import cmd_config_set, ConfigError
    from flrn.commands.scan import probe
    bridges = [probe(ports[0]), probe(ports[1])]
    r = cmd_config_set(bridges, "tx_power", 30, force=True)
    assert r["applied"] == {ports[0]: 17, ports[1]: 17}   # clamped echo
    with pytest.raises(ConfigError) as e:
        cmd_config_set(bridges, "channel", 14, force=True)
    assert "bad_value" in str(e.value)
    pair.stop()


def test_config_set_channel_disagreement_raises():
    pair = FakeBridgePair(disagree_channel=7)   # B boots reporting 7
    ports = pair.start()
    from flrn.commands.config import cmd_config_set, ConfigError
    from flrn.commands.scan import probe
    bridges = [probe(ports[0]), probe(ports[1])]
    with pytest.raises(ConfigError) as e:
        cmd_config_set(bridges, "channel", 6, force=True)
    assert "disagree" in str(e.value)
    pair.stop()


def test_cli_exit_codes_busy_and_ok(monkeypatch, capsys):
    import flrn.cli as cli_mod
    import flrn.link
    pair = FakeBridgePair()
    ports = pair.start()
    monkeypatch.setattr(flrn.link, "port_holder",
                        lambda port: "4242")       # rnsd holds it
    assert cli_mod.main(["stats", ports[0]]) == 2  # busy class
    monkeypatch.setattr(flrn.link, "port_holder", lambda port: None)
    assert cli_mod.main(["stats", ports[0]]) == 0  # happy path
    pair.stop()


def test_run_link_test_partial_capture_and_scramble():
    partial = FakeBridgePair(drop_after=3)
    ports = partial.start()
    from flrn.commands.test import run_link_test
    r = run_link_test(ports[0], ports[1], n=10, timeout=3)
    assert r["received"] == 3 and r["in_order"] is True
    assert r["passed"] is False                 # 7 frames lost
    partial.stop()

    scrambled = FakeBridgePair(scramble=True)
    ports = scrambled.start()
    r = run_link_test(ports[0], ports[1], n=10, timeout=3)
    assert r["in_order"] is False
    assert r["passed"] is False                 # all delivered, bytes changed
    scrambled.stop()


def test_link_test_one_of_50_delivered_is_fail():
    """The bench case: 1 of 50 frames delivered. The seeds are trivially
    ascending (in_order — the old verdict — says PASS), but the gate is
    exact delivery, so `passed` is False."""
    pair = FakeBridgePair(drop_after=1)
    ports = pair.start()
    try:
        from flrn.commands.test import run_link_test
        r = run_link_test(ports[0], ports[1], n=50, timeout=3)
        assert (r["sent"], r["received"]) == (50, 1)
        assert r["in_order"] is True and r["passed"] is False
    finally:
        pair.stop()


def test_link_test_changed_byte_is_fail():
    """Every frame delivered, in order, one body byte changed: content
    integrity is part of the verdict, not just the seed order."""
    pair = FakeBridgePair(corrupt=1)
    ports = pair.start()
    try:
        from flrn.commands.test import run_link_test
        r = run_link_test(ports[0], ports[1], n=10, timeout=3)
        assert r["received"] == 10 and r["in_order"] is True
        assert r["passed"] is False
    finally:
        pair.stop()


def test_link_test_duplicate_frame_is_fail():
    """A frame delivered twice fails the gate. The count is not asserted:
    the capture stops at the first read holding n frames, so it is 10 or
    11 depending on chunking (the duplicate sits inside either window)."""
    pair = FakeBridgePair(duplicate=4)
    ports = pair.start()
    try:
        from flrn.commands.test import run_link_test
        r = run_link_test(ports[0], ports[1], n=10, timeout=3)
        assert r["passed"] is False and r["in_order"] is False
    finally:
        pair.stop()


def test_cli_test_exit_code_follows_passed(capsys):
    """`flrn test` gates on `passed`: exit 0 + PASS only when every frame
    came back intact, else exit 1 + FAIL; --json carries the flag."""
    import flrn.cli as cli_mod
    for opts, code in (({}, 0), ({"scramble": True}, 1)):
        pair = FakeBridgePair(**opts)
        ports = pair.start()
        try:
            assert cli_mod.main(["test", ports[0], ports[1],
                                 "-n", "10"]) == code
            assert ("PASS" in capsys.readouterr().out) is (code == 0)
            assert cli_mod.main(["test", ports[0], ports[1], "-n", "10",
                                 "--json"]) == code
            assert json.loads(capsys.readouterr().out)["passed"] \
                is (code == 0)
        finally:
            pair.stop()


def test_cli_test_fail_line_shows_delivered_over_sent(monkeypatch, capsys):
    """The bench case through the CLI (default -n 50, 1 delivered): exit 1
    and the line says how many of the sent frames arrived — no PASS token
    for a `grep PASS` gate to trip on. The capture timeout is shortened
    so the test does not sit out the 20 s default."""
    import flrn.cli as cli_mod
    from flrn.commands.test import run_link_test
    monkeypatch.setattr(cli_mod, "run_link_test",
                        lambda a, b, n=50: run_link_test(a, b, n=n,
                                                         timeout=3))
    pair = FakeBridgePair(drop_after=1)
    ports = pair.start()
    try:
        assert cli_mod.main(["test", ports[0], ports[1]]) == 1
    finally:
        pair.stop()
    out = capsys.readouterr().out
    assert "received 1/50" in out and "FAIL" in out and "PASS" not in out


# ---- Paced writer: the bridge's ARQ window is 8 frames ----


def test_link_test_paced_against_slow_windowed_link(capsys):
    """The bench case behind pacing: a slow link (20 ms a frame) whose
    ARQ window holds 8 frames. A 50-frame burst is refused beyond the
    window; the paced writer keeps at most 8 frames unread at B, so
    every frame arrives, nothing is refused, and the CLI exits 0."""
    import flrn.cli as cli_mod
    from flrn.commands.test import run_link_test
    window = 8
    pair = FakeBridgePair(link_delay=0.02, window=window)
    ports = pair.start()
    try:
        r = run_link_test(ports[0], ports[1], n=50)
        assert r["passed"] is True and r["received"] == 50
        a = pair.bridges[0]
        assert a.tx_window_overflow == 0       # nothing refused
        assert a.max_lead <= window            # never more than a window ahead
        assert cli_mod.main(["test", ports[0], ports[1]]) == 0
    finally:
        pair.stop()
    assert "PASS" in capsys.readouterr().out


def test_link_test_stalled_link_returns_within_timeout():
    """Nothing reaches B inside the budget (the air holds every frame
    longer than the run lasts): the writer, parked on a full window,
    gives up at `timeout` with passed False."""
    import time
    from flrn.commands.test import run_link_test
    pair = FakeBridgePair(link_delay=5)
    ports = pair.start()
    try:
        t0 = time.monotonic()
        r = run_link_test(ports[0], ports[1], n=50, timeout=1)
        elapsed = time.monotonic() - t0
    finally:
        pair.stop()
    assert r["passed"] is False and r["received"] == 0
    assert elapsed < 5


# ---- Review-fix wave 1 ----


def test_scan_skips_silent_without_abort():
    """One good bridge + one silent port: scan returns exactly ONE
    Bridge and does not abort on the dead candidate."""
    pair = FakeBridgePair(silent=True)
    silent_port = pair.start()[0]
    from flrn.commands.scan import scan_bridges
    from flrn.detect import Bridge
    good = FakeBridgePair()
    good_port = good.start()[0]
    try:
        found = scan_bridges(ports=[good_port, silent_port])
        assert len(found) == 1
        assert isinstance(found[0], Bridge) and found[0].fw == "m3"
    finally:
        pair.stop()
        good.stop()


def test_ctrl_newline_tolerance_and_double_newline_data():
    """§8 one-trailing-\\n form is answered as CTRL; \\n\\n falls through
    to DATA (crosses to the peer)."""
    import time
    from flrn.link import BridgeLink, deframe, frame
    pair = FakeBridgePair()
    ports = pair.start()
    la = BridgeLink(ports[0])
    lb = BridgeLink(ports[1])
    la.open()
    lb.open()

    def framed_reply_within():
        buf = b""
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            n = getattr(la._ser, "in_waiting", 0)
            if n:
                buf += la._ser.read(n)
            if deframe(buf):
                return deframe(buf)
            time.sleep(0.02)
        return []

    la._ser.write(frame(b'{"cmd":"get","key":"channel"}\n'))
    assert framed_reply_within() == [b'{"channel":1}']

    def peer_data_within():
        buf = b""
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            n = getattr(lb._ser, "in_waiting", 0)
            if n:
                buf += lb._ser.read(n)
            if deframe(buf):
                return deframe(buf)
            time.sleep(0.02)
        return []

    la._ser.write(frame(b'{"cmd":"get","key":"channel"}\n\n'))
    assert peer_data_within() == [b'{"cmd":"get","key":"channel"}\n\n']
    la.close()
    lb.close()
    pair.stop()


def test_fake_set_strict_numerics_and_pmk_hex():
    """The fake mirrors parseNum (whole-token) and isxdigit×32: malformed
    numerics and non-hex pmk get bad_value; numeric strings parse."""
    pair = FakeBridgePair()
    ports = pair.start()
    from flrn.link import BridgeLink, deframe, frame
    import time
    link = BridgeLink(ports[0])
    link.open()

    def ctrl(raw_req):
        link._ser.write(frame(raw_req))
        buf = b""
        deadline = time.monotonic() + 2
        while time.monotonic() < deadline:
            n = getattr(link._ser, "in_waiting", 0)
            if n:
                buf += link._ser.read(n)
            frames = deframe(buf)
            if frames:
                return frames[0]
            time.sleep(0.02)
        return None

    assert ctrl(b'{"cmd":"set","key":"channel","val":"abc"}') == \
        b'{"err":"bad_value"}'
    assert ctrl(b'{"cmd":"set","key":"channel","val":"6x"}') == \
        b'{"err":"bad_value"}'
    assert ctrl(b'{"cmd":"set","key":"channel","val":"6"}') == \
        b'{"ok":true,"effective":6}'          # numeric string parses
    assert ctrl(b'{"cmd":"set","key":"pmk","val":'
                b'"zz112233445566778899AABBCCDDEEFF"}') == \
        b'{"err":"bad_value"}'                 # non-hex charset
    assert ctrl(b'{"cmd":"set","key":"pmk","val":'
                b'"00112233445566778899AABBCCDDEEFF"}') == \
        b'{"ok":true}'
    link.close()
    pair.stop()


def test_cli_exit_code_fail_class():
    """main() exit code 1: the fail class (silent bridge -> LinkTimeout)."""
    import flrn.cli as cli_mod
    pair = FakeBridgePair(silent=True)
    port = pair.start()[0]
    try:
        assert cli_mod.main(["stats", port]) == 1
    finally:
        pair.stop()


# ---- Review-fix wave 2 ----


def test_ctrl_skips_bridge_event_before_reply():
    """FakeBridge emits an unsolicited §8 event ahead of every CTRL
    reply; ctrl() must skip it and return the real reply."""
    pair = FakeBridgePair(emit_event=True)
    ports = pair.start()
    from flrn.link import BridgeLink
    link = BridgeLink(ports[0])
    link.open()
    try:
        assert link.ctrl({"cmd": "get", "key": "channel"}) == {"channel": 1}
    finally:
        link.close()
        pair.stop()


def test_scan_skips_malformed_boot_channel():
    """A boot line whose channel is not an int (malformed firmware
    output) omits the port from the scan instead of aborting it with a
    ValueError traceback."""
    pair = FakeBridgePair(boot_channel=b'"six"')
    port = pair.start()[0]
    try:
        from flrn.commands.scan import scan_bridges
        assert scan_bridges(ports=[port]) == []
    finally:
        pair.stop()


# ---- M4: stats schema v2, rate/freq caps, tp field ----


def test_stats_v2_keys():
    """20-key schema: the two CRC counters flow; rssi null renders as an
    en dash (ESP-NOW bridges report no RSSI); a real RSSI flows
    through on an FLRC bridge."""
    pair = FakeBridgePair()
    ports = pair.start()
    from flrn.commands.stats import stats
    s = stats(ports[0])
    assert len(s) == 20
    assert s["rx_crc_fail"] == 0 and s["rx_frame_fail"] == 0
    assert s["o_dropped"] == 0 and s["lbt_giveup"] == 0
    assert s["airtime_ms"] == 0
    assert s["rssi"] == "\u2013"          # JSON null -> dash
    pair.stop()

    flrc = FakeBridgePair(flrc=True, rssi=-60)
    ports = flrc.start()
    s = stats(ports[0])
    assert s["rssi"] == -60               # FLRC bridge reports RSSI
    flrc.stop()


def test_config_rate_freq():
    """FLRC-caps fakes accept exact rate/freq values and reject others
    exactly as the firmware would; boot-apply keys demand --force on a
    single bridge; ESP-NOW caps keep rate unsupported."""
    pair = FakeBridgePair(flrc=True)
    ports = pair.start()
    from flrn.commands.config import (cmd_config_get, cmd_config_set,
                                      ConfigError)
    from flrn.commands.scan import probe
    bridges = [probe(ports[0]), probe(ports[1])]
    r = cmd_config_set(bridges, "rate", 520, force=True)
    assert r["applied"] == {ports[0]: 520, ports[1]: 520}
    assert cmd_config_get(bridges[0], "rate") == {"rate": 520}
    r = cmd_config_set(bridges, "freq", 2400, force=True)
    assert r["applied"][ports[0]] == 2400
    r = cmd_config_set(bridges, "tx_power", 30, force=True)
    assert r["applied"] == {ports[0]: 12, ports[1]: 12}  # FLRC ceiling
    with pytest.raises(ConfigError) as e:
        cmd_config_set(bridges, "rate", 700, force=True)
    assert "bad_value" in str(e.value)
    with pytest.raises(ConfigError):
        cmd_config_set(bridges, "freq", 2484, force=True)
    with pytest.raises(SystemExit):          # boot-apply key, ONE bridge
        cmd_config_set([bridges[0]], "rate", 1040)
    pair.stop()

    espnow = FakeBridgePair()                # ESP-NOW caps
    ports = espnow.start()
    b2 = [probe(ports[0]), probe(ports[1])]
    with pytest.raises(ConfigError) as e:
        cmd_config_set(b2, "rate", 520, force=True)
    assert "unsupported" in str(e.value)
    espnow.stop()


def test_scan_tp_field():
    """The boot tp/freq/rate fields reach the Bridge identity (and the
    ESP-NOW default when the fields are absent)."""
    pair = FakeBridgePair(flrc=True)
    ports = pair.start()
    from flrn.commands.scan import probe, scan_bridges
    b = probe(ports[0])
    assert b.tp == "flrc" and b.freq == 2440 and b.rate == 260
    assert scan_bridges(ports=[ports[0]])[0].tp == "flrc"
    pair.stop()

    espnow = FakeBridgePair()
    ports = espnow.start()
    assert probe(ports[0]).tp == "espnow"    # absent field -> default
    espnow.stop()
