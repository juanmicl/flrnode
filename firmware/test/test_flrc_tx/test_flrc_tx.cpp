#include <unity.h>
#include <string.h>
#include "RadioLib.h"  // stub (native_flrc env: -I test/support)
#include "core/arq_session.h"
#include "core/l2_pdu.h"
#include "transport/flrc_transport.h"

static unsigned logCountOf(const char* name) {
  unsigned n = 0;
  for (unsigned i = 0; i < radiolib_stub::callCount &&
                       i < radiolib_stub::kLogCap; ++i)
    if (strcmp(radiolib_stub::log[i], name) == 0) ++n;
  return n;
}

static void beginOk(flr::FlrcTransport& t) {
  radiolib_stub::resetStub();
  TEST_ASSERT_TRUE(t.begin());
}

static void flrc_send_128_rejected() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t big[128] = {0};
  const unsigned before = radiolib_stub::callCount;
  TEST_ASSERT_FALSE(t.send(big, sizeof(big)));  // 7-bit header wrap guard
  TEST_ASSERT_EQUAL_UINT32(before, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().txOk);
}

static void fifo_depth_8() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t f[8] = {0};
  for (int i = 0; i < 8; ++i) TEST_ASSERT_TRUE(t.send(f, 8));
  TEST_ASSERT_FALSE(t.send(f, 8));  // 9th: FIFO full (ARQ ladder recovers)
  TEST_ASSERT_EQUAL_UINT32(8, t.stats().txOk);
}

// RadioLib 8's chip-level primitives stage the TX straight from RX
// (bench 2026-12-04: no standby, no startTransmit detour); the exact
// sequence is pinned by tx_start_without_standby below.

static void flrc_tx_burst_order() {
  flr::FlrcTransport t;
  beginOk(t);  // stub default rssi -80: LBT Go on every decision
  for (int i = 0; i < 5; ++i) {
    uint8_t f[8];
    memset(f, (uint8_t)i, 8);
    TEST_ASSERT_TRUE(t.send(f, 8));
  }
  for (int i = 0; i < 5; ++i) {
    t.pump();  // pop head + LBT Go + startTransmit (one radio op/tick)
    TEST_ASSERT_EQUAL_UINT32(8, radiolib_stub::txLen);
    TEST_ASSERT_EQUAL_UINT8((uint8_t)i, radiolib_stub::txBuf[0]);
    const unsigned before = radiolib_stub::callCount;
    radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_TX_DONE;
    radiolib_stub::fireDio1();
    // Flag-only ISR: RadioLib calls never run in interrupt context.
    TEST_ASSERT_EQUAL_UINT32(before, radiolib_stub::callCount);
    t.pump();  // services TX_DONE: clear + re-arm + TX bookkeeping
    TEST_ASSERT_EQUAL_UINT32(before + 3, radiolib_stub::callCount);
    TEST_ASSERT_EQUAL_STRING(
        "clear_irq", radiolib_stub::log[radiolib_stub::callCount - 3]);
    TEST_ASSERT_EQUAL_STRING(
        "set_rx", radiolib_stub::log[radiolib_stub::callCount - 1]);
    // Next fragment only after the turnaround hold: let the clock run.
    radiolib_stub::nowMs += flr::kFlrcTurnaroundMs;
  }
  TEST_ASSERT_EQUAL_UINT32(5, logCountOf("set_tx"));
  TEST_ASSERT_EQUAL_UINT32(5, logCountOf("set_rx"));  // 5 TX_DONEs serviced
  TEST_ASSERT_EQUAL_UINT32(5, t.stats().txOk);
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().txFail);
}

