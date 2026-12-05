// Sender pacing (protocol.md section 5.1; P-24..P-28, P-31) for a
// transport that declares maxInFlight() below the ARQ window or a
// peerTurnaroundMs() above 0 (the FLRC transport: 1 and 3). The
// observable is the wire: every send() a session hands to its transport
// is logged with the time it happened, so "started" is read off the
// transport calls, never off session state. Case 1 pins the default
// limits and case 8 the sender-reset resync under pacing; the others
// drive the paced sender.
#include <unity.h>
#include <vector>
#include "../mock_transport.h"
#include "core/arq_session.h"
#include "core/l2_pdu.h"

using Pdu = std::vector<uint8_t>;

// One logged send(): when the session handed the PDU over, and its header.
struct Send {
  uint32_t t;
  uint8_t ftype;
  uint16_t seq;
  uint8_t idx;
  uint8_t cnt;
  uint8_t retry;
};

// Frames a sender has STARTED (first fragment handed over) and not
// retired yet, rebuilt from the wire the way the sender does it: an ACK
// retires every seq it covers, cumulatively or by bitmap bit.
struct StartTracker {
  std::vector<uint16_t> open;
  size_t maxOpen = 0;  // frames still open when the last frame started
  void start(uint16_t seq) {
    for (uint16_t s : open)
      if (s == seq) return;
    if (open.size() > maxOpen) maxOpen = open.size();
    open.push_back(seq);
  }
  void ack(uint16_t cum, uint8_t bitmap) {
    for (size_t i = open.size(); i-- > 0;) {
      const int16_t d = (int16_t)(uint16_t)(open[i] - cum);
      if (d <= 0 || (d <= 8 && (bitmap & (1u << (7 - (d - 1))))))
        open.erase(open.begin() + (std::ptrdiff_t)i);
    }
  }
};

// MockTransport with a clock: send() is logged at `now`.
struct TimedTransport : MockTransport {
  uint32_t now = 0;
  std::vector<Send> log;
  StartTracker* tracker = nullptr;
  bool send(const uint8_t* d, size_t n) override {
    flr::L2Pdu h; const uint8_t* pl; size_t pn;
    if (flr::l2Decode(d, n, &h, &pl, &pn)) {
      log.push_back(Send{now, h.ftype, h.seq, h.fragIdx, h.fragCnt,
                         (uint8_t)((h.flags & flr::L2_FLAG_RETRY) != 0)});
      if (h.ftype == flr::L2_DATA_FRAG && tracker != nullptr)
        tracker->start(h.seq);
    }
    return MockTransport::send(d, n);
  }
};

struct PacingNode {
  TimedTransport ta, tb;
  flr::ArqSession sa, sb;
  std::vector<Pdu> delivered;  // L3 frames sb delivered
  StartTracker tracker;        // what sa started and has not retired
  uint32_t curT = 0;

  // A's limits and budget are set before begin(): the session reads them there.
  void init(uint8_t maxInFlightA = 8, uint32_t turnaroundA = 0,
            size_t mtuA = 0, uint8_t minFrameLen = 0) {
    ta.wire(&tb); tb.wire(&ta);
    ta.setMaxInFlight(maxInFlightA); ta.setPeerTurnaroundMs(turnaroundA);
    if (mtuA) sa.setMtuPayload(mtuA);
    if (minFrameLen) {
      ta.setMinFrameLen(minFrameLen); tb.setMinFrameLen(minFrameLen);
    }
    ta.tracker = &tracker;
    sa.begin(&ta, 0); sb.begin(&tb, 0);
    sb.onDelivered([](void* c, const uint8_t* d, size_t n) {
      static_cast<PacingNode*>(c)->delivered.emplace_back(d, d + n);
    }, this);
    ta.onFrame([](void* c, const uint8_t* d, size_t n, int16_t) {
      auto* N = static_cast<PacingNode*>(c);
      flr::L2Pdu h; const uint8_t* pl; size_t pn;
      const bool isAck = flr::l2Decode(d, n, &h, &pl, &pn) &&
                         h.ftype == flr::L2_ACK;
      N->sa.onPdu(d, n, N->curT);
      if (isAck)
        N->tracker.ack(h.seq, (uint8_t)((h.fragIdx << 4) | h.fragCnt));
    }, this);
    tb.onFrame([](void* c, const uint8_t* d, size_t n, int16_t) {
      auto* N = static_cast<PacingNode*>(c);
      N->sb.onPdu(d, n, N->curT);
    }, this);
  }
  // The host writes one frame at curT.
  bool txA(const uint8_t* f, size_t len) {
    ta.now = tb.now = curT;
    return sa.tx(f, len, curT);
  }
  // Sender-side tick only (no pump): for tests that hold the ACK back.
  void tickA(uint32_t t) { ta.now = t; sa.tick(t); }
  // One millisecond of the bridge loop: both ticks, then both pumps.
  void step(uint32_t now) {
    curT = now; ta.now = tb.now = now;
    sa.tick(now); sb.tick(now);
    ta.pump(); tb.pump();
  }
  void run(uint32_t to) { while (curT < to) step(curT + 1); }
};

