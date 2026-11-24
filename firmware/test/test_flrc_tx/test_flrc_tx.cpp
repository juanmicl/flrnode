#include <unity.h>
#include <string.h>
#include "RadioLib.h"  // stub (native_flrc env: -I test/support)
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

// RadioLib 8's async startTransmit() reconfigures packet params and writes
// the shared TX/RX data buffer while the chip is still in RX; its blocking
// transmit() leaves RX first. The transport must do the same BEFORE
// staging (bench 2026-11-24: this was not the cause of the bridge loss).
static void tx_leaves_rx_before_staging() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t f[8] = {0};
  TEST_ASSERT_TRUE(t.send(f, 8));
  const unsigned before = radiolib_stub::callCount;
  t.pump();  // pop head + LBT Go + TX
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(before + 2, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("start_transmit",
                           radiolib_stub::log[radiolib_stub::callCount - 1]);
  TEST_ASSERT_EQUAL_STRING("standby",
                           radiolib_stub::log[radiolib_stub::callCount - 2]);
}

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
    t.pump();  // services TX_DONE: finish + re-arm + TX bookkeeping
    TEST_ASSERT_EQUAL_UINT32(before + 3, radiolib_stub::callCount);
    TEST_ASSERT_EQUAL_STRING(
        "finish_transmit", radiolib_stub::log[radiolib_stub::callCount - 3]);
    TEST_ASSERT_EQUAL_STRING(
        "start_receive", radiolib_stub::log[radiolib_stub::callCount - 1]);
    // Next fragment only after the turnaround hold: let the clock run.
    radiolib_stub::nowMs += flr::kFlrcTurnaroundMs;
  }
  TEST_ASSERT_EQUAL_UINT32(5, logCountOf("start_transmit"));
  TEST_ASSERT_EQUAL_UINT32(5, logCountOf("finish_transmit"));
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
  TEST_ASSERT_EQUAL_UINT32(0, logCountOf("start_transmit"));
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().lbtGiveup);
  t.pump();  // attempt 8 -> GiveUp
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().lbtGiveup);
  TEST_ASSERT_FALSE(t.takeSendFailed());  // never burns an ARQ retry
  TEST_ASSERT_EQUAL_UINT32(0, logCountOf("start_transmit"));  // head kept
  radiolib_stub::instantRssi = -80;  // channel clears
  t.pump();                          // fresh budget -> Go
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("start_transmit"));
  TEST_ASSERT_EQUAL_UINT32(6, radiolib_stub::txLen);
  TEST_ASSERT_EQUAL_UINT8(0xAB, radiolib_stub::txBuf[0]);  // same frame
}

static void start_transmit_error_sets_flag() {
  flr::FlrcTransport t;
  beginOk(t);
  radiolib_stub::startTransmitResult = RADIOLIB_ERR_INVALID_FREQUENCY;
  uint8_t f[6] = {9, 9, 9, 9, 9, 9};  // kFlrcMinFrame: 4 B is refused now
  TEST_ASSERT_TRUE(t.send(f, 6));
  t.pump();  // radio error -> flag set (non-bridge: requeued + txRetry)
  TEST_ASSERT_TRUE(t.takeSendFailed());
  TEST_ASSERT_FALSE(t.takeSendFailed());           // consumed once
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().txFail);   // counted at take
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().txRetry);  // ping-pong requeue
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
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("start_transmit"));
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_TX_DONE;
  radiolib_stub::fireDio1();
  radiolib_stub::nowMs = doneAt;
  t.pump();  // services TX_DONE: finish + re-arm + bookkeeping
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("start_transmit"));  // same pump
  radiolib_stub::nowMs = doneAt + flr::kFlrcTurnaroundMs - 1;
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("start_transmit"));  // still held
  radiolib_stub::nowMs = doneAt + flr::kFlrcTurnaroundMs;
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(2, logCountOf("start_transmit"));  // goes out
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
  TEST_ASSERT_EQUAL_UINT32(before + 2, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("start_transmit",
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
  t.pump();  // services TX_DONE (nowMs 0): hold until 2
  radiolib_stub::instantRssi = -50;  // channel busy by the time we may send
  radiolib_stub::nowMs = 1;
  t.pump();  // held: no LBT probe on a busy channel
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("start_transmit"));
  radiolib_stub::nowMs = 2;
  t.pump();  // hold over -> attempt 0: Backoff (rng 0 -> 1 ms)
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("start_transmit"));
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().lbtGiveup);
  t.pump();  // same clock: mid-backoff, nothing started
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("start_transmit"));
  for (int i = 0; i < 7; ++i) {  // attempts 1-7: Backoff
    radiolib_stub::nowMs += 2;    // cross the backoff window
    t.pump();
  }
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().lbtGiveup);  // 8 backoffs so far
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("start_transmit"));
  radiolib_stub::nowMs += 2;
  t.pump();  // attempt 8 -> GiveUp
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().lbtGiveup);
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("start_transmit"));  // head kept
  radiolib_stub::instantRssi = -80;  // channel clears
  radiolib_stub::nowMs += 2;
  t.pump();                          // fresh budget -> Go
  TEST_ASSERT_EQUAL_UINT32(2, logCountOf("start_transmit"));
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
  TEST_ASSERT_EQUAL_UINT32(0, logCountOf("start_transmit"));
  t.pump();  // same clock (nowMs still 0)
  TEST_ASSERT_EQUAL_UINT32(1, logCountOf("start_transmit"));
  TEST_ASSERT_EQUAL_UINT8(0xA5, radiolib_stub::txBuf[0]);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(flrc_send_128_rejected);
  RUN_TEST(fifo_depth_8);
  RUN_TEST(tx_leaves_rx_before_staging);
  RUN_TEST(flrc_tx_burst_order);
  RUN_TEST(flrc_lbt_giveup_keeps_frame);
  RUN_TEST(start_transmit_error_sets_flag);
  RUN_TEST(tx_hold_after_tx_done);
  RUN_TEST(tx_hold_across_millis_wrap);
  RUN_TEST(first_tx_not_delayed);
  RUN_TEST(tx_hold_keeps_lbt_budget);
  RUN_TEST(rx_does_not_hold_tx);
  return UNITY_END();
}
