#pragma once
#include <stddef.h>
#include <stdint.h>

#include "core/l2_pdu.h"

namespace flr {

// FLRC radio policy constants (M4 spec decisions 3-7). docs/compliance.md
// is the normative RF companion: any change here is recorded there in the
// same change set (frozen Block 2 rule).
constexpr int16_t kLbtThresholdDbm = -66;  // ETSI-derived @ 12.5 dBm EIRP
constexpr uint8_t kLbtMaxAttempts = 8;
constexpr uint32_t kLbtSlotMs = 1;         // backoff = 1-15 slots
constexpr uint8_t kFlrcMtu = 127;          // FLRC payload cap. RadioLib only
                                           // rejects >255; the 7-bit FLRC
                                           // length header wraps silently —
                                           // WE enforce 127.
constexpr size_t kFlrcMtuPayload = kFlrcMtu - L2_PDU_OVERHEAD;  // 121:
                                           // 127 - 6 B PDU overhead (§4, v2)
// Measured 2026-11-24: the chip never stores an FLRC payload shorter than this.
constexpr uint8_t kFlrcMinFrame = 6;
constexpr uint8_t kFlrcMaxPower = 12;      // dBm conducted; RadioLib API is
                                           // integer-only, chip max 13
constexpr uint16_t kFlrcFreqDefault = 2440;
// Preamble length in bits (FLRC allows 4..32). With 16 bits a receiver
// that had just been re-armed lost about 1% of the packets (bench
// 2026-11-24, ping-pong, 1000 pings per run: 8-15 pongs lost with 16,
// 0 and 7 with 32). Cause not established: a freshly started receiver
// needing time to acquire is the suspect. Costs 16 bits of airtime per
// frame.
constexpr uint16_t kFlrcPreambleBits = 32;
// Turnaround hold: the next TX waits this long after TX_DONE is
// serviced. Its job is the gap between two fragments of ONE frame:
// the far end is still reading the packet and re-arming its RX
// (measured 2026-12-04 with the profiler build: 1.2 ms after an
// 8-byte frame, 1.5 ms after 123 bytes or more). This side spends
// 0.65 ms re-arming its own RX and 0.74-1.02 ms staging the next TX
// before anything reaches the air, so 1 ms leaves about 0.9 ms of
// margin. Bench 2026-11-25 (bridge, 260 kbps, 21 multi-fragment
// frames one at a time, 46 fragment transitions): no hold -> 26 tx
// retries and 8 NAK rounds, 1 ms and 2 ms -> 0 and 0. Frame
// boundaries are NOT covered by it: the receiver is deaf again right
// after it transmits its ACK, and two 100 B frames written
// back-to-back collided in 27 of 40 pairs at a 2 ms hold (none from
// 4 ms). The ARQ paces those (kFlrcMaxInFlight,
// kFlrcPeerTurnaroundMs): it can see frame boundaries.
constexpr uint32_t kFlrcTurnaroundMs = 1;

// Sender pacing (ArqSession reads both through Transport). The radio
// queue holds 8 PDUs and one occupies the radio for 8-13 ms (0.7-5.7 ms
// of that on air at 260 kbps), while the ARQ retry timer (60 ms) counts
// from queueing: with 8 frames handed at once the bench saw 202 tx
// retries for 50 frames and 47 of 50 delivered; one frame in transit
// at a time, 0 retries and 50 of 50 (2026-11-25).
constexpr uint8_t kFlrcMaxInFlight = 1;
// After the peer transmits its ACK or NAK it is deaf while it clears
// and re-arms: 0.65 ms after a TX (measured 2026-12-04). Before the
// next frame reaches the air this side also spends 1.2 ms reading the
// ACK and 0.74 ms staging, so 1 ms keeps more than 2 ms of margin;
// 3 ms was sized for an estimated 2-2.5 ms window. With both holds at
// 1 ms the bench pair passed its gate at 260, 520 and 1040 kbps, and a
// 512-byte frame took 20.5 ms at 1040 kbps instead of 24.8.
constexpr uint32_t kFlrcPeerTurnaroundMs = 1;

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
