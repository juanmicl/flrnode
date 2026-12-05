#!/usr/bin/env python3
"""Generate FLRNode golden vectors (RNS wire format: FLAG + escaped
payload + FLAG, no FCS, no type byte). Output: one .txt per case, lines
of hex bytes with comments."""
import pathlib

def escape(b: bytes) -> bytes:
    out = bytearray()
    for x in b:
        if x == 0x7E: out += b"\x7D\x5E"
        elif x == 0x7D: out += b"\x7D\x5D"
        else: out.append(x)
    return bytes(out)

def unescape(b: bytes) -> bytes:
    out = bytearray()
    esc = False
    for x in b:
        if esc:
            out.append({0x5E: 0x7E, 0x5D: 0x7D}.get(x, x))
            esc = False
        elif x == 0x7D:
            esc = True
        else:
            out.append(x)
    return bytes(out)

def hdlc(payload: bytes) -> bytes:
    return b"\x7E" + escape(payload) + b"\x7E"

OUT = pathlib.Path(__file__).parent
cases = {
    "p01_empty_data":   hdlc(b""),
    "p02_stuffing":     hdlc(b"\x7E\x7D\x11\x22"),
    "p04_hello":        hdlc(b"hello flrnode"),
    "ctrl_stats":       hdlc(b'{"cmd":"stats"}\n'),
}
for name, wire in cases.items():
    lines = [f"# {name}"] + [f"{b:02X}" for b in wire]
    (OUT / f"{name}.txt").write_text("\n".join(lines) + "\n")

# self-check: decoded roundtrip == input for every case (and the
# escape map: 7D 5E -> 7E, 7D 5D -> 7D)
for payload in (b"", b"\x7E\x7D\x11\x22", b"hello flrnode",
                b'{"cmd":"stats"}\n'):
    assert unescape(escape(payload)) == payload
assert unescape(b"\x7D\x5E\x7D\x5D") == b"\x7E\x7D"

# ---- protocol v2 CRC vectors (P-33) ----
# CRC-16/CCITT-FALSE == binascii.crc_hqx(x, 0xFFFF): bitwise, poly
# 0x1021, init 0xFFFF, no reflection, no xorout. These lines are the
# native tests' only CRC source; never hand-type one.
import binascii

def crc16(b: bytes) -> int:
    return binascii.crc_hqx(b, 0xFFFF)

# Frozen check values: cross-check the generator itself.
_checks = [
    (b"", 0xFFFF),
    (b"A", 0xB915),
    (b"123456789", 0x29B1),
    (b"1234567890", 0x3218),
    (b"\x00\x00\x00\x00", 0x84C0),
    (b"\xff\xff\xff\xff", 0x1D0F),
    (b"\x00", 0xE1F0),
    (b"hello, flrnode", 0xA721),
    (bytes(range(246)), 0x2681),   # 246 bytes 00..F5
    (b"\xA5", 0x04BF),
]
for x, want in _checks:
    got = crc16(x)
    assert got == want, f"crc16({x[:12]!r}) = {got:#06x}, want {want:#06x}"

# ver-2 PDU bodies with their trailers (frozen spec vectors).
_pdus = [
    ("ack_77_a5",   bytes.fromhex("90004DA5")),
    ("ack_12345_0", bytes.fromhex("90303900")),
    ("nak_empty",   bytes.fromhex("A0000000")),
    ("nak_1",       bytes.fromhex("A0000000000201")),
    ("nak_2",       bytes.fromhex("A0000000010207030401")),
    ("data_retry",  bytes.fromhex("81414213AABB")),
    ("data_zero",   bytes.fromhex("800102130000")),
]
lines = ["# raw crc16 vectors: <hex-data>,<hex-crc>; crc = crc_hqx(x, 0xFFFF)"]
for x, _ in _checks:
    lines.append(f"{x.hex()},{crc16(x):04X}")
lines.append("# ver-2 PDU bodies + trailers: <name>,<hex-body>,<hex-trailer>")
for name, body in _pdus:
    lines.append(f"{name},{body.hex()},{crc16(body):04X}")
(OUT / "l2crc.txt").write_text("\n".join(lines) + "\n")
print("golden vectors written")
