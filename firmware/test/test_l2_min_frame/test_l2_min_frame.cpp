// Transports with a minimum frame length (FLRC: the SX1280 loses every
// PDU shorter than 6 B). The L2 session pads its control PDUs and
// reshapes fragmentation around it: protocol.md 5.2, 5.3, 6 (P-21..23).
#include <unity.h>
#include <string.h>
#include <vector>
#include "../mock_transport.h"
#include "core/arq_session.h"
#include "core/l2_pdu.h"

using Pdu = std::vector<uint8_t>;

// Two sessions back-to-back over a wired mock pair. Every PDU a
// transport received is captured before its session consumes it, so the
// tests read the bytes on air, never session internals.
struct MinFrameNode {
  MockTransport ta, tb;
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

// Deliver one crafted 4-byte-payload DATA PDU to B straight from the
// wire (A's session is not involved), then step twice: B answers inside
// the first step and A's transport is pumped before B's within a step.
static void feedB(MinFrameNode& n, uint16_t seq, uint8_t idx = 0,
                  uint8_t cnt = 1) {
  const uint8_t p[4] = {1, 2, 3, 4};
  uint8_t wire[16];
  const size_t w = mkFrag(seq, idx, cnt, p, 4, wire, sizeof(w));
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

// 1. A frame gets through and the ACK coming back is the 6-byte padded
//    form [b0, seq_hi, seq_lo, bitmap, 0, 0].
static void test_min6_ack_is_6_bytes_zero_padded() {
  MinFrameNode n;
  n.init(6, 123);
  uint8_t f[20]; fillFrame(f, 20);
  TEST_ASSERT_TRUE(n.sa.tx(f, 20, 0));
  n.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), 20);
  static const uint8_t ack6[6] = {0x50, 0x00, 0x01, 0x00, 0x00, 0x00};
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.saRx.size());
  TEST_ASSERT_EQUAL_UINT32(6, (uint32_t)n.saRx[0].size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(ack6, n.saRx[0].data(), 6);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);  // ACK landed
}

// 2. The empty NAK (receiver is ahead, 5.4) goes out as 6 bytes with a
//    zero tail; a NAK with entries is never padded (1 entry = 7 bytes).
static void test_min6_nak_forms() {
  MinFrameNode n;
  n.init(6, 123);
  feedB(n, 1);    // baseline: window policing is post-baseline
  feedB(n, 50);   // far above rcv_cum+8: empty NAK
  TEST_ASSERT_EQUAL_UINT32(1, n.sb.stats().rxWindowOverflow);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.saRx.size());
  TEST_ASSERT_EQUAL_UINT32(6, (uint32_t)n.saRx[1].size());
  static const uint8_t nak6[6] = {0x60, 0x00, 0x00, 0x00, 0x00, 0x00};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(nak6, n.saRx[1].data(), 6);
  // what A received decodes as an empty NAK and retransmits nothing
  flr::L2Pdu h; const uint8_t* pl; size_t pn;
  TEST_ASSERT_TRUE(flr::l2Decode(n.saRx[1].data(), n.saRx[1].size(),
                                 &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT8(flr::L2_NAK, h.ftype);
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)pn);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);
  // gap NAK, one entry [seq 2, mask 0x01]: 7 bytes, no padding
  feedB(n, 2, 1, 2);
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)n.saRx.size());
  TEST_ASSERT_EQUAL_UINT32(7, (uint32_t)n.saRx[2].size());
  static const uint8_t nak7[7] = {0x60, 0, 0, 0, 0x00, 0x02, 0x01};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(nak7, n.saRx[2].data(), 7);
}

// 3. No minimum (ESP-NOW): the ACK and the empty NAK stay exactly
//    4 bytes.
static void test_min0_ack_and_empty_nak_stay_4_bytes() {
  MinFrameNode n;
  n.init(0, 246);
  uint8_t f[20]; fillFrame(f, 20);
  TEST_ASSERT_TRUE(n.sa.tx(f, 20, 0));
  n.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  static const uint8_t ack4[4] = {0x50, 0x00, 0x01, 0x00};
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.saRx.size());
  TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)n.saRx[0].size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(ack4, n.saRx[0].data(), 4);
  feedB(n, 50);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.saRx.size());
  static const uint8_t nak4[4] = {0x60, 0x00, 0x00, 0x00};
  TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)n.saRx[1].size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(nak4, n.saRx[1].data(), 4);
}

