#include "core/config_store.h"
#include <string.h>

namespace flr {

void ConfigStore::save(const Config& c, uint8_t out[kImage]) {
  // Layout v2: [magic:1][channel:1][power:1][period:2][pmk:16]
  // [rate:2][freq:2][sender:2][checksum:2]. Every byte is written —
  // the checksum covers bytes 0..26, so determinism is structural.
  out[0] = kMagicV2;
  out[1] = c.channel;
  out[2] = c.txPower;
  out[3] = (uint8_t)(c.statsPeriod >> 8);
  out[4] = (uint8_t)c.statsPeriod;
  for (int i = 0; i < 16; ++i) out[5 + i] = c.pmk[i];
  out[21] = (uint8_t)(c.rate >> 8);
  out[22] = (uint8_t)c.rate;
  out[23] = (uint8_t)(c.freq >> 8);
  out[24] = (uint8_t)c.freq;
  out[25] = (uint8_t)(c.senderId >> 8);
  out[26] = (uint8_t)c.senderId;
  uint16_t sum = 0;
  for (size_t i = 0; i < kImage - 2; ++i) sum = (uint16_t)(sum + out[i]);
  out[kImage - 2] = (uint8_t)(sum >> 8);
  out[kImage - 1] = (uint8_t)sum;
}

void ConfigStore::clampFields_(Config* c) const {
  // Channel/freq snap to the NEAR bound (14 -> 13, 3000 -> 2483);
  // bit-rot is caught probabilistically, not certainly.
  if (c->channel < kMinChannel) c->channel = kMinChannel;
  else if (c->channel > kMaxChannel) c->channel = kMaxChannel;
  if (c->txPower > maxPower_) c->txPower = maxPower_;
  if (c->statsPeriod == 0 || c->statsPeriod > 3600) c->statsPeriod = 5;
  // Rate has no ordering (260/520/1040): anything else -> default.
  if (c->rate != 260 && c->rate != 520 && c->rate != 1040) c->rate = 260;
  if (c->freq < kMinFreq) c->freq = kMinFreq;
  else if (c->freq > kMaxFreq) c->freq = kMaxFreq;
}

bool ConfigStore::load(const uint8_t* in, size_t n, Config* out,
                       bool* migratedV1) {
  // Defaults are CLAMPED to the active power ceiling: every failure
  // path below hands them back, and an unclamped 17 would be reported
  // (and first-persisted) on an FLRC build whose radio runs 12.
  Config dflt{};
  clampFields_(&dflt);
  if (migratedV1 != nullptr) *migratedV1 = false;
  // v1 image (24 B): [magic][channel][power][period:2][pmk:16]
  // [reserved:1][checksum:2] — the old checksum covers bytes 0..21.
  if (n >= 24 && in[0] == kMagicV1) {
    uint16_t s = 0;
    for (size_t i = 0; i < 22; ++i) s = (uint16_t)(s + in[i]);
    if (s == (uint16_t)((in[22] << 8) | in[23])) {
      Config c;
      c.channel = in[1];
      c.txPower = in[2];
      c.statsPeriod = (uint16_t)((in[3] << 8) | in[4]);
      memcpy(c.pmk, in + 5, 16);
      // v2 keys keep defaults (senderId 0 -> main generates it once)
      clampFields_(&c);
      *out = c;
      if (migratedV1 != nullptr) *migratedV1 = true;
      return true;
    }
    *out = dflt;  // v1 magic but broken v1 checksum
    return false;
  }
  if (n < kImage || in[0] != kMagicV2) { *out = dflt; return false; }
  uint16_t sum = 0;
  for (size_t i = 0; i < kImage - 2; ++i) sum = (uint16_t)(sum + in[i]);
  const uint16_t stored =
      (uint16_t)((in[kImage - 2] << 8) | in[kImage - 1]);
  if (sum != stored) { *out = dflt; return false; }
  Config c;
  c.channel = in[1];
  c.txPower = in[2];
  c.statsPeriod = (uint16_t)((in[3] << 8) | in[4]);
  memcpy(c.pmk, in + 5, 16);
  c.rate = (uint16_t)((in[21] << 8) | in[22]);
  c.freq = (uint16_t)((in[23] << 8) | in[24]);
  c.senderId = (uint16_t)((in[25] << 8) | in[26]);
  // Clamp every field (belt-and-braces: the set path clamps too).
  clampFields_(&c);
  *out = c;
  return true;
}

}  // namespace flr
