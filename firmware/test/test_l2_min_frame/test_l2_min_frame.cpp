// PDU size rules of protocol v2: every PDU carries a 2-byte CRC-16, so
// the ACK and the empty NAK are exactly 6 bytes, the smallest DATA PDU
// is 7, and no padding or budget-reshaping exists any more (P-38). The
// transports' own refusal of frames below their minimum stays.
#include <unity.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "../mock_transport.h"
#include "core/arq_session.h"
#include "core/l2_pdu.h"

using Pdu = std::vector<uint8_t>;

// MockTransport that also counts what the air then swallows: a PDU
// below the minimum never reaches the far capture, so the captures
// alone cannot show it.
struct CountingTransport : MockTransport {
  size_t shortSends = 0;  // below the 6-byte minimum (lost on air)
  size_t longSends = 0;   // above the 127-byte FLRC frame
  bool send(const uint8_t* d, size_t n) override {
    if (n < 6) ++shortSends;
    if (n > 127) ++longSends;
    return MockTransport::send(d, n);
  }
};

// Two sessions back-to-back over a wired mock pair. Every PDU a
// transport received is captured before its session consumes it, so the
// tests read the bytes on air, never session internals.
struct MinFrameNode {
  CountingTransport ta, tb;
  flr::ArqSession sa, sb;
  std::vector<Pdu> delivered;  // L3 frames sb delivered
  std::vector<Pdu> sbRx;       // DATA PDUs tb received from A
  std::vector<Pdu> saRx;       // ACK/NAK PDUs ta received from B
  uint32_t curT = 0;

  // minFrameLen on both transports; A fragments at mtuPayload.
  void init(uint8_t minFrameLen, size_t mtuPayload) {
    ta.wire(&tb); tb.wire(&ta);
    ta.setMinFrameLen(minFrameLen); tb.setMinFrameLen(minFrameLen);
    sa.setMtuPayload(mtuPayload);
    sa.begin(&ta, 0);
    sb.begin(&tb, 0);
    sb.onDelivered([](void* c, const uint8_t* d, size_t n) {
      static_cast<MinFrameNode*>(c)->delivered.emplace_back(d, d + n);
    }, this);
    ta.onFrame([](void* c, const uint8_t* d, size_t n, int16_t) {
      auto* N = static_cast<MinFrameNode*>(c);
      N->saRx.emplace_back(d, d + n);
      N->sa.onPdu(d, n, N->curT);
    }, this);
    tb.onFrame([](void* c, const uint8_t* d, size_t n, int16_t) {
      auto* N = static_cast<MinFrameNode*>(c);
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

static void fillFrame(uint8_t* f, size_t len) {
  for (size_t i = 0; i < len; ++i) f[i] = (uint8_t)(i * 7 + 3);
}

// One crafted DATA-FRAG wire PDU (same helper shape as test_arq).
static size_t mkFrag(uint16_t seq, uint8_t idx, uint8_t cnt,
                     const uint8_t* d, size_t n, uint8_t* wire,
                     size_t cap) {
  flr::L2Pdu h{};
  h.ftype = flr::L2_DATA_FRAG; h.seq = seq;
  h.fragIdx = idx; h.fragCnt = cnt;
  return flr::l2Encode(h, d, n, wire, cap);
}

// Deliver one crafted 4-byte-payload DATA PDU (frame + trailer, so the
// receiver accepts it) to B straight from the wire, then step twice.
static void feedB(MinFrameNode& n, uint16_t seq, uint8_t idx = 0,
                  uint8_t cnt = 1) {
  const uint8_t p[4] = {1, 2, 3, 4};
  uint8_t wf[6];  // 4-byte frame + CRC-16 trailer
  memcpy(wf, p, 4);
  const uint16_t c = (uint16_t)flr::l2Crc16(p, 4);
  wf[4] = (uint8_t)(c >> 8);
  wf[5] = (uint8_t)c;
  uint8_t wire[16];
  const size_t w = mkFrag(seq, idx, cnt, wf, 6, wire, sizeof(wire));
  TEST_ASSERT_TRUE(n.ta.send(wire, w));
  n.step(n.curT + 5);
  n.step(n.curT + 5);
}

// Payload lengths of every DATA-FRAG PDU for `seq` that B received,
// in arrival order.
static std::vector<size_t> dataPayloadLens(const MinFrameNode& n,
                                           uint16_t seq) {
  std::vector<size_t> out;
  for (const auto& p : n.sbRx) {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (flr::l2Decode(p.data(), p.size(), &h, &pl, &pn) &&
        h.ftype == flr::L2_DATA_FRAG && h.seq == seq)
      out.push_back(pn);
  }
  return out;
}

static void assertLens(const std::vector<size_t>& got, const size_t* want,
                       size_t cnt) {
  TEST_ASSERT_EQUAL_UINT32((uint32_t)cnt, (uint32_t)got.size());
  for (size_t i = 0; i < cnt && i < got.size(); ++i)
    TEST_ASSERT_EQUAL_UINT32((uint32_t)want[i], (uint32_t)got[i]);
}

// 1 (P-38). With or without a transport minimum, the ACK is exactly
//    6 bytes (header + CRC): no padded form exists any more.
static void test_ack_is_6_bytes_on_any_minimum() {
  MinFrameNode n;
  n.init(6, 121);
  uint8_t f[20]; fillFrame(f, 20);
  TEST_ASSERT_TRUE(n.sa.tx(f, 20, 0));
  n.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), 20);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.saRx.size());
  TEST_ASSERT_EQUAL_UINT32(6, (uint32_t)n.saRx[0].size());
  flr::L2Pdu h; const uint8_t* pl; size_t pn;
  TEST_ASSERT_TRUE(flr::l2Decode(n.saRx[0].data(), n.saRx[0].size(),
                                 &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT8(flr::L2_ACK, h.ftype);
  TEST_ASSERT_EQUAL_UINT16(1, h.seq);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);  // ACK landed

  // The same without a minimum: still exactly 6 bytes (P-38: no
  // 4-byte short form any more).
  MinFrameNode z;
  z.init(0, 121);
  uint8_t g[20]; fillFrame(g, 20);
  TEST_ASSERT_TRUE(z.sa.tx(g, 20, 0));
  z.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)z.delivered.size());
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)z.saRx.size());
  TEST_ASSERT_EQUAL_UINT32(6, (uint32_t)z.saRx[0].size());
}

