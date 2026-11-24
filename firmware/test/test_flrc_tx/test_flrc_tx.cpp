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

// RadioLib 8 leaves the chip in RX while startTransmit() stages the packet
// (only its blocking transmit() calls standby() first), and TX and RX share
// the data buffer: a packet arriving mid-staging lands on top of the
// outgoing one (bench 2026-11-24: the far end's ACK/NAK bytes showed up in
// place of each data header). The transport must leave RX BEFORE staging.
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
    TEST_ASSERT_EQUAL_UINT32(before + 2, radiolib_stub::callCount);
    TEST_ASSERT_EQUAL_STRING(
        "finish_transmit", radiolib_stub::log[radiolib_stub::callCount - 2]);
    TEST_ASSERT_EQUAL_STRING(
        "start_receive", radiolib_stub::log[radiolib_stub::callCount - 1]);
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
  uint8_t f[4] = {9, 9, 9, 9};
  TEST_ASSERT_TRUE(t.send(f, 4));
  t.pump();  // radio error -> flag set (non-bridge: requeued + txRetry)
  TEST_ASSERT_TRUE(t.takeSendFailed());
  TEST_ASSERT_FALSE(t.takeSendFailed());           // consumed once
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().txFail);   // counted at take
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().txRetry);  // ping-pong requeue
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(flrc_send_128_rejected);
  RUN_TEST(fifo_depth_8);
  RUN_TEST(tx_leaves_rx_before_staging);
  RUN_TEST(flrc_tx_burst_order);
  RUN_TEST(flrc_lbt_giveup_keeps_frame);
  RUN_TEST(start_transmit_error_sets_flag);
  return UNITY_END();
}
