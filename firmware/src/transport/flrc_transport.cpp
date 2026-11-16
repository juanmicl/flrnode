#include "transport/flrc_transport.h"
#include <string.h>

#ifdef ARDUINO
#include <Arduino.h>
#include <SPI.h>
#endif
#if defined(ARDUINO_ARCH_ESP32)
#include <esp_system.h>  // esp_random(); RadioLib randomByte() is 0 on SX128x
#endif

namespace flr {
namespace {

FlrcTransport* g_self = nullptr;  // DIO1 C callback carries no context

uint32_t flrNowMs() {
#ifdef ARDUINO
  return millis();
#else
  return radiolib_stub::nowMs;
#endif
}

uint8_t defaultRng() {
#if defined(ARDUINO_ARCH_ESP32)
  return (uint8_t)(esp_random() & 0xFF);
#else
  return 0;  // native stub; tests inject via setRngForTest
#endif
}

}  // namespace

// First-failure gate: records the RadioLib stage + code for main's
// boot error line.
#define FLR_STAGE(call, stage)                            \
  do {                                                    \
    const int16_t _r = (call);                            \
    if (_r != RADIOLIB_ERR_NONE) {                        \
      initErr_ = _r;                                      \
      initStage_ = stage;                                 \
      return false;                                       \
    }                                                     \
  } while (0)

FlrcTransport::FlrcTransport()
    : mod_(7, 9, 8, 36, SPI, SPISettings(8000000, MSBFIRST, SPI_MODE0)),
      radio_(&mod_) {}

bool FlrcTransport::begin() {
  initStage_ = "";
  initErr_ = 0;
  syncRepaired_ = false;
  g_self = this;
  // T3S3 wiring (wiring.md): SCK 5, MISO 3, MOSI 6, NSS 7. The Module
  // bound to those pins was constructed with the object (RadioLib
  // pattern); SPI itself is opened here, before any radio command.
  SPI.begin(5, 3, 6, 7);
  ConfigFLRC_t cfg;
  cfg.frequency = RADIOLIB_UNIT_MEGA(freqMhz_);
  cfg.bitRate = RADIOLIB_UNIT_KILO(flrcRateToBr(rateKbps_));
  cfg.codingRate = 3;  // CR 3/4, FEC on. NEVER the struct default: the
                       // generic RADIOLIB_FLRC_CR_2_3 is invalid on SX1280.
  cfg.power = txPower_ < 0 ? 0 : (txPower_ > kFlrcMaxPower ? kFlrcMaxPower
                                                           : txPower_);
  cfg.preambleLength = 16;
  cfg.dataShaping = RADIOLIB_SHAPING_0_5;
  FLR_STAGE(radio_.beginFLRC(cfg), "beginFLRC");
  FLR_STAGE(radio_.setHighSensitivityMode(true), "setHighSensitivityMode");
  uint8_t sw[4];
  memcpy(sw, kFlrcSyncDefault, 4);
  syncRepaired_ = flrcSyncValidate(sw);  // §16.4 trap; default is clean
  FLR_STAGE(radio_.setSyncWord(sw, 4), "setSyncWord");
  FLR_STAGE(radio_.setCRC(3), "setCRC");  // 3 B radio CRC (ELRS choice);
                                          // HDLC CRC stays authoritative
  FLR_STAGE(radio_.variablePacketLengthMode(kFlrcMtu),
            "variablePacketLengthMode");
  radio_.setDio1Action(&FlrcTransport::dio1Isr_);
  FLR_STAGE(radio_.startReceive(), "startReceive");  // continuous RX
  return true;
}

#undef FLR_STAGE

bool FlrcTransport::send(const uint8_t* data, size_t len) {
  if (len > kFlrcMtu) return false;  // RadioLib only checks 255; the
                                     // 7-bit FLRC length header would
                                     // wrap silently on air
  if (!txFifo_.push(data, (uint16_t)len, 0)) return false;  // FIFO full
  ++stats_.txOk;
  return true;
}

void FlrcTransport::onFrame(FrameCb cb, void* ctx) {
  cb_ = cb;
  ctx_ = ctx;
}

void FlrcTransport::pump() {
#if !defined(FLR_APP_BRIDGE)
  // Ping-pong builds consume the radio failure here (M1 accounting;
  // the error path below already requeued the frame). Bridge builds
  // leave the flag to ArqSession via takeSendFailed (protocol.md 7.1,
  // send failure = retry #1).
  if (sendFailed_.load(std::memory_order_relaxed)) {
    sendFailed_.store(false, std::memory_order_relaxed);
    ++stats_.txFail;
  }
#endif
  const uint32_t now = flrNowMs();
  bool completed = false;
  if (txInFlight_) {
    if (txDone_.load(std::memory_order_relaxed)) {
      txDone_.store(false, std::memory_order_relaxed);
      txInFlight_ = false;
      // The ISR already finished the TX and re-armed RX (level-asserted
      // DIO1 discipline); this branch is bookkeeping only.
      // Airtime accounting: RadioLib getTimeOnAir() is LoRa-only, so
      // our own §7.3.2 math is the authority (CR is pinned to 3/4).
      stats_.airtimeMs +=
          flrcAirtimeUs(flrcRateToBr(rateKbps_), 3, txHead_.len) / 1000;
      txHeadValid_ = false;
      lbtAttempt_ = 0;
      completed = true;  // one radio transaction per pump tick
    }
  } else if (!txHeadValid_) {
    if (txFifo_.pop(&txHead_)) {
      txHeadValid_ = true;
      lbtAttempt_ = 0;
      lbtRetryAtMs_ = 0;
    }
  }
  if (txHeadValid_ && !txInFlight_ && !completed) {
    if (lbtRetryAtMs_ != 0 && (int32_t)(now - lbtRetryAtMs_) < 0) {
      // mid-backoff: waiting out the random 1-15 slots
    } else {
      uint8_t slots = 0;
      const LbtDecision d =
          lbtDecide((int16_t)radio_.getRSSI(false), lbtAttempt_,
                    rng_ ? rng_() : defaultRng(), &slots);
      if (d == LbtDecision::Go) {
        // Settle: the chip is in RX and the previous radio op is at
        // least one loop tick old (>> the ~100 us the front end needs).
        const int16_t r = radio_.startTransmit(txHead_.data, txHead_.len);
        if (r != RADIOLIB_ERR_NONE) {
          sendFailed_.store(true, std::memory_order_relaxed);
#if !defined(FLR_APP_BRIDGE)
          txFifo_.push(txHead_.data, txHead_.len, 0);  // auto-retry pool
          ++stats_.txRetry;
#endif
          txHeadValid_ = false;
          lbtAttempt_ = 0;
          lbtRetryAtMs_ = 0;
        } else {
          txInFlight_ = true;
        }
      } else if (d == LbtDecision::Backoff) {
        ++lbtAttempt_;
        lbtRetryAtMs_ = now + (uint32_t)slots * kLbtSlotMs;
      } else {  // GiveUp: a congested channel never burns an ARQ retry
        ++stats_.lbtGiveup;
        lbtAttempt_ = 0;  // fresh budget next tick; head STAYS queued
        lbtRetryAtMs_ = 0;
      }
    }
  }
  RingFrame f;
  while (ring_.pop(&f)) {  // ISR-fed from Task 5; tests feed ringPushIsr
    ++stats_.rx;
    stats_.lastRssi = f.rssi;
    if (cb_) cb_(ctx_, f.data, f.len, f.rssi);
  }
  stats_.ringOverflow = ring_.overflowCount() + txFifo_.overflowCount();
}

bool FlrcTransport::takeSendFailed() {
  // Same relaxed load/store pair as espnow: single producer (radio
  // error path), single consumer (bridge loop); no exchange() so the
  // no-libatomic lx106 story stays identical.
  if (sendFailed_.load(std::memory_order_relaxed)) {
    sendFailed_.store(false, std::memory_order_relaxed);
    ++stats_.txFail;  // bridge consumption point: radio loss lands here
    return true;
  }
  return false;
}

void FLR_IRAM FlrcTransport::dio1Isr_() {
  if (g_self == nullptr) return;
  g_self->rxIsrBody_();
}

void FlrcTransport::rxIsrBody_() {
  // Minimal ISR work: read flags, land one RX packet in the SPSC ring,
  // finish/clear TX, re-arm. SPI reads at packet rate (ELRS pattern).
  const uint16_t flags = radio_.getIrqStatus();
  if (flags & RADIOLIB_SX128X_IRQ_TX_DONE) {
    // Clear the level-asserted DIO1 NOW — in-ISR finish + re-arm, the
    // same pattern as the RX branch below. Deferring the clear to
    // pump() would re-fire this ISR (each hit an SPI read) while pump
    // makes its own SPI calls: non-reentrant wedge risk.
    radio_.finishTransmit();
    radio_.startReceive();
    txDone_.store(true, std::memory_order_relaxed);
  }
  if (!(flags & RADIOLIB_SX128X_IRQ_RX_DONE)) return;
  // Requiring HEADER_VALID also covers HEADER_ERROR (mutually
  // exclusive on the chip: no valid header drops right here).
  const bool headerOk = (flags & RADIOLIB_SX128X_IRQ_HEADER_VALID) != 0;
  const bool crcBad = (flags & RADIOLIB_SX128X_IRQ_CRC_ERROR) != 0;
  if (!headerOk || crcBad) {
    // Corrupted/unsynced frame: drop with no counter (LQ is the packet
    // success rate); clear flags via the public path and re-arm.
    radio_.finishTransmit();
    radio_.startReceive();
    return;
  }
  size_t off = 0;  // real API exposes no offset variant (kept for
  (void)off;       // documentation parity with the GFSK/BLE codecs)
  const size_t len = radio_.getPacketLength(true);
  uint8_t buf[kFlrcMtu];
  if (len > 0 && len <= kFlrcMtu) {
    radio_.readData(buf, len);
    ring_.push(buf, (uint16_t)len,
               (int16_t)radio_.getRSSI(true));  // packet RSSI (rssiSync)
  }  // len 0 / > 127: impossible via the variable-length header; guarded
     // anyway so the ring stays clean.
  // clearIrqStatus() is protected in RadioLib 8.0.0: the public way to
  // clear flags (and the standby readData left us in) is finishTransmit
  // -> startReceive (both public; ELRS-equivalent re-arm path).
  radio_.finishTransmit();
  radio_.startReceive();  // re-arm continuous RX
}

}  // namespace flr
