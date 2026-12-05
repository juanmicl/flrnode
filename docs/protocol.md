# FLRNode Protocol Specification (v2)

Status: DRAFT (authoritative for implementation)
Language: RFC 2119 (MUST/SHOULD/MAY). Reserved bits MUST be sent as 0 and
MUST be ignored on receive. Version: a receiver accepts ONLY its own
version. There is no dual path and no compatibility mode: a v1 node and
a v2 node never talk, and never corrupt each other either; both ends are
flashed together (mixed-pair signature, §4).

This document is self-contained. Implement from this spec only.

---

## 1. Layering

```
┌────────────────────────────────────────────────────────┐
│ Host app (RNS SerialInterface, flrn CLI, minicom)      │
├────────────────────────────────────────────────────────┤
│ L3  HDLC serial framing          (§2)                  │
├────────────────────────────────────────────────────────┤
│ L2  Frame/fragment ARQ           (§3-§6)               │
├────────────────────────────────────────────────────────┤
│ L1  Transport: ESP-NOW / FLRC    (§7)                  │
└────────────────────────────────────────────────────────┘
```

Threat model: confidentiality/authenticity are provided by upper layers
(Reticulum E2E crypto; ESP-NOW CCMP at L1). This protocol provides
delivery reliability and link integrity: every L2 PDU and every frame
carries a CRC-16 (§4, §5.4). The serial framing itself still carries NO
integrity check — RNS frames are self-protecting end-to-end. Do NOT add
crypto here.

---

## 2. L3: HDLC serial framing

Serial: 921600 baud, 8N1, no flow control.

Serial framing is EXACTLY RNS's simplified HDLC (RNS/Interfaces/
SerialInterface.py, HDLC class). A frame carries a raw payload:

| Payload | Content                                     |
|---------|---------------------------------------------|
| 0-512 B | RNS frame, RNS fragment, or CTRL JSON (§8)  |

There is NO inner type byte and NO FCS (corruption a serial link inserts
stays undetectable here — rule 5). Integrity on the radio link is the
L2 CRC-16 (§4) plus the ARQ (§3-§6); end-to-end integrity is RNS's own.

### 2.1 Framing rules

1. Frame on wire = `FLAG, escaped(PAYLOAD…), FLAG`
2. FLAG = 0x7E. ESC = 0x7D, ESC_MASK = 0x20: on the wire
   0x7E→`7D 5E`, 0x7D→`7D 5D`. Escaping applies to the whole payload.
3. Payload 0-512 B. A 0-length payload frame (FLAG FLAG) is not a
   frame on receive: the deframer delivers only non-empty runs.
4. Max stuffed frame on serial: 1026 B (fully-stuffed 512 B payload
   + 2 FLAG). Deframer accumulator cap: 515 B unstuffed.
