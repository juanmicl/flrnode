#include <unity.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "../mock_transport.h"
#include "core/arq_session.h"
#include "core/l2_pdu.h"

struct RadioCapture {
  std::vector<std::vector<uint8_t>> pdus;
};
static void radioCb(void* ctx, const uint8_t* d, size_t n, int16_t) {
  static_cast<RadioCapture*>(ctx)->pdus.emplace_back(d, d + n);
}

static void sessionSetup(MockTransport& a, MockTransport& b,
                         RadioCapture& cap, flr::ArqSession& s,
                         uint16_t seed = 0) {
  a.wire(&b); b.wire(&a);
  b.onFrame(radioCb, &cap);
  if (seed) s.begin(&a, 0, seed); else s.begin(&a, 0);
}

static size_t peerDataCount(const RadioCapture& cap, uint16_t seq,
                            uint8_t idx, bool retryFlag) {
  size_t hits = 0;
  for (auto& p : cap.pdus) {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (flr::l2Decode(p.data(), p.size(), &h, &pl, &pn) &&
        h.ftype == flr::L2_DATA_FRAG && h.seq == seq &&
        h.fragIdx == idx && ((h.flags & flr::L2_FLAG_RETRY) != 0) == retryFlag)
      ++hits;
  }
  return hits;
}

// Craft one DATA-FRAG wire PDU (test helper for receiver-side feeds).
static size_t mkFrag(uint16_t seq, uint8_t idx, uint8_t cnt,
                     const uint8_t* d, size_t n, uint8_t* wire,
                     size_t cap) {
  flr::L2Pdu h{};
  h.ftype = flr::L2_DATA_FRAG; h.seq = seq;
  h.fragIdx = idx; h.fragCnt = cnt;
  return flr::l2Encode(h, d, n, wire, cap);
}

// Build the L3 WIRE frame an on-air sender fragments: the L3 bytes plus
// the CRC-16 trailer (protocol v2, P-36). out needs L + 2 bytes.
static size_t l3Wire(const uint8_t* f, size_t L, uint8_t* out) {
  memcpy(out, f, L);
  const uint16_t c = (uint16_t)flr::l2Crc16(f, L);
  out[L] = (uint8_t)(c >> 8);
  out[L + 1] = (uint8_t)c;
  return L + 2;
}

// Craft one complete single-fragment DATA PDU whose payload is the
// 4-byte frame p plus its trailer (a frame a real sender would emit).
static size_t mkFragFramed(uint16_t seq, const uint8_t* p, size_t L,
                           uint8_t* wire, size_t cap) {
  uint8_t wf[L + 2];
  const size_t wl = l3Wire(p, L, wf);
  return mkFrag(seq, 0, 1, wf, wl, wire, cap);
}

static void test_tx_single_frame_on_air() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  uint8_t f[10]; for (int i = 0; i < 10; ++i) f[i] = (uint8_t)i;
  TEST_ASSERT_TRUE(s.tx(f, 10, 0));
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)cap.pdus.size());
  flr::L2Pdu h; const uint8_t* pl; size_t pn;
  TEST_ASSERT_TRUE(flr::l2Decode(cap.pdus[0].data(), cap.pdus[0].size(),
                                 &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT8(flr::L2_DATA_FRAG, h.ftype);
  TEST_ASSERT_EQUAL_UINT16(1, h.seq);          // first seq is 1
  TEST_ASSERT_EQUAL_UINT8(0, h.fragIdx);
  TEST_ASSERT_EQUAL_UINT8(1, h.fragCnt);
  // The fragment payload carries the frame PLUS its CRC-16 trailer
  // (protocol v2): 10 + 2 bytes inside a 4 + 12 + 2 PDU.
  TEST_ASSERT_EQUAL_UINT32(12, (uint32_t)pn);
  TEST_ASSERT_EQUAL_UINT32(18, (uint32_t)cap.pdus[0].size());
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().txFrames);
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().txFrags);
}

static void test_seq_monotonic_skips_zero() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s, 65534);
  uint8_t f[4] = {0, 0, 0, 0};
  TEST_ASSERT_TRUE(s.tx(f, 4, 0));
  TEST_ASSERT_TRUE(s.tx(f, 4, 0));
  TEST_ASSERT_TRUE(s.tx(f, 4, 0));
  b.pump();
  flr::L2Pdu h; const uint8_t* pl; size_t pn;
  flr::l2Decode(cap.pdus[0].data(), cap.pdus[0].size(), &h, &pl, &pn);
  TEST_ASSERT_EQUAL_UINT16(65535, h.seq);
  flr::l2Decode(cap.pdus[1].data(), cap.pdus[1].size(), &h, &pl, &pn);
  TEST_ASSERT_EQUAL_UINT16(1, h.seq);          // 0 skipped
  flr::l2Decode(cap.pdus[2].data(), cap.pdus[2].size(), &h, &pl, &pn);
  TEST_ASSERT_EQUAL_UINT16(2, h.seq);
}

static void test_window_backlog_overflow() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  static uint8_t f[flr::L3_MAX];
  for (size_t i = 0; i < 9; ++i)               // 8 window + 1 backlog
    TEST_ASSERT_TRUE(s.tx(f, flr::L3_MAX, 0));
  for (size_t i = 0; i < 3; ++i)               // backlog fills to 4
    TEST_ASSERT_TRUE(s.tx(f, flr::L3_MAX, 0));
  TEST_ASSERT_FALSE(s.tx(f, flr::L3_MAX, 0));  // 13th: rejected
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().txWindowOverflow);
  TEST_ASSERT_EQUAL_UINT32(12, s.stats().txFrames);
}

static void test_retry_ladder_then_dropped() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  uint8_t f[4] = {1, 1, 1, 1};
  TEST_ASSERT_TRUE(s.tx(f, 4, 0));
  uint32_t t = 60;                              // ladder timeouts 60,120,240,480,500
  uint32_t step = 60;
  for (int r = 0; r < 5; ++r) {
    t += step;                                  // tick lands on the next
    step = (step * 2 > 500) ? 500 : step * 2;   // timeout boundary
    s.tick(t);
    b.pump();
    TEST_ASSERT_EQUAL_UINT32(r + 1,
        peerDataCount(cap, 1, 0, true));        // one RETRY per ladder step
  }
  s.tick(t + 1000);                             // retries exhausted: DROPPED
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().txDropped);
  // gap legal: next frame takes seq 2, not 1
  TEST_ASSERT_TRUE(s.tx(f, 4, t + 1000));
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, peerDataCount(cap, 2, 0, false));
}

static void test_ack_retires_frames() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  uint8_t f[4] = {0, 0, 0, 0};
  s.tx(f, 4, 0);                                 // seq 1
  s.tx(f, 4, 0);                                 // seq 2
  uint8_t ack[8];
  const size_t n = flr::l2EncodeAck(2, 0, ack, sizeof(ack));  // cum=2
  s.onPdu(ack, n, 10);
  TEST_ASSERT_EQUAL_UINT32(0, s.stats().txDropped);
  // window empty now: 8 more accepted
  for (int i = 0; i < 8; ++i) TEST_ASSERT_TRUE(s.tx(f, 4, 10));
}

static void test_nak_immediate_retransmit_with_retry_flag() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  static uint8_t f[300];                        // 2 fragments of 246
  TEST_ASSERT_TRUE(s.tx(f, 300, 0));            // seq 1, frags 0..1
  b.pump();
  const uint16_t seqs[1] = {1};
  const uint8_t masks[1] = {0x02};              // frag 1 missing
  uint8_t nak[16];
  const size_t n = flr::l2EncodeNak(seqs, masks, 1, nak, sizeof(nak));
  s.onPdu(nak, n, 5);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, peerDataCount(cap, 1, 1, true));
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().txRetries);
}

static void test_transport_failure_oldest_retry1() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  uint8_t f[4] = {9, 9, 9, 9};
  s.tx(f, 4, 0);                                 // seq 1 (oldest)
  s.tx(f, 4, 1);                                 // seq 2
  b.pump();
  s.onTransportSendFailed(3);                    // attributed to seq 1
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, peerDataCount(cap, 1, 0, true));
  TEST_ASSERT_EQUAL_UINT32(0, peerDataCount(cap, 2, 0, true));
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().txRetries);
}


static void test_nak_retransmit_lost_recovers() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  static uint8_t f[300];                        // 2 fragments of 246
  TEST_ASSERT_TRUE(s.tx(f, 300, 0));            // seq 1, frags 0..1
  b.pump();
  const uint16_t seqs[1] = {1};
  const uint8_t masks[1] = {0x02};
  uint8_t nak[16];
  const size_t n = flr::l2EncodeNak(seqs, masks, 1, nak, sizeof(nak));
  s.onPdu(nak, n, 5);                            // retransmit #1 (covered)
  b.pump();
  s.onPdu(nak, n, 10);                           // #1 lost on air: the peer
  b.pump();                                      // NAKs again -> fires again
  TEST_ASSERT_EQUAL_UINT32(2, peerDataCount(cap, 1, 1, true));
}

static void test_covered_ladder_expiry() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  uint8_t f[4] = {0, 0, 0, 0};
  TEST_ASSERT_TRUE(s.tx(f, 4, 0));               // seq 1
  b.pump();
  const uint16_t seqs[1] = {1};
  const uint8_t masks[1] = {0x01};
  uint8_t nak[16];
  const size_t n = flr::l2EncodeNak(seqs, masks, 1, nak, sizeof(nak));
  s.onPdu(nak, n, 5);                            // retransmit #1, covered
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, peerDataCount(cap, 1, 0, true));
  s.tick(505);                                   // covered skip expires
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(2, peerDataCount(cap, 1, 0, true));
  for (int i = 0; i < 3; ++i) {                  // ladder to exhaustion
    s.tick(505 + 500 * (i + 1));
    b.pump();
  }
  TEST_ASSERT_EQUAL_UINT32(5, peerDataCount(cap, 1, 0, true));
  s.tick(505 + 500 * 4 + 1000);                  // retries exhausted
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().txDropped);
}

static void test_stale_is_silent() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  const uint8_t f[4] = {0, 0, 0, 0};
  uint8_t pdu[16];
  const size_t pn = mkFragFramed(1, f, 4, pdu, sizeof(pdu));
  s.onPdu(pdu, pn, 10);                          // completes: rcvCum = 1
  const uint32_t acksBefore = s.stats().ackSent;
  const uint32_t dupsBefore = s.stats().rxDups;
  const uint32_t staleBefore = s.stats().rxStale;
  s.onPdu(pdu, pn, 20);                          // same seq again: STALE
  TEST_ASSERT_EQUAL_UINT32(acksBefore, s.stats().ackSent);   // silent
  TEST_ASSERT_EQUAL_UINT32(dupsBefore, s.stats().rxDups);
  TEST_ASSERT_EQUAL_UINT32(staleBefore + 1, s.stats().rxStale);
}

