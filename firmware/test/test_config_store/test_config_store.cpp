#include <unity.h>
#include <string.h>
#include "core/config_store.h"

using flr::Config;
using flr::ConfigStore;

static void test_defaults_match_spec() {
  Config c;
  TEST_ASSERT_EQUAL_UINT8(1, c.channel);
  TEST_ASSERT_EQUAL_UINT8(17, c.txPower);
  TEST_ASSERT_EQUAL_UINT16(5, c.statsPeriod);
  TEST_ASSERT_EQUAL_UINT16(260, c.rate);    // v2 defaults (M4)
  TEST_ASSERT_EQUAL_UINT16(2440, c.freq);
  TEST_ASSERT_EQUAL_UINT16(0, c.senderId);  // 0 = generate at boot
}

static void test_roundtrip() {
  ConfigStore s;
  Config in;
  in.channel = 6; in.txPower = 14; in.statsPeriod = 2;
  memset(in.pmk, 0xAB, 16);
  uint8_t img[ConfigStore::kImage];
  s.save(in, img);
  Config out;
  TEST_ASSERT_TRUE(s.load(img, sizeof(img), &out));
  TEST_ASSERT_EQUAL_UINT8(6, out.channel);
  TEST_ASSERT_EQUAL_UINT8(14, out.txPower);
  TEST_ASSERT_EQUAL_UINT16(2, out.statsPeriod);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(in.pmk, out.pmk, 16);
  TEST_ASSERT_EQUAL_UINT16(260, out.rate);   // untouched v2 fields
  TEST_ASSERT_EQUAL_UINT16(2440, out.freq);
}

static void test_clamp_on_load() {
  ConfigStore s;
  Config in;
  in.txPower = 30;   // over cap -> clamped at load
  in.channel = 14;   // out of EU domain -> clamped to 13
  in.freq = 3000;    // out of band -> clamped to 2483
  in.rate = 700;     // not a FLRC pair -> default 260
  uint8_t img[ConfigStore::kImage];
  s.save(in, img);
  Config out;
  TEST_ASSERT_TRUE(s.load(img, sizeof(img), &out));
  TEST_ASSERT_EQUAL_UINT8(17, out.txPower);
  TEST_ASSERT_EQUAL_UINT8(13, out.channel);
  TEST_ASSERT_EQUAL_UINT16(2483, out.freq);
  TEST_ASSERT_EQUAL_UINT16(260, out.rate);
}

static void test_corrupt_magic_defaults() {
  ConfigStore s;
  uint8_t img[ConfigStore::kImage] = {0};
  img[0] = 0x00;  // bad magic
  Config out;
  TEST_ASSERT_FALSE(s.load(img, sizeof(img), &out));
  TEST_ASSERT_EQUAL_UINT8(1, out.channel);       // defaults
  TEST_ASSERT_EQUAL_UINT8(17, out.txPower);
}

static void test_corrupt_checksum_defaults() {
  ConfigStore s;
  Config in;
  in.channel = 6;
  uint8_t img[ConfigStore::kImage];
  s.save(in, img);
  img[ConfigStore::kImage - 1] ^= 0xFF;  // flip last checksum byte
  Config out;
  TEST_ASSERT_FALSE(s.load(img, sizeof(img), &out));
  TEST_ASSERT_EQUAL_UINT8(1, out.channel);
}

static void test_short_input_defaults() {
  ConfigStore s;
  uint8_t img[10] = {0};
  Config out;
  TEST_ASSERT_FALSE(s.load(img, sizeof(img), &out));
  TEST_ASSERT_EQUAL_UINT8(17, out.txPower);
}

static void test_save_is_deterministic() {
  ConfigStore s;
  Config in;
  in.channel = 6;
  uint8_t a[ConfigStore::kImage], b[ConfigStore::kImage];
  // poison both buffers differently so uninitialised bytes would show
  memset(a, 0xAA, sizeof(a)); memset(b, 0x55, sizeof(b));
  s.save(in, a); s.save(in, b);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(a, b, ConfigStore::kImage);
}

static void test_stats_period_clamp_to_default() {
  ConfigStore s;
  Config in;
  in.statsPeriod = 7200;   // > 3600 -> default 5
  uint8_t img[ConfigStore::kImage];
  s.save(in, img);
  Config out;
  TEST_ASSERT_TRUE(s.load(img, sizeof(img), &out));
  TEST_ASSERT_EQUAL_UINT16(5, out.statsPeriod);
}

// ---- v2 (M4): rate/freq/senderId + v1 migration ----

// Build a valid v1 image by hand (old 24 B layout; checksum over
// bytes 0..21, reserved byte at 21 zero).
static void buildV1(uint8_t img[24], uint8_t ch, uint8_t pwr,
                    uint16_t per) {
  memset(img, 0, 24);
  img[0] = ConfigStore::kMagicV1;
  img[1] = ch;
  img[2] = pwr;
  img[3] = (uint8_t)(per >> 8);
  img[4] = (uint8_t)per;
  memset(img + 5, 0xAB, 16);
  uint16_t s = 0;
  for (int i = 0; i < 22; ++i) s = (uint16_t)(s + img[i]);
  img[22] = (uint8_t)(s >> 8);
  img[23] = (uint8_t)s;
}

