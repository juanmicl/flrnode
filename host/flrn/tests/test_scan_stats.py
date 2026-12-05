from flrn.commands.stats import STATS_KEYS, parse_stats_reply


def test_parse_stats_reply_all_20_keys():
    # A reply with the 16 core ARQ keys: the bridge/transport counters
    # fill as missing ("-"), keeping the pinned 20-key output shape.
    reply = {"stats": {k: 0 for k in STATS_KEYS[:16]}}
    parsed = parse_stats_reply(reply)
    assert len(parsed) == 20 and parsed["ack_sent"] == 0
    assert parsed["rx_crc_fail"] == 0 and parsed["rx_frame_fail"] == 0
    assert parsed["o_dropped"] == "-" and parsed["lbt_giveup"] == "-"
    assert parsed["airtime_ms"] == "-" and parsed["rssi"] == "-"


def test_parse_stats_reply_rssi_null_is_dash():
    # An explicit rssi null (the tier reports no RSSI) renders as an en
    # dash — distinct from "-" (key absent from the reply).
    parsed = parse_stats_reply(
        {"stats": {**{k: 0 for k in STATS_KEYS}, "rssi": None}})
    assert parsed["rssi"] == "\u2013"


def test_parse_stats_reply_rejects_wrong_shape():
    import pytest
    with pytest.raises(ValueError):
        parse_stats_reply({"nope": 1})