static void fillFrame(uint8_t* f, size_t len, uint8_t seed) {
  for (size_t i = 0; i < len; ++i) f[i] = (uint8_t)(i * 7 + 3 + seed);
}

// DATA sends of `seq` (of every seq when 0), in order.
static std::vector<Send> dataSends(const TimedTransport& t, uint16_t seq = 0) {
  std::vector<Send> out;
  for (const Send& s : t.log)
    if (s.ftype == flr::L2_DATA_FRAG && (seq == 0 || s.seq == seq))
      out.push_back(s);
  return out;
}

// (time, frag_idx, RETRY flag) of each DATA send, in order.
struct Want { uint32_t t; uint8_t idx; uint8_t retry; };

static void assertSends(const std::vector<Send>& got, const Want* want,
                        size_t n) {
  TEST_ASSERT_EQUAL_UINT32((uint32_t)n, (uint32_t)got.size());
  for (size_t i = 0; i < n && i < got.size(); ++i) {
    TEST_ASSERT_EQUAL_UINT32(want[i].t, got[i].t);
    TEST_ASSERT_EQUAL_UINT8(want[i].idx, got[i].idx);
    TEST_ASSERT_EQUAL_UINT8(want[i].retry, got[i].retry);
  }
}

#define ASSERT_SENDS(got, ...)                                            \
  do {                                                                    \
    /* Un-capturable name: `got` is expanded after this declaration. */   \
    const Want flr_want_[] = {__VA_ARGS__};                               \
    assertSends(got, flr_want_, sizeof(flr_want_) / sizeof(flr_want_[0])); \
  } while (0)

// 1. P-24. Default limits (ESP-NOW, mock): nothing is ever held back. Two
//    frames queued back-to-back start in the same call and all four
//    fragments are handed over at once.
static void test_defaults_hands_everything_over_at_once() {
  PacingNode n; n.init();
  TEST_ASSERT_EQUAL_UINT8(8, n.ta.maxInFlight());
  TEST_ASSERT_EQUAL_UINT32(0, n.ta.peerTurnaroundMs());
  static uint8_t f[300], g[300];
  fillFrame(f, 300, 0); fillFrame(g, 300, 1);
  TEST_ASSERT_TRUE(n.txA(f, 300));   // seq 1: 2 fragments
  TEST_ASSERT_TRUE(n.txA(g, 300));   // seq 2: 2 fragments
  ASSERT_SENDS(dataSends(n.ta), {0, 0, 0}, {0, 1, 0}, {0, 0, 0}, {0, 1, 0});
  const std::vector<Send> d = dataSends(n.ta);
  TEST_ASSERT_EQUAL_UINT16(1, d[0].seq);
  TEST_ASSERT_EQUAL_UINT16(1, d[1].seq);
  TEST_ASSERT_EQUAL_UINT16(2, d[2].seq);
  TEST_ASSERT_EQUAL_UINT16(2, d[3].seq);
  TEST_ASSERT_EQUAL_UINT32(4, n.sa.stats().txFrags);
  TEST_ASSERT_EQUAL_UINT32(1, n.tracker.maxOpen);  // pipelined, as before
  n.run(30);
  // Nothing is held back for a later tick.
  TEST_ASSERT_EQUAL_UINT32(4, (uint32_t)dataSends(n.ta).size());
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), 300);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(g, n.delivered[1].data(), 300);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);
}