// ---- Integration over a wired mock pair (Task 6) ----
#include <string.h>

struct TwoNode {
  MockTransport ta, tb;
  flr::ArqSession sa, sb;
  std::vector<std::vector<uint8_t>> delivered;
  std::vector<std::vector<uint8_t>> saRx;  // PDUs sa received (ACKs/NAKs)
  std::vector<std::vector<uint8_t>> sbRx;  // PDUs sb received (DATA frags)
  uint32_t curT = 0;

  void init(uint16_t seedA = 0, size_t mtuA = 0) {
    ta.wire(&tb); tb.wire(&ta);
    if (mtuA) sa.setMtuPayload(mtuA);  // before begin() (M4: FLRC 123)
    if (seedA) sa.begin(&ta, 0, seedA); else sa.begin(&ta, 0);
    sb.begin(&tb, 0);
    sb.onDelivered([](void* c, const uint8_t* d, size_t n) {
      static_cast<TwoNode*>(c)->delivered.emplace_back(d, d + n);
    }, this);
    ta.onFrame([](void* c, const uint8_t* d, size_t n, int16_t) {
      auto* N = static_cast<TwoNode*>(c);
      N->saRx.emplace_back(d, d + n);
      N->sa.onPdu(d, n, N->curT);
    }, this);
    tb.onFrame([](void* c, const uint8_t* d, size_t n, int16_t) {
      auto* N = static_cast<TwoNode*>(c);
      N->sbRx.emplace_back(d, d + n);
      N->sb.onPdu(d, n, N->curT);
    }, this);
  }
  void step(uint32_t now) {
    curT = now;
    sa.tick(now);
    sb.tick(now);
    ta.pump();
    tb.pump();
  }
  void run(uint32_t from, uint32_t to, uint32_t dt = 5) {
    for (uint32_t t = from; t < to; t += dt) step(t);
  }
};

// First NAK (lowest-seq entry) sa received for `seq`; false if none.
static bool firstNakEntry(const TwoNode& n, uint16_t seq, uint8_t* maskOut) {
  for (auto& p : n.saRx) {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (!flr::l2Decode(p.data(), p.size(), &h, &pl, &pn)) continue;
    if (h.ftype != flr::L2_NAK || pn < 3) continue;
    if ((uint16_t)((pl[0] << 8) | pl[1]) == seq) {
      *maskOut = pl[2];
      return true;
    }
  }
  return false;
}

static void test_p04_happy_path_end_to_end() {
  TwoNode n;
  n.init();
  uint8_t f[20];
  for (int i = 0; i < 20; ++i) f[i] = (uint8_t)(i * 5);
  TEST_ASSERT_TRUE(n.sa.tx(f, 20, 0));
  n.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), 20);
  TEST_ASSERT_EQUAL_UINT32(1, n.sb.stats().ackSent);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);
  // ACK retired the sender window: 8 more frames accepted
  for (int i = 0; i < 8; ++i) TEST_ASSERT_TRUE(n.sa.tx(f, 20, 60));
}

static void test_p08_gap_nak_exact_recovery() {
  TwoNode n;
  n.init();
  n.ta.setDropEvery(2);      // drops the 2nd send: fragment 1 of seq 1
  static uint8_t f[500];
  for (size_t i = 0; i < 500; ++i) f[i] = (uint8_t)(i ^ 0xA7);
  TEST_ASSERT_TRUE(n.sa.tx(f, 500, 0));       // 3 fragments
  n.run(0, 60);
  // Section 5.3 trigger: the first NAK must be the lower-gap one fired
  // by fragment 2's arrival (mask 0x02 = fragment 1 only). The old
  // burst trigger NAKed from fragment 0's arrival with mask 0x06
  // (requesting the still-in-air fragments 1 AND 2) — never again.
  uint8_t mask = 0;
  TEST_ASSERT_TRUE(firstNakEntry(n, 1, &mask));
  TEST_ASSERT_EQUAL_UINT8(0x02, mask);
  n.run(60, 400);   // recovery: NAK retransmits slip the dropEvery(2)
                    // parity and the covered-skip ladder
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT32(500, (uint32_t)n.delivered[0].size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), 500);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, n.sb.stats().nakSent);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, n.sa.stats().txRetries);
}

static void test_p10_overflow_empty_nak() {
  TwoNode n;
  n.init();
  // Baseline first: window policing is a POST-baseline behaviour (a
  // rebooting receiver baselines on first contact instead — see the
  // reboot-resync test); P-10 tests the enforcement after it. The
  // crafted frame carries the frame trailer, like any sender's.
  const uint8_t p[4] = {1, 2, 3, 4};
  uint8_t wire[16];
  size_t w = mkFragFramed(1, p, 4, wire, sizeof(wire));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));       // baselines sb at rcvCum=1
  n.step(0);
  w = mkFrag(50, 0, 1, p, 4, wire, sizeof(wire));  // dropped: no verify
  TEST_ASSERT_TRUE(n.ta.send(wire, w));       // 50 >> rcvCum+8
  n.step(5);
  TEST_ASSERT_EQUAL_UINT32(1, n.sb.stats().rxWindowOverflow);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
}

static void test_p11_seq_wrap() {
  TwoNode n;
  n.init(65533);               // seqs 65534, 65535, 1 (0 skipped)
  uint8_t f[4] = {0, 0, 0, 0};
  for (int i = 0; i < 3; ++i) TEST_ASSERT_TRUE(n.sa.tx(f, 4, 0));
  n.run(0, 80);
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
}

static void test_lossy_soak_full_recovery() {
  TwoNode n;
  n.init();
  n.ta.setDropEvery(5);
  n.tb.setDropEvery(7);
  static uint8_t f[flr::L3_MAX];
  for (size_t i = 0; i < flr::L3_MAX; ++i) f[i] = (uint8_t)(i * 7 + 3);
  const size_t sizes[6] = {10, 100, 246, 247, 400, 512};
  uint32_t t = 0;
  for (int i = 0; i < 18; ++i) {
    f[0] = (uint8_t)i;  // per-frame seed: identity is pinned, not just size
    TEST_ASSERT_TRUE(n.sa.tx(f, sizes[i % 6], t));
    // 120 ms of stepping per frame: ACKs flow, the window drains, and
    // the backlog never exceeds its 4-frame bound (capacity is 12).
    n.run(t, t + 120, 5);
    t += 120;
  }
  n.run(t, t + 8000, 5);   // settle: retries, NAKs and GC-advance
  // GC-advance (protocol amendment): a retry-exhausted DROPPED frame
  // leaves a gap the receiver skips after T_slot_gc — delivered is
  // every NON-dropped frame, in order (a subsequence of the feed).
  const uint32_t dropped = n.sa.stats().txDropped;
  TEST_ASSERT_EQUAL_UINT32(18 - dropped, (uint32_t)n.delivered.size());
  size_t fi = 0;
  for (size_t di = 0; di < n.delivered.size(); ++di) {
    while (fi < 18 && n.delivered[di].size() != sizes[fi % 6]) ++fi;
    TEST_ASSERT_TRUE(fi < 18);
    f[0] = (uint8_t)fi;  // expected seed of feed frame fi
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[di].data(), sizes[fi % 6]);
    ++fi;
  }
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, n.sa.stats().txRetries);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, n.sb.stats().nakSent);
}

static void test_ack_discipline_dup_vs_stale() {
  TwoNode n;
  n.init();
  static uint8_t f[500];
  TEST_ASSERT_TRUE(n.sa.tx(f, 500, 0));       // seq 1: 3 fragments
  n.run(0, 100);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT32(1, n.sb.stats().ackSent);  // NOT per-fragment
  // STALE (seq <= rcvCum): SILENT per P-07 — no re-ACK, no dup count
  flr::L2Pdu h{};
  h.ftype = flr::L2_DATA_FRAG; h.seq = 1; h.fragIdx = 0; h.fragCnt = 1;
  const uint8_t p[4] = {9, 9, 9, 9};
  uint8_t wire[16];
  size_t w = flr::l2Encode(h, p, 4, wire, sizeof(wire));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));
  n.run(100, 140);
  TEST_ASSERT_EQUAL_UINT32(1, n.sb.stats().ackSent);   // still one
  TEST_ASSERT_EQUAL_UINT32(0, n.sb.stats().rxDups);
  // rxStale >= 1: the crafted stale fragment AND any in-flight NAK
  // retransmissions crossing the completion all count as stale.
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, n.sb.stats().rxStale);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  // within-slot duplicate (P-06): re-ACK + rxDups, delivered once
  TEST_ASSERT_TRUE(n.sa.tx(f, 300, 140));      // seq 2: 2 fragments
  n.run(140, 200);                             // delivered; ACK #2
  h.seq = 3; h.fragIdx = 0; h.fragCnt = 2;     // in-window partial slot
  w = flr::l2Encode(h, p, 4, wire, sizeof(wire));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));        // exact duplicate
  n.run(200, 260);
  TEST_ASSERT_EQUAL_UINT32(3, n.sb.stats().ackSent);   // re-ACK fired
  TEST_ASSERT_EQUAL_UINT32(1, n.sb.stats().rxDups);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.delivered.size());
}

// ---- Fix 2: section 5.3 NAK trigger (burst-safe) ----

// (a) an in-order 3-fragment burst with nothing lost produces ZERO NAKs
static void test_burst_in_order_zero_naks() {
  TwoNode n;
  n.init();
  static uint8_t f[500];                    // 3 fragments, in order
  for (size_t i = 0; i < 500; ++i) f[i] = (uint8_t)(i * 13);
  TEST_ASSERT_TRUE(n.sa.tx(f, 500, 0));
  n.run(0, 120);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), 500);
  TEST_ASSERT_EQUAL_UINT32(0, n.sb.stats().nakSent);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);
}