static void flrc_lbt_giveup_keeps_frame() {
  flr::FlrcTransport t;
  beginOk(t);
  radiolib_stub::instantRssi = -50;  // busy channel
  uint8_t f[6] = {0xAB, 1, 2, 3, 4, 5};
  TEST_ASSERT_TRUE(t.send(f, 6));
  for (int i = 0; i < 8; ++i) {  // attempts 0-7: Backoff (rng 0 -> 1 ms)
    t.pump();
    radiolib_stub::nowMs += 2;    // cross the backoff window
  }
  TEST_ASSERT_EQUAL_UINT32(0, logCountOf("set_tx"));
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().lbtGiveup);
  t.pump();  // attempt 8 -> GiveUp
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().lbtGiveup);
  TEST_ASSERT_FALSE(t.takeSendFailed());  // never burns an ARQ retry
  TEST_ASSERT_EQUAL_UINT32(0, logCountOf("set_tx"));  // head kept
  radiolib_stub::instantRssi = -80;  // channel clears
  t.pump();                          // fresh budget -> Go
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("set_tx"));
  TEST_ASSERT_EQUAL_UINT32(6, radiolib_stub::txLen);
  TEST_ASSERT_EQUAL_UINT8(0xAB, radiolib_stub::txBuf[0]);  // same frame
}

static void tx_stage_error_sets_flag() {
  flr::FlrcTransport t;
  beginOk(t);
  radiolib_stub::writeBufferResult = RADIOLIB_ERR_INVALID_FREQUENCY;
  uint8_t f[6] = {9, 9, 9, 9, 9, 9};  // kFlrcMinFrame: 4 B is refused now
  TEST_ASSERT_TRUE(t.send(f, 6));
  t.pump();  // radio error -> flag set (non-bridge: requeued + txRetry)
  TEST_ASSERT_TRUE(t.takeSendFailed());
  TEST_ASSERT_FALSE(t.takeSendFailed());           // consumed once
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().txFail);   // counted at take
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().txRetry);  // ping-pong requeue
}

// ---- failed TX staging: the radio must not be left deaf ----

// A staging call that fails (here write_buffer): non-bridge builds
// requeue the frame and the error path re-arms RX.
static void failedStartTx(flr::FlrcTransport& t) {
  beginOk(t);
  radiolib_stub::writeBufferResult = RADIOLIB_ERR_INVALID_FREQUENCY;
  uint8_t f[6] = {9, 9, 9, 9, 9, 9};
  TEST_ASSERT_TRUE(t.send(f, 6));
  t.pump();  // var_len -> write_buffer error -> armRx_
}

// A staging error leaves the chip wherever the partial staging put it;
// the error path must bring it back to continuous RX.
static void tx_stage_error_rearms_rx() {
  flr::FlrcTransport t;
  failedStartTx(t);
  TEST_ASSERT_EQUAL_STRING("var_len_127",
                           radiolib_stub::log[radiolib_stub::callCount - 2]);
  TEST_ASSERT_EQUAL_STRING("set_rx",
                           radiolib_stub::log[radiolib_stub::callCount - 1]);
}

struct RxCap {
  uint8_t b[64];
  size_t len = 0;
};
static void capCb(void* ctx, const uint8_t* d, size_t n, int16_t) {
  auto* c = static_cast<RxCap*>(ctx);
  if (n > sizeof(c->b)) n = sizeof(c->b);
  memcpy(c->b, d, n);
  c->len = n;
}

// ...and the radio really listens: the next frame arrives with its bytes.
static void radio_listens_after_tx_stage_error() {
  flr::FlrcTransport t;
  RxCap cap;
  failedStartTx(t);
  t.onFrame(capCb, &cap);
  uint8_t pkt[20];
  for (int i = 0; i < 20; ++i) pkt[i] = (uint8_t)(i * 9 + 1);
  radiolib_stub::injectRx(20, pkt);  // longer than the failed TX frame
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(20, cap.len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(pkt, cap.b, 20);
}

// Airtime is summed in microseconds and only reported in milliseconds.
// Truncated per TX, a 127-byte frame (5693 us) counted 5 ms and lost
// 0.69 ms every time; a 6-byte ACK counted nothing at all.
static void airtime_accumulates_in_microseconds() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t f[127];
  memset(f, 0x5A, sizeof(f));
  for (int i = 0; i < 2; ++i) {
    TEST_ASSERT_TRUE(t.send(f, sizeof(f)));
    t.pump();  // TX starts
    radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_TX_DONE;
    radiolib_stub::fireDio1();
    t.pump();  // TX_DONE bookkeeping
    if (i == 0) TEST_ASSERT_EQUAL_UINT32(5, t.stats().airtimeMs);  // 5693 us
    radiolib_stub::nowMs += flr::kFlrcTurnaroundMs;  // hold over for the next
  }
  TEST_ASSERT_EQUAL_UINT32(11, t.stats().airtimeMs);  // 2 x 5693 us, not 10
}

