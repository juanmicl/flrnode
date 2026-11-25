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
                           radiolib_stub::log[radiolib_stub::callCount - 3]);
  TEST_ASSERT_EQUAL_STRING("start_receive",
                           radiolib_stub::log[radiolib_stub::callCount - 1]);
}

// Both drop paths: a corrupt payload (CRC) and a bad header. Each must
// re-arm RX (three stub calls) and deliver nothing.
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
  // Exactly three new stub calls: finish_transmit clears the flags,
  // var_len_127 + start_receive re-arm. Without the count check this
  // would pass vacuously if the frame were merely ignored.
  TEST_ASSERT_EQUAL_UINT32(before + 3, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("finish_transmit",
                           radiolib_stub::log[radiolib_stub::callCount - 3]);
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

// The chip never stores a payload shorter than kFlrcMinFrame: it still
// raises RX_DONE with the right length, but the data buffer is unchanged
// (bench 2026-11-24). Nothing of it is real, so it is dropped like a
// corrupt frame: not read, not delivered, not counted.
static void rxShortDroppedCase(size_t len) {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t pkt[8] = {7, 7, 7, 7, 7, 7, 7, 7};
  radiolib_stub::injectRx(len, pkt);
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;  // a good IRQ alone
  const unsigned before = radiolib_stub::callCount;
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(0, g_len);         // never reaches the callback
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().rx);  // not counted
  // Not read (there is nothing to read), only re-armed.
  TEST_ASSERT_EQUAL_UINT32(before + 3, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("start_receive",
                           radiolib_stub::log[radiolib_stub::callCount - 1]);
}

static void rx_shorter_than_min_frame_dropped() {
  rxShortDroppedCase(4);
  rxShortDroppedCase(flr::kFlrcMinFrame - 1);  // the boundary just below
}

// One latch, one serviced packet: as long as pump() runs once per DIO1
// edge nothing piles up in the ring (9 packets -> 9 delivered, no
// overflow). The ISR itself never touches the ring any more.
static void rx_no_loss_at_pump_cadence() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t pkt[flr::kFlrcMinFrame] = {7, 7, 7, 7, 7, 7};  // a storable frame
  for (int i = 0; i < 9; ++i) {
    radiolib_stub::injectRx(sizeof(pkt), pkt);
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
  uint8_t pkt[flr::kFlrcMinFrame] = {7, 7, 7, 7, 7, 7};  // a storable frame
  radiolib_stub::injectRx(sizeof(pkt), pkt);
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;
  radiolib_stub::fireDio1();
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().rx);
  t.pump();  // nothing left latched
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().rx);
}

// Run one TX to completion: queued, started by pump(), TX_DONE serviced.
static void txComplete(flr::FlrcTransport& t, const uint8_t* f, size_t len) {
  TEST_ASSERT_TRUE(t.send(f, len));
  t.pump();  // pop head + LBT Go + TX
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_TX_DONE;
  radiolib_stub::fireDio1();
  t.pump();  // services TX_DONE: finish + re-arm + TX bookkeeping
}

// Inject one good frame, raise DIO1 and service it.
static void rxInject(flr::FlrcTransport& t, const uint8_t* pkt, size_t len) {
  radiolib_stub::injectRx(len, pkt);
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;
  radiolib_stub::fireDio1();
  t.pump();
}

// RadioLib's TX staging writes the sent length into the chip's
// packet-length field and startReceive() does not restore it: after a TX
// of L bytes the chip raises RX_DONE for a longer frame but stores
// nothing, the shared data buffer still holding the last TX (bench
// 2026-11-24: frames of 6..127 bytes were lost after a TX of 13/64/127
// bytes until the length was restored before each startReceive).
static void rx_longer_than_last_tx_delivered() {
  flr::FlrcTransport t;
  beginOk(t);
  const uint8_t tx[6] = {0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6};
  uint8_t pkt[20];
  for (int i = 0; i < 20; ++i) pkt[i] = (uint8_t)(i * 9 + 1);
  txComplete(t, tx, sizeof(tx));
  rxInject(t, pkt, sizeof(pkt));
  TEST_ASSERT_EQUAL_UINT32(20, g_len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(pkt, g_buf, 20);  // not the 6 TX bytes
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().rx);
}

