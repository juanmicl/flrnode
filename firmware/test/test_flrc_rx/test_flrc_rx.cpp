#include <unity.h>
#include <string.h>
#include "RadioLib.h"  // stub (native_flrc env: -I test/support)
#include "transport/flrc_transport.h"

static uint8_t g_buf[64];
static size_t g_len = 0;
static int16_t g_rssi = 0;

static void frameCb(void*, const uint8_t* d, size_t n, int16_t r) {
  if (n > sizeof(g_buf)) n = sizeof(g_buf);
  memcpy(g_buf, d, n);
  g_len = n;
  g_rssi = r;
}

static void beginOk(flr::FlrcTransport& t) {
  radiolib_stub::resetStub();
  g_len = 0;
  g_rssi = 0;
  TEST_ASSERT_TRUE(t.begin());
  t.onFrame(frameCb, nullptr);
}

static void rx_good_frame() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t pkt[11];
  for (int i = 0; i < 11; ++i) pkt[i] = (uint8_t)(i * 9 + 1);
  radiolib_stub::injectRx(11, pkt);
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE |
                            RADIOLIB_SX128X_IRQ_HEADER_VALID;
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(11, g_len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(pkt, g_buf, 11);
  TEST_ASSERT_EQUAL_INT16(-71, g_rssi);  // packet RSSI (stub default)
  TEST_ASSERT_EQUAL_INT16(-71, t.stats().lastRssi);
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().rx);
}

static void rx_crc_error_dropped() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t pkt[6] = {1, 2, 3, 4, 5, 6};
  radiolib_stub::injectRx(6, pkt);
  radiolib_stub::irqFlags =
      RADIOLIB_SX128X_IRQ_RX_DONE | RADIOLIB_SX128X_IRQ_HEADER_VALID |
      RADIOLIB_SX128X_IRQ_CRC_ERROR;
  const unsigned before = radiolib_stub::callCount;
  radiolib_stub::fireDio1();
  // The drop path must RE-ARM RX from inside the ISR via the public
  // clear path: exactly two new stub calls (finish_transmit clears the
  // flags, start_receive re-arms — clearIrqStatus is protected in
  // RadioLib 8.0.0). Without the count check the test would pass
  // vacuously pre-implementation.
  TEST_ASSERT_EQUAL_UINT32(before + 2, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("finish_transmit",
                           radiolib_stub::log[radiolib_stub::callCount - 2]);
  TEST_ASSERT_EQUAL_STRING("start_receive",
                           radiolib_stub::log[radiolib_stub::callCount - 1]);
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(0, g_len);  // nothing delivered
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().rx);
}

static void rx_ring_overflow() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t pkt[4] = {7, 7, 7, 7};
  for (int i = 0; i < 9; ++i) {  // 8 usable slots -> the 9th overflows
    radiolib_stub::injectRx(4, pkt);
    radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE |
                              RADIOLIB_SX128X_IRQ_HEADER_VALID;
    radiolib_stub::fireDio1();
  }
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(8, t.stats().rx);  // the 8 that fit
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, t.stats().ringOverflow);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(rx_good_frame);
  RUN_TEST(rx_crc_error_dropped);
  RUN_TEST(rx_ring_overflow);
  return UNITY_END();
}