// ---- turnaround hold (kFlrcTurnaroundMs): TX_DONE holds the NEXT TX ----

// One TX with its TX_DONE serviced at stub clock doneAt, the next frame
// already queued: it must not start in the pump that serviced TX_DONE,
// nor at doneAt + kFlrcTurnaroundMs - 1, and it must start once
// kFlrcTurnaroundMs has elapsed. doneAt is uint32_t clock arithmetic:
// it may sit right on the millis() wrap.
static void assertTurnaroundHold(uint32_t doneAt) {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t f[8] = {0};
  TEST_ASSERT_TRUE(t.send(f, 8));
  TEST_ASSERT_TRUE(t.send(f, 8));
  radiolib_stub::nowMs = doneAt - 10;
  t.pump();  // first TX starts
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("set_tx"));
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_TX_DONE;
  radiolib_stub::fireDio1();
  radiolib_stub::nowMs = doneAt;
  t.pump();  // services TX_DONE: clear + re-arm + bookkeeping
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("set_tx"));  // same pump
  radiolib_stub::nowMs = doneAt + flr::kFlrcTurnaroundMs - 1;
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("set_tx"));  // still held
  radiolib_stub::nowMs = doneAt + flr::kFlrcTurnaroundMs;
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(2, logCountOf("set_tx"));  // goes out
}

// The far end needs ~2-2.5 ms after a frame before it listens again
// (bench 2026-11-24/25, bridge at 260 kbps): without a hold the next
// fragment of a burst went on air while it was still deaf.
static void tx_hold_after_tx_done() {
  assertTurnaroundHold(1000);
}

// Same hold across the millis() wrap: neither lost nor stretched.
static void tx_hold_across_millis_wrap() {
  assertTurnaroundHold(0xFFFFFFFFu);
}

// Only a TX_DONE holds. The first TX goes out in the pump that pops it,
// whatever the clock says: 24.8 days up is where a bare "deadline 0"
// would read as a hold until millis() wraps back to zero.
static void first_tx_not_delayed() {
  flr::FlrcTransport t;
  beginOk(t);
  radiolib_stub::nowMs = 0x80000000u;
  uint8_t f[8] = {0};
  TEST_ASSERT_TRUE(t.send(f, 8));
  const unsigned before = radiolib_stub::callCount;
  t.pump();  // pop head + LBT Go + TX
  TEST_ASSERT_EQUAL_UINT32(before + 5, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("set_tx",
                           radiolib_stub::log[radiolib_stub::callCount - 1]);
}

// The hold spends no LBT budget and loses no backoff: once it is over
// the next decision is attempt 0, a Backoff schedules the retry, the
// frame stays queued and the give-up ladder still takes all 8 backoffs.
static void tx_hold_keeps_lbt_budget() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t f[8] = {0};
  TEST_ASSERT_TRUE(t.send(f, 8));
  TEST_ASSERT_TRUE(t.send(f, 8));
  t.pump();  // first TX starts (nowMs 0)
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_TX_DONE;
  radiolib_stub::fireDio1();
  t.pump();  // services TX_DONE (nowMs 0): hold until kFlrcTurnaroundMs
  radiolib_stub::instantRssi = -50;  // channel busy by the time we may send
  radiolib_stub::nowMs = flr::kFlrcTurnaroundMs - 1;
  t.pump();  // held: no LBT probe on a busy channel
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("set_tx"));
  radiolib_stub::nowMs = flr::kFlrcTurnaroundMs;
  t.pump();  // hold over -> attempt 0: Backoff (rng 0 -> 1 ms)
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("set_tx"));
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().lbtGiveup);
  t.pump();  // same clock: mid-backoff, nothing started
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("set_tx"));
  for (int i = 0; i < 7; ++i) {  // attempts 1-7: Backoff
    radiolib_stub::nowMs += 2;    // cross the backoff window
    t.pump();
  }
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().lbtGiveup);  // 8 backoffs so far
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("set_tx"));
  radiolib_stub::nowMs += 2;
  t.pump();  // attempt 8 -> GiveUp
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().lbtGiveup);
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("set_tx"));  // head kept
  radiolib_stub::instantRssi = -80;  // channel clears
  radiolib_stub::nowMs += 2;
  t.pump();                          // fresh budget -> Go
  TEST_ASSERT_EQUAL_UINT32(2, logCountOf("set_tx"));
  TEST_ASSERT_EQUAL_UINT8(0, radiolib_stub::txBuf[0]);  // the queued frame
}