// 2. P-25. maxInFlight 1: frame 2 stays out of the transport until frame 1 is
//    ACKed, then goes out whole and in order.
static void test_max_in_flight_1_holds_second_frame_until_ack() {
  PacingNode n; n.init(1);
  static uint8_t f[300], g[300];
  fillFrame(f, 300, 0); fillFrame(g, 300, 1);
  TEST_ASSERT_TRUE(n.txA(f, 300));   // seq 1: started at 0
  TEST_ASSERT_TRUE(n.txA(g, 300));   // seq 2: pending
  ASSERT_SENDS(dataSends(n.ta, 1), {0, 0, 0}, {0, 1, 0});
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 2).size());
  TEST_ASSERT_EQUAL_UINT32(2, n.sa.stats().txFrames);  // admitted, not refused
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txWindowOverflow);
  // txFrags counts what was handed over, not what was queued.
  TEST_ASSERT_EQUAL_UINT32(2, n.sa.stats().txFrags);
  n.step(1);    // B receives frame 1 and ACKs it
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 2).size());
  n.step(2);    // A processes the ACK: frame 1 retired
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 2).size());
  n.step(3);    // frame 2 starts
  ASSERT_SENDS(dataSends(n.ta, 2), {3, 0, 0}, {3, 1, 0});
  TEST_ASSERT_EQUAL_UINT32(4, n.sa.stats().txFrags);
  n.run(20);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)n.delivered.size());
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[0].data(), 300);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(g, n.delivered[1].data(), 300);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);
  TEST_ASSERT_EQUAL_UINT32(0, n.tracker.maxOpen);         // never two started

  // A transport that reports no bound gets one frame at a time, never none.
  PacingNode z; z.init(0);
  TEST_ASSERT_TRUE(z.txA(f, 300));
  ASSERT_SENDS(dataSends(z.ta), {0, 0, 0}, {0, 1, 0});
}

// 3. P-26. maxInFlight 1 and a 3 ms peer turnaround: after an ACK is processed
//    the next frame waits the full 3 ms, not 2.
static void test_peer_turnaround_holds_next_frame_for_3ms() {
  PacingNode n; n.init(1, 3);
  static uint8_t f[300], g[300];
  fillFrame(f, 300, 0); fillFrame(g, 300, 1);
  TEST_ASSERT_TRUE(n.txA(f, 300));   // seq 1: started at 0
  TEST_ASSERT_TRUE(n.txA(g, 300));   // seq 2: pending
  uint8_t ack[8];
  const size_t an = flr::l2EncodeAck(1, 0, ack, sizeof(ack));
  n.ta.now = 10;
  n.sa.onPdu(ack, an, 10);           // the ACK is processed at 10 ms
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 2).size());
  n.tickA(11);
  n.tickA(12);                       // 1 ms before its turn: still nothing
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 2).size());
  n.tickA(13);                       // 3 ms after the ACK: frame 2 starts
  ASSERT_SENDS(dataSends(n.ta, 2), {13, 0, 0}, {13, 1, 0});

  // The same across the millis() roll-over: the ACK lands 2 ms before it.
  PacingNode w; w.init(1, 3);
  TEST_ASSERT_TRUE(w.txA(f, 300));   // seq 1: started at 0
  TEST_ASSERT_TRUE(w.txA(g, 300));   // seq 2: pending
  w.ta.now = 0xFFFFFFFEu;
  w.sa.onPdu(ack, an, 0xFFFFFFFEu);
  w.tickA(0xFFFFFFFFu);
  w.tickA(0x00000000u);  // a plain "now >= notBefore" would fire here
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(w.ta, 2).size());
  w.tickA(0x00000001u);              // 0xFFFFFFFE + 3, wrapped
  ASSERT_SENDS(dataSends(w.ta, 2), {1, 0, 0}, {1, 1, 0});
}

