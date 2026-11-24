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

// The DIO1 ISR is flag-only: no RadioLib call may run in interrupt
// context (their SPI busy-waits call yield(), i.e. vPortYield(), which
// panics from an ISR). Nothing is delivered before pump() services it.
static void assertIsrMadeNoRadioCalls(unsigned before) {
  TEST_ASSERT_EQUAL_UINT32(before, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_UINT32(0, g_len);
}

// A good FLRC packet reports RX_DONE ALONE on the real chip:
// HEADER_VALID is not raised (bench 2026-11-24, t3s3_diag: flags 0x0002
// on every good frame). Requiring it dropped every valid frame.
static void rx_good_frame() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t pkt[11];
  for (int i = 0; i < 11; ++i) pkt[i] = (uint8_t)(i * 9 + 1);
  radiolib_stub::injectRx(11, pkt);
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;
  const unsigned before = radiolib_stub::callCount;
  radiolib_stub::fireDio1();
  assertIsrMadeNoRadioCalls(before);
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(11, g_len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(pkt, g_buf, 11);
  TEST_ASSERT_EQUAL_INT16(-71, g_rssi);  // packet RSSI (stub default)
  TEST_ASSERT_EQUAL_INT16(-71, t.stats().lastRssi);
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().rx);
  // ... and the service re-armed continuous RX via the public clear
  // path (clearIrqStatus is protected in RadioLib 8.0.0).
  TEST_ASSERT_EQUAL_STRING("finish_transmit",
                           radiolib_stub::log[radiolib_stub::callCount - 2]);
  TEST_ASSERT_EQUAL_STRING("start_receive",
                           radiolib_stub::log[radiolib_stub::callCount - 1]);
}

// Both drop paths: a corrupt payload (CRC) and a bad header. Each must
// re-arm RX (two stub calls) and deliver nothing.
static void rxDropCase(uint16_t badFlag) {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t pkt[6] = {1, 2, 3, 4, 5, 6};
  radiolib_stub::injectRx(6, pkt);
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE | badFlag;
  const unsigned before = radiolib_stub::callCount;
  radiolib_stub::fireDio1();
  assertIsrMadeNoRadioCalls(before);
  t.pump();
  // Exactly two new stub calls: finish_transmit clears the flags,
  // start_receive re-arms. Without the count check this would pass
  // vacuously if the frame were merely ignored.
  TEST_ASSERT_EQUAL_UINT32(before + 2, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("finish_transmit",
                           radiolib_stub::log[radiolib_stub::callCount - 2]);
  TEST_ASSERT_EQUAL_STRING("start_receive",
                           radiolib_stub::log[radiolib_stub::callCount - 1]);
  TEST_ASSERT_EQUAL_UINT32(0, g_len);  // nothing delivered
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().rx);
}

static void rx_crc_error_dropped() {
  rxDropCase(RADIOLIB_SX128X_IRQ_CRC_ERROR);
}

static void rx_header_error_dropped() {
  rxDropCase(RADIOLIB_SX128X_IRQ_HEADER_ERROR);
}

// One latch, one serviced packet: as long as pump() runs once per DIO1
// edge nothing piles up in the ring (9 packets -> 9 delivered, no
// overflow). The ISR itself never touches the ring any more.
static void rx_no_loss_at_pump_cadence() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t pkt[4] = {7, 7, 7, 7};
  for (int i = 0; i < 9; ++i) {
    radiolib_stub::injectRx(4, pkt);
    radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;
    radiolib_stub::fireDio1();
    t.pump();
  }
  TEST_ASSERT_EQUAL_UINT32(9, t.stats().rx);
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().ringOverflow);
}

// A second DIO1 edge before pump() coalesces into the same latch: the
// chip holds one packet per interrupt, so the service reads exactly
// one frame. This pins the "one packet per pump" contract the bridge
// loop relies on (and documents why pump() must run every iteration).
static void rx_latch_coalesces_until_serviced() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t pkt[4] = {7, 7, 7, 7};
  radiolib_stub::injectRx(4, pkt);
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;
  radiolib_stub::fireDio1();
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().rx);
  t.pump();  // nothing left latched
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().rx);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(rx_good_frame);
  RUN_TEST(rx_crc_error_dropped);
  RUN_TEST(rx_header_error_dropped);
  RUN_TEST(rx_no_loss_at_pump_cadence);
  RUN_TEST(rx_latch_coalesces_until_serviced);
  return UNITY_END();
}