5. RX: any non-empty unescaped run between flags is delivered as-is
   (corruption is undetectable at this layer — that is inherent to
   RNS's format). A FLAG inside a frame (impossible if TX compliant)
   resyncs: discard partial run, `rx_resync++`. Invalid escape
   (0x7D followed by neither 0x5E nor 0x5D): raw byte kept, one
   resync counted. Oversize run: chunked drop, one resync per chunk.
6. Inter-frame silence has no semantic. Back-to-back frames allowed.
7. RX buffering: a bridge must take one maximum-size frame written in
   a single burst (rule 4). How that is met depends on the host link.
   - USB CDC (T3S3): the link has no baud rate to pace it and a
     maximum-size wire frame arrives within about a millisecond, so the
     driver buffer has to hold it. The ESP32 driver default of 256 B
     truncated frames above ~250 B on the T3S3 (bench 2026-11-24); the
     firmware sizes the RX and TX driver buffers to 2048 B.
   - UART at 921600 baud (WEMOS D1 mini): the line itself paces a
     maximum frame over 5.6-11 ms (514-1026 B, rule 4) and the bridge
     drains the port on every loop pass. 512 B frames passed at the M2
     bench (2026-09-28: 9 of 9 frames, two of them 512 B).

Boot and error lines are emitted as raw (un-framed) ASCII on the
same UART — before HDLC operation and on fatal paths. This is
deliberate: flrn's boot probe reads them without an HDLC layer, and
RNS's deframer discards the stray run at the next flag byte.

Amendment (bench-discovered at gate 3, 2026-09-28): the pre-bench
spec assumed `[TYPE, PAYLOAD, FCS_LO, FCS_HI]` with CRC-16/XMODEM —
RNS's actual SerialInterface uses NONE of that. The CRC check dropped
every real RNS frame, and the appended type+FCS bytes corrupted RNS's
parser. The wire format is byte-for-byte RNS's from this amendment on.

---

## 3. L2: addressing & peer keys

L2 delivers `(peer_key, L3 frame)` upward and accepts `(peer_key|null, frame)`
— the target design. Today's L2 serves one peer per node and carries no
key (limitation at the end of this section).

- **ESP-NOW**: peer_key = 6-byte MAC from the radio header. Broadcast MAC
  (FF:…:FF) is legal for CTRL announcements only; DATA via broadcast SHOULD
  be avoided (no ACK possible).
- **FLRC**: radio has no addressing, and the L2 PDU carries none (§4:
  no sender identity on air). `sender_id` is a config value (random at
  first boot, persisted) reported on the boot line (`sid`) and by CTRL
  `get`: it tells a board's owner which board is which; it is not
  transmitted. In the target design it would ride in the PDU as the
  peer_key, under the PDU CRC-16, with 0x0000 (unset) and 0xFFFF
  (broadcast) reserved; until then peer_key = the one configured peer.

Peers are learned implicitly. Peer table: 8 entries max, LRU eviction.

Known limitation (initial release): the ESP-NOW bridge firmware
pairs with a single build-time peer MAC (`FLR_PEER_MAC`); the learned
LRU table above is the target design and lands with multi-peer
support (M4/M5). Until then a FLRNode link is point-to-point.

---

## 4. L2: PDU format

All multi-byte fields big-endian unless stated. One PDU per L1
transmission. Every PDU = `[4-byte header][payload][CRC-16]` — DATA-FRAG,
ACK, NAK and CTRL alike:

```
Offset  Size  Field
0       1     B0 = [ver:2][ftype:2][flags:4]
1       2     SEQ        (frame sequence number, per sender)
3       1     B3 = [frag_idx:4][frag_cnt:4]
4       n     PAYLOAD    (0…MTU-6 bytes)
4+n     2     CRC-16 big-endian over header + payload (see below)
```

- CRC-16 = CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection,
  xorout 0 (check value of "123456789" = 0x29B1), computed bitwise in
  `l2Crc16`. The sender computes the same CRC over the whole L3 frame
  (L bytes, 1 ≤ L ≤ 512) and appends it big-endian; the WIRE frame of
  L+2 bytes is what gets fragmented (§6). L3_MAX stays 512 (the limit
  of what the host may hand over).
- `ver` = 2. Receiver MUST drop every PDU with `ver` != 2 (`ver_drop++`).
  There is no dual path: a v1 node and a v2 node never talk, and never
  corrupt each other either; both ends are flashed together. Mixed-pair
  signature: the v2 side counts `rx_crc_fail` while `rx_frags` stays 0
  (a v1 PDU of 6 B or more fails the CRC before its version is read);
  the v1 side receives nothing it accepts.
- `ftype`:
  - 0 DATA-FRAG: payload = fragment of a wire L3 frame (frame + trailer)
  - 1 ACK: see §5.2
  - 2 NAK: see §5.3
  - 3 CTRL: payload = 1 JSON line (mesh-wide config/status, no `\n` on air)
- `flags` (DATA-FRAG): bit0 = RETRY (set on retransmission; informational),
  bits1-3 reserved.
- `SEQ`: 16-bit, monotonically increasing per sender, wraps mod 65536.
  Sequence 0 is never used (sentinel, §5.4).
- `frag_idx`: 0…14; `frag_cnt`: 1…15 (frag_cnt==0 invalid → drop).
  frag_idx MUST be < frag_cnt. All fragments of one SEQ carry the same
  frag_cnt. Last fragment may be short; others MUST be exactly MTU-6.

Decode order (strict): PDU shorter than 6 B → drop; CRC mismatch → drop
and `rx_crc_fail++`; then the structural checks (ver, frag_idx/frag_cnt,
SEQ, ACK exactly 6 bytes, NAK payload a multiple of 3 up to 4 entries).

MTU per transport (per-fragment payload budget = MTU − 6: 4 B header +
2 B CRC):
ESP-NOW: MTU 250 → 244 B/frag. FLRC: MTU 127 → 121 B/frag.

Max reassembled L3 frame = **512 B** (wire frame 514 B with trailer) ⇒
max fragments actually used: ⌈514/244⌉ = 3 (ESP-NOW), ⌈514/121⌉ = 5
(FLRC). Both < 15 (headroom for future bigger MTUs). Senders MUST reject
L3 frames > 512 B (`tx_too_big++`, CTRL event `frame_dropped`). For
RNS-sized frames about 2.3% more bytes go on air than in v1.

---

## 5. L2: ARQ (window, cumulative ACK, NAK)

### 5.1 Sender state machine (per L3 frame)

```
NEW → FRAGMENTED → PENDING ──► IN_FLIGHT ── cumulative ACK ≥ SEQ ──► DONE
                                    │  ▲
                                    ▼  │
                                 RETRY_WAIT (per-fragment timers)
                                    │  retries > MAX_RETRIES
                                    ▼
                                 DROPPED (stats + CTRL event `frame_dropped`)
```

PENDING is left in the same call unless the transport paces the sender
(third bullet).

- Window: **W = 8** frames IN_FLIGHT simultaneously (per sender, global).
  Sender MUST NOT emit a DATA-FRAG with SEQ > cumulative_ack + W (the
  receiver window is rcv_cum+1..rcv_cum+8; the pre-amendment "+W - 1"
  bounded one seq short of it).
- Per-fragment retransmission timer: `T_retry = 60 ms << retry_count`,
  capped at 500 ms. MAX_RETRIES = 5. Retransmit ONLY fragments not covered
  by the latest ACK/NAK bitmap, with RETRY flag set.
- Sender pacing, for a transport whose `maxInFlight()` is below W or
  whose `peerTurnaroundMs()` is above 0 (§7; FLRC declares 1 frame and
  1 ms,
  ESP-NOW the defaults). A frame admitted to the window is PENDING until
  it is STARTED, and only a STARTED frame has its fragments handed to
  the transport and its `T_retry` timers armed.
  - A frame starts while fewer than `maxInFlight()` frames are started
    and the peer's `peerTurnaroundMs()` have elapsed since the peer last
    transmitted an ACK or NAK to this sender (a half-duplex peer is deaf
    right after it transmits). Oldest allocation first, whether the
    trigger is `tx()`, backlog promotion or the sender's periodic tick.
  - A frame retired by an ACK, or DROPPED, frees its place; the next
    pending frame starts on the next tick or the next `tx()`, never
    inside ACK processing.
  - A pending frame is invisible to `T_retry` and to NAKs. The
    transport's send-failure signal (§7.1) belongs to the oldest STARTED
    frame; with none started it is discarded.
  - A fragment listed by a NAK is retransmitted at once or, while the
    peer's turnaround is still running, by the first tick after it: one
    retry either way. A timer retransmission made in the meantime
    answers the NAK.
  With the default limits (W and 0 ms) every frame starts as it is
  queued and the sequence of transmissions is exactly the unpaced one.
- DROPPED frames do NOT advance SEQ allocation; SEQ is per-frame, gaps are
  legal and expected (see §5.4).

### 5.2 ACK PDU (ftype=1)

```
B0 = ver|1|0000
SEQ = cumulative ACK value N ("every frame ≤ N fully delivered")
B3 = 8-bit reassembly bitmap (the full byte; see semantics below)
CRC-16 over B0…B3, big-endian
```
Total: 6 B. PAYLOAD: none.

Bitmap semantics: bit (7−i) of B3 = 1 ⇒ frame N+1+i (i=0…7) is **fully
reassembled** at receiver. 0 = not yet / unknown. Cumulative ACK N advances
the sender window. Sender advances its `cumulative_ack` to the highest
contiguous 1-bit.

Receiver sends ACK when: a frame completes reassembly, upon receiving a
duplicate fragment (idempotent re-ACK), or upon a RETRY-marked stale or
overflow fragment (resync re-ACK, §5.4). No delayed-ACK, no piggybacking
in v2.

Withdrawn in v2: the padded form. The ACK is 6 B by construction
(4 B header + 2 B CRC), which meets every transport minimum in the tree
(FLRC 6 B, §7.2); no other ACK shape exists, and an ACK that is not
exactly 6 B is malformed and dropped (§4 decode order).

### 5.3 NAK PDU (ftype=2)

Sent immediately when receiver detects a gap: fragment with frag_idx > 0
arrives for an unknown/partial SEQ inside its window.

Second trigger, for a fragment lost with nothing behind it to reveal the
gap: a partial frame whose slot has received no new fragment for more
than `T_NAK_AGE` = 25 ms is NAKed with its full missing mask, on a
fragment arrival or on the receiver's periodic tick. One NAK per loss
episode: the trigger latches the slot until a new fragment of it
arrives.

```
PAYLOAD (3 bytes per entry, up to 4 entries):
  [seq:2][missing_mask:1]  — bit j set ⇒ fragment j missing
```

Sender responds by retransmitting listed fragments (bypassing timers,
respecting RETRY flag): at once, or once the peer's turnaround has
elapsed on a paced transport (§5.1).

Sizes in v2: empty NAK (no entries, sent on window overflow, §5.4) = 6 B;
a NAK with k entries = 6 + 3k B (9/12/15/18, k ≤ 4). No padded forms
exist; a NAK whose payload is not a multiple of 3 up to 4 entries is
malformed and dropped (§4 decode order).

### 5.4 Receiver state (per peer)

- `rcv_cum`: highest contiguous fully-delivered SEQ.
- 8 slots for SEQ = rcv_cum+1 … rcv_cum+8, each: `frag_recv[15]` bitmask
  - `frag_cnt` + partial payload buffer.
- Delivery and verification (v2): when the LAST missing fragment of a
  slot lands, the receiver verifies the frame trailer BEFORE anything
  reports the frame: a `Verify` callback (registered separately from
  `Deliver`) compares the last two bytes of the assembled wire frame
  with `l2Crc16` over the preceding ones (§4). On failure
  (`FragRx::CRC_FAIL`): nothing is delivered, the frame never appears in
  the ACK bitmap (also when it completed out of order), the receiver's
  baseline is not set if it was the first frame, `rx_frame_fail++`, and
  the slot's fragment state is cleared so every fragment must be
  received again. No new ARQ state: the cleared slot is an ordinary
  partial slot — the existing gap NAK (lower indices, on arrival) and
  the aged NAK after `T_NAK_AGE` = 25 ms (full mask) bring the fragments
  back, and the sender's ladder (60 ms doubling, cap 500 ms, 5 retries)
  is the backstop (§5.1). A frame that keeps failing is dropped by the
  sender after its retries, exactly as a frame that keeps getting lost;
  the receiver's slot GC and GC-advance move past it (§6). On success
  the trailer is stripped: the host receives exactly L bytes, and
  `rcv_cum` advances past all contiguous complete-and-verified slots.
- **Dedup is purely positional**: SEQ ≤ rcv_cum → stale, drop silently
  (`stale++`; unless RETRY — the §5.4 resync re-ACKs it, still counted).
  Duplicate fragment within a slot → merge idempotently
  (OR the bit), re-ACK. No time-based caches exist in this protocol.
- SEQ > rcv_cum+8 → outside window → drop (`window_overflow++`) and send
  NAK with empty payload (signals the sender it is ahead); unless RETRY —
  the §5.4 resync answers an OVERFLOW+RETRY fragment with an ACK and the
  slot wipe instead.
- Wrap-around comparison is modular over 65536; SEQ 0 is skipped by
  senders to keep the "stale ⇔ SEQ ≤ rcv_cum" test unambiguous at boot
  (rcv_cum initializes to 0).
- Fragment placement: a non-last fragment sets the slot's fragment size
  to its own length and is stored at `frag_idx × size`; the last
  fragment sits at `(frag_cnt − 1) × size`, and the frame's length is
  `(frag_cnt − 1) × size` plus the last fragment's own length. A last
  fragment that arrives before any full one has no size to sit behind:
  it is not stored and its bit stays clear, so the NAK keeps asking for
  it until it arrives again behind a full fragment (P-30).
- Resync after a lone reboot (amendment 2026-12-04; P-19b, P-31,
  P-32). SEQ carries no sender identity, so a peer that rebooted alone
  is detected only through its RETRY marks and its ACKs. Both sides
  resync without a manual reset:
  - Receiver: a RETRY-marked DATA-FRAG is a fragment the sender still
    holds, so it is answered even when it is stale or outside the
    window — the receiver emits its normal ACK (`rx_stale` /
    `rx_window_overflow` still count the fragment). Fragments WITHOUT
    RETRY keep the old behaviour: stale stays silent (P-07), overflow
    gets the empty NAK (P-10). When the RETRY-marked fragment lies at
    least W behind `rcv_cum` (modular `(rcv_cum - SEQ) ≥ W` — no live
    sender holds a frame that far back: it never allocates below its
    last accepted cum), the sender has rebooted alone. The receiver
    then FIRST frees every slot above `rcv_cum` — leftovers of the
    pre-reset sender at `rcv_cum+1…` would otherwise merge with the
    sender's re-keyed frames — so its ACK bitmap comes back empty.
  - Sender: before its first allocation it ignores ACKs (nothing to
    retire, and the test below has no anchor). After it, and until it
    has ACCEPTED an ACK since boot, an ACK whose cumulative N is
    linearly farther from its first allocated SEQ F than its whole
    allocation — `(N - F) mod 65536 > (A - F) mod 65536`, with A the
    allocation frontier — is FOREIGN: the peer kept counting through
    the reboot. A half-range comparison cannot substitute: the
    distance between the boot numbering and the peer's cum is
    unbounded. On a foreign ACK the sender accepts the cum (this also
    unblocks the backlog) and then:
    - if the cum lies within W of F (`1 ≤ (F - N) mod 65536 ≤ W`, the
      wrap band), it KEEPS its SEQs and retires by the ACK as usual;
      frames now beyond the receiver's window edge (modular distance
      from the accepted cum > W — they wrap far below the peer's cum)
      are held unstarted and never put on air until the cum advances;
    - otherwise it re-keys every window frame in place, oldest
      allocation first: a fresh SEQ each (allocation resumes from N);
      per frame the retry counts, covered bits, last-send times,
      started flag and pending NAKs are reset; allocation order (FIFO)
      and payload/fragmentation are kept. Nothing counts as dropped
      and `tx_frags` is not re-counted by the re-key. The frames are
      pending again, so pacing hands them out under `maxInFlight`
      after the peer's turnaround — the resync ACK is a peer
      transmission.
    Backlog frames need nothing: they promote with the next fresh SEQs
    once the accepted cum unblocks allocation. The same hold applies to
    re-keyed frames that land beyond the receiver's window edge (the
    8th frame at cum 65528 sits at distance 9 until the cum reaches
    65535): the start condition never starts a frame beyond
    `cumulative_ack + W`.
  - Residuals (documented, not fixed; the complete cure is a reserved
    "fresh sender" flag bit in B0):
    - Low cum, retire-as-delivered: with cum ≤ W, frames the fresh
      numbering places at or below the peer's cum are retired as
      delivered without being delivered (their content is lost).
    - Low cum, re-key without a wipe: the slot wipe needs the fragment
      at least W behind `rcv_cum`; inside that band the sender keeps or
      re-keys SEQs onto `rcv_cum+1…` — exactly where leftover partial
      slots of the pre-reset sender sit (a reboot under 5 s with frames
      in flight). Such frames share SEQs with those slots and merge or
      get substituted (observed: a 3-fragment frame delivering as the
      old fragment 0 plus its own fragments 1 and 2). Typical traffic:
      a young link — the receiver has delivered only a handful of
      frames since its boot — where the sender reboots alone with
      partial frames in flight. Nothing counted under v1; in v2 such a
      merged frame fails the trailer check instead (`rx_frame_fail++`).
    - Wrap-band tail: after a wrap-band resync the fresh frames beyond
      the receiver's window edge are held unstarted; they deliver only
      after the cum advances, which at the wrap edge waits for the
      receiver's `T_slot_gc` GC-advance — up to 5 s.
    - Rare ordering residual: a tick-side GC-advance ACK that reaches a
      rebooted sender before its first RETRY triggers the foreign-ACK
      resync without the receiver ever seeing a far-behind fragment —
      the slot wipe never runs, with the same merge exposure as above.
    - Whole-frame substitution (v2 residual): a complete leftover frame
      standing in for another carries a valid trailer and is delivered —
      no CRC can catch it. The partial-merge case above IS caught by v2:
      mixed fragments of two frames fail the delivery verification
      (`rx_frame_fail++`) instead of reaching the host altered.
  - The slot wipe ALWAYS fires for an OVERFLOW + RETRY fragment (a live
    sender is never ahead of the window), and for a STALE + RETRY
    fragment from W behind `rcv_cum` on.