// 2 (P-38). The empty NAK is 6 bytes and a 1-entry NAK is 9, with or
//    without a transport minimum (6 + 3k with the trailer).
static void test_nak_forms_6_and_9_bytes() {
  MinFrameNode n;
  n.init(6, 121);
  feedB(n, 1);    // baseline: window policing is post-baseline
  feedB(n, 50);   // far above rcv_cum+8: empty NAK
  TEST_ASSERT_EQUAL_UINT32(1, n.sb.stats().rxWindowOverflow);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.saRx.size());
  TEST_ASSERT_EQUAL_UINT32(6, (uint32_t)n.saRx[1].size());
  flr::L2Pdu h; const uint8_t* pl; size_t pn;
  TEST_ASSERT_TRUE(flr::l2Decode(n.saRx[1].data(), n.saRx[1].size(),
                                 &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT8(flr::L2_NAK, h.ftype);
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)pn);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);
  // gap NAK, one entry [seq 2, mask 0x01]: 9 bytes with the trailer
  feedB(n, 2, 1, 2);
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)n.saRx.size());
  TEST_ASSERT_EQUAL_UINT32(9, (uint32_t)n.saRx[2].size());
  TEST_ASSERT_TRUE(flr::l2Decode(n.saRx[2].data(), n.saRx[2].size(),
                                 &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT16(2, (uint16_t)((pl[0] << 8) | pl[1]));
  TEST_ASSERT_EQUAL_UINT8(0x01, pl[2]);

  // Without a minimum the same sizes (P-38: no 4-byte forms).
  MinFrameNode z;
  z.init(0, 121);
  feedB(z, 1);
  feedB(z, 50);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)z.saRx.size());
  TEST_ASSERT_EQUAL_UINT32(6, (uint32_t)z.saRx[1].size());
  feedB(z, 2, 1, 2);
  TEST_ASSERT_EQUAL_UINT32(9, (uint32_t)z.saRx[2].size());
}

// 4 (P-38). Budget = MTU - 6 = 121 on FLRC: a 124-byte L3 frame is a
//    126-byte wire frame, split 121 + 5 (PDUs 127 and 11 bytes).
static void test_budget121_splits_121_plus_5() {
  MinFrameNode n;
  n.init(6, 121);
  uint8_t f[124]; fillFrame(f, 124);
  TEST_ASSERT_TRUE(n.sa.tx(f, 124, 0));
  n.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), 124);
  static const size_t want[2] = {121, 5};
  assertLens(dataPayloadLens(n, 1), want, 2);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.sbRx.size());
  TEST_ASSERT_EQUAL_UINT32(127, (uint32_t)n.sbRx[0].size());
  TEST_ASSERT_EQUAL_UINT32(11, (uint32_t)n.sbRx[1].size());
}