static void test_v2_roundtrip() {
  ConfigStore s;
  Config in;
  in.channel = 6; in.txPower = 12; in.statsPeriod = 2;
  memset(in.pmk, 0xAB, 16);
  in.rate = 1040; in.freq = 2450; in.senderId = 0xBEEF;
  uint8_t img[ConfigStore::kImage];
  s.save(in, img);
  TEST_ASSERT_EQUAL_UINT8(ConfigStore::kMagicV2, img[0]);
  Config out;
  bool mig = true;
  TEST_ASSERT_TRUE(s.load(img, sizeof(img), &out, &mig));
  TEST_ASSERT_FALSE(mig);
  TEST_ASSERT_EQUAL_UINT8(6, out.channel);
  TEST_ASSERT_EQUAL_UINT8(12, out.txPower);
  TEST_ASSERT_EQUAL_UINT16(2, out.statsPeriod);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(in.pmk, out.pmk, 16);
  TEST_ASSERT_EQUAL_UINT16(1040, out.rate);
  TEST_ASSERT_EQUAL_UINT16(2450, out.freq);
  TEST_ASSERT_EQUAL_UINT16(0xBEEF, out.senderId);
}

static void test_v1_migrate() {
  ConfigStore s;
  uint8_t img[24];
  buildV1(img, 6, 14, 9);
  Config out;
  bool mig = false;
  TEST_ASSERT_TRUE(s.load(img, sizeof(img), &out, &mig));
  TEST_ASSERT_TRUE(mig);
  TEST_ASSERT_EQUAL_UINT8(6, out.channel);
  TEST_ASSERT_EQUAL_UINT8(14, out.txPower);
  TEST_ASSERT_EQUAL_UINT16(9, out.statsPeriod);
  TEST_ASSERT_EQUAL_UINT16(260, out.rate);   // v2 defaults fill in
  TEST_ASSERT_EQUAL_UINT16(2440, out.freq);
  TEST_ASSERT_EQUAL_UINT16(0, out.senderId); // main generates + persists
}

static void test_config_v1_migrate_clamps_power() {
  ConfigStore s;
  s.setMaxPower(12);         // FLRC build: ceiling set BEFORE load
  uint8_t img[24];
  buildV1(img, 1, 17, 5);    // stored 17 was a legal v1 ESP-NOW value
  Config out;
  TEST_ASSERT_TRUE(s.load(img, sizeof(img), &out, nullptr));
  TEST_ASSERT_EQUAL_UINT8(12, out.txPower);  // clamped to FLRC ceiling
  TEST_ASSERT_EQUAL_UINT8(12, s.maxPower());
}

static void test_v1_bad_checksum_rejected() {
  ConfigStore s;
  uint8_t img[24];
  buildV1(img, 6, 14, 9);
  img[23] ^= 0xFF;
  Config out;
  bool mig = false;
  TEST_ASSERT_FALSE(s.load(img, sizeof(img), &out, &mig));
  TEST_ASSERT_FALSE(mig);
  TEST_ASSERT_EQUAL_UINT8(1, out.channel);  // defaults
}

static void test_defaults_clamp_to_maxpower() {
  // Review fix C: every load() FAILURE path hands back defaults — on
  // an FLRC build (ceiling 12 set before load) those defaults must be
  // clamped too, or a fresh unit reports tx_power 17 while the radio
  // runs 12 (compliance-sensitive display + first image persists 17).
  ConfigStore s;
  s.setMaxPower(12);
  uint8_t img[ConfigStore::kImage];
  memset(img, 0xEE, sizeof(img));  // garbage: no valid magic/checksum
  Config out;
  bool mig = false;
  TEST_ASSERT_FALSE(s.load(img, sizeof(img), &out, &mig));
  TEST_ASSERT_EQUAL_UINT8(12, out.txPower);  // clamped default, not 17
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_defaults_match_spec);
  RUN_TEST(test_roundtrip);
  RUN_TEST(test_clamp_on_load);
  RUN_TEST(test_corrupt_magic_defaults);
  RUN_TEST(test_corrupt_checksum_defaults);
  RUN_TEST(test_short_input_defaults);
  RUN_TEST(test_save_is_deterministic);
  RUN_TEST(test_stats_period_clamp_to_default);
  RUN_TEST(test_v2_roundtrip);
  RUN_TEST(test_v1_migrate);
  RUN_TEST(test_config_v1_migrate_clamps_power);
  RUN_TEST(test_v1_bad_checksum_rejected);
  RUN_TEST(test_defaults_clamp_to_maxpower);
  return UNITY_END();
}