// 4. P-27. A pending frame has no timers. With no ACK for frame 1 at all,
//    frame 2 sends nothing while frame 1 climbs the ladder, and starts
//    only once frame 1 is dropped — with a full ladder of its own.
static void test_pending_frame_ignores_retry_ladder() {
  PacingNode n; n.init(1);
  static uint8_t f[4], g[4];
  fillFrame(f, 4, 0); fillFrame(g, 4, 1);
  TEST_ASSERT_TRUE(n.txA(f, 4));     // seq 1: started at 0
  TEST_ASSERT_TRUE(n.txA(g, 4));     // seq 2: pending
  n.tickA(60); n.tickA(180); n.tickA(420);   // ladder 60, 120, 240 ms
  ASSERT_SENDS(dataSends(n.ta, 1), {0, 0, 0}, {60, 0, 1}, {180, 0, 1},
               {420, 0, 1});
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 2).size());
  n.tickA(600);                      // 600 ms without an ACK
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 2).size());
  n.tickA(900); n.tickA(1400);       // retries 4 and 5
  ASSERT_SENDS(dataSends(n.ta, 1), {0, 0, 0}, {60, 0, 1}, {180, 0, 1},
               {420, 0, 1}, {900, 0, 1}, {1400, 0, 1});
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 2).size());
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  n.tickA(1401);                     // retries exhausted: frame 1 DROPPED
  TEST_ASSERT_EQUAL_UINT32(1, n.sa.stats().txDropped);
  n.tickA(1402);
  const std::vector<Send> d2 = dataSends(n.ta, 2);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)d2.size());   // only now, and fresh
  TEST_ASSERT_EQUAL_UINT8(0, d2[0].retry);
  const uint32_t t0 = d2[0].t;       // the drop's tick or the one after it
  TEST_ASSERT_TRUE(t0 == 1401 || t0 == 1402);
  n.tickA(t0 + 59);
  TEST_ASSERT_EQUAL_UINT32(1, (uint32_t)dataSends(n.ta, 2).size());
  n.tickA(t0 + 60);  // armed by the start, not by the queueing at 0
  ASSERT_SENDS(dataSends(n.ta, 2), {t0, 0, 0}, {t0 + 60, 0, 1});
  // 5 retries for frame 1, 1 for frame 2
  TEST_ASSERT_EQUAL_UINT32(6, n.sa.stats().txRetries);
}

// 5. P-26 (P-28 in its last block). A NAK lists fragment 1. With a 3 ms
//    peer turnaround the retransmission waits (the peer is deaf right
//    after it transmitted); with the default 0 ms it goes out at once,
//    as before.
static void test_nak_retransmit_waits_for_peer_turnaround() {
  static uint8_t f[300]; fillFrame(f, 300, 0);
  const uint16_t seqs[1] = {1};
  const uint8_t masks[1] = {0x02};              // fragment 1 missing
  uint8_t nak[16];
  const size_t nn = flr::l2EncodeNak(seqs, masks, 1, nak, sizeof(nak));
  PacingNode n; n.init(8, 3);
  TEST_ASSERT_TRUE(n.txA(f, 300));              // seq 1: fragments 0 and 1 at 0
  n.ta.now = 5;
  n.sa.onPdu(nak, nn, 5);
  ASSERT_SENDS(dataSends(n.ta, 1), {0, 0, 0}, {0, 1, 0});   // not at once
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);
  n.tickA(7);                                   // nor 1 ms before its turn
  ASSERT_SENDS(dataSends(n.ta, 1), {0, 0, 0}, {0, 1, 0});
  n.tickA(8);  // 3 ms after the NAK: once, as a retry
  ASSERT_SENDS(dataSends(n.ta, 1), {0, 0, 0}, {0, 1, 0}, {8, 1, 1});
  TEST_ASSERT_EQUAL_UINT32(1, n.sa.stats().txRetries);
  n.tickA(9); n.tickA(10);                      // not a second time
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)dataSends(n.ta, 1).size());
  TEST_ASSERT_EQUAL_UINT32(1, n.sa.stats().txRetries);

  PacingNode m; m.init();                       // default: 0 ms
  TEST_ASSERT_TRUE(m.txA(f, 300));
  m.ta.now = 5;
  m.sa.onPdu(nak, nn, 5);
  ASSERT_SENDS(dataSends(m.ta, 1), {0, 0, 0}, {0, 1, 0}, {5, 1, 1});
  TEST_ASSERT_EQUAL_UINT32(1, m.sa.stats().txRetries);

  // A deferred fragment whose ladder boundary falls inside the wait is
  // sent once, by the ladder; its turn does not send it a second time.
  PacingNode k; k.init(8, 3);
  TEST_ASSERT_TRUE(k.txA(f, 300));              // fragments 0 and 1 at 0
  k.ta.now = 59;
  k.sa.onPdu(nak, nn, 59);                      // deferred until 62 ...
  k.tickA(60);  // ... but the ladder fires at 60
  ASSERT_SENDS(dataSends(k.ta, 1), {0, 0, 0}, {0, 1, 0}, {60, 0, 1},
               {60, 1, 1});
  k.tickA(62);  // the turn comes: nothing more
  ASSERT_SENDS(dataSends(k.ta, 1), {0, 0, 0}, {0, 1, 0}, {60, 0, 1},
               {60, 1, 1});
  TEST_ASSERT_EQUAL_UINT32(2, k.sa.stats().txRetries);

  // A NAK can only repeat what was on air: a pending frame ignores it
  // (no retry burned, nothing sent before its turn).
  PacingNode q; q.init(1);
  TEST_ASSERT_TRUE(q.txA(f, 300));              // seq 1: started
  TEST_ASSERT_TRUE(q.txA(f, 300));              // seq 2: pending
  const uint16_t seqs2[1] = {2};
  const uint8_t masks2[1] = {0x01};
  uint8_t nak2[16];
  const size_t n2 = flr::l2EncodeNak(seqs2, masks2, 1, nak2, sizeof(nak2));
  q.ta.now = 5;
  q.sa.onPdu(nak2, n2, 5);
  q.tickA(6);
  TEST_ASSERT_EQUAL_UINT32(0, q.sa.stats().txRetries);
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(q.ta, 2).size());
}

