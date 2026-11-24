#include <unity.h>
#include <string.h>
#include "core/flrc_policy.h"

using namespace flr;

static void lbt_go_below_threshold() {
  uint8_t slots = 99;
  TEST_ASSERT_EQUAL(static_cast<uint8_t>(LbtDecision::Go),
                    static_cast<uint8_t>(lbtDecide(-67, 0, 0, &slots)));
}

static void lbt_backoff_bounds() {
  uint8_t slots = 0;
  TEST_ASSERT_EQUAL(static_cast<uint8_t>(LbtDecision::Backoff),
                    static_cast<uint8_t>(lbtDecide(-50, 3, 0, &slots)));
  TEST_ASSERT_EQUAL_UINT8(1, slots);  // 1 + 0 % 15
  TEST_ASSERT_EQUAL(static_cast<uint8_t>(LbtDecision::Backoff),
                    static_cast<uint8_t>(lbtDecide(-50, 3, 14, &slots)));
  TEST_ASSERT_EQUAL_UINT8(15, slots);  // 1 + 14
}

static void lbt_giveup_at_8() {
  uint8_t slots = 0;
  TEST_ASSERT_EQUAL(static_cast<uint8_t>(LbtDecision::GiveUp),
                    static_cast<uint8_t>(lbtDecide(-50, 8, 0, &slots)));
}

static void sync_default_clean() {
  uint8_t sw[4];
  memcpy(sw, kFlrcSyncDefault, 4);
  TEST_ASSERT_FALSE(flrcSyncValidate(sw));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(kFlrcSyncDefault, sw, 4);
}

static void sync_trap_pairs_repaired() {
  uint8_t sw[4] = {0x8C, 0x38, 0x00, 0x00};
  TEST_ASSERT_TRUE(flrcSyncValidate(sw));
  const uint8_t expect[4] = {0x38, 0x8C, 0x40, 0x00};  // MSB swapped + LSB |= 0x40
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expect, sw, 4);
}

static void sync_lsb_range_repaired() {
  uint8_t sw[4] = {0x14, 0x24, 0x00, 0xEF};
  TEST_ASSERT_TRUE(flrcSyncValidate(sw));
  TEST_ASSERT_EQUAL_UINT8(0x40, sw[2]);
  TEST_ASSERT_EQUAL_UINT8(0xEF, sw[3]);
}

static void rate_map() {
  TEST_ASSERT_EQUAL_UINT16(260, flrcRateToBr(260));
  TEST_ASSERT_EQUAL_UINT16(520, flrcRateToBr(520));
  TEST_ASSERT_EQUAL_UINT16(1000, flrcRateToBr(1040));
  TEST_ASSERT_EQUAL_UINT16(0, flrcRateToBr(700));
}

static void airtime_vector() {
  // 32+21+32+16+1355+24 = 1480 bits @ 260 kbps -> 5693 us (ceil)
  TEST_ASSERT_EQUAL_UINT32(5693, flrcAirtimeUs(260, 3, 127));
}

static void airtime_cr4() {
  // 32+21+32+16+256+24 = 381 bits @ 1000 kbps -> 381 us
  TEST_ASSERT_EQUAL_UINT32(381, flrcAirtimeUs(1000, 4, 32));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(lbt_go_below_threshold);
  RUN_TEST(lbt_backoff_bounds);
  RUN_TEST(lbt_giveup_at_8);
  RUN_TEST(sync_default_clean);
  RUN_TEST(sync_trap_pairs_repaired);
  RUN_TEST(sync_lsb_range_repaired);
  RUN_TEST(rate_map);
  RUN_TEST(airtime_vector);
  RUN_TEST(airtime_cr4);
  return UNITY_END();
}
