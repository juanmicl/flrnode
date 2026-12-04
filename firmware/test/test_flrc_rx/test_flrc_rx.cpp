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

// True when the ordered call log holds at least one entry named `name`.
static bool logHas(const char* name) {
  for (unsigned i = 0; i < radiolib_stub::callCount &&
                        i < radiolib_stub::kLogCap; ++i)
    if (strcmp(radiolib_stub::log[i], name) == 0) return true;
  return false;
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
  // The service ended with the flags dropped; the chip stayed in RX the
  // whole cycle (rx_never_leaves_rx / rx_cycle_transactions pin it).
  TEST_ASSERT_EQUAL_STRING("clear_irq",
                           radiolib_stub::log[radiolib_stub::callCount - 1]);
}

// Both drop paths: a corrupt payload (CRC) and a bad header. Each is
// read out of the chip (FIFO status + flags) and nothing else happens:
// two transactions, no payload read, nothing delivered.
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
  // Exactly two new stub calls: the 0x17 FIFO-status read and the flag
  // clear. Without the count check this would pass vacuously if the
  // frame were merely ignored.
  TEST_ASSERT_EQUAL_UINT32(before + 2, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("spi_read_stream",
                           radiolib_stub::log[radiolib_stub::callCount - 2]);
  TEST_ASSERT_EQUAL_STRING("clear_irq",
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
  // Not read (there is nothing to read): FIFO status + flag clear only.
  TEST_ASSERT_EQUAL_UINT32(before + 2, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("clear_irq",
                           radiolib_stub::log[radiolib_stub::callCount - 1]);
  TEST_ASSERT_FALSE(logHas("read_buffer"));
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

// An RX cycle no longer re-arms anything (the chip never leaves RX;
// rx_never_leaves_rx and rx_cycle_transactions pin that), and the TX
// length/re-arm pair is pinned in test_flrc_tx
// (tx_sets_its_length_then_rx_max_is_restored). The old rearm tests are
// gone with the startReceive detour.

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

// The fast RX path reads the chip's FIFO in place and never leaves RX:
// no standby, no finish_transmit, no start_receive, no read_data in the
// whole log, and the chip is still listening after the cycle (bench
// 2026-12-04: the 0x17/0x1D stream reads replaced the
// readData/getRSSI/finishTransmit/startReceive detour).
static void rx_never_leaves_rx() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t pkt[11];
  for (int i = 0; i < 11; ++i) pkt[i] = (uint8_t)(i * 9 + 1);
  radiolib_stub::injectRx(11, pkt);
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;
  const unsigned before = radiolib_stub::callCount;  // cycle starts here
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(11, g_len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(pkt, g_buf, 11);
  // The cycle itself must add none of the leave-RX calls (begin()'s
  // initial start_receive is outside this window).
  for (unsigned i = before; i < radiolib_stub::callCount; ++i) {
    TEST_ASSERT_NOT_EQUAL(0, strcmp(radiolib_stub::log[i], "standby"));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(radiolib_stub::log[i], "finish_transmit"));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(radiolib_stub::log[i], "start_receive"));
    TEST_ASSERT_NOT_EQUAL(0, strcmp(radiolib_stub::log[i], "read_data"));
  }
  TEST_ASSERT_EQUAL_STRING("rx", radiolib_stub::chipMode);
}

// The chip stores the payload at its own FIFO offset and reports that
// offset in the 0x17 reply: the transport must hand it to read_buffer
// and deliver the bytes from there, not assume offset 0.
static void rx_reads_at_chip_offset() {
  flr::FlrcTransport t;
  beginOk(t);
  uint8_t pkt[11];
  for (int i = 0; i < 11; ++i) pkt[i] = (uint8_t)(i * 9 + 1);
  radiolib_stub::rxOff = 64;
  radiolib_stub::injectRx(11, pkt);  // payload lands at buffer offset 64
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(11, g_len);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(pkt, g_buf, 11);
  TEST_ASSERT_EQUAL_UINT8(64, radiolib_stub::readBufOff);
  TEST_ASSERT_EQUAL_UINT8(11, radiolib_stub::readBufLen);
}

// One good RX cycle is exactly four SPI transactions, in order:
// buffer status (0x17), payload (read_buffer), packet status (0x1D,
// carries the packet RSSI), clear flags. No re-arm transaction at all.
static void rx_cycle_transactions() {
  flr::FlrcTransport t;
  beginOk(t);
  const uint8_t pkt[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  radiolib_stub::injectRx(sizeof(pkt), pkt);
  radiolib_stub::irqFlags = RADIOLIB_SX128X_IRQ_RX_DONE;
  const unsigned before = radiolib_stub::callCount;
  radiolib_stub::fireDio1();
  t.pump();
  TEST_ASSERT_EQUAL_UINT32(before + 4, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("spi_read_stream", radiolib_stub::log[before]);
  TEST_ASSERT_EQUAL_UINT16(RADIOLIB_SX128X_CMD_GET_RX_BUFFER_STATUS,
                           radiolib_stub::cmdAt[before]);
  TEST_ASSERT_EQUAL_STRING("read_buffer", radiolib_stub::log[before + 1]);
  TEST_ASSERT_EQUAL_STRING("spi_read_stream", radiolib_stub::log[before + 2]);
  TEST_ASSERT_EQUAL_UINT16(RADIOLIB_SX128X_CMD_GET_PACKET_STATUS,
                           radiolib_stub::cmdAt[before + 2]);
  TEST_ASSERT_EQUAL_STRING("clear_irq", radiolib_stub::log[before + 3]);
  TEST_ASSERT_EQUAL_UINT32(8, g_len);
  TEST_ASSERT_EQUAL_INT16(-71, g_rssi);  // from the 0x1D packet status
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
  RUN_TEST(rx_never_leaves_rx);
  RUN_TEST(rx_reads_at_chip_offset);
  RUN_TEST(rx_cycle_transactions);
  RUN_TEST(min_frame_len_is_6);
  RUN_TEST(send_refuses_below_min_frame);
  return UNITY_END();
}