// 4. No minimum: a 124-byte frame at the FLRC budget is still split
//    123 + 1 (PDUs 127 and 5 bytes).
static void test_min0_124_still_splits_123_plus_1() {
  MinFrameNode n;
  n.init(0, 123);
  uint8_t f[124]; fillFrame(f, 124);
  TEST_ASSERT_TRUE(n.sa.tx(f, 124, 0));
  n.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), 124);
  static const size_t want[2] = {123, 1};
  assertLens(dataPayloadLens(n, 1), want, 2);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.sbRx.size());
  TEST_ASSERT_EQUAL_UINT32(127, (uint32_t)n.sbRx[0].size());
  TEST_ASSERT_EQUAL_UINT32(5, (uint32_t)n.sbRx[1].size());
}

// 5. The L3 lengths whose tail would be a single byte (123k + 1) are
//    delivered byte-exact, split with a 122-byte budget, and every PDU
//    either side received is at least the 6-byte minimum.
static void test_min6_one_byte_tail_frames_delivered() {
  MinFrameNode n;
  n.init(6, 123);
  static uint8_t f[flr::L3_MAX]; fillFrame(f, flr::L3_MAX);
  static const size_t lens[4] = {124, 247, 370, 493};
  static const size_t cnt[4] = {2, 3, 4, 5};
  static const size_t split[4][5] = {
      {122, 2}, {122, 122, 3}, {122, 122, 122, 4},
      {122, 122, 122, 122, 5}};
  uint32_t t = 0;
  for (size_t k = 0; k < 4; ++k) {
    TEST_ASSERT_TRUE(n.sa.tx(f, lens[k], t));
    n.run(t, t + 60);
    t += 60;
    assertLens(dataPayloadLens(n, (uint16_t)(k + 1)), split[k], cnt[k]);
    TEST_ASSERT_EQUAL_UINT32(k + 1, (uint32_t)n.delivered.size());
    TEST_ASSERT_EQUAL_UINT32((uint32_t)lens[k],
                             (uint32_t)n.delivered[k].size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[k].data(), lens[k]);
  }
  for (const auto* rx : {&n.sbRx, &n.saRx})
    for (const auto& p : *rx)
      TEST_ASSERT_GREATER_OR_EQUAL_UINT32(6, (uint32_t)p.size());
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);  // nothing lost
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
}

// 5b. The reshaped layout survives loss: a dropped tail is retransmitted
//     with the same budget and the unchanged receiver reassembles it.
static void test_min6_reshaped_frame_recovers_from_lost_tail() {
  MinFrameNode n;
  n.init(6, 123);
  n.ta.setDropEvery(2);  // 2nd send on air = the 2-byte tail fragment
  uint8_t f[124]; fillFrame(f, 124);
  TEST_ASSERT_TRUE(n.sa.tx(f, 124, 0));
  n.run(0, 200);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), 124);
  static const size_t want[2] = {122, 2};  // tail re-sent, same layout
  assertLens(dataPayloadLens(n, 1), want, 2);
  TEST_ASSERT_EQUAL_UINT32(1, n.sa.stats().txRetries);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  TEST_ASSERT_EQUAL_UINT32(0, n.sb.stats().metaConflict);
}

// 6a. A 1-byte L3 frame is one PDU of 5 bytes: refused up front.
static void test_min6_one_byte_frame_refused() {
  MinFrameNode n;
  n.init(6, 123);
  const uint8_t one[1] = {0xA5};
  TEST_ASSERT_FALSE(n.sa.tx(one, 1, 0));
  TEST_ASSERT_EQUAL_UINT32(1, n.sa.stats().txTooBig);
  // boundary: 2 B is the smallest frame whose PDU reaches the minimum
  const uint8_t two[2] = {0xA5, 0x5A};
  TEST_ASSERT_TRUE(n.sa.tx(two, 2, 0));
  n.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(1, n.sa.stats().txFrames);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.sbRx.size());  // only the 2 B frame
  TEST_ASSERT_EQUAL_UINT32(6, (uint32_t)n.sbRx[0].size());
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(two, n.delivered[0].data(), 2);
}