// 6. P-25 and P-26, end to end. A is paced like the FLRC transport (one
//    frame in flight, 3 ms after an ACK) and fragments at the FLRC
//    budget (121: MTU 127 minus the 6-byte PDU overhead) with the
//    6-byte minimum; B keeps the defaults. Three FLRC-shaped frames
//    written back-to-back arrive byte-exact and A never has two frames
//    started.
static void test_paced_pair_delivers_with_one_frame_in_flight() {
  PacingNode n; n.init(1, 3, 121, 6);
  static const size_t lens[3] = {124, 247, 512};
  static uint8_t frames[3][flr::L3_MAX];
  for (size_t k = 0; k < 3; ++k) {
    fillFrame(frames[k], lens[k], (uint8_t)(k * 31));
    TEST_ASSERT_TRUE(n.txA(frames[k], lens[k]));   // 2 and 3 wait
  }
  ASSERT_SENDS(dataSends(n.ta, 1), {0, 0, 0}, {0, 1, 0});   // 124 = 122 + 2
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 2).size());
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 3).size());
  n.run(40);
  TEST_ASSERT_EQUAL_UINT32(3, (uint32_t)n.delivered.size());
  for (size_t k = 0; k < 3 && k < n.delivered.size(); ++k) {
    TEST_ASSERT_EQUAL_UINT32((uint32_t)lens[k],
                             (uint32_t)n.delivered[k].size());
    TEST_ASSERT_EQUAL_UINT8_ARRAY(frames[k], n.delivered[k].data(),
                                  (uint32_t)lens[k]);
  }
  // Each frame starts 3 ms after A processed the ACK of the one before
  // (processed at 2 and 6): 124 = 121 + 5, 247 = 121 + 121 + 7, 512 =
  // 121 * 4 + 30 (the wire lengths carry the 2-byte frame trailer).
  ASSERT_SENDS(dataSends(n.ta, 2), {5, 0, 0}, {5, 1, 0}, {5, 2, 0});
  ASSERT_SENDS(dataSends(n.ta, 3), {9, 0, 0}, {9, 1, 0}, {9, 2, 0}, {9, 3, 0},
               {9, 4, 0});
  TEST_ASSERT_EQUAL_UINT32(10, n.sa.stats().txFrags);
  TEST_ASSERT_EQUAL_UINT32(0, n.tracker.maxOpen);         // never two started
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);
  TEST_ASSERT_EQUAL_UINT32(0, n.sb.stats().metaConflict);
}