// (b) fragment 1 of 3 arriving after fragment 0 was lost produces
// exactly one NAK listing fragment 0 (never the higher fragments)
static void test_nak_gap_lists_lower_missing_only() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  static uint8_t f[500];
  for (size_t i = 0; i < 500; ++i) f[i] = (uint8_t)(i ^ 0x3C);
  // The wire frame (fragmentation input) carries the CRC-16 trailer:
  // 502 bytes at the 244-byte budget -> fragments 244, 244, 14.
  static uint8_t wf[502];
  const size_t wl = l3Wire(f, 500, wf);
  uint8_t wire[300]; size_t w;
  w = mkFrag(1, 1, 3, wf + 244, 244, wire, sizeof(wire));  // frag 0 LOST
  s.onPdu(wire, w, 0);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().nakSent);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)cap.pdus.size());
  flr::L2Pdu h; const uint8_t* pl; size_t pn;
  TEST_ASSERT_TRUE(flr::l2Decode(cap.pdus[0].data(), cap.pdus[0].size(),
                                 &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT8(flr::L2_NAK, h.ftype);
  TEST_ASSERT_EQUAL_UINT16(1, (uint16_t)((pl[0] << 8) | pl[1]));  // entry
  TEST_ASSERT_EQUAL_UINT8(0x01, pl[2]);    // fragment 0 ONLY (not 0x05)
  // burst tail arrives: the lower gap re-NAKs fragment 0, still nothing
  // above the arriving index is requested
  w = mkFrag(1, 2, 3, wf + 488, wl - 488, wire, sizeof(wire));
  s.onPdu(wire, w, 5);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(2, s.stats().nakSent);
  TEST_ASSERT_TRUE(flr::l2Decode(cap.pdus[1].data(), cap.pdus[1].size(),
                                 &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT8(0x01, pl[2]);
  // fragment 0 arrives: completes (trailer checks out), delivers,
  // ACKs — no further NAK
  w = mkFrag(1, 0, 3, wf, 244, wire, sizeof(wire));
  s.onPdu(wire, w, 10);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(2, s.stats().nakSent);
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().ackSent);
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().rxDelivered);
}

// (c) a slot partial beyond the ~25 ms age threshold produces a NAK
// from tick(), latched to one per gap episode
static void test_nak_from_tick_after_age_threshold() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  static uint8_t f[500];
  for (size_t i = 0; i < 500; ++i) f[i] = (uint8_t)(i ^ 0x3C);
  static uint8_t wf[502];
  const size_t wl = l3Wire(f, 500, wf);   // never completes: no verify
  uint8_t wire[300]; size_t w;
  w = mkFrag(1, 0, 3, wf, 244, wire, sizeof(wire));  // frags 1..2 missing
  s.onPdu(wire, w, 0);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(0, s.stats().nakSent);   // idx 0: never NAKs
  s.tick(20);                                       // below threshold
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(0, s.stats().nakSent);
  s.tick(30);                                       // partial > 25 ms
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().nakSent);
  s.tick(100);                                      // latched: no storm
  s.tick(200);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().nakSent);
  // a stored fragment re-arms the latch
  w = mkFrag(1, 2, 3, wf + 488, wl - 488, wire, sizeof(wire));
  s.onPdu(wire, w, 210);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(2, s.stats().nakSent);   // lower-gap NAK (frag 1)
  s.tick(300);                                      // aged again, re-armed
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(3, s.stats().nakSent);
}

// ---- Fix 3: rebooted receiver resyncs on first contact ----

static void test_receiver_reboot_baselines_mid_stream() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  std::vector<std::vector<uint8_t>> got;
  s.onDelivered([](void* c, const uint8_t* d, size_t n) {
    static_cast<std::vector<std::vector<uint8_t>>*>(c)->emplace_back(d, d + n);
  }, &got);
  static uint8_t f[500];
  for (size_t i = 0; i < 500; ++i) f[i] = (uint8_t)(i ^ 0x5C);
  // Sender mid-stream at seq 40000, receiver just booted (rcvCum 0, no
  // baseline): the burst must deliver and baseline there, NOT overflow.
  // The wire frame carries the trailer: 502 bytes -> 244 + 244 + 14.
  static uint8_t wf[502];
  const size_t wl = l3Wire(f, 500, wf);
  uint8_t wire[300]; size_t w;
  w = mkFrag(40000, 0, 3, wf, 244, wire, sizeof(wire));
  s.onPdu(wire, w, 0);
  w = mkFrag(40000, 1, 3, wf + 244, 244, wire, sizeof(wire));
  s.onPdu(wire, w, 3);
  w = mkFrag(40000, 2, 3, wf + 488, wl - 488, wire, sizeof(wire));
  s.onPdu(wire, w, 6);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(0, s.stats().rxWindowOverflow);  // no overflow
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)got.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, got[0].data(), 500);
  // ACK path works: the completion ACK carries cum = 40000
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().ackSent);
  flr::L2Pdu h; const uint8_t* pl; size_t pn;
  TEST_ASSERT_TRUE(flr::l2Decode(cap.pdus[0].data(), cap.pdus[0].size(),
                                 &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT8(flr::L2_ACK, h.ftype);
  TEST_ASSERT_EQUAL_UINT16(40000, h.seq);
  // post-baseline: the window is now 40001..40008 and enforcement is on
  uint8_t p[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  w = mkFragFramed(40001, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 10);
  TEST_ASSERT_EQUAL_UINT32(2, s.stats().rxDelivered);
}

// ---- Fix 4: SEQ allocation stays inside the ACKed window ----

static void test_tx_parks_beyond_ack_window() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  static uint8_t big[500];                  // 3 fragments each
  static uint8_t small[10];
  TEST_ASSERT_TRUE(s.tx(small, 10, 0));     // seq 1
  for (int i = 0; i < 7; ++i)
    TEST_ASSERT_TRUE(s.tx(big, 500, 0));    // seqs 2..8 (oracle setup)
  b.pump();
  // Frame 2 lost a fragment; frame 3 completed out of order: receiver
  // ACKs cum=1 with seq3's bitmap bit -> seq1 + seq3 retire (2 slots).
  uint8_t ack[8];
  const size_t n = flr::l2EncodeAck(1, 0x40, ack, sizeof(ack));
  s.onPdu(ack, n, 10);
  TEST_ASSERT_TRUE(s.tx(small, 10, 10));    // seq 9 <= cum(1)+8: on air
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, peerDataCount(cap, 9, 0, false));
  // Next allocation would be 10 > cum+8: PARKED, never on air (pre-fix
  // it was sent and overflow-dropped by the receiver after 5 retries).
  TEST_ASSERT_TRUE(s.tx(small, 10, 10));
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(0, peerDataCount(cap, 10, 0, false));
  TEST_ASSERT_EQUAL_UINT32(0, s.stats().txTooBig);
  TEST_ASSERT_EQUAL_UINT32(0, s.stats().txWindowOverflow);
  TEST_ASSERT_EQUAL_UINT32(10, s.stats().txFrames);  // parked counts
  // Window advances (cum=8): the parked frame promotes on tick.
  const size_t n2 = flr::l2EncodeAck(8, 0, ack, sizeof(ack));
  s.onPdu(ack, n2, 20);
  s.tick(25);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, peerDataCount(cap, 10, 0, false));
}

// ---- Fix 5: ACK triggers ----

// (a) ACK whenever ANY in-window slot completes, not only on cum advance
static void test_ack_on_out_of_order_completion() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  uint8_t p[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  uint8_t wire[16]; size_t w;
  w = mkFragFramed(1, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 0);                      // cum 0 -> 1: ACK 1
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().ackSent);
  w = mkFragFramed(3, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 5);                      // complete but blocked by 2
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(2, s.stats().ackSent);   // 5.2: completion ACK
  flr::L2Pdu h; const uint8_t* pl; size_t pn;
  TEST_ASSERT_TRUE(flr::l2Decode(cap.pdus[1].data(), cap.pdus[1].size(),
                                 &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT8(flr::L2_ACK, h.ftype);
  TEST_ASSERT_EQUAL_UINT16(1, h.seq);               // cum unchanged
  TEST_ASSERT_EQUAL_UINT8(0x40, (uint8_t)((h.fragIdx << 4) | h.fragCnt));
  TEST_ASSERT_EQUAL_UINT32(0, s.stats().nakSent);   // no NAK rides along
  w = mkFragFramed(2, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 10);                     // cum 1 -> 3 (2 and 3 deliver)
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(3, s.stats().ackSent);
  TEST_ASSERT_TRUE(flr::l2Decode(cap.pdus[2].data(), cap.pdus[2].size(),
                                 &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT16(3, h.seq);
  TEST_ASSERT_EQUAL_UINT32(3, s.stats().rxDelivered);
}

// (b) tick-side deliveries / GC-advance also produce the ACK
static void test_ack_on_tick_gc_advance() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  uint8_t p[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  uint8_t wire[16]; size_t w;
  w = mkFragFramed(1, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 0);                      // cum 0 -> 1: ACK 1
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().ackSent);
  w = mkFragFramed(3, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 10);  // complete witness behind the ABSENT seq 2
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(2, s.stats().ackSent);
  // tick past T_slot_gc: seq 2 is skipped (GC-advance), the kept
  // complete seq 3 delivers, and ArqSession emits the ACK for the
  // tick-side advance (cum 1 -> 3).
  s.tick(5000 + 50);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(3, s.stats().ackSent);
  flr::L2Pdu h; const uint8_t* pl; size_t pn;
  TEST_ASSERT_TRUE(flr::l2Decode(cap.pdus[2].data(), cap.pdus[2].size(),
                                 &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT8(flr::L2_ACK, h.ftype);
  TEST_ASSERT_EQUAL_UINT16(3, h.seq);
  TEST_ASSERT_EQUAL_UINT32(2, s.stats().rxDelivered);
}

// ---- M4: parametrized fragment MTU (spec decision 8) ----

// Non-retry DATA-FRAG wire PDUs for `seq` seen by the receiver, plus the
// largest wire PDU length (the MTU evidence).
static size_t dataFragsSeen(const std::vector<std::vector<uint8_t>>& rx,
                            uint16_t seq, size_t* maxLen) {
  size_t hits = 0;
  *maxLen = 0;
  for (auto& p : rx) {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (flr::l2Decode(p.data(), p.size(), &h, &pl, &pn) &&
        h.ftype == flr::L2_DATA_FRAG && h.seq == seq &&
        (h.flags & flr::L2_FLAG_RETRY) == 0) {
      ++hits;
      if (p.size() > *maxLen) *maxLen = p.size();
    }
  }
  return hits;
}

static void mtu_123_five_frags() {
  TwoNode n;
  n.init(0, 121);
  static uint8_t f[flr::L3_MAX];
  for (size_t i = 0; i < flr::L3_MAX; ++i) f[i] = (uint8_t)(i * 3 + 1);
  TEST_ASSERT_TRUE(n.sa.tx(f, flr::L3_MAX, 0));  // 514 wire @ 121 -> 5 frags
  n.run(0, 200);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), flr::L3_MAX);
  size_t maxLen = 0;
  TEST_ASSERT_EQUAL_UINT32(5,
      (uint32_t)dataFragsSeen(n.sbRx, 1, &maxLen));
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(127, (uint32_t)maxLen);  // wire cap
}

static void mtu_default_unchanged() {
  TwoNode n;
  n.init();
  static uint8_t f[flr::L3_MAX];
  TEST_ASSERT_TRUE(n.sa.tx(f, flr::L3_MAX, 0));  // default 244 -> 3 frags
  n.run(0, 200);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  size_t maxLen = 0;
  TEST_ASSERT_EQUAL_UINT32(3,
      (uint32_t)dataFragsSeen(n.sbRx, 1, &maxLen));
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(250, (uint32_t)maxLen);
}

// Transport whose send() always refuses — the FIFO-saturation analogue:
// sendFragment_ ignores the return BY DESIGN (arq_session.cpp:65; spec
// decision 7) and the section-5 ladder owns recovery.
struct RefusingTransport : MockTransport {
  uint32_t refusals = 0;
  bool send(const uint8_t* /*d*/, size_t /*n*/) override {
    ++refusals;
    return false;
  }
};

static void tx_send_refused_ladder_recovers() {
  RefusingTransport a; MockTransport b; RadioCapture cap; flr::ArqSession s;
  a.wire(&b); b.wire(&a);
  b.onFrame(radioCb, &cap);
  s.begin(&a, 0);
  uint8_t f[4] = {7, 7, 7, 7};
  TEST_ASSERT_TRUE(s.tx(f, 4, 0));            // accepted despite refusal
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().txFrames);
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().txFrags);  // counted as sent (design)
  uint32_t t = 60;                             // ladder 60,120,240,480,500
  uint32_t step = 60;
  for (int r = 0; r < 5; ++r) {
    t += step;
    step = (step * 2 > 500) ? 500 : step * 2;
    s.tick(t);
    b.pump();
    TEST_ASSERT_EQUAL_UINT32((uint32_t)(r + 1), s.stats().txRetries);
  }
  s.tick(t + 1000);                            // retries exhausted: DROPPED
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().txDropped);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(6, a.refusals);  // 1 + 5 ladder sends
}