// RX callback as the bridge uses it: queue the reply straight away.
static void replyCb(void* ctx, const uint8_t*, size_t, int16_t) {
  static const uint8_t ack[6] = {0xA5, 0, 0, 0, 0, 0};
  static_cast<flr::FlrcTransport*>(ctx)->send(ack, sizeof(ack));
}

// Only TX_DONE holds, never an RX: the ACK a frame triggers goes out in
// the very next pump, same millisecond, to land in the far end's gap.
static void rx_does_not_hold_tx() {
  flr::FlrcTransport t;
  beginOk(t);
  t.onFrame(replyCb, &t);
  const uint8_t pkt[6] = {1, 2, 3, 4, 5, 6};
  radiolib_stub::injectRx(6, pkt);
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;
  radiolib_stub::fireDio1();
  t.pump();  // RX serviced + delivered; the reply is queued in the drain
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().rx);
  TEST_ASSERT_EQUAL_UINT32(0, logCountOf("set_tx"));
  t.pump();  // same clock (nowMs still 0)
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("set_tx"));
  TEST_ASSERT_EQUAL_UINT8(0xA5, radiolib_stub::txBuf[0]);
}

// ---- pins: behaviour that is right today and must stay that way ----

// A DIO1 edge latched with no IRQ flag set, while a TX is in flight, is
// a no-op: no RadioLib call beyond the status read, the TX stays in
// flight and its bookkeeping runs exactly once, on the real TX_DONE.
static void no_flag_latch_is_a_noop() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t f[127];
  memset(f, 0x5A, sizeof(f));
  TEST_ASSERT_TRUE(t.send(f, sizeof(f)));
  TEST_ASSERT_TRUE(t.send(f, sizeof(f)));
  t.pump();  // TX 1 starts
  const unsigned before = radiolib_stub::callCount;
  radiolib_stub::irqFlags = 0;
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(before, radiolib_stub::callCount);  // nothing
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("set_tx"));           // in flight
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().airtimeMs);            // not booked
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_TX_DONE;
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(5, t.stats().airtimeMs);  // booked once: 5693 us
}

// Protocol v2: the ACK is 6 bytes by construction (header 4 + CRC 2),
// exactly the FLRC minimum, so nothing is padded and send() takes it.
// The two live in different headers: if kFlrcMinFrame grew past 6,
// every ACK would be refused by send() — silently, since the return
// value is ignored.
static void padded_ack_clears_flrc_min_frame() {
  flr::FlrcTransport t;
  beginOk(t);
  TEST_ASSERT_EQUAL_UINT32(6, t.minFrameLen());
  uint8_t ack[6];
  TEST_ASSERT_EQUAL_UINT32(6, (uint32_t)flr::l2EncodeAck(1, 0, ack, 6));
  TEST_ASSERT_TRUE(t.send(ack, 6));   // exactly at the minimum: accepted
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().txOk);
  flr::ArqSession s;
  s.begin(&t, 0);
  flr::L2Pdu h{};  // one-fragment DATA frame
  h.ftype = flr::L2_DATA_FRAG;
  h.seq = 1;
  h.fragCnt = 1;
  // 6 frame bytes + a valid trailer, like any sender's fragment.
  uint8_t pl[8] = {0};
  const uint16_t c = (uint16_t)flr::l2Crc16(pl, 6);
  pl[6] = (uint8_t)(c >> 8);
  pl[7] = (uint8_t)c;
  uint8_t pdu[16];
  const size_t n = flr::l2Encode(h, pl, sizeof(pl), pdu, sizeof(pdu));
  TEST_ASSERT_TRUE(n > 0);
  s.onPdu(pdu, n, 0);  // slot completes -> ACK
  TEST_ASSERT_EQUAL_UINT32(1, s.stats().ackSent);  // send() took it
  TEST_ASSERT_EQUAL_UINT32(2, t.stats().txOk);     // 6 bytes, in the FIFO
}

