#include <unity.h>
#include "RadioLib.h"  // stub (native_flrc env: -I test/support)
#include "transport/flrc_transport.h"

// Ruling 2026-11-16: the Module object constructs with the transport
// (RadioLib-recommended pattern), so the call log starts with "module"
// BEFORE begin()'s "spi_begin" — the plan's expected order had them
// swapped. Spec intent (SPI wiring -> radio config) is unchanged.
static void begin_init_order() {
  radiolib_stub::resetStub();
  flr::FlrcTransport t;
  TEST_ASSERT_TRUE(t.begin());
  static const char* expect[] = {
      "module", "spi_begin", "beginFLRC", "high_sens", "sync_word",
      "crc3", "var_len_127", "dio1_action", "start_receive"};
  TEST_ASSERT_EQUAL_UINT32(9, radiolib_stub::callCount);
  for (unsigned i = 0; i < 9; ++i)
    TEST_ASSERT_EQUAL_STRING(expect[i], radiolib_stub::log[i]);
  // Captured radio config: defaults per spec decision 3.
  TEST_ASSERT_EQUAL_UINT32(RADIOLIB_UNIT_MEGA(2440),
                           radiolib_stub::cfg.frequency);
  TEST_ASSERT_EQUAL_UINT32(RADIOLIB_UNIT_KILO(260),
                           radiolib_stub::cfg.bitRate);
  TEST_ASSERT_EQUAL_UINT8(3, radiolib_stub::cfg.codingRate);
  TEST_ASSERT_EQUAL_INT8(12, radiolib_stub::cfg.power);
  TEST_ASSERT_EQUAL_UINT16(16, radiolib_stub::cfg.preambleLength);
  // Sync word: the §16.4-clean default, unmodified.
  TEST_ASSERT_EQUAL_UINT32(4, radiolib_stub::syncLen);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(flr::kFlrcSyncDefault,
                                radiolib_stub::syncWord, 4);
  TEST_ASSERT_EQUAL_UINT8(3, radiolib_stub::crcLen);
  TEST_ASSERT_EQUAL_UINT32(127, radiolib_stub::varLenMax);
  TEST_ASSERT_TRUE(radiolib_stub::highSens);
  TEST_ASSERT_FALSE(t.syncRepaired());
  // Pinned T3S3 pins reached SPI and the Module.
  TEST_ASSERT_EQUAL_INT8(5, radiolib_stub::spiPins[0]);   // SCK
  TEST_ASSERT_EQUAL_INT8(3, radiolib_stub::spiPins[1]);   // MISO
  TEST_ASSERT_EQUAL_INT8(6, radiolib_stub::spiPins[2]);   // MOSI
  TEST_ASSERT_EQUAL_INT8(7, radiolib_stub::spiPins[3]);   // SS/NSS
  TEST_ASSERT_EQUAL_UINT8(7, radiolib_stub::modPins[0]);  // NSS
  TEST_ASSERT_EQUAL_UINT8(9, radiolib_stub::modPins[1]);  // DIO1
  TEST_ASSERT_EQUAL_UINT8(8, radiolib_stub::modPins[2]);  // RST
  TEST_ASSERT_EQUAL_UINT8(36, radiolib_stub::modPins[3]); // BUSY
}

static void begin_fail_stage() {
  radiolib_stub::resetStub();
  radiolib_stub::beginFlrcResult = RADIOLIB_ERR_INVALID_FREQUENCY;
  flr::FlrcTransport t;
  TEST_ASSERT_FALSE(t.begin());
  TEST_ASSERT_EQUAL_STRING("beginFLRC", t.lastInitStage());
  TEST_ASSERT_EQUAL_INT16(RADIOLIB_ERR_INVALID_FREQUENCY, t.lastInitErr());
  // No calls past the failure: spi_begin, module, beginFLRC only.
  TEST_ASSERT_EQUAL_UINT32(3, radiolib_stub::callCount);
  TEST_ASSERT_EQUAL_STRING("beginFLRC", radiolib_stub::log[2]);
}

static void begin_rate_and_freq_setters() {
  radiolib_stub::resetStub();
  flr::FlrcTransport t;
  t.setRate(1040);      // config rate -> RadioLib br 1000 (policy map)
  t.setFrequency(2450);
  TEST_ASSERT_TRUE(t.begin());
  TEST_ASSERT_EQUAL_UINT32(RADIOLIB_UNIT_KILO(1000),
                           radiolib_stub::cfg.bitRate);
  TEST_ASSERT_EQUAL_UINT32(RADIOLIB_UNIT_MEGA(2450),
                           radiolib_stub::cfg.frequency);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(begin_init_order);
  RUN_TEST(begin_fail_stage);
  RUN_TEST(begin_rate_and_freq_setters);
  return UNITY_END();
}