// ---- Sender pacing pin (protocol.md 5.1, P-24) ----
// The pacing rules key off the transport's limits. With the defaults
// (8 frames in flight, 0 ms peer turnaround) not one PDU may move:
// every send() either side made in one lossy run, in call order, is the
// string below, recorded before the pacing change existed.

// MockTransport that notes each send() as one token: aD1.0 = A sent
// fragment 0 of seq 1 (suffix r = RETRY), bK2/40 = B ACKed cum 2 with
// bitmap 0x40, aN2.1; = A NAKed fragment 0 of seq 2.
struct TapTransport : MockTransport {
  char side = 'a';
  std::string* log = nullptr;
  bool send(const uint8_t* d, size_t n) override {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (log == nullptr || !flr::l2Decode(d, n, &h, &pl, &pn))
      return MockTransport::send(d, n);
    char tok[40];
    int k = 0;
    if (h.ftype == flr::L2_DATA_FRAG) {
      k = snprintf(tok, sizeof(tok), "%cD%u.%u%s", side, (unsigned)h.seq,
                   (unsigned)h.fragIdx,
                   (h.flags & flr::L2_FLAG_RETRY) ? "r" : "");
    } else if (h.ftype == flr::L2_ACK) {
      k = snprintf(tok, sizeof(tok), "%cK%u/%X", side, (unsigned)h.seq,
                   (unsigned)((h.fragIdx << 4) | h.fragCnt));
    } else {
      k = snprintf(tok, sizeof(tok), "%cN", side);
      for (size_t e = 0; e + 3 <= pn; ++e)
        k += snprintf(tok + k, sizeof(tok) - (size_t)k, "%u.%X;",
                      (unsigned)((pl[e] << 8) | pl[e + 1]),
                      (unsigned)pl[e + 2]);
    }
    *log += std::string(tok, (size_t)k);
    *log += ' ';
    return MockTransport::send(d, n);
  }
};

static const char kDefaultSendSequence[] =
    "aD1.0 aD2.0 aD2.1 aD3.0 aD3.1 aD3.2 aD4.0 aD4.1 aD5.0 aD6.0 "
    "aD6.1 aD6.2 aD7.0 aD8.0 bK1/0 bK2/0 bN3.2; bK2/40 bK2/60 aD3.1r "
    "aD9.0 aD9.1 aD10.0 bK2/62 bK2/63 bN3.2; aD3.1r bK5/18 aD6.0r "
    "aD6.1r aD6.2r aD7.0r aD8.0r bN6.1; bN6.1; bK5/58 bK5/78 aD6.0r "
    "bN6.1; aD6.0r bK10/0 ";

static void test_default_limits_send_sequence_unchanged() {
  std::string log;
  TapTransport a, b;
  a.log = &log; b.side = 'b'; b.log = &log;
  flr::ArqSession sa, sb;
  struct Link { flr::ArqSession* sa; flr::ArqSession* sb; uint32_t t; }
      link{&sa, &sb, 0};
  std::vector<std::vector<uint8_t>> delivered;
  a.wire(&b); b.wire(&a);
  sa.begin(&a, 0); sb.begin(&b, 0);
  sb.onDelivered([](void* c, const uint8_t* d, size_t n) {
    static_cast<std::vector<std::vector<uint8_t>>*>(c)->emplace_back(d, d + n);
  }, &delivered);
  a.onFrame([](void* c, const uint8_t* d, size_t n, int16_t) {
    auto* L = static_cast<Link*>(c); L->sa->onPdu(d, n, L->t);
  }, &link);
  b.onFrame([](void* c, const uint8_t* d, size_t n, int16_t) {
    auto* L = static_cast<Link*>(c); L->sb->onPdu(d, n, L->t);
  }, &link);
  a.setDropEvery(5);   // loss both ways: retries, NAKs, lost ACKs. The
  b.setDropEvery(11);  // 13-fragment burst also overflows the mock's 8-frame
                       // RX ring.
  // Ten frames back-to-back: 8 in the window, 2 parked in the backlog.
  static uint8_t f[flr::L3_MAX];
  static const size_t lens[10] = {10, 300, 500, 247, 20, 512, 100, 5, 250, 123};
  for (size_t k = 0; k < 10; ++k) {
    f[0] = (uint8_t)k;
    TEST_ASSERT_TRUE(sa.tx(f, lens[k], 0));
  }
  for (uint32_t t = 0; t < 3000; t += 5) {
    link.t = t; sa.tick(t); sb.tick(t); a.pump(); b.pump();
  }
  TEST_ASSERT_EQUAL_UINT32(10, (uint32_t)delivered.size());
  TEST_ASSERT_EQUAL_UINT32(0, sa.stats().txDropped);
  TEST_ASSERT_EQUAL_STRING(kDefaultSendSequence, log.c_str());
}

// ---- Sender-reset resync (protocol.md section 5.4; P-19b, P-31, P-32) ----

// Craft one DATA-FRAG wire PDU with the RETRY flag set.
static size_t mkFragRetry(uint16_t seq, uint8_t idx, uint8_t cnt,
                          const uint8_t* d, size_t n, uint8_t* wire,
                          size_t cap) {
  flr::L2Pdu h{};
  h.ftype = flr::L2_DATA_FRAG;
  h.flags = flr::L2_FLAG_RETRY;
  h.seq = seq;
  h.fragIdx = idx;
  h.fragCnt = cnt;
  return flr::l2Encode(h, d, n, wire, cap);
}

// TwoNode's own A-side feed, restorable after a silent ring drain.
static void twoNodeFeedA(void* c, const uint8_t* d, size_t n, int16_t) {
  auto* N = static_cast<TwoNode*>(c);
  N->saRx.emplace_back(d, d + n);
  N->sa.onPdu(d, n, N->curT);
}

// Last non-RETRY first-fragment SEQ the peer received (the freshest
// original transmission; 0 if none).
static uint16_t lastFirstFragSeq(const std::vector<std::vector<uint8_t>>& rx) {
  uint16_t seq = 0;
  for (auto& p : rx) {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (flr::l2Decode(p.data(), p.size(), &h, &pl, &pn) &&
        h.ftype == flr::L2_DATA_FRAG && h.fragIdx == 0 &&
        (h.flags & flr::L2_FLAG_RETRY) == 0)
      seq = h.seq;
  }
  return seq;
}

// Every non-RETRY first-fragment SEQ the peer received, in order.
static std::vector<uint16_t> firstFragSeqs(
    const std::vector<std::vector<uint8_t>>& rx) {
  std::vector<uint16_t> out;
  for (auto& p : rx) {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (flr::l2Decode(p.data(), p.size(), &h, &pl, &pn) &&
        h.ftype == flr::L2_DATA_FRAG && h.fragIdx == 0 &&
        (h.flags & flr::L2_FLAG_RETRY) == 0)
      out.push_back(h.seq);
  }
  return out;
}

// True when the sender received an ACK with cumulative value `cum`.
static bool sawAckCum(const std::vector<std::vector<uint8_t>>& rx,
                      uint16_t cum) {
  for (auto& p : rx) {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (flr::l2Decode(p.data(), p.size(), &h, &pl, &pn) &&
        h.ftype == flr::L2_ACK && h.seq == cum)
      return true;
  }
  return false;
}

// Bitmap of the last ACK the session emitted (0xFF = no ACK at all).
static uint8_t lastAckBitmap(const RadioCapture& cap) {
  for (size_t i = cap.pdus.size(); i-- > 0;) {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (flr::l2Decode(cap.pdus[i].data(), cap.pdus[i].size(),
                      &h, &pl, &pn) && h.ftype == flr::L2_ACK)
      return (uint8_t)((h.fragIdx << 4) | h.fragCnt);
  }
  return 0xFF;
}

// Baseline the receiver's rcvCum at `cum` with one crafted single-
// fragment frame (the first completion baselines wherever it lands).
// The crafted frame carries the trailer, like any sender's.
static void plantCum(TwoNode& n, uint16_t cum) {
  const uint8_t p[4] = {1, 2, 3, 4};
  uint8_t wire[16];
  const size_t w = mkFragFramed(cum, p, 4, wire, sizeof(wire));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));
  n.step(0);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
}