// 6a reversed (P-38). The minimum-frame reject is gone: a 1-byte L3
//    frame on a 6-byte minimum goes out as ONE 7-byte PDU and delivers.
static void test_min6_one_byte_frame_delivered_as_7_byte_pdu() {
  MinFrameNode n;
  n.init(6, 121);
  const uint8_t one[1] = {0xA5};
  TEST_ASSERT_TRUE(n.sa.tx(one, 1, 0));
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txTooBig);  // no reject any more
  n.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(1, n.sa.stats().txFrames);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.sbRx.size());  // one PDU
  // payload = the 1-byte frame + its 2-byte trailer inside a 4 + 3 + 2 PDU
  TEST_ASSERT_EQUAL_UINT32(9, (uint32_t)n.sbRx[0].size());
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(one, n.delivered[0].data(), 1);
  // ... and without a minimum the same PDU (nothing grows).
  MinFrameNode z;
  z.init(0, 121);
  TEST_ASSERT_TRUE(z.sa.tx(one, 1, 0));
  z.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)z.sbRx.size());
  TEST_ASSERT_EQUAL_UINT32(9, (uint32_t)z.sbRx[0].size());
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)z.delivered.size());
}

// N (P-38). A one-byte tail is an ordinary fragment: L3 120 is a
//    122-byte wire frame split 121 + 1; the small PDU is 7 bytes and
//    delivers; nothing is refused.
static void test_one_byte_tail_delivered() {
  MinFrameNode n;
  n.init(6, 121);
  uint8_t f[120]; fillFrame(f, 120);
  TEST_ASSERT_TRUE(n.sa.tx(f, 120, 0));
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txTooBig);
  n.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), 120);
  static const size_t want[2] = {121, 1};  // the tail is 1 payload byte
  assertLens(dataPayloadLens(n, 1), want, 2);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.sbRx.size());
  TEST_ASSERT_EQUAL_UINT32(127, (uint32_t)n.sbRx[0].size());
  TEST_ASSERT_EQUAL_UINT32(7, (uint32_t)n.sbRx[1].size());  // 4 + 1 + 2
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);  // nothing lost
}

// 512 B of pseudo-random bytes. Every frame is a prefix of it, so a
// frame reassembled from misplaced bytes never matches by accident.
static const uint8_t* noise() {
  static uint8_t buf[flr::L3_MAX];
  static bool once = false;
  if (!once) {
    uint32_t x = 0x25A9F1C3;
    for (size_t i = 0; i < flr::L3_MAX; ++i) {
      x ^= x << 13; x ^= x >> 17; x ^= x << 5;
      buf[i] = (uint8_t)x;
    }
    once = true;
  }
  return buf;
}

// 8 (P-38). Every L3 length from 2 to 512 B at the 121-byte budget with
//    the 6-byte minimum, under air loss both ways: each length is
//    delivered once, byte-exact, with no PDU outside 6..127 B.
static void test_min6_every_length_under_loss() {
  MinFrameNode n;
  n.init(6, 121);
  n.ta.setDropEvery(3);  // every 3rd of A's sends (fragments and retries)
  n.tb.setDropEvery(5);  // every 5th of B's sends (ACKs and NAKs)
  const uint8_t* f = noise();
  for (size_t len = 2; len <= flr::L3_MAX; ++len) {
    TEST_ASSERT_TRUE(n.sa.tx(f, len, n.curT));
    const size_t before = n.delivered.size();
    for (uint32_t ms = 0; ms < 3000 && n.delivered.size() == before; ms += 5)
      n.step(n.curT + 5);
    char msg[40];
    snprintf(msg, sizeof(msg), "L3 length %u", (unsigned)len);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)(before + 1),
                                     (uint32_t)n.delivered.size(), msg);
    TEST_ASSERT_EQUAL_UINT32_MESSAGE((uint32_t)len,
                                     (uint32_t)n.delivered.back().size(), msg);
    TEST_ASSERT_EQUAL_UINT8_ARRAY_MESSAGE(f, n.delivered.back().data(),
                                          (uint32_t)len, msg);
  }
  TEST_ASSERT_EQUAL_UINT32(511, (uint32_t)n.delivered.size());  // once each
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  TEST_ASSERT_EQUAL_UINT32(0, n.sb.stats().metaConflict);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, n.ta.stats().txFail);  // loss happened
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, n.tb.stats().txFail);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, n.sa.stats().txRetries);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, n.sb.stats().nakSent);
  // Nothing below the minimum left either sender (it would never
  // arrive), and nothing above the FLRC frame did either.
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)n.ta.shortSends);
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)n.tb.shortSends);
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)n.ta.longSends);
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)n.tb.longSends);
  for (const auto* rx : {&n.sbRx, &n.saRx})
    for (const auto& p : *rx) {
      TEST_ASSERT_GREATER_OR_EQUAL_UINT32(6, (uint32_t)p.size());
      TEST_ASSERT_LESS_OR_EQUAL_UINT32(127, (uint32_t)p.size());
    }
}