// 7. P-28. The transport's send-failure flag belongs to a frame it was handed.
//    A frame that has not started never takes that retry.
static void test_send_failure_touches_started_frame_only() {
  static uint8_t f[4], g[4];
  fillFrame(f, 4, 0); fillFrame(g, 4, 1);
  uint8_t ack[8];
  const size_t an = flr::l2EncodeAck(1, 0, ack, sizeof(ack));

  PacingNode n; n.init(1);
  TEST_ASSERT_TRUE(n.txA(f, 4));     // seq 1: started at 0
  TEST_ASSERT_TRUE(n.txA(g, 4));     // seq 2: pending
  n.ta.now = 2;
  n.sa.onPdu(ack, an, 2);  // seq 1 is ACKed before the flag is consumed
  n.sa.onTransportSendFailed(3);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);
  ASSERT_SENDS(dataSends(n.ta), {0, 0, 0});
  n.tickA(4);                        // frame 2 starts later, whole and fresh
  const std::vector<Send> d = dataSends(n.ta);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)d.size());
  TEST_ASSERT_EQUAL_UINT16(2, d[1].seq);
  TEST_ASSERT_EQUAL_UINT32(4, d[1].t);
  TEST_ASSERT_EQUAL_UINT8(0, d[1].retry);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txRetries);

  PacingNode m; m.init(1);
  TEST_ASSERT_TRUE(m.txA(f, 4));     // seq 1: started
  TEST_ASSERT_TRUE(m.txA(g, 4));     // seq 2: pending
  m.ta.now = 1;
  m.sa.onTransportSendFailed(1);     // the started frame takes retry #1
  const std::vector<Send> e = dataSends(m.ta);
  TEST_ASSERT_EQUAL_UINT32(2, (uint32_t)e.size());
  TEST_ASSERT_EQUAL_UINT16(1, e[0].seq);
  TEST_ASSERT_EQUAL_UINT16(1, e[1].seq);
  TEST_ASSERT_EQUAL_UINT8(1, e[1].retry);
  TEST_ASSERT_EQUAL_UINT32(1, m.sa.stats().txRetries);
  // ... and the pending frame is left alone.
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(m.ta, 2).size());
}

// 8. P-19b under pacing (replaces the old wedge characterisation: the
//    resync of section 5.4 makes the receiver reset unnecessary). A
//    sender that reboots alone with a FULL window plus a FULL backlog
//    (12 frames queued at the reset) resyncs from the peer's ACK and
//    delivers all 12 in order — with the default limits and with the
//    FLRC pacing knobs (one frame in flight, 3 ms turnaround).
static void test_sender_reset_full_window_and_backlog() {
  static uint8_t f[20];
  for (int i = 0; i < 20; ++i) f[i] = (uint8_t)(i * 3 + 1);

  PacingNode n; n.init();
  for (int i = 0; i < 10; ++i) {              // healthy stream: cum 10
    f[0] = (uint8_t)i;
    TEST_ASSERT_TRUE(n.txA(f, 20));
    n.run(n.curT + 20);
  }
  TEST_ASSERT_EQUAL_UINT32(10, (uint32_t)n.delivered.size());
  n.sa.begin(&n.ta, n.curT);                  // the sender reboots alone
  for (int i = 0; i < 12; ++i) {              // 8 window + 4 backlog
    f[0] = (uint8_t)(50 + i);
    TEST_ASSERT_TRUE(n.txA(f, 20));
  }
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txWindowOverflow);
  n.run(n.curT + 800);
  TEST_ASSERT_EQUAL_UINT32(22, (uint32_t)n.delivered.size());
  for (int i = 0; i < 12; ++i) {
    f[0] = (uint8_t)(50 + i);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(f, n.delivered[10 + i].data(), 20);
  }
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txDropped);

  PacingNode m; m.init(1, 3);                 // FLRC-style pacing knobs
  for (int i = 0; i < 10; ++i) {
    f[0] = (uint8_t)i;
    TEST_ASSERT_TRUE(m.txA(f, 20));
    m.run(m.curT + 20);
  }
  TEST_ASSERT_EQUAL_UINT32(10, (uint32_t)m.delivered.size());
  m.sa.begin(&m.ta, m.curT);                  // reboot alone, 12 queued
  for (int i = 0; i < 12; ++i) {
    f[0] = (uint8_t)(50 + i);
    TEST_ASSERT_TRUE(m.txA(f, 20));
  }
  m.run(m.curT + 3000);
  TEST_ASSERT_EQUAL_UINT32(22, (uint32_t)m.delivered.size());
  TEST_ASSERT_EQUAL_UINT32(0, m.sa.stats().txDropped);
}