// 1 (P-19b). A sender that reboots ALONE resyncs from its peer's next
// ACK: 20 frames total, 12 before the reset and 8 after (3 at once,
// then 5 singles) — all delivered byte-exact and in order, nothing
// dropped, nothing refused.
static void test_sender_reset_alone_resyncs() {
  TwoNode n;
  n.init();
  static uint8_t f[20];
  for (int i = 0; i < 20; ++i) f[i] = (uint8_t)(i * 3 + 1);
  for (int i = 0; i < 12; ++i) {              // healthy stream: cum 12
    f[0] = (uint8_t)i;
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.run(n.curT, n.curT + 40);
  }
  TEST_ASSERT_EQUAL_UINT32(12, (uint32_t)n.delivered.size());
  n.sa.begin(&n.ta, n.curT);                  // the sender reboots alone
  for (int i = 0; i < 3; ++i) {               // 3 at once
    f[0] = (uint8_t)(100 + i);
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
  }
  n.run(n.curT, n.curT + 400);                // the resync happens here
  for (int i = 3; i < 8; ++i) {               // then 5 singles
    f[0] = (uint8_t)(100 + i);
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.run(n.curT, n.curT + 40);
  }
  TEST_ASSERT_EQUAL_UINT32(20, (uint32_t)n.delivered.size());
  for (int i = 0; i < 8; ++i) {
    f[0] = (uint8_t)(100 + i);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[12 + i].data(), 20);
  }
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txWindowOverflow);
}

// 2 (P-19b). The resync works wherever the peer's cum sits: stale band
// (20000, 40000) and overflow band (65528). One single-fragment frame
// per band; it is re-keyed to cum+1 and delivered byte-exact.
static void test_sender_reset_stale_and_overflow_bands() {
  static const uint16_t cums[3] = {20000, 40000, 65528};
  static const uint16_t rekeyed[3] = {20001, 40001, 65529};
  static uint8_t f[20];
  for (int i = 1; i < 20; ++i) f[i] = (uint8_t)(i * 5);
  for (int k = 0; k < 3; ++k) {
    TwoNode n;
    n.init();
    plantCum(n, cums[k]);
    n.sa.begin(&n.ta, n.curT);                // reboot alone: SEQ restarts
    f[0] = (uint8_t)(0x40 + k);
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.run(n.curT, n.curT + 600);
    TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.delivered.size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[1].data(), 20);
    TEST_ASSERT_EQUAL_UINT16(rekeyed[k], lastFirstFragSeq(n.sbRx));
    TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  }
}

// 3 (P-19b). Wrap band: with the peer's cum at 65530 / 65534 the fresh
// SEQs sit inside the receiver's window; the foreign ACK keeps them (no
// re-key) and the frame delivers once, after the 5 s GC-advance.
// Extended (wrap-band tail): more fresh frames than the window has room
// below the wrap — the frames beyond the receiver's window edge must
// NOT climb the ladder (their OVERFLOW+RETRY would wipe the completed
// slots, freeze the cum and park everything); they wait for the cum to
// advance instead and deliver.
static void test_sender_reset_below_wrap() {
  static const uint16_t cums[2] = {65530, 65534};
  static uint8_t f[20];
  for (int i = 1; i < 20; ++i) f[i] = (uint8_t)(i * 7);
  for (int k = 0; k < 2; ++k) {
    TwoNode n;
    n.init();
    plantCum(n, cums[k]);
    n.sa.begin(&n.ta, n.curT);
    f[0] = (uint8_t)(0x60 + k);
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.run(n.curT, n.curT + 100);              // ACK retires, SEQs kept
    TEST_ASSERT_EQUAL_UINT16(1, lastFirstFragSeq(n.sbRx));
    n.run(n.curT, n.curT + 6000);             // GC-advance delivers
    TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.delivered.size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[1].data(), 20);
    TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  }
  // cum 65534 with 8 frames: seqs 1..6 fit (window positions cum+3..
  // cum+8), seqs 7..8 wrap far below the peer's cum.
  {
    TwoNode n;
    n.init();
    plantCum(n, 65534);
    n.sa.begin(&n.ta, n.curT);
    for (int i = 1; i < 20; ++i) f[i] = (uint8_t)(i * 7);
    for (int i = 0; i < 8; ++i) {
      f[0] = (uint8_t)(140 + i);
      TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    }
    n.run(n.curT, n.curT + 6500);             // tail waits for the GC
    TEST_ASSERT_EQUAL_UINT32(9, (uint32_t)n.delivered.size());
    for (int i = 0; i < 8; ++i) {
      f[0] = (uint8_t)(140 + i);
      TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[1 + i].data(), 20);
    }
    TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
    f[0] = 149;                               // nothing parked for good
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.run(n.curT, n.curT + 40);
    TEST_ASSERT_EQUAL_UINT32(10, (uint32_t)n.delivered.size());
  }
  // cum 65530 with 3 frames: seqs 1..2 fit, seq 3 wraps below the cum.
  {
    TwoNode n;
    n.init();
    plantCum(n, 65530);
    n.sa.begin(&n.ta, n.curT);
    for (int i = 1; i < 20; ++i) f[i] = (uint8_t)(i * 7);
    for (int i = 0; i < 3; ++i) {
      f[0] = (uint8_t)(150 + i);
      TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    }
    n.run(n.curT, n.curT + 6500);
    TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)n.delivered.size());
    for (int i = 0; i < 3; ++i) {
      f[0] = (uint8_t)(150 + i);
      TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[1 + i].data(), 20);
    }
    TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
    f[0] = 159;
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.run(n.curT, n.curT + 40);
    TEST_ASSERT_EQUAL_UINT32(5, (uint32_t)n.delivered.size());
  }
}

// 4 (P-31 residual). Peer cum 8 == W with 8 frames queued at the reset:
// no wedge and nothing dropped, but the frames the ACK's cum covers are
// retired as delivered without being delivered — the documented loss.
static void test_sender_reset_cum_lte_window() {
  TwoNode n;
  n.init();
  plantCum(n, 8);
  n.sa.begin(&n.ta, n.curT);
  static uint8_t f[20];
  for (int i = 1; i < 20; ++i) f[i] = (uint8_t)(i * 3 + 1);
  for (int i = 0; i < 8; ++i) {
    f[0] = (uint8_t)(200 + i);
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
  }
  n.run(n.curT, n.curT + 300);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);       // no ladder burn
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size()); // loss pinned
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(8, n.sb.stats().rxStale);
  for (int i = 0; i < 8; ++i) {               // no wedge: the next 8 flow
    f[0] = (uint8_t)(220 + i);
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
  }
  n.run(n.curT, n.curT + 400);
  TEST_ASSERT_EQUAL_UINT32(9, (uint32_t)n.delivered.size());
  for (int i = 0; i < 8; ++i) {
    f[0] = (uint8_t)(220 + i);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[1 + i].data(), 20);
  }
}

// 5. Pin: a normal session never re-keys — 20 paced frames keep
// consecutive SEQs 1..20 and nothing drops.
static void test_full_ack_does_not_rekey() {
  TwoNode n;
  n.init();
  static uint8_t f[20];
  for (int i = 0; i < 20; ++i) f[i] = (uint8_t)(i * 11 + 2);
  for (int i = 0; i < 20; ++i) {
    f[0] = (uint8_t)i;
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.run(n.curT, n.curT + 40);
  }
  TEST_ASSERT_EQUAL_UINT32(20, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  const std::vector<uint16_t> seqs = firstFragSeqs(n.sbRx);
  TEST_ASSERT_EQUAL_UINT32(20, (uint32_t)seqs.size());
  for (size_t i = 0; i < seqs.size(); ++i)
    TEST_ASSERT_EQUAL_UINT16((uint16_t)(i + 1), seqs[i]);
}

// 6 (P-32). Receiver ACK discipline for the resync: a non-RETRY stale
// stays silent; a stale RETRY inside W is re-ACKed with the slots left
// alone; a stale or overflow RETRY from W behind on is ACKed with an
// empty bitmap and every slot freed. The counters still count.
static void test_stale_and_overflow_retry_are_reacked() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  const uint8_t p[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  uint8_t wire[16]; size_t w;
  w = mkFragFramed(100, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 0);                        // cum -> 100 (trailer ok)
  w = mkFrag(101, 0, 2, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 1);                        // partial slot 101
  w = mkFragFramed(102, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 2);                        // complete, blocked slot 102
  b.pump();
  const uint32_t acks0 = s.stats().ackSent;
  const uint32_t naks0 = s.stats().nakSent;
  // Non-RETRY stale: silent (P-07), slots untouched.
  w = mkFrag(99, 0, 1, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 10);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(acks0, s.stats().ackSent);
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().rxStale);
  // Stale RETRY within W (rcvCum - 99 = 1): re-ACK, slots intact.
  w = mkFragRetry(99, 0, 1, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 20);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(acks0 + 1, s.stats().ackSent);
  TEST_ASSERT_NOT_EQUAL(0, lastAckBitmap(cap));  // 101/102 still reported
  TEST_ASSERT_EQUAL_UINT32(2, s.stats().rxStale);
  // Overflow RETRY: ACK (never the empty NAK), slots wiped.
  w = mkFragRetry(200, 0, 1, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 30);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(naks0, s.stats().nakSent);
  TEST_ASSERT_EQUAL_UINT32(acks0 + 2, s.stats().ackSent);
  TEST_ASSERT_EQUAL_UINT8(0, lastAckBitmap(cap));  // all slots freed
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().rxWindowOverflow);
  // Stale RETRY from W behind: same wipe + ACK.
  w = mkFragRetry(50, 0, 1, p, 8, wire, sizeof(wire));
  s.onPdu(wire, w, 40);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(acks0 + 3, s.stats().ackSent);
  TEST_ASSERT_EQUAL_UINT8(0, lastAckBitmap(cap));
  TEST_ASSERT_EQUAL_UINT32(3, s.stats().rxStale);
}

