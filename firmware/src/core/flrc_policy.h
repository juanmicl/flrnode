#pragma once
#include <stddef.h>
#include <stdint.h>

namespace flr {

// FLRC radio policy constants (M4 spec decisions 3-7). docs/compliance.md
// is the normative RF companion: any change here lands in the same commit
// there (frozen Block 2 rule).
constexpr int16_t kLbtThresholdDbm = -66;  // ETSI-derived @ 12.5 dBm EIRP
constexpr uint8_t kLbtMaxAttempts = 8;
constexpr uint32_t kLbtSlotMs = 1;         // backoff = 1-15 slots
constexpr uint8_t kFlrcMtu = 127;          // FLRC payload cap. RadioLib only
                                           // rejects >255; the 7-bit FLRC
                                           // length header wraps silently —
                                           // WE enforce 127.
constexpr size_t kFlrcMtuPayload = 123;    // 127 - 4 B L2 header (§4)
// Measured 2026-11-24: the chip never stores an FLRC payload shorter than this.
constexpr uint8_t kFlrcMinFrame = 6;
constexpr uint8_t kFlrcMaxPower = 12;      // dBm conducted; RadioLib API is
                                           // integer-only, chip max 13
constexpr uint16_t kFlrcFreqDefault = 2440;
// Preamble length in bits (FLRC allows 4..32). 16 lost ~1% of the
// packets a receiver got right after an RX restart (bench 2026-11-24,
// ping-pong: 8-15 lost per 1000 with 16, 0 with 32): a freshly started
// receiver needs more than ~60 us to acquire the carrier. Costs 16 bits
// of airtime per frame.
constexpr uint16_t kFlrcPreambleBits = 32;
// Turnaround hold: after a TX the far end needs ~2-2.5 ms before it
// listens again, so the next TX waits this long after TX_DONE is
// serviced. Bench 2026-11-24/25 (bridge, 260 kbps, 46 fragment
// transitions): no hold -> 26 tx retries, 8 NAK rounds; a 1 ms hold ->
// 0 and 0. 2 ms for margin. Costs ~1 ms per fragment per ms of hold.
constexpr uint32_t kFlrcTurnaroundMs = 2;

// Default 4-byte sync word. Passes the §16.4 trap clean (flrcSyncValidate).
extern const uint8_t kFlrcSyncDefault[4];  // {0x14, 0x24, 0xC5, 0xA9}

enum class LbtDecision : uint8_t { Go = 0, Backoff, GiveUp };

// One listen-before-talk decision for a TX try at attempt `attempt`
// (0-based). Channel idle (rssi <= threshold) -> Go. Busy and attempts
// remain -> Backoff with *backoffSlots = 1 + (rng % 15) random slots.
// Busy and attempt >= kLbtMaxAttempts -> GiveUp (caller keeps the frame
// and retries later; never burns an ARQ retry).
// Context: pump (loop) with the chip in RX. Blocking: never. Failure:
// none; backoffSlots untouched unless Backoff (may be null).
LbtDecision lbtDecide(int16_t instantRssiDbm, uint8_t attempt,
                      uint8_t rng, uint8_t* backoffSlots);

// Validate/repair a 4-byte FLRC sync word against the SX1280 datasheet
// §16.4 PER trap: MSB pair 0x8C38/0x630E -> swap the two MSB bytes;
// then LSB pair <= 0x3EFF (CR 3/4 prohibited range) -> set bit 14.
// Deterministic: same input, same output. Context: setup (radio init).
// Blocking: never. Failure: none; returns true when a repair was applied
// (caller logs a boot warn line).
bool flrcSyncValidate(uint8_t bytes[4]);

// Config rate (kbps) -> RadioLib br value. FLRC bitrate/BW come in fixed
// pairs; "1040 kbps" is RadioLib's br=1000 (BW 1.2 MHz).
// Context: any. Blocking: never. Failure: 0 for any other value (caller
// rejects as config bad_value).
uint16_t flrcRateToBr(uint16_t rateKbps);

// Time on air in microseconds for one FLRC frame (DS §7.3.2): preamble
// kFlrcPreambleBits + fixed timing-recovery 21 + sync 32 + header 16 +
// coded payload + CRC-3 24 bits, divided by the bitrate. RadioLib
// getTimeOnAir() returns ERR_WRONG_MODEM in FLRC, so this is the airtime
// authority for stats.
// Context: any. Blocking: never. Failure: 0 on br == 0 or len > kFlrcMtu.
uint32_t flrcAirtimeUs(uint16_t br, uint8_t codingRate, size_t len);

}  // namespace flr