// 6b. Without a minimum the same 1-byte frame is delivered.
static void test_min0_one_byte_frame_delivered() {
  MinFrameNode n;
  n.init(0, 123);
  const uint8_t one[1] = {0xA5};
  TEST_ASSERT_TRUE(n.sa.tx(one, 1, 0));
  n.run(0, 60);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txTooBig);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(one, n.delivered[0].data(), 1);
}

// 7. l2Decode: the 6-byte ACK decodes to the header of its 4-byte form;
//    any other trailing bytes are malformed.
static void test_decode_padded_ack_strict() {
  uint8_t buf[8] = {0};
  TEST_ASSERT_EQUAL_UINT32(6, (uint32_t)flr::L2_PADDED_LEN);
  TEST_ASSERT_EQUAL_UINT32(4,
      (uint32_t)flr::l2EncodeAck(0x1234, 0x5A, buf, 4));
  flr::L2Pdu h4{}; flr::L2Pdu h6{};
  const uint8_t *pl, *pl6; size_t pn, pn6;
  TEST_ASSERT_TRUE(flr::l2Decode(buf, 4, &h4, &pl, &pn));
  TEST_ASSERT_TRUE(flr::l2Decode(buf, flr::L2_PADDED_LEN, &h6, &pl6, &pn6));
  TEST_ASSERT_EQUAL_UINT8(flr::L2_ACK, h6.ftype);
  TEST_ASSERT_EQUAL_UINT16(h4.seq, h6.seq);
  TEST_ASSERT_EQUAL_UINT8(h4.fragIdx, h6.fragIdx);
  TEST_ASSERT_EQUAL_UINT8(h4.fragCnt, h6.fragCnt);
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)pn6);  // padding is no payload
  buf[4] = 1;
  TEST_ASSERT_FALSE(flr::l2Decode(buf, 6, &h6, &pl6, &pn6));
  buf[4] = 0; buf[5] = 0x80;
  TEST_ASSERT_FALSE(flr::l2Decode(buf, 6, &h6, &pl6, &pn6));
  buf[5] = 0;
  TEST_ASSERT_FALSE(flr::l2Decode(buf, 5, &h6, &pl6, &pn6));  // only 4 or 6
  TEST_ASSERT_FALSE(flr::l2Decode(buf, 7, &h6, &pl6, &pn6));
}

// 7b. Same for the empty NAK; a NAK with entries keeps its 7 bytes.
static void test_decode_padded_empty_nak_strict() {
  uint8_t buf[8] = {0};
  TEST_ASSERT_EQUAL_UINT32(4,
      (uint32_t)flr::l2EncodeNak(nullptr, nullptr, 0, buf, sizeof(buf)));
  flr::L2Pdu h{}; const uint8_t* pl; size_t pn;
  TEST_ASSERT_TRUE(flr::l2Decode(buf, 4, &h, &pl, &pn));
  TEST_ASSERT_TRUE(flr::l2Decode(buf, flr::L2_PADDED_LEN, &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT8(flr::L2_NAK, h.ftype);
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)pn);
  buf[4] = 0x21;
  TEST_ASSERT_FALSE(flr::l2Decode(buf, 6, &h, &pl, &pn));
  const uint16_t seqs[1] = {7};
  const uint8_t masks[1] = {0x02};
  TEST_ASSERT_EQUAL_UINT32(7,
      (uint32_t)flr::l2EncodeNak(seqs, masks, 1, buf, sizeof(buf)));
  TEST_ASSERT_TRUE(flr::l2Decode(buf, 7, &h, &pl, &pn));
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)pn);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_min6_ack_is_6_bytes_zero_padded);
  RUN_TEST(test_min6_nak_forms);
  RUN_TEST(test_min0_ack_and_empty_nak_stay_4_bytes);
  RUN_TEST(test_min0_124_still_splits_123_plus_1);
  RUN_TEST(test_min6_one_byte_tail_frames_delivered);
  RUN_TEST(test_min6_reshaped_frame_recovers_from_lost_tail);
  RUN_TEST(test_min6_one_byte_frame_refused);
  RUN_TEST(test_min0_one_byte_frame_delivered);
  RUN_TEST(test_decode_padded_ack_strict);
  RUN_TEST(test_decode_padded_empty_nak_strict);
  return UNITY_END();
}