### 5.5 Flow & error accounting (mandatory counters)

The normative counter set is the 20-key stats schema of §8. Protocol v2
reinstates a link integrity check: `rx_crc_fail` counts PDUs dropped at
decode for a bad CRC (air, driver or buffer corruption); `rx_frame_fail`
counts complete frames rejected at trailer verification (§5.4 — it
should stay 0; a non-zero value means a protocol or memory fault).
Airtime (ms) counted at L1.

---

## 6. Fragmentation rules

1. L3 frame of length L (1 ≤ L ≤ 512): the sender appends the CRC-16
   trailer (§4) and fragments the WIRE frame of W = L+2 bytes:
   `frag_cnt = ⌈W / (MTU−6)⌉`, 1…15.
2. Fragment i payload = wire-frame bytes
   [i·(MTU−6), min((i+1)·(MTU−6), W)).
3. Fragments are transmitted back-to-back (burst), idx ascending.
4. Reassembly delivers ONLY on completeness AND a verified trailer
   (§5.4; no partial delivery).
5. If any fragment of a slot is older than `T_slot_gc = 5 s`, the slot is
   discarded (`slot_gc++`). The timer protects receiver memory only;
   correctness comes from sender retries + NAK. GC-advance (amendment):
   when the head-of-window slot (SEQ == rcv_cum+1) is absent and the
   oldest existing in-window slot has aged past T_slot_gc, rcv_cum
   advances past consecutively absent head slots (partial head slots are
   never skipped), after which contiguous completes deliver normally.
   Aged complete slots are kept as the aging witness and deliver after
   the skip; only aged partial slots are discarded.
   This bounds head-of-line stalls caused by sender-DROPPED frames: a
   permanent gap cannot wedge the window beyond T_slot_gc.