// P-38. A full-budget fragment (kFlrcMtuPayload bytes of payload) is a
// 127-byte PDU on the wire and the transport takes it.
static void test_max_fragment_fits_flrc_frame() {
  flr::FlrcTransport t;
  beginOk(t);
  flr::L2Pdu h{};
  h.ftype = flr::L2_DATA_FRAG;
  h.seq = 7;
  h.fragCnt = 5;
  static uint8_t pl[121];
  for (size_t i = 0; i < sizeof(pl); ++i) pl[i] = (uint8_t)i;
  uint8_t pdu[128];
  const size_t n = flr::l2Encode(h, pl, flr::kFlrcMtuPayload, pdu,
                                 sizeof(pdu));
  TEST_ASSERT_EQUAL_UINT32(127, (uint32_t)n);  // 4 + 121 + 2
  TEST_ASSERT_TRUE(t.send(pdu, n));
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().txOk);
}

// ---- fast TX path (bench 2026-12-04): stage straight from RX ----

// TX_DONE service: clear the flags, restore the RX max length, restart
// RX with set_rx. Exactly three transactions, no standby, no
// finish_transmit, no start_receive; the chip ends in RX.
static void tx_done_rearm_without_standby() {
  flr::FlrcTransport t;
  beginOk(t);
  const uint8_t f[13] = {0xEE};
  TEST_ASSERT_TRUE(t.send(f, sizeof(f)));
  t.pump();  // TX staged straight from RX
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_TX_DONE;
  const unsigned before = radiolib_stub::callCount;
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(before + 3, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("clear_irq", radiolib_stub::log[before]);
  TEST_ASSERT_EQUAL_STRING("var_len_127", radiolib_stub::log[before + 1]);
  TEST_ASSERT_EQUAL_UINT32(127, radiolib_stub::varLenMax);
  TEST_ASSERT_EQUAL_STRING("set_rx", radiolib_stub::log[before + 2]);
  TEST_ASSERT_EQUAL_STRING("rx", radiolib_stub::chipMode);
  TEST_ASSERT_EQUAL_UINT32(0, logCountOf("standby"));
  TEST_ASSERT_EQUAL_UINT32(0, logCountOf("finish_transmit"));
  // start_receive only once: begin()'s initial continuous RX. The
  // TX_DONE service itself never restarts RX through it.
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("start_receive"));
}

// The Go branch stages the frame without leaving RX: the LBT probe, the
// frame length written into packet params, the payload into the chip's
// buffer, flags cleared, then set_tx. No standby, no start_transmit.
static void tx_start_without_standby() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t f[8] = {0xC3, 1, 2, 3, 4, 5, 6, 7};
  TEST_ASSERT_TRUE(t.send(f, sizeof(f)));
  const unsigned before = radiolib_stub::callCount;
  t.pump();  // pop head + LBT Go + stage TX
  TEST_ASSERT_EQUAL_UINT32(before + 5, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("get_rssi", radiolib_stub::log[before]);
  TEST_ASSERT_EQUAL_STRING("var_len_127", radiolib_stub::log[before + 1]);
  TEST_ASSERT_EQUAL_UINT32(8, radiolib_stub::varLenMax);  // its own length
  TEST_ASSERT_EQUAL_STRING("write_buffer", radiolib_stub::log[before + 2]);
  TEST_ASSERT_EQUAL_UINT32(8, radiolib_stub::txLen);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f, radiolib_stub::txBuf, 8);
  TEST_ASSERT_EQUAL_STRING("clear_irq", radiolib_stub::log[before + 3]);
  TEST_ASSERT_EQUAL_STRING("set_tx", radiolib_stub::log[before + 4]);
  TEST_ASSERT_EQUAL_UINT32(0, logCountOf("standby"));
  TEST_ASSERT_EQUAL_UINT32(0, logCountOf("start_transmit"));
}