// 7 (P-19b). A reset into a dirty window: half of a frame at cum+1 (in
// the shape of the first new frame) and a complete one at cum+2 are
// planted; the slot wipe makes both new frames arrive byte-exact,
// nothing merged.
static void test_reset_into_dirty_window() {
  TwoNode n;
  n.init();
  const uint8_t dirty[4] = {0xA1, 0xA2, 0xA3, 0xA4};
  uint8_t wire[16]; size_t w;
  w = mkFragFramed(10, dirty, 4, wire, sizeof(wire));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));       // baseline: cum -> 10
  n.step(0);
  w = mkFrag(11, 0, 2, dirty, 4, wire, sizeof(wire));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));       // half of "frame 11"
  n.step(1);
  w = mkFragFramed(12, dirty, 4, wire, sizeof(wire));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));       // complete, blocked (trailer ok)
  n.step(2);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  n.ta.onFrame(nullptr, nullptr);             // the planted frames' ACKs
  n.ta.pump();                                // never reach the sender
  n.ta.onFrame(twoNodeFeedA, &n);
  n.sa.begin(&n.ta, n.curT);                  // the sender reboots alone
  static uint8_t f[20], g[20];
  for (int i = 0; i < 20; ++i) {
    f[i] = (uint8_t)(i * 3 + 5);
    g[i] = (uint8_t)(i * 9 + 7);
  }
  TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
  TEST_ASSERT_TRUE(n.sa.tx(g, 20, n.curT));
  n.run(n.curT, n.curT + 600);
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[1].data(), 20);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(g, n.delivered[2].data(), 20);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
}

// 8 (P-19b). After the re-key, repeated copies of the receiver's
// cumulative ACK are idempotent: nothing drops and the session flows.
static void test_resync_acks_are_idempotent() {
  TwoNode n;
  n.init();
  plantCum(n, 20000);
  n.sa.begin(&n.ta, n.curT);
  static uint8_t f[20];
  for (int i = 1; i < 20; ++i) f[i] = (uint8_t)(i * 3 + 9);
  f[0] = 91;
  TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
  f[0] = 92;
  TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
  n.run(n.curT, n.curT + 400);                // resync + delivery
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)n.delivered.size());
  uint8_t ack[8];
  const size_t an = flr::l2EncodeAck(20002, 0, ack, sizeof(ack));
  n.sa.onPdu(ack, an, n.curT);                // three copies of the same
  n.sa.onPdu(ack, an, n.curT);                // cumulative ACK
  n.sa.onPdu(ack, an, n.curT);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  f[0] = 93;
  TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));   // the session still flows
  n.run(n.curT, n.curT + 40);
  TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)n.delivered.size());
}

// 9 (PIN, the no-wipe band — protocol.md §5.4 residual). Inside W of
// the peer's cum the resync keeps or re-keys SEQs WITHOUT the slot
// wipe (the wipe needs the fragment >= W behind rcv_cum): leftover
// partial slots above the cum share SEQs with the fresh frames and
// MERGE. In protocol v2 the frame trailer catches every such merge:
// the frame is rejected (rx_frame_fail), the ARQ re-fetches the merged
// fragments and the frame then delivers byte-exact, once.
static void test_sender_reset_without_wipe_band() {
  static uint8_t f[500];
  // --- cum 5, 3 frames queued (the first one 3 fragments), a leftover
  // cnt-3 partial at 6: the re-keyed frame 1 lands on the leftover slot,
  // its fragment 0 arrives as a DUP of the old one, the completion
  // merges old bytes and fails the trailer, and the ARQ repairs it.
  {
    TwoNode n;
    n.init();
    plantCum(n, 5);
    const uint8_t dirty[4] = {0xB1, 0xB2, 0xB3, 0xB4};
    uint8_t wire[16];
    const size_t w = mkFrag(6, 0, 3, dirty, 4, wire, sizeof(wire));
    TEST_ASSERT_TRUE(n.ta.send(wire, w));     // leftover partial slot 6
    n.step(1);
    n.ta.onFrame(nullptr, nullptr);           // its ACKs never reach the
    n.ta.pump();                              // pre-reboot sender
    n.ta.onFrame(twoNodeFeedA, &n);
    n.sa.begin(&n.ta, n.curT);
    for (size_t i = 0; i < 500; ++i) f[i] = (uint8_t)(i * 3 + 1);
    f[0] = 71;
    TEST_ASSERT_TRUE(n.sa.tx(f, 500, n.curT));  // 3 fragments
    f[0] = 72;
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    f[0] = 73;
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.run(n.curT, n.curT + 400);
    TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)n.delivered.size());
    TEST_ASSERT_EQUAL_UINT32(500, (uint32_t)n.delivered[1].size());
    f[0] = 71;
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[1].data(), 500);  // repaired
    f[0] = 72;
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[2].data(), 20);
    f[0] = 73;
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[3].data(), 20);
    TEST_ASSERT_EQUAL_UINT32(1, n.sb.stats().rxFrameFail);  // merge caught
    TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
    TEST_ASSERT_EQUAL_UINT32(0, n.sb.stats().metaConflict);
  }
  // --- cum 6, 8 frames queued (frame 7 is 2 fragments), a leftover
  // cnt-2 partial at 7: the ACK cum 6 is NOT foreign (the cum is within
  // the allocation), so frames 1..6 retire as delivered WITHOUT being
  // delivered (the loss residual); frame 7 merges with the leftover,
  // fails the trailer, and is repaired; frame 8 alone is correct.
  {
    TwoNode n;
    n.init();
    plantCum(n, 6);
    const uint8_t dirty[4] = {0xC1, 0xC2, 0xC3, 0xC4};
    static uint8_t g[300];
    for (size_t i = 0; i < 300; ++i) g[i] = (uint8_t)(i * 7 + 5);
    uint8_t wire[16];
    const size_t w = mkFrag(7, 0, 2, dirty, 4, wire, sizeof(wire));
    TEST_ASSERT_TRUE(n.ta.send(wire, w));     // leftover partial slot 7
    n.step(1);
    n.ta.onFrame(nullptr, nullptr);
    n.ta.pump();
    n.ta.onFrame(twoNodeFeedA, &n);
    n.sa.begin(&n.ta, n.curT);
    for (int i = 1; i < 20; ++i) f[i] = (uint8_t)(i * 7 + 3);
    for (int i = 0; i < 8; ++i) {
      if (i == 6) {
        TEST_ASSERT_TRUE(n.sa.tx(g, 300, n.curT));  // frame 7: 2 fragments
      } else {
        f[0] = (uint8_t)(80 + i);
        TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
      }
    }
    n.run(n.curT, n.curT + 400);
    TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)n.delivered.size());
    TEST_ASSERT_EQUAL_UINT32(300, (uint32_t)n.delivered[1].size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(g, n.delivered[1].data(), 300);  // repaired
    f[0] = 87;
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[2].data(), 20);
    TEST_ASSERT_EQUAL_UINT32(1, n.sb.stats().rxFrameFail);  // merge caught
    TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
    TEST_ASSERT_EQUAL_UINT32(0, n.sb.stats().metaConflict);
  }
}

// 10 (FIX). A frame that was STARTED before a re-key had its fragments
// counted by startFrame_; re-starting it after the re-key must not
// count them a second time (9 fragments reported 18 pre-fix).
static void test_rekey_tx_frags_counted_once() {
  TwoNode n;
  n.init();
  plantCum(n, 20000);
  n.sa.begin(&n.ta, n.curT);
  static uint8_t f[300];
  for (size_t i = 0; i < 300; ++i) f[i] = (uint8_t)(i * 3 + 1);
  TEST_ASSERT_TRUE(n.sa.tx(f, 300, n.curT));  // seq 1: 2 fragments, started
  TEST_ASSERT_EQUAL_UINT32(2, n.sa.stats().txFrags);
  n.run(n.curT, n.curT + 400);                // resync re-keys and re-starts
  TEST_ASSERT_EQUAL_UINT32(2, n.sa.stats().txFrags);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[1].data(), 300);
}

// 11 (PIN). ACKs that arrive before the session's first allocation are
// ignored: they must not set lastCum_ (which would disarm the resync
// and retire the fresh SEQs as delivered). Two leftover ACK(20) first,
// then 8 frames — all delivered.
static void test_ack_before_first_allocation_is_ignored() {
  TwoNode n;
  n.init();
  plantCum(n, 20);
  uint8_t ack[8];
  const size_t an = flr::l2EncodeAck(20, 0, ack, sizeof(ack));
  n.sa.onPdu(ack, an, 1);                     // leftover ACK(20) ...
  n.sa.onPdu(ack, an, 2);                     // ... twice, no tx() yet
  static uint8_t f[20];
  for (int i = 1; i < 20; ++i) f[i] = (uint8_t)(i * 5 + 1);
  for (int i = 0; i < 8; ++i) {
    f[0] = (uint8_t)(60 + i);
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.run(n.curT, n.curT + 40);
  }
  TEST_ASSERT_EQUAL_UINT32(9, (uint32_t)n.delivered.size());
  for (int i = 0; i < 8; ++i) {
    f[0] = (uint8_t)(60 + i);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[1 + i].data(), 20);
  }
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
}

// 12. Both ends reset: the receiver baselines on first contact again
// and the fresh numbering flows (3 frames delivered).
static void test_both_reset() {
  TwoNode n;
  n.init();
  static uint8_t f[20];
  for (int i = 0; i < 20; ++i) f[i] = (uint8_t)(i * 5 + 1);
  for (int i = 0; i < 4; ++i) {
    f[0] = (uint8_t)i;
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.run(n.curT, n.curT + 40);
  }
  TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)n.delivered.size());
  n.sa.begin(&n.ta, n.curT);
  n.sb.begin(&n.tb, n.curT);                  // both sides reboot
  for (int i = 0; i < 3; ++i) {
    f[0] = (uint8_t)(30 + i);
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.run(n.curT, n.curT + 40);
  }
  TEST_ASSERT_EQUAL_UINT32(7, (uint32_t)n.delivered.size());
  for (int i = 0; i < 3; ++i) {
    f[0] = (uint8_t)(30 + i);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[4 + i].data(), 20);
  }
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
}

// 13. A lost FINAL cumulative ACK must not drop a delivered frame: the
// retransmission is stale at the receiver, and the re-ACK it triggers
// retires the frame instead of burning the ladder to DROPPED (P-32).
// The recovery is bounded: one retry per fragment, and for a
// 3-fragment frame exactly 3 RETRY fragments and 3 re-ACKs.
static int retryFragCount(const std::vector<std::vector<uint8_t>>& rx,
                          uint16_t seq) {
  int hits = 0;
  for (auto& p : rx) {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (flr::l2Decode(p.data(), p.size(), &h, &pl, &pn) &&
        h.ftype == flr::L2_DATA_FRAG && h.seq == seq &&
        (h.flags & flr::L2_FLAG_RETRY) != 0)
      ++hits;
  }
  return hits;
}