6. Withdrawn in v2: the minimum-frame rules (the single-fragment reject
   below MIN_FRAME and the one-byte-smaller budget for a 1-byte last
   fragment). With the trailer every PDU is 6 B or more by construction:
   ACK and empty NAK are exactly 6 B and the smallest DATA PDU is 7 B —
   against FLRC's 6-byte minimum on every transport in the tree (§7.2).
   The transport's own refusal of frames shorter than its minimum stays;
   the reassembler still learns the fragment size from any non-last
   fragment (§5.4).

Memory budget (per peer): 8 slots × (15/15 used worst case 514 B wire
frame + 32 B meta) ≈ 4.4 KB. Acceptable on ESP8266. Document actuals in
code comments.

---

## 7. L1: transports

### 7.1 ESP-NOW

- Channel fixed at boot from config (default 1). All nodes same channel.
- Encryption: CCMP with PMK + per-peer LMK (config). Unencrypted mode
  exists for bench testing but MUST emit a CTRL warning at boot.
- Send: `esp_now_send`; failure callback → immediate retry once, then
  PDU queued for T_retry (counts as retry #1).
- LR mode (ESP32 only): config flag, off by default.

### 7.2 FLRC (SX1280 via RadioLib 8.0.0)

- LilyGO T3S3 "SX1280 2.4G **Without PA**" (docs/wiring.md; pins fixed
  in firmware, variant chosen at build time — no RF switch on this
  board).
- Frequency: default 2440 MHz (config `freq`, 2400-2483, applied at
  boot). Rates 260/520/1040 kbps (config `rate`; the RadioLib br map is
  260/520/**1000** — "1040" names the BR_1_000_BW_1_2 pair, 1.04 Mbps).
  FEC on (CR 3/4, passed explicitly: the generic struct default is
  invalid on SX1280). Preamble 32 bits (16 lost about 1% of the packets
  at a freshly re-armed receiver, bench 2026-11-24), shaping 0.5, radio
  CRC 3 B (the chip-level check stays; payload integrity on the link is
  the L2 CRC-16, section 4, and recovery is the ARQ's, section 5; the
  serial framing itself carries no FCS, section 2).
- Sync word: exactly 4 bytes (RadioLib rejects other lengths); default
  `14 24 C5 A9`. The datasheet §16.4 PER trap is validated at init:
  MSB pair `0x8C38`/`0x630E` → MSB bytes swapped; LSB pair ≤ `0x3EFF`
  (prohibited with CR 3/4) → bit 14 set. A repair reports on the boot
  line (`"warn":"sync word repaired"`).
- Init order (first failure aborts with the stage on the boot error
  line; the bridge stays up for CTRL diagnostics): SPI custom pins
  8 MHz → Module → `beginFLRC` → high-sensitivity → validated sync
  word → CRC-3 → variable length 127 → DIO1 ISR → continuous RX →
  one DIO1 mapping for both directions (RX_DONE and TX_DONE on DIO1;
  the CRC and header error flags latched), written once. The DIO1
  ISR only latches a flag and `pump()` does the radio work: RadioLib's
  SPI busy-waits call `yield()`, which panics from an ISR on Arduino.
- Radio flow after init: RadioLib's chip-level primitives only. Its
  transmit and receive calls re-stage the chip for every frame (11 SPI
  transactions to start a TX, 23 to read a frame; this flow uses 4 and
  4). A TX is staged straight from RX (sent length, WriteBuffer, flags
  down, SetTx); after TX_DONE the flags go down and SetRx re-arms
  continuous RX, with no standby in between. A received frame is read
  in place (buffer status, ReadBuffer at the offset the chip reports,
  packet status, flags down) while the chip keeps listening. Costs on
  the T3S3 (bench 2026-12-04): 391-678 us to stage a TX, listening
  again 365 us after TX_DONE is serviced, 240-543 us to read a frame.
- TX: static 8-frame FIFO (RadioLib has no internal send queue; ARQ
  bursts up to 5 fragments). `send()` refuses len > 127 (RadioLib only
  checks 255 — the 7-bit FLRC length header would wrap silently) and a
  full FIFO; sendFragment_ ignores the refusal BY DESIGN (§5: the retry
  ladder owns recovery — same semantics as an espnow driver-queue
  refusal).
- Minimum frame length **6 B** (bench, two T3S3, 2026-11-24): the SX1280
  raises RX_DONE with the right length for an FLRC payload shorter than
  6 bytes (one FLRC block) but never writes it into the data buffer, so
  such frames are lost silently. The transport reports it
  (`minFrameLen()` = 6) and `send()` refuses shorter frames. Protocol v2
  needs no L2 help: the ACK and the empty NAK are 6 B and the smallest
  DATA PDU is 7 B by construction (§4, §6) — the v1 padding and the
  fragmentation reshape are withdrawn. ESP-NOW reports no minimum.
- RX length restore: every RX re-arm sets variable length 127 first.
  TX staging writes the sent length into the chip's packet-length
  field and nothing restores it by itself, so after a TX of L bytes no
  frame longer than L was stored (RX_DONE with the right length, data
  buffer unchanged; bench 2026-11-24).
- Half-duplex turnaround, in two parts.
  - Fragment to fragment: after a TX completes, the transport holds the
    next TX for 1 ms (`kFlrcTurnaroundMs`). The far end reads the packet
    and re-arms RX in loop context: 1.2 ms after an 8-byte frame, 1.5 ms
    after 123 bytes or more (measured 2026-12-04). Without a hold, 8 of
    21 multi-fragment frames needed a NAK round on the bench
    (2026-11-25); with a hold of 1 ms or more none of 21 did. The hold
    covers the gap between two fragments of ONE frame only. The ACK is
    not held: it goes out as soon as possible and lands in the
    sender's gap. Nor does the hold see frame boundaries: the receiver
    is deaf again for 0.65 ms while it clears and re-arms, right after
    it transmits an ACK or NAK. Two 100 B frames written back-to-back
    collided in 27 of 40 pairs with a 2 ms hold, in 1 of 40 with 3 ms,
    in none with 4, 5 or 6 ms.
  - Frame boundaries and ACK/NAK-triggered sends are paced by the ARQ
    (§5.1), which can see them, with two values the transport reports:
    - `maxInFlight()` = 1 (`kFlrcMaxInFlight`): one frame's fragments
      in the radio queue at a time. The queue holds 8 PDUs and the
      retry timer counts 60 ms from the hand-over, so with eight frames
      handed over at once the fragments beyond the queue were not sent
      until a retry and the queued ones went on air past their first
      retry boundary: the bench saw 150 to 200 retries and 47 to 48 of
      50 frames delivered (2026-11-25, 260 kbps), against 50 of 50 with
      no retry while the host wrote one frame at a time.
    - `peerTurnaroundMs()` = 1 ms (`kFlrcPeerTurnaroundMs`): after an
      ACK or NAK from the peer, the sender waits this long before a new
      frame or a NAK-listed retransmission.
- LBT before every TX: instant RSSI with the chip in RX (CAD does not
  exist in FLRC); above **−66 dBm** (ETSI-derived at 12.5 dBm EIRP,
  docs/compliance.md) → backoff 1-15 random slots × 1 ms; give up after
  8 attempts (`lbt_giveup++`), the head frame STAYS queued and pump
  retries with a fresh budget — this does NOT consume an ARQ retry.
  Radio TX errors drop the head frame and set the send-failure flag
  (§7.1 semantics: counts as retry #1).
- Airtime accounting mandatory (own §7.3.2 math — RadioLib
  `getTimeOnAir()` is LoRa-only; feeds stats + future duty view).

---

## 8. CTRL channel (JSON lines)

Both directions, carried as plain serial frames (§2 — no type byte on
the wire). Requests are detected by a content heuristic: payload starts
with `{"` and is < 96 B; one trailing `\n` is tolerated and trimmed.
Replies are framed identically. Example pairs:

```
→ {"cmd":"stats"}                        ← {"stats":{"tx_frames":123,…}}
→ {"cmd":"get","key":"channel"}          ← {"channel":1}
→ {"cmd":"set","key":"rate","val":520}   ← {"ok":true}
→ (unsolicited)                          ← {"event":"frame_dropped","seq":42,
                                             "reason":"max_retries"}
```

Keys: `channel rate tx_power pmk node_id stats_period freq sender_id`
(transport caps below — rate/freq are FLRC-only). Sets apply to
flash and take effect on reboot EXCEPT `stats_period` (immediate).
Unknown cmd → `{"err":"unknown_cmd"}`. JSON must be strict (no comments).
On-air CTRL (ftype=3) uses the same schema minus `\n`, max 110 B.

### M3 amendment: get/set and the error vocabulary

Commands beyond `stats`: `{"cmd":"get","key":K}` replies
`{"<K>":<value>}`; `{"cmd":"set","key":K,"val":V}` replies
`{"ok":true,"effective":<applied-value>}` on successful numeric sets
(the applied value, post-clamp; pmk sets reply bare `{"ok":true}`,
never echoing the key). Valid keys and their semantics:

- `channel` (1-13): persisted, applied on reboot; outside the domain
  is rejected with `bad_value` (EU band plan; region constant is
  revisited when the web flasher ships).
- `tx_power` (dBm conducted): persisted, clamped to 17 (the ESP-NOW
  compliance cap; see docs/compliance.md); the reply carries the
  effective value. The clamp runs on set AND on boot-load.
- `stats_period` (seconds): accepted without reboot and persisted;
  1-3600 accepted, ≤ 0 or >3600 falls back to 5. The periodic stats
  emitter is deferred (v1 bridges originate no unsolicited wire
  frames); hosts poll with `{"cmd":"stats"}` (flrn `stats --watch`).
- `rate`: FLRC-only. Get returns the configured value; set accepts
  exactly 260, 520 or 1040 kbps (hard boundary — anything else is
  `bad_value`), persists, and applies at the NEXT BOOT (radio
  re-init, like `channel`); the reply carries the effective value. On
  the ESP-NOW transport get and set are refused with
  `unsupported_transport`.
- `freq`: FLRC-only. Get/set in MHz; the band edge is a hard boundary
  (2400-2483; outside → `bad_value`, never clamped). Boot-apply like
  `rate`. ESP-NOW: `unsupported_transport`.
- `node_id`: read-only; get returns the bridge's own MAC as upper-case
  hex (plumbed from the boot-line MAC parse; on FLRC, from the efuse
  MAC).
- `sender_id`: read-only identity, auto-generated at first boot (or
  v1-image migration) and persisted; get returns
  `{"sender_id":<u16>}`; set is refused with `read_only`.
- `pmk`: write-only — get is refused with `write_only`; set persists
  the 16-byte key (exactly 32 hex chars). ESP-NOW tier only: on FLRC
  both get and set are refused with `unsupported_transport` (CCMP keys
  are an esp_now concept; L1 confidentiality on the FLRC tier is RNS
  end-to-end crypto — the sync word filters, it does not encrypt). The
  key transits local USB serial in plaintext; physical port access
  equals key access.

The `stats` reply carries the full 20-key schema (protocol v2) — the
normative key list, inside `{"stats":{…}}`, in firmware emit order:
`tx_frames tx_frags tx_retries tx_dropped tx_too_big tx_window_overflow
meta_conflict rx_frags rx_delivered rx_dups rx_stale rx_window_overflow
rx_crc_fail rx_frame_fail nak_sent ack_sent o_dropped lbt_giveup
airtime_ms rssi`. `rx_crc_fail` counts PDUs whose CRC failed at decode
(air, driver or buffer corruption); `rx_frame_fail` counts complete
frames rejected at trailer verification (§5.4 — it should stay 0; a
non-zero value means a protocol or memory fault). `o_dropped`
counts bytes dropped at the serial output ring (host not draining);
`lbt_giveup`/`airtime_ms` are FLRC-tier counters; `rssi` is the last
delivered frame's RSSI in dBm, or `null` on tiers that report none
(ESP8266; hosts render null as a dash, distinct from a missing key).

Error vocabulary (complete): `unknown_cmd`, `unknown_key`,
`unsupported_transport`, `write_only`, `read_only`, `bad_value`. A bridge
receiving `get`/`set` on firmware that predates them replies
`unknown_cmd` (hosts treat that as "firmware predates config
support — reflash").

CTRL commands are compact JSON: no whitespace between tokens, ≤ 95
bytes total, printable ASCII only (0x20-0x7E); a single trailing `\n`
is tolerated. Spaced forms like `{"cmd": "get", …}` are rejected by
the bridge (needle matching + classifier) — clients (flrn) must emit
compact separators and validate the ≤ 95 B bound on outgoing
commands.

---

## 9. Conformance test matrix (IDs referenced by the native suites and
test/test_hdlc_golden/golden/)

| ID  | Scenario                                              | Expectation |
|-----|-------------------------------------------------------|-------------|
| P-01| HDLC roundtrip, empty DATA payload                    | byte-exact vs golden |
| P-02| Stuffing: payload `7E 7D 11 22`                        | wire `7E 7D 5E 7D 5D 11 22 7E` (byte-exact vs golden) |
| P-03| Corruption on the serial wire (bit flip in a frame)    | NOT detectable at L3 (HDLC has no FCS — RNS format); frame delivered as-is; RNS E2E integrity is the catcher. Corruption inside the radio link IS caught (P-34) |
| P-04| Single-fragment frame, happy path                      | delivered, ACK advances |
| P-05| 5-fragment frame, reverse order                        | delivered via NAK + reorder |
| P-06| Duplicate fragment                                     | idempotent, re-ACK, `rx_dups++` |
| P-07| Stale seq (≤ rcv_cum), no RETRY | silent drop, `rx_stale++`; RETRY-marked: re-ACK (P-32, §5.4), still counted |
| P-08| Gap mid-window                                        | NAK lists exact missing mask |
| P-09| Retry exhaustion (5×)                                 | DROPPED, event emitted |
| P-10| Window overflow (seq > rcv_cum+8), no RETRY | drop + empty NAK; RETRY-marked: ACK + slot wipe (P-32, §5.4), still counted |
| P-11| SEQ wrap (65535 → 2)                                  | no stall, positional test correct |
| P-12| Two peers interleaved                                 | independent slots/counters |
| P-13| frag_cnt mismatch across same SEQ                     | newer cnt wins, re-fragment state reset, `meta_conflict++` |
| P-14| L3 frame > 512 B                                      | rejected, `tx_too_big++` |
| P-15| ver=1 PDU (v1 peer) at a v2 receiver                  | dropped: its CRC fails before the version is read, `rx_crc_fail++`, `rx_frags` stays 0; a v1/v2 pair never talks (§4) |
| P-16| LBT busy 8× / TX-FIFO full                            | LBT: head stays queued, no retry consumed; refused send (FIFO full) → ARQ ladder recovers |
| P-17| 1000 frames @10 fps soak                              | 0 loss (cabled), mem stable |
| P-18| CTRL roundtrip all cmds                                | schema-conformant replies |
| P-19a| Receiver reset mid-burst | resync ≤ 1 frame loss (baselines on the first completion, §5.4) |
| P-19b| Sender reset mid-burst (alone) | foreign-ACK resync: re-ACK on RETRY, sender re-keys, delivered without resetting the receiver (§5.4 residuals) |
| P-20| 2 h soak with stats_period 5 s                        | no drift/leak (heap delta < 512 B) |
| P-21| ACK / empty NAK on a transport with MIN_FRAME 6 B       | both are exactly 6 B on the wire (4 B header + 2 B CRC); no padded forms exist; any other length is malformed and dropped (§4) |
| P-22| WITHDRAWN in v2 (was: 1-byte-last-fragment reshape, L3 124/247/370/493 B on FLRC) | no minimum-frame rules left in L2 (§6 rule 6); see P-23, P-38. ID kept, not renumbered |
| P-23| 1-byte L3 frame on a transport with MIN_FRAME 6 B       | delivered: its DATA PDU is 4+3+2 = 9 B ≥ MIN_FRAME; no minimum-frame rejection left in L2 |
| P-24| Default transport limits (`maxInFlight` W, `peerTurnaroundMs` 0) | every frame starts as queued; the sequence of transmissions is the unpaced one |
| P-25| `maxInFlight` 1, frames queued back-to-back (and through the backlog) | a frame is handed over only after the one before is ACKed, whole and oldest first |
| P-26| `peerTurnaroundMs` (3 ms in the test) after an ACK or NAK | next frame and NAK-listed fragment handed over 3 ms later, not 1 ms before; also across the `millis()` roll-over |
| P-27| Pending frame, no ACK for the frame before it          | nothing on air while that frame climbs the ladder; starts only once it is DROPPED, its timers armed then |
| P-28| Send-failure flag with no STARTED frame; NAK for a pending frame | no retry charged, nothing sent |
| P-29| L3 lengths 2..512 B on FLRC under air loss both ways   | delivered once, byte-exact, every PDU 6..127 B, `meta_conflict` 0 |
| P-30| WITHDRAWN in v2 (was: 122-byte and 123-byte fragments interleaved, the two v1 budgets; last fragment first) | one budget per transport now; a last fragment that arrives before any full one is P-05 (accepted, not stored, re-requested) |
| P-31| Sender restarts mid-stream (resync, §5.4) | stale/overflow RETRY fragments are re-ACKed, sender re-keys; delivered without resetting the receiver (residuals: cum ≤ W frames retired as delivered; cum = 65529 window-edge loss) |
| P-32| Resync ACK: stale or overflow fragment with RETRY set | ACK, never the empty NAK; when the fragment is ≥ W behind `rcv_cum`, slots are freed and the bitmap is empty; `rx_stale`/`rx_window_overflow` still count |
| P-33| `l2Crc16` golden vectors (generated, never typed)     | every vector matches the generator output (Appendix A); check value of "123456789" = 0x29B1 |
| P-34| Single-bit error in a PDU (header, payload or trailer) | dropped at decode, `rx_crc_fail++`; no other counter or state changes |
| P-35| PDU with valid CRC but `ver` != 2                     | dropped (`ver_drop++`) |
| P-36| Complete slot whose trailer does not match            | not delivered, never in the ACK bitmap (also out of order), baseline not set before the first delivery, `rx_frame_fail++`, every fragment received again; a persistent failure is dropped by the sender after its retries and the next frame delivers after slot GC |
| P-37| Trailer stripping at delivery                         | the host receives exactly the L3 frame, L bytes, without its trailer |
| P-38| Sizes and budgets (v2)                                | ACK 6, empty NAK 6, NAK 6+3k; budget = MTU − 6 (244/121); a 512-byte frame is 5 fragments on FLRC and 3 on ESP-NOW; the largest PDU fits the transport frame; no padding forms; no minimum-frame rules left in L2 |

---

## Appendix A: Golden vector generator (commit its output)

`test/test_hdlc_golden/golden/generate.py` (stdlib only). Run on any host; commit the
emitted `.txt` files. Tests MUST load these, never hand-type CRCs.
Protocol v2: the generator also emits the `l2Crc16` golden vectors
(P-33), with `binascii.crc_hqx`, independent of the firmware's own loop.

```python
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
```

## Appendix B: Constant summary

| Constant       | Value    | Notes                          |
|----------------|----------|--------------------------------|
| SERIAL_BAUD    | 921600   | 8N1                            |
| MAX_L3_FRAME   | 512 B    | reject above                   |
| W (window)     | 8        | frames                         |
| T_retry base   | 60 ms    | ×2 per retry                   |
| T_retry cap    | 500 ms   |                                |
| MAX_RETRIES    | 5        | then DROPPED                   |
| MAX_IN_FLIGHT  | 8 / 1    | frames handed to the transport at once: ESP-NOW / FLRC (§5.1) |
| PEER_TURNAROUND| 0 / 1 ms | wait after an ACK or NAK from the peer: ESP-NOW / FLRC (§5.1) |
| T_NAK_AGE      | 25 ms    | aged NAK trigger (§5.3)        |
| T_slot_gc      | 5 s      | receiver slot GC               |
| CRC-16         | CCITT-FALSE | poly 0x1021, init 0xFFFF, no reflection, xorout 0; check "123456789" = 0x29B1 (§4) |
| PDU overhead   | 6 B      | 4 B header + 2 B CRC; every PDU ≥ 6 B |
| PDU sizes      | DATA 6+n / ACK 6 / NAK 6+3k | k ≤ 4, NAK ≤ 18 B (§4) |
| Frame trailer  | 2 B      | CRC-16 over the L3 frame; wire frame = L+2 (§4) |
| MTU (ESP-NOW)  | 250 B    | 244 B payload/frag (budget = MTU − 6) |
| MTU (FLRC)     | 127 B    | 121 B payload/frag (budget = MTU − 6) |
| MIN_FRAME FLRC | 6 B      | shorter frames lost on air; transport refusal only — smallest L2 PDU is 7 B (§6) |
| PEERS_MAX      | 8        | LRU                            |
| SEQ_SENTINEL   | 0        | never used                     |

End of specification.
