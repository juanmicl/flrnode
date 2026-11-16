#pragma once
#include <stddef.h>
#include <stdint.h>

namespace flr {

struct Config {
  uint8_t channel = 1;
  uint8_t txPower = 17;      // dBm conducted; valid [0, 17] (EIRP basis)
  uint16_t statsPeriod = 5;  // seconds
  uint8_t pmk[16] = {0};     // zeros => compiled dev key
  // v2 (M4): FLRC keys. rate is one of 260/520/1040 kbps; senderId 0
  // means "generate at first boot and persist" (main does this).
  uint16_t rate = 260;
  uint16_t freq = 2440;
  uint16_t senderId = 0;
};

// Pure serialise/parse/clamp for the persistent config image. No
// Arduino includes; the caller (main) performs actual EEPROM I/O.
class ConfigStore {
 public:
  static constexpr uint8_t kMagicV1 = 0xC7;  // M3 image (24 B)
  static constexpr uint8_t kMagicV2 = 0xC8;  // M4 image (29 B)
  static constexpr size_t kImage = 29;
  static constexpr uint8_t kMaxPower = 17;   // dBm conducted (ESP-NOW
                                             // ceiling; FLRC sets 12)
  static constexpr uint8_t kMinChannel = 1, kMaxChannel = 13;
  static constexpr uint16_t kMinFreq = 2400, kMaxFreq = 2483;

  // EIRP clamp ceiling is transport-dependent: ESP-NOW 17 (default),
  // FLRC 12. Call BEFORE load()/any set path runs so the stored value
  // clamps on the boot-load path too.
  // Context: setup. Blocking: never. Failure: none.
  void setMaxPower(uint8_t dbm) { maxPower_ = dbm; }
  uint8_t maxPower() const { return maxPower_; }

  // Serialise the v2 image layout [magic:1][channel:1][power:1]
  // [period:2][pmk:16][rate:2][freq:2][sender:2][checksum:2] (all
  // big-endian pairs) into out[kImage]; writes ALL 29 bytes
  // (deterministic output; checksum covers bytes 0..26).
  // Context: any. Blocking: O(1). Failure: none.
  void save(const Config& c, uint8_t out[kImage]);

  // Parse + clamp. A valid v1 image (magic 0xC7, checksum over bytes
  // 0..21 of the old 24 B layout) migrates: v1 fields load, the v2
  // keys keep their defaults, *migratedV1 = true (caller re-saves).
  // Context: any. Blocking: O(1). Failure: false on short input /
  // bad magic / bad checksum; *out = defaults.
  bool load(const uint8_t* in, size_t n, Config* out,
            bool* migratedV1 = nullptr);

 private:
  void clampFields_(Config* c) const;
  uint8_t maxPower_ = kMaxPower;
};

}  // namespace flr