static int ackCumCount(const std::vector<std::vector<uint8_t>>& rx,
                       uint16_t cum) {
  int hits = 0;
  for (auto& p : rx) {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (flr::l2Decode(p.data(), p.size(), &h, &pl, &pn) &&
        h.ftype == flr::L2_ACK && h.seq == cum)
      ++hits;
  }
  return hits;
}

static void test_lost_final_ack_does_not_drop_the_frame() {
  TwoNode n;
  n.init();
  static uint8_t f[20];
  for (int i = 0; i < 20; ++i) f[i] = (uint8_t)(i * 3 + 1);
  for (int i = 0; i < 3; ++i) {
    f[0] = (uint8_t)(30 + i);
    TEST_ASSERT_TRUE(n.sa.tx(f, 20, n.curT));
    n.step(n.curT + 1);             // the frame reaches B and delivers
    TEST_ASSERT_EQUAL_UINT32(i + 1, (uint32_t)n.delivered.size());
    n.ta.onFrame(nullptr, nullptr); // its final ACK is lost: drained,
    n.ta.pump();                    // never reaches A
    n.ta.onFrame(twoNodeFeedA, &n);
    n.run(n.curT, n.curT + 2000);   // ladder retries; the re-ACK saves it
    TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
    TEST_ASSERT_TRUE(sawAckCum(n.saRx, (uint16_t)(i + 1)));
  }
  // Upper bound: the recovery cost exactly one retry per frame.
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(3, n.sa.stats().txRetries);
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT32(3, n.sb.stats().rxDelivered);  // each once
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(3, n.sa.stats().txRetries);
  // A 3-fragment frame whose final ACK is lost: all three fragments go
  // out once as RETRY, three re-ACKs come back, nothing drops.
  static uint8_t g[500];
  for (size_t i = 0; i < 500; ++i) g[i] = (uint8_t)(i ^ 0x5B);
  TEST_ASSERT_TRUE(n.sa.tx(g, 500, n.curT));    // seq 4: 3 fragments
  n.step(n.curT + 1);
  TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)n.delivered.size());
  n.ta.onFrame(nullptr, nullptr);               // the final ACK is lost
  n.ta.pump();
  n.ta.onFrame(twoNodeFeedA, &n);
  n.run(n.curT, n.curT + 2000);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(g, n.delivered[3].data(), 500);
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)retryFragCount(n.sbRx, 4));
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)ackCumCount(n.saRx, 4));
  TEST_ASSERT_EQUAL_UINT32(6, n.sa.stats().txRetries);  // 3 + 3, bounded
}

// ---- Protocol v2: CRC checks (P-34, P-36, P-37) ----

// Transport that flips one bit in the first payload byte of its first
// PDU: air corruption that still reaches the receiver.
struct CorruptFirstPdu : MockTransport {
  bool armed = true;
  bool send(const uint8_t* d, size_t n) override {
    if (armed && n > flr::L2_PDU_OVERHEAD) {
      armed = false;
      uint8_t copy[300];
      memcpy(copy, d, n);
      copy[4] ^= 0x01;
      return MockTransport::send(copy, n);
    }
    return MockTransport::send(d, n);
  }
};

// P-34. A corrupted fragment is dropped at decode (rx_crc_fail), the
// gap NAK brings it back, and the frame delivers exactly once with
// nothing dropped.
static void test_corrupt_fragment_lost_then_recovered() {
  CorruptFirstPdu ta, tb;
  flr::ArqSession sa, sb;
  std::vector<std::vector<uint8_t>> delivered;
  uint32_t curT = 0;
  ta.wire(&tb); tb.wire(&ta);
  sa.begin(&ta, 0); sb.begin(&tb, 0);
  sb.onDelivered([](void* c, const uint8_t* d, size_t n) {
    static_cast<std::vector<std::vector<uint8_t>>*>(c)->emplace_back(d,
                                                                     d + n);
  }, &delivered);
  ta.onFrame([](void* c, const uint8_t* d, size_t n, int16_t) {
    static_cast<flr::ArqSession*>(c)->onPdu(d, n, 0);
  }, &sa);
  tb.onFrame([](void* c, const uint8_t* d, size_t n, int16_t) {
    static_cast<flr::ArqSession*>(c)->onPdu(d, n, 0);
  }, &sb);
  static uint8_t f[300];
  for (size_t i = 0; i < 300; ++i) f[i] = (uint8_t)(i * 11);
  TEST_ASSERT_TRUE(sa.tx(f, 300, 0));   // seq 1: frag 0 corrupted on air
  for (uint32_t t = 0; t < 300; t += 5) {
    sa.tick(t); sb.tick(t);
    ta.pump(); tb.pump();
  }
  TEST_ASSERT_EQUAL_UINT32(1, sb.stats().rxCrcFail);   // counted, once
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, delivered[0].data(), 300);
  TEST_ASSERT_EQUAL_UINT32(0, sa.stats().txDropped);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, sa.stats().txRetries);
}

// P-34. A PDU whose header is corrupted touches NOTHING: it is dropped
// at decode (rx_crc_fail) before stale/overflow classification, and no
// ACK goes out for it.
static void test_corrupt_header_touches_nothing() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  const uint8_t p[4] = {1, 2, 3, 4};
  uint8_t wire[16];
  size_t w = mkFragFramed(1, p, 4, wire, sizeof(wire));
  s.onPdu(wire, w, 0);                        // baseline: cum -> 1
  b.pump();
  const uint32_t stale0 = s.stats().rxStale;
  const uint32_t overflow0 = s.stats().rxWindowOverflow;
  const uint32_t acks0 = s.stats().ackSent;
  // A RETRY-marked stale fragment with its SEQ field corrupted.
  flr::L2Pdu h{};
  h.ftype = flr::L2_DATA_FRAG; h.flags = flr::L2_FLAG_RETRY;
  h.seq = 1; h.fragIdx = 0; h.fragCnt = 1;
  const uint8_t pl[3] = {1, 2, 3};
  w = flr::l2Encode(h, pl, 3, wire, sizeof(wire));
  wire[1] ^= 0x01;                            // SEQ bit flipped
  s.onPdu(wire, w, 10);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().rxCrcFail);  // decode rejection
  TEST_ASSERT_EQUAL_UINT32(stale0, s.stats().rxStale);
  TEST_ASSERT_EQUAL_UINT32(overflow0, s.stats().rxWindowOverflow);
  TEST_ASSERT_EQUAL_UINT32(acks0, s.stats().ackSent);
  // ... and a VALID stale RETRY still gets its re-ACK afterwards.
  w = mkFragFramed(1, p, 4, wire, sizeof(wire));
  flr::L2Pdu d{}; d.ftype = flr::L2_DATA_FRAG;
  d.flags = flr::L2_FLAG_RETRY; d.seq = 1; d.fragIdx = 0; d.fragCnt = 1;
  w = flr::l2Encode(d, pl, 3, wire, sizeof(wire));  // trailer-less: stale
  s.onPdu(wire, w, 15);
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(stale0 + 1, s.stats().rxStale);
  TEST_ASSERT_EQUAL_UINT32(acks0 + 1, s.stats().ackSent);  // re-ACK (P-32)
}

// P-34. A corrupted cumulative ACK is ignored: the frame is not
// retired, the ladder retransmits it, and the peer delivers it once.
static void test_corrupt_ack_ignored() {
  TwoNode n;
  n.init();
  static uint8_t f[20];
  for (int i = 0; i < 20; ++i) f[i] = (uint8_t)(i * 3 + 1);
  TEST_ASSERT_TRUE(n.sa.tx(f, 20, 0));
  n.step(1);                    // B delivers the frame, ACK queued
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  n.ta.onFrame(nullptr, nullptr);   // the real ACK is "lost" on the way
  n.ta.pump();
  n.ta.onFrame(twoNodeFeedA, &n);
  uint8_t ack[6];
  const size_t an = flr::l2EncodeAck(1, 0, ack, sizeof(ack));
  ack[1] ^= 0x01;               // SEQ byte corrupted: CRC fails
  n.sa.onPdu(ack, an, 2);       // ignored
  n.run(2, 300);                // the ladder repeats; the re-ACK retires
  TEST_ASSERT_EQUAL_UINT32(1, n.sa.stats().txRetries);  // retransmitted
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());  // once
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, n.sb.stats().rxStale); // re-ACKed
}

// P-34. A corrupted NAK is ignored: nothing retransmits.
static void test_corrupt_nak_ignored() {
  TwoNode n;
  n.init();
  static uint8_t f[300];
  for (size_t i = 0; i < 300; ++i) f[i] = (uint8_t)(i * 7 + 5);
  TEST_ASSERT_TRUE(n.sa.tx(f, 300, 0));   // seq 1: 2 fragments
  n.step(1);                              // both land; B ACKs
  n.ta.onFrame(nullptr, nullptr);         // the ACK is lost
  n.ta.pump();
  n.ta.onFrame(twoNodeFeedA, &n);
  const uint16_t seqs[1] = {1};
  const uint8_t masks[1] = {0x02};        // fragment 1 requested
  uint8_t nak[16];
  const size_t nn = flr::l2EncodeNak(seqs, masks, 1, nak, sizeof(nak));
  nak[6] ^= 0x01;                         // first payload byte corrupted
  n.sa.onPdu(nak, nn, 2);                 // ignored
  n.step(3);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);
  n.run(3, 300);                          // real flow: lost ACK -> re-ACK
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
}