// 9. P-25. Backlog promotion under pacing: the 9th frame parks in the backlog
//    as before. Promoted into the window it stays pending while an older
//    frame is in flight, and each frame starts only after the previous
//    one is ACKed.
static void test_backlog_promotion_waits_under_pacing() {
  PacingNode n; n.init(1);
  static uint8_t f[4]; fillFrame(f, 4, 0);
  for (int i = 0; i < 9; ++i) TEST_ASSERT_TRUE(n.txA(f, 4));  // 1..8, 9 parked
  TEST_ASSERT_EQUAL_UINT32(9, n.sa.stats().txFrames);
  TEST_ASSERT_EQUAL_UINT32(0, n.sa.stats().txWindowOverflow);
  ASSERT_SENDS(dataSends(n.ta), {0, 0, 0});
  TEST_ASSERT_EQUAL_UINT32(1, n.sa.stats().txFrags);
  uint8_t ack[8];
  for (uint16_t cum = 1; cum <= 8; ++cum) {
    const size_t an = flr::l2EncodeAck(cum, 0, ack, sizeof(ack));
    n.ta.now = (uint32_t)(2 * cum - 1);
    n.sa.onPdu(ack, an, n.ta.now);  // retires seq `cum` in pump context
    // The next frame does not start inside onPdu.
    TEST_ASSERT_EQUAL_UINT32(cum, (uint32_t)dataSends(n.ta).size());
    n.tickA((uint32_t)(2 * cum));
    const std::vector<Send> d = dataSends(n.ta);
    TEST_ASSERT_EQUAL_UINT32(cum + 1, (uint32_t)d.size());
    TEST_ASSERT_EQUAL_UINT16((uint16_t)(cum + 1), d.back().seq);  // in order
    TEST_ASSERT_EQUAL_UINT32((uint32_t)(2 * cum), d.back().t);
  }
  TEST_ASSERT_EQUAL_UINT32(9, n.sa.stats().txFrags);
}

// 10. P-25. FIFO: a frame the host writes between an ACK and the next tick
//     starts behind the frames already waiting, never ahead of them.
static void test_new_frame_waits_behind_older_pending_frames() {
  PacingNode n; n.init(1);  // no turnaround: the ACK alone frees the turn
  static uint8_t f[4], g[4], h[4];
  fillFrame(f, 4, 0); fillFrame(g, 4, 1); fillFrame(h, 4, 2);
  uint8_t ack[8];
  TEST_ASSERT_TRUE(n.txA(f, 4));     // seq 1: started at 0
  TEST_ASSERT_TRUE(n.txA(g, 4));     // seq 2: pending
  size_t an = flr::l2EncodeAck(1, 0, ack, sizeof(ack));
  n.ta.now = 1;
  n.sa.onPdu(ack, an, 1);            // seq 1 retired in pump context
  n.curT = 2;
  TEST_ASSERT_TRUE(n.txA(h, 4));     // seq 3, written before the next tick
  ASSERT_SENDS(dataSends(n.ta, 2), {2, 0, 0});  // the OLDER frame goes out
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 3).size());
  an = flr::l2EncodeAck(2, 0, ack, sizeof(ack));
  n.ta.now = 3;
  n.sa.onPdu(ack, an, 3);
  n.curT = 4;
  TEST_ASSERT_TRUE(n.txA(f, 4));     // seq 4
  ASSERT_SENDS(dataSends(n.ta, 3), {4, 0, 0});
  TEST_ASSERT_EQUAL_UINT32(0, (uint32_t)dataSends(n.ta, 4).size());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_defaults_hands_everything_over_at_once);
  RUN_TEST(test_max_in_flight_1_holds_second_frame_until_ack);
  RUN_TEST(test_peer_turnaround_holds_next_frame_for_3ms);
  RUN_TEST(test_pending_frame_ignores_retry_ladder);
  RUN_TEST(test_nak_retransmit_waits_for_peer_turnaround);
  RUN_TEST(test_paced_pair_delivers_with_one_frame_in_flight);
  RUN_TEST(test_send_failure_touches_started_frame_only);
  RUN_TEST(test_sender_reset_full_window_and_backlog);
  RUN_TEST(test_backlog_promotion_waits_under_pacing);
  RUN_TEST(test_new_frame_waits_behind_older_pending_frames);
  return UNITY_END();
}
