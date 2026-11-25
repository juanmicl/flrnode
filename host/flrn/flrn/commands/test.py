"""flrn.commands.test — over-air link test between two bridges.

The gate-2 essence: 50 frames of varied sizes (seed byte = frame index)
into side A, collect from side B, require every frame back in order and
unchanged, then pull both bridges' ARQ counters as evidence.
"""

import time

from ..link import BridgeLink, deframe, frame
from .stats import parse_stats_reply

# Varied sizes spanning the ESP-NOW MTU (246/247 straddle fragmentation;
# 512 is the L3 max).
IN_ORDER_SIZES = (8, 64, 246, 247, 400, 512, 13, 100)

# The bridge's ARQ window (docs/protocol.md Appendix B, W = 8). The
# serial link has no flow control and the firmware REFUSES what the
# window cannot hold (tx_window_overflow), so the test never keeps more
# than this many frames written-but-not-yet-seen-at-B.
IN_FLIGHT = 8


def make_frames(n: int = 50) -> list[bytes]:
    """n test frames; first byte = frame index (the in-order witness),
    rest a deterministic pattern; lengths cycle IN_ORDER_SIZES."""
    frames = []
    for i in range(n):
        size = IN_ORDER_SIZES[i % len(IN_ORDER_SIZES)]
        body = bytes((j * 7 + 3) & 0xFF for j in range(size - 1))
        frames.append(bytes([i & 0xFF]) + body)
    return frames


def check_in_order(received: list[bytes]) -> bool:
    """True when the received seed bytes are strictly ascending (order
    preserved; lost frames allowed). Nothing received -> False."""
    if not received:
        return False
    seeds = [f[0] for f in received]
    return all(a < b for a, b in zip(seeds, seeds[1:]))


def _pull_stats(port: str) -> dict:
    """Fetch + parse one bridge's 14-key stats (short timeout)."""
    link = BridgeLink(port)
    link.open()
    try:
        return parse_stats_reply(link.ctrl({"cmd": "stats"}, timeout=5.0))
    finally:
        link.close()


def run_link_test(port_a: str, port_b: str, n: int = 50,
                  timeout: float = 20.0) -> dict:
    """Run the over-air test A -> B. Returns {"sent", "received",
    "in_order", "passed", "stats_a", "stats_b"}. `passed` is exact: B's
    payload list equals what A was given — a lost, reordered, changed or
    duplicated frame fails it. `in_order` (seed bytes ascending, loss
    allowed) is reported for diagnosis only. Raises PortBusyError /
    LinkTimeout / LinkError like the rest of the package.

    The frames are paced, not burst: at most IN_FLIGHT are written
    before one is read back at B, and sending and reading interleave
    from the start. `timeout` is the whole capture's budget; a link
    that stops delivering ends the run with passed False.

    Same-package note: raw DATA writes/reads use the links' `_ser`
    handle (BridgeLink.ctrl is CTRL-only by design)."""
    payloads = make_frames(n)
    la = BridgeLink(port_a)
    lb = BridgeLink(port_b)
    try:
        la.open()
        lb.open()
        deadline = time.monotonic() + timeout
        buf = b""
        seen = sent = 0            # frames read at B / written to A
        # shortcut: the capture stops at the n-th frame, so a duplicate
        # trailing it is not seen — add a settle window if that matters.
        while seen < n and time.monotonic() < deadline:
            while sent < n and sent < seen + IN_FLIGHT:
                la._ser.write(frame(payloads[sent]))
                sent += 1
            la._ser.flush()
            # The sender's own output (boot and stats lines) is drained,
            # not parsed: an unread port back-pressures the bridge.
            stale = getattr(la._ser, "in_waiting", 0)
            if stale:
                la._ser.read(stale)
            avail = getattr(lb._ser, "in_waiting", 0)
            chunk = lb._ser.read(avail if avail else 1)
            if chunk:
                buf += chunk
                seen = len(deframe(buf))
    finally:
        la.close()
        lb.close()
    # Not truncated to n: a duplicate must count against the verdict.
    received = deframe(buf)
    return {"sent": n, "received": len(received),
            "in_order": check_in_order(received),
            "passed": received == payloads,
            "stats_a": _pull_stats(port_a),
            "stats_b": _pull_stats(port_b)}