// The TX stages its own length into the chip's packet-length field and
// the TX_DONE re-arm stages the RX maximum back (bench 2026-11-24:
// startReceive left the TX length in, so longer frames stored nothing).
static void tx_sets_its_length_then_rx_max_is_restored() {
  flr::FlrcTransport t;
  beginOk(t);
  const uint8_t f[13] = {0xEE};
  TEST_ASSERT_TRUE(t.send(f, sizeof(f)));
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(13, radiolib_stub::varLenMax);  // TX length
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_TX_DONE;
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(127, radiolib_stub::varLenMax);  // RX max back
}

// Any staging error (write_buffer, and separately set_tx) takes the
// old send-failure path: flag set, and the chip back in RX via the
// re-arm (never left deaf).
static void fast_tx_error_takes_the_send_failure_path() {
  uint8_t f[6] = {9, 9, 9, 9, 9, 9};
  {  // write_buffer fails: set_tx never runs
    flr::FlrcTransport t;
    beginOk(t);
    radiolib_stub::writeBufferResult = RADIOLIB_ERR_INVALID_FREQUENCY;
    TEST_ASSERT_TRUE(t.send(f, sizeof(f)));
    t.pump();
    TEST_ASSERT_TRUE(t.takeSendFailed());
    TEST_ASSERT_FALSE(t.takeSendFailed());  // consumed once
    TEST_ASSERT_EQUAL_UINT32(0, logCountOf("set_tx"));
    TEST_ASSERT_EQUAL_STRING("rx", radiolib_stub::chipMode);
  }
  {  // set_tx fails after a clean stage
    flr::FlrcTransport t;
    beginOk(t);
    radiolib_stub::setTxResult = RADIOLIB_ERR_INVALID_FREQUENCY;
    TEST_ASSERT_TRUE(t.send(f, sizeof(f)));
    t.pump();
    TEST_ASSERT_TRUE(t.takeSendFailed());
    TEST_ASSERT_EQUAL_STRING("rx", radiolib_stub::chipMode);
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(flrc_send_128_rejected);
  RUN_TEST(fifo_depth_8);
  RUN_TEST(flrc_tx_burst_order);
  RUN_TEST(flrc_lbt_giveup_keeps_frame);
  RUN_TEST(tx_stage_error_sets_flag);
  RUN_TEST(tx_stage_error_rearms_rx);
  RUN_TEST(radio_listens_after_tx_stage_error);
  RUN_TEST(airtime_accumulates_in_microseconds);
  RUN_TEST(tx_hold_after_tx_done);
  RUN_TEST(tx_hold_across_millis_wrap);
  RUN_TEST(first_tx_not_delayed);
  RUN_TEST(tx_hold_keeps_lbt_budget);
  RUN_TEST(rx_does_not_hold_tx);
  RUN_TEST(no_flag_latch_is_a_noop);
  RUN_TEST(padded_ack_clears_flrc_min_frame);
  RUN_TEST(test_max_fragment_fits_flrc_frame);
  RUN_TEST(tx_done_rearm_without_standby);
  RUN_TEST(tx_start_without_standby);
  RUN_TEST(tx_sets_its_length_then_rx_max_is_restored);
  RUN_TEST(fast_tx_error_takes_the_send_failure_path);
  return UNITY_END();
}