// Pin: a frame no longer than the last TX (an ACK-sized one after a
// full-MTU data frame) must keep arriving.
static void rx_shorter_than_last_tx_delivered() {
  flr::FlrcTransport t;
  beginOk(t);
  const uint8_t tx[127] = {0xEE};
  const uint8_t pkt[6] = {1, 2, 3, 4, 5, 6};
  txComplete(t, tx, sizeof(tx));
  rxInject(t, pkt, sizeof(pkt));
  TEST_ASSERT_EQUAL_UINT32(6, g_len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(pkt, g_buf, 6);
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().rx);
}

// An RX re-arm is finishTransmit -> variablePacketLengthMode(127) ->
// startReceive, in that order: the length is back before RX restarts.
static void assertRearmTail() {
  const unsigned c = radiolib_stub::callCount;
  TEST_ASSERT_EQUAL_STRING("finish_transmit", radiolib_stub::log[c - 3]);
  TEST_ASSERT_EQUAL_STRING("var_len_127", radiolib_stub::log[c - 2]);
  TEST_ASSERT_EQUAL_STRING("start_receive", radiolib_stub::log[c - 1]);
}

static void rearm_after_tx_done_restores_rx_length() {
  flr::FlrcTransport t;
  beginOk(t);
  const uint8_t tx[13] = {0xEE};
  TEST_ASSERT_TRUE(t.send(tx, sizeof(tx)));
  t.pump();  // pop head + LBT Go + TX
  const unsigned before = radiolib_stub::callCount;
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_TX_DONE;
  radiolib_stub::fireDio1();
  assertIsrMadeNoRadioCalls(before);
  t.pump();
  // Exactly three calls: finish, restore the length, restart RX.
  TEST_ASSERT_EQUAL_UINT32(before + 3, radiolib_stub::callCount);
  assertRearmTail();
}

static void rearm_after_rx_restores_rx_length() {
  flr::FlrcTransport t;
  beginOk(t);
  const uint8_t pkt[6] = {1, 2, 3, 4, 5, 6};
  radiolib_stub::injectRx(6, pkt);
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;
  const unsigned before = radiolib_stub::callCount;
  radiolib_stub::fireDio1();
  assertIsrMadeNoRadioCalls(before);
  t.pump();
  // read_data, then the three re-arm calls.
  TEST_ASSERT_EQUAL_UINT32(before + 4, radiolib_stub::callCount);
  assertRearmTail();
}

// The L2 sender holds the base interface: the limit must arrive through
// the virtual override, not the base default of 0.
static void min_frame_len_is_6() {
  flr::FlrcTransport t;
  flr::Transport& base = t;
  TEST_ASSERT_EQUAL_UINT8(6, base.minFrameLen());
}

// The chip never stores an FLRC payload shorter than 6 bytes (bench
// 2026-11-24: 4- and 5-byte frames raise RX_DONE with the right length
// and RSSI, the data buffer is unchanged), so send() refuses one before
// it reaches the FIFO.
static void send_refuses_below_min_frame() {
  flr::FlrcTransport t;
  beginOk(t);
  const uint8_t f5[5] = {1, 2, 3, 4, 5};
  TEST_ASSERT_FALSE(t.send(f5, sizeof(f5)));
  const unsigned before = radiolib_stub::callCount;
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(before, radiolib_stub::callCount);  // FIFO empty
  TEST_ASSERT_EQUAL_UINT32(0, t.stats().txOk);
  const uint8_t f6[6] = {1, 2, 3, 4, 5, 6};
  TEST_ASSERT_TRUE(t.send(f6, sizeof(f6)));
  TEST_ASSERT_EQUAL_UINT32(1, t.stats().txOk);
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(6, radiolib_stub::txLen);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(f6, radiolib_stub::txBuf, 6);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(rx_good_frame);
  RUN_TEST(rx_crc_error_dropped);
  RUN_TEST(rx_header_error_dropped);
  RUN_TEST(rx_shorter_than_min_frame_dropped);
  RUN_TEST(rx_no_loss_at_pump_cadence);
  RUN_TEST(rx_latch_coalesces_until_serviced);
  RUN_TEST(rx_longer_than_last_tx_delivered);
  RUN_TEST(rx_shorter_than_last_tx_delivered);
  RUN_TEST(rearm_after_tx_done_restores_rx_length);
  RUN_TEST(rearm_after_rx_restores_rx_length);
  RUN_TEST(min_frame_len_is_6);
  RUN_TEST(send_refuses_below_min_frame);
  return UNITY_END();
}
