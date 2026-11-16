from flrn.commands.stats import STATS_KEYS, parse_stats_reply


def test_parse_stats_reply_all_18_keys():
    # A v1-shaped reply (the original 14 keys): the 4 new counters fill
    # as missing ("-"), keeping the pinned 18-key output shape.
    reply = {"stats": {k: 0 for k in STATS_KEYS[:14]}}
    parsed = parse_stats_reply(reply)
    assert len(parsed) == 18 and parsed["ack_sent"] == 0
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