// P-36. A frame that completes early (out of order, behind a delivered
// lower frame) with a merged bad fragment: never in the ACK bitmap,
// repaired by the ARQ within 60 ms, counted once.
static void test_frame_fail_out_of_order_recovered() {
  TwoNode n;
  n.init();
  static uint8_t f[300];
  for (size_t i = 0; i < 300; ++i) f[i] = (uint8_t)(i * 5);
  static uint8_t junk[244];
  memset(junk, 0x5A, sizeof(junk));
  uint8_t wire[300]; size_t w;
  // Frame 1 delivers normally: the receiver is post-baseline at cum 1.
  static uint8_t first[20];
  for (int i = 0; i < 20; ++i) first[i] = (uint8_t)(i * 3 + 1);
  TEST_ASSERT_TRUE(n.sa.tx(first, 20, 0));
  n.run(0, 40);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  // Leftover garbage as fragment 0 of seq 2 (cnt 2, full-size shape).
  w = mkFrag(2, 0, 2, junk, 244, wire, sizeof(wire));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));
  n.step(41);
  TEST_ASSERT_TRUE(n.sa.tx(f, 300, n.curT));  // seq 2: 244 + 58 wire
  n.step(42);  // frag 0 DUPs the garbage, frag 1 completes -> CRC_FAIL
  TEST_ASSERT_EQUAL_UINT32(1, n.sb.stats().rxFrameFail);
  // A neighbouring frame completes out of order: the failed slot is in
  // no bitmap (the ACK reports only seq 3, never seq 2).
  const uint8_t p[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  w = mkFragFramed(3, p, 8, wire, sizeof(wire));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));
  n.step(43);
  n.step(44);   // the completion ACK crosses back to A
  // The failed slot never appears as complete: every ACK reports only
  // what IS complete, and seq 2 shows up in none of them.
  bool sawReport = false;
  for (auto& pdu : n.saRx) {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (flr::l2Decode(pdu.data(), pdu.size(), &h, &pl, &pn) &&
        h.ftype == flr::L2_ACK) {
      const uint8_t bm = (uint8_t)((h.fragIdx << 4) | h.fragCnt);
      if (bm == 0) continue;              // dup re-ACKs: nothing complete
      TEST_ASSERT_FALSE(sawReport);       // the first report is seq 3's
      sawReport = true;
      TEST_ASSERT_EQUAL_UINT8(0x40, bm);  // seq 3 only, NEVER seq 2 (0x80)
    }
  }
  TEST_ASSERT_TRUE(sawReport);
  const uint32_t t0 = n.curT;
  n.run(t0, t0 + 60);          // repaired within 60 ms (gap + aged NAK)
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[1].data(), 300);
  TEST_ASSERT_EQUAL_UINT32(1, n.sb.stats().rxFrameFail);  // counted once
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
}

// P-36. A leftover old fragment under a SEQ the new frame reuses: the
// completion merges old bytes with the new ones, fails the trailer
// (rx_frame_fail), and the ARQ repairs it — the frame then delivers
// byte-exact, once.
static void test_frame_fail_merge_residual_repaired() {
  MockTransport a, b; RadioCapture cap; flr::ArqSession s;
  sessionSetup(a, b, cap, s);
  std::vector<std::vector<uint8_t>> got;
  s.onDelivered([](void* c, const uint8_t* d, size_t n) {
    static_cast<std::vector<std::vector<uint8_t>>*>(c)->emplace_back(d,
                                                                     d + n);
  }, &got);
  static uint8_t f[300];
  for (size_t i = 0; i < 300; ++i) f[i] = (uint8_t)(i * 3 + 1);
  static uint8_t wf[302];
  const size_t wl = l3Wire(f, 300, wf);   // frags 244 + 58 at budget 244
  // Leftover: fragment 0 of a cnt-2 slot at seq 1, 4 old bytes.
  const uint8_t old0[4] = {0xB1, 0xB2, 0xB3, 0xB4};
  uint8_t wire[300]; size_t w;
  w = mkFrag(1, 0, 2, old0, 4, wire, sizeof(wire));
  s.onPdu(wire, w, 0);
  // The real frame: fragment 0 DUPs the old bytes, fragment 1 completes.
  w = mkFrag(1, 0, 2, wf, 244, wire, sizeof(wire));
  s.onPdu(wire, w, 5);
  w = mkFrag(1, 1, 2, wf + 244, wl - 244, wire, sizeof(wire));
  s.onPdu(wire, w, 10);
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().rxFrameFail);  // rejected
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)got.size());   // never delivered
  // The cleared slot is an ordinary partial: the gap NAK asks fragment
  // 0 again (the lower indices of the completing index 1).
  b.pump();
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().nakSent);
  // Re-fed fragment 0 (now with the real bytes) and fragment 1 again.
  w = mkFrag(1, 0, 2, wf, 244, wire, sizeof(wire));
  s.onPdu(wire, w, 20);
  w = mkFrag(1, 1, 2, wf + 244, wl - 244, wire, sizeof(wire));
  s.onPdu(wire, w, 25);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)got.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, got[0].data(), 300);  // host sees 300
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().rxFrameFail);    // still exactly one
}

// P-36. A frame whose every completion is re-corrupted (the bench's
// FLR_FAULT_FRAME_CRC_EVERY path, replayed by hand): the sender burns
// its retries, drops the frame, the NAKs stop, and the NEXT frame
// delivers after the receiver's slot GC skips the permanent gap.
static void test_frame_fail_persistent_drops_and_unblocks() {
  TwoNode n;
  n.init();
  static uint8_t f[300];
  for (size_t i = 0; i < 300; ++i) f[i] = (uint8_t)(i * 5 + 3);
  static uint8_t junk[244];
  memset(junk, 0x5A, sizeof(junk));
  static uint8_t junkTail[58];
  memset(junkTail, 0xA5, sizeof(junkTail));
  uint8_t wire[300]; size_t w;
  // Leftover garbage as fragment 0 of seq 1: every completion merges it.
  w = mkFrag(1, 0, 2, junk, 244, wire, sizeof(wire));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));
  n.step(1);
  TEST_ASSERT_TRUE(n.sa.tx(f, 300, n.curT));
  // Re-poison the tail slot once per loop pass (in-band garbage "from
  // the sender"), so every completion fails until the ladder is spent.
  const uint32_t guard = n.curT + 2000;
  while (n.sa.stats().txDropped == 0 && n.curT < guard) {
    n.step(n.curT + 1);
    if (n.sa.stats().txDropped != 0) break;
    w = mkFrag(1, 1, 2, junkTail, 58, wire, sizeof(wire));
    n.sb.onPdu(wire, w, n.curT);
  }
  TEST_ASSERT_EQUAL_UINT32(1, n.sa.stats().txDropped);
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)n.delivered.size());
  // NAKs stop: without new fragments the aged trigger stays latched.
  const uint32_t nakAfterDrop = n.sb.stats().nakSent;
  for (uint32_t t = 0; t < 120; t += 5) n.step(n.curT + 1);
  TEST_ASSERT_EQUAL_UINT32(nakAfterDrop, n.sb.stats().nakSent);
  // The next frame flows, but only after the slot GC skips the gap.
  static uint8_t g[20];
  for (int i = 0; i < 20; ++i) g[i] = (uint8_t)(i * 9 + 1);
  TEST_ASSERT_TRUE(n.sa.tx(g, 20, n.curT));   // seq 2: completes, blocked
  n.run(n.curT, n.curT + 12000);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(g, n.delivered[0].data(), 20);
}

// P-37. The host receives exactly the L3 bytes: the frame trailer never
// reaches the deliver callback, at every length band.
static void test_delivered_has_no_trailer() {
  TwoNode n;
  n.init();
  static const size_t lens[12] = {1, 119, 120, 121, 122, 123, 124,
                                  243, 244, 245, 246, 512};
  static uint8_t f[flr::L3_MAX];
  for (size_t i = 0; i < flr::L3_MAX; ++i) f[i] = (uint8_t)(i * 7 + 5);
  uint32_t t = 0;
  for (size_t k = 0; k < 12; ++k) {
    f[0] = (uint8_t)(40 + k);
    TEST_ASSERT_TRUE(n.sa.tx(f, lens[k], t));
    n.run(t, t + 200);
    t += 200;
    char msg[40];
    snprintf(msg, sizeof(msg), "L3 length %u", (unsigned)lens[k]);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)(k + 1),
                                     (uint32_t)n.delivered.size(), msg);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)lens[k],
        (uint32_t)n.delivered[k].size(), msg);
    TEST_ASSERT_EQUAL_UINT8_ARRAY_MESSAGE(f, n.delivered[k].data(),
        (uint32_t)lens[k], msg);
  }
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_tx_single_frame_on_air);
  RUN_TEST(test_seq_monotonic_skips_zero);
  RUN_TEST(test_window_backlog_overflow);
  RUN_TEST(test_retry_ladder_then_dropped);
  RUN_TEST(test_ack_retires_frames);
  RUN_TEST(test_nak_immediate_retransmit_with_retry_flag);
  RUN_TEST(test_transport_failure_oldest_retry1);
  RUN_TEST(test_nak_retransmit_lost_recovers);
  RUN_TEST(test_covered_ladder_expiry);
  RUN_TEST(test_stale_is_silent);
  RUN_TEST(test_p04_happy_path_end_to_end);
  RUN_TEST(test_p08_gap_nak_exact_recovery);
  RUN_TEST(test_p10_overflow_empty_nak);
  RUN_TEST(test_p11_seq_wrap);
  RUN_TEST(test_lossy_soak_full_recovery);
  RUN_TEST(test_ack_discipline_dup_vs_stale);
  RUN_TEST(test_burst_in_order_zero_naks);
  RUN_TEST(test_nak_gap_lists_lower_missing_only);
  RUN_TEST(test_nak_from_tick_after_age_threshold);
  RUN_TEST(test_receiver_reboot_baselines_mid_stream);
  RUN_TEST(test_tx_parks_beyond_ack_window);
  RUN_TEST(test_ack_on_out_of_order_completion);
  RUN_TEST(test_ack_on_tick_gc_advance);
  RUN_TEST(mtu_123_five_frags);
  RUN_TEST(mtu_default_unchanged);
  RUN_TEST(tx_send_refused_ladder_recovers);
  RUN_TEST(test_default_limits_send_sequence_unchanged);
  RUN_TEST(test_sender_reset_alone_resyncs);
  RUN_TEST(test_sender_reset_stale_and_overflow_bands);
  RUN_TEST(test_sender_reset_below_wrap);
  RUN_TEST(test_sender_reset_cum_lte_window);
  RUN_TEST(test_full_ack_does_not_rekey);
  RUN_TEST(test_stale_and_overflow_retry_are_reacked);
  RUN_TEST(test_reset_into_dirty_window);
  RUN_TEST(test_resync_acks_are_idempotent);
  RUN_TEST(test_sender_reset_without_wipe_band);
  RUN_TEST(test_rekey_tx_frags_counted_once);
  RUN_TEST(test_ack_before_first_allocation_is_ignored);
  RUN_TEST(test_both_reset);
  RUN_TEST(test_lost_final_ack_does_not_drop_the_frame);
  RUN_TEST(test_corrupt_fragment_lost_then_recovered);
  RUN_TEST(test_corrupt_header_touches_nothing);
  RUN_TEST(test_corrupt_ack_ignored);
  RUN_TEST(test_corrupt_nak_ignored);
  RUN_TEST(test_frame_fail_out_of_order_recovered);
  RUN_TEST(test_frame_fail_merge_residual_repaired);
  RUN_TEST(test_frame_fail_persistent_drops_and_unblocks);
  RUN_TEST(test_delivered_has_no_trailer);
  return UNITY_END();
}
