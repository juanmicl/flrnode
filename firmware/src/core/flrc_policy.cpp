#include "core/flrc_policy.h"

namespace flr {

const uint8_t kFlrcSyncDefault[4] = {0x14, 0x24, 0xC5, 0xA9};

LbtDecision lbtDecide(int16_t instantRssiDbm, uint8_t attempt, uint8_t rng,
                      uint8_t* backoffSlots) {
  if (instantRssiDbm <= kLbtThresholdDbm) return LbtDecision::Go;
  if (attempt >= kLbtMaxAttempts) return LbtDecision::GiveUp;
  if (backoffSlots != nullptr) *backoffSlots = (uint8_t)(1 + (rng % 15));
  return LbtDecision::Backoff;
}

bool flrcSyncValidate(uint8_t b[4]) {
  bool repaired = false;
  const uint16_t msb = (uint16_t)((b[0] << 8) | b[1]);
  if (msb == 0x8C38 || msb == 0x630E) {
    const uint8_t t = b[0];
    b[0] = b[1];
    b[1] = t;
    repaired = true;
  }
  const uint16_t lsb = (uint16_t)((b[2] << 8) | b[3]);
  if (lsb <= 0x3EFF) {
    b[2] = (uint8_t)(b[2] | 0x40);  // force bit 14: LSB pair > 0x3EFF
    repaired = true;
  }
  return repaired;
}

uint16_t flrcRateToBr(uint16_t rateKbps) {
  switch (rateKbps) {
    case 260: return 260;
    case 520: return 520;
    case 1040: return 1000;  // RadioLib FLRC_BR_1_000_BW_1_2
    default: return 0;
  }
}

uint32_t flrcAirtimeUs(uint16_t br, uint8_t codingRate, size_t len) {
  if (br == 0 || len > kFlrcMtu) return 0;
  uint32_t coded;
  if (codingRate == 2) {
    coded = (uint32_t)len * 8 * 2;             // CR 1/2
  } else if (codingRate == 3) {
    coded = ((uint32_t)len * 32 + 2) / 3;      // CR 3/4 (ceil bits*4/3)
  } else {
    coded = (uint32_t)len * 8;                 // CR 1/1
  }
  const uint32_t bits = 109 + coded;  // 16 pre + 21 TR + 32 sync + 16 hdr
                                      // + 24 CRC-3
  return (bits * 1000 + br - 1) / br;  // ceiling of bits*1000/br us
}

}  // namespace flr