// One crafted DATA-FRAG straight into B's session (A is not involved).
static void feedSb(MinFrameNode& n, uint16_t seq, uint8_t idx, uint8_t cnt,
                   const uint8_t* d, size_t dn) {
  uint8_t wire[131];
  const size_t w = mkFrag(seq, idx, cnt, d, dn, wire, sizeof(wire));
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(6, (uint32_t)w);
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(127, (uint32_t)w);
  n.sb.onPdu(wire, w, n.curT);
  n.curT += 5;
}

// 9 (P-38). Placement rule (core/fragmenter.cpp), budget 121 with no
//    reshaping: fragments of 121-byte-budget frames, two in the
//    receiver at a time, interleaved with the last one first (which the
//    NAK then brings back), reassemble byte-exact with no meta
//    conflict. The fed fragments carry the frame trailer, so each
//    completion passes the frame check.
static void test_min6_last_fragment_first_budget121() {
  MinFrameNode n;
  n.init(6, 121);
  const uint8_t* f = noise();
  // 121*k+1 (one-byte tails: the smallest DATA PDU is 7 bytes)
  // alternates with plain multi-fragment lengths.
  static const size_t shapes[8] = {122, 245, 125, 247, 300, 370, 493, 492};
  static const size_t kBudget = 121;
  // Build each frame WITH its trailer first, then feed its fragments.
  static uint8_t wire8[8][flr::L3_MAX + 2];
  static size_t wireLen[8];
  static uint8_t cnts[8];
  for (size_t k = 0; k < 8; ++k) {
    memcpy(wire8[k], f, shapes[k]);
    const uint16_t c = (uint16_t)flr::l2Crc16(f, shapes[k]);
    wire8[k][shapes[k]] = (uint8_t)(c >> 8);
    wire8[k][shapes[k] + 1] = (uint8_t)c;
    wireLen[k] = shapes[k] + 2;
    cnts[k] = (uint8_t)((wireLen[k] + kBudget - 1) / kBudget);
  }
  for (size_t p = 0; p < 4; ++p) {
    const size_t a = 2 * p, b = 2 * p + 1;
    const uint16_t seqA = (uint16_t)(2 * p + 1), seqB = (uint16_t)(2 * p + 2);
    const uint8_t lastA = (uint8_t)(cnts[a] - 1), lastB = (uint8_t)(cnts[b] - 1);
    // The last fragment of each frame arrives before any full one.
    feedSb(n, seqA, lastA, cnts[a], wire8[a] + lastA * kBudget,
           wireLen[a] - lastA * kBudget);
    feedSb(n, seqB, lastB, cnts[b], wire8[b] + lastB * kBudget,
           wireLen[b] - lastB * kBudget);
    // The full ones, interleaved.
    for (uint8_t i = 0; i < lastA || i < lastB; ++i) {
      if (i < lastA) feedSb(n, seqA, i, cnts[a], wire8[a] + i * kBudget, kBudget);
      if (i < lastB) feedSb(n, seqB, i, cnts[b], wire8[b] + i * kBudget, kBudget);
    }
    TEST_ASSERT_EQUAL_UINT32(2 * (uint32_t)p, (uint32_t)n.delivered.size());
    // What the NAK brings back: now it has a size to sit behind.
    feedSb(n, seqA, lastA, cnts[a], wire8[a] + lastA * kBudget,
           wireLen[a] - lastA * kBudget);
    feedSb(n, seqB, lastB, cnts[b], wire8[b] + lastB * kBudget,
           wireLen[b] - lastB * kBudget);
    TEST_ASSERT_EQUAL_UINT32(2 * ((uint32_t)p + 1),
                             (uint32_t)n.delivered.size());
  }
  for (size_t k = 0; k < 8 && k < n.delivered.size(); ++k) {
    TEST_ASSERT_EQUAL_UINT32((uint32_t)shapes[k],
                             (uint32_t)n.delivered[k].size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[k].data(),
                                  (uint32_t)shapes[k]);
  }
  TEST_ASSERT_EQUAL_UINT32(0, n.sb.stats().metaConflict);
  TEST_ASSERT_EQUAL_UINT32(0, n.sb.stats().rxDups);
  TEST_ASSERT_EQUAL_UINT32(0, n.sb.stats().rxStale);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_ack_is_6_bytes_on_any_minimum);
  RUN_TEST(test_nak_forms_6_and_9_bytes);
  RUN_TEST(test_budget121_splits_121_plus_5);
  RUN_TEST(test_min6_one_byte_frame_delivered_as_7_byte_pdu);
  RUN_TEST(test_one_byte_tail_delivered);
  RUN_TEST(test_min6_every_length_under_loss);
  RUN_TEST(test_min6_last_fragment_first_budget121);
  return UNITY_END();
}
