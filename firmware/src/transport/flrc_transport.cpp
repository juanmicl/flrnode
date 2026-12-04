#include "transport/flrc_transport.h"
#include <string.h>
#include <stdio.h>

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

uint32_t flrcNowUs() {
#ifdef ARDUINO
  return micros();
#else
  return 0;
#endif
}

uint8_t defaultRng() {
#if defined(ARDUINO_ARCH_ESP32)
  return (uint8_t)(esp_random() & 0xFF);
#else
  return 0;  // native stub; tests inject via setRngForTest
#endif
}

#if defined(FLR_M1_VERBOSE) && defined(ARDUINO)
// Bench tracing (build flag): any RadioLib error, with its call site.
inline void traceRl(const char* where, int16_t st) {
  if (st == RADIOLIB_ERR_NONE) return;
  char line[96];
  snprintf(line, sizeof(line),
           "{\"t\":\"rl_err\",\"where\":\"%s\",\"st\":%d,\"ms\":%lu}", where,
           (int)st, (unsigned long)millis());
  Serial.println(line);
}
#else
inline void traceRl(const char*, int16_t) {}
#endif

}  // namespace

#if defined(FLR_M1_PROFILE) && defined(ARDUINO)
// Bench profiler (build flag): microseconds spent in each RadioLib
// call of one radio cycle, printed after the radio work so the serial
// write cannot distort it. One JSON line per cycle: {"t":"cyc","k":kind,
// "lat":isr->service us,"loop":us since the previous pump(),"deaf":us
// from the cycle start to the end of the re-arm,"c":[[call,us],...]}
namespace {
struct CycTrace {
  static constexpr unsigned kMax = 10;
  const char* names[kMax] = {};
  uint32_t us[kMax] = {};
  unsigned n = 0;
  void add(const char* nm, uint32_t d) {
    if (n < kMax) {
      names[n] = nm;
      us[n] = d;
      ++n;
    }
  }
};
CycTrace g_cyc;
uint32_t g_cycStartUs = 0;
uint32_t g_cycLatUs = 0;
uint32_t g_loopGapUs = 0;
uint32_t g_lastPumpUs = 0;
}  // namespace
inline void cycBegin() {
  g_cyc = CycTrace{};
  g_cycStartUs = micros();
}
inline void cycPrint(const char* kind) {
  char line[320];
  size_t o = (size_t)snprintf(line, sizeof(line),
                              "{\"t\":\"cyc\",\"k\":\"%s\",\"lat\":%lu,"
                              "\"loop\":%lu,\"deaf\":%lu,\"c\":[",
                              kind, (unsigned long)g_cycLatUs,
                              (unsigned long)g_loopGapUs,
                              (unsigned long)(micros() - g_cycStartUs));
  for (unsigned i = 0; i < g_cyc.n && o + 40 < sizeof(line); ++i) {
    o += (size_t)snprintf(line + o, sizeof(line) - o, "%s[\"%s\",%lu]",
                          i ? "," : "", g_cyc.names[i],
                          (unsigned long)g_cyc.us[i]);
  }
  snprintf(line + o, sizeof(line) - o, "]}");
  Serial.println(line);
}
#endif
// FLR_T(name, call): time one RadioLib call into the cycle trace
// (identity without FLR_M1_PROFILE).
#if defined(FLR_M1_PROFILE) && defined(ARDUINO)
template <class F>
auto flrTimed(const char* nm, F&& f) -> decltype(f()) {
  const uint32_t t0 = micros();
  decltype(f()) r = f();
  g_cyc.add(nm, micros() - t0);
  return r;
}
#define FLR_T(nm, call) flrTimed(nm, [&]() { return (call); })
#else
inline void cycBegin() {}
#define FLR_T(nm, call) (call)
#endif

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
  cfg.preambleLength = kFlrcPreambleBits;  // 16-bit lost ~1% at a cold RX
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
  // One static DIO1 mapping for both directions, written once: the RX
  // error set latched into the global mask, RX_DONE/TX_DONE routed to
  // DIO1. No later transition touches it.
  radio_.setDioIrqParams(
      RADIOLIB_SX128X_IRQ_RX_DONE | RADIOLIB_SX128X_IRQ_TX_DONE |
          RADIOLIB_SX128X_IRQ_CRC_ERROR | RADIOLIB_SX128X_IRQ_HEADER_ERROR,
      RADIOLIB_SX128X_IRQ_RX_DONE | RADIOLIB_SX128X_IRQ_TX_DONE, 0, 0);
  return true;
}

#undef FLR_STAGE

bool FlrcTransport::send(const uint8_t* data, size_t len) {
  if (len > kFlrcMtu) return false;  // RadioLib only checks 255; the
                                     // 7-bit FLRC length header would
                                     // wrap silently on air
  if (len < kFlrcMinFrame) return false;  // far end: RX_DONE, no data stored
  if (!txFifo_.push(data, (uint16_t)len, 0)) return false;  // FIFO full
  ++stats_.txOk;
  return true;
}

void FlrcTransport::onFrame(FrameCb cb, void* ctx) {
  cb_ = cb;
  ctx_ = ctx;
}

void FlrcTransport::pump() {
#if defined(FLR_M1_PROFILE) && defined(ARDUINO)
  {
    const uint32_t t = micros();
    g_loopGapUs = g_lastPumpUs ? t - g_lastPumpUs : 0;
    g_lastPumpUs = t;
  }
#endif
  serviceIrq_();  // DIO1 latch: read the packet / finish TX / re-arm RX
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
  if (txHold_ && (uint32_t)(now - txDoneAtMs_) >= kFlrcTurnaroundMs) {
    txHold_ = false;  // hold over; checked every tick, head queued or not
  }
  bool completed = false;
  if (txInFlight_) {
    if (txDone_.load(std::memory_order_relaxed)) {
      txDone_.store(false, std::memory_order_relaxed);
      txInFlight_ = false;
      // serviceIrq_() already cleared the TX flags and re-armed RX;
      // this branch is bookkeeping only.
      // Airtime accounting: RadioLib getTimeOnAir() is LoRa-only, so
      // our own §7.3.2 math is the authority (CR is pinned to 3/4).
      // Summed in us: cut to ms per TX, an ACK counted as nothing.
      airtimeUs_ += flrcAirtimeUs(flrcRateToBr(rateKbps_), 3, txHead_.len);
      stats_.airtimeMs = airtimeUs_ / 1000;
      txHeadValid_ = false;
      lbtAttempt_ = 0;
      completed = true;  // one radio transaction per pump tick
      // Turnaround hold (kFlrcTurnaroundMs): the far end is still
      // re-arming its RX. `now` is taken after that re-arm above.
      txDoneAtMs_ = now;
      txHold_ = true;
    }
  } else if (!txHeadValid_) {
    if (txFifo_.pop(&txHead_)) {
      txHeadValid_ = true;
      lbtAttempt_ = 0;
      lbtRetryAtMs_ = 0;
    }
  }
  if (txHeadValid_ && !txInFlight_ && !completed) {
    if (txHold_) {
      // turnaround hold: only the TX start waits. No LBT probe, so no
      // attempt is spent and no backoff is scheduled before its time.
    } else if (lbtRetryAtMs_ != 0 && (int32_t)(now - lbtRetryAtMs_) < 0) {
      // mid-backoff: waiting out the random 1-15 slots
    } else {
      uint8_t slots = 0;
      cycBegin();
      const int16_t rssiNow =
          FLR_T("lbtRssi", (int16_t)radio_.getRSSI(false));
      const LbtDecision d =
          lbtDecide(rssiNow, lbtAttempt_, rng_ ? rng_() : defaultRng(), &slots);
      if (d == LbtDecision::Go) {
        // Stage the TX straight from RX with the chip-level primitives
        // (bench 2026-12-04: no standby, no startTransmit — 4
        // transactions instead of 11). Order matters: the length into
        // packet params, the payload into the chip buffer, the flags
        // down, then setTx. The instant RSSI above was valid: the chip
        // had been in RX for at least one loop tick before the LBT
        // probe (>> the ~100 us the front end needs).
        int16_t r =
            FLR_T("varLen", radio_.variablePacketLengthMode(
                                (uint8_t)txHead_.len));
        traceRl("variablePacketLengthMode", r);
        if (r == RADIOLIB_ERR_NONE) {
          r = FLR_T("writeBuf", radio_.writeBuffer(txHead_.data,
                                                   (uint8_t)txHead_.len, 0));
          traceRl("writeBuffer", r);
        }
        if (r == RADIOLIB_ERR_NONE) {
          r = FLR_T("clrIrq", radio_.clearIrqStatus());
          traceRl("clearIrqStatus", r);
        }
        if (r == RADIOLIB_ERR_NONE) {
          r = FLR_T("setTx", radio_.setTx());
          traceRl("setTx", r);
        }
#if defined(FLR_M1_PROFILE) && defined(ARDUINO)
        cycPrint("tx_start");
#endif
        if (r != RADIOLIB_ERR_NONE) {
          sendFailed_.store(true, std::memory_order_relaxed);
#if !defined(FLR_APP_BRIDGE)
          txFifo_.push(txHead_.data, txHead_.len, 0);  // auto-retry pool
          ++stats_.txRetry;
#endif
          txHeadValid_ = false;
          lbtAttempt_ = 0;
          lbtRetryAtMs_ = 0;
          // A partial staging can leave the chip mid-transition and
          // this TX will not bring it back: re-arm, or the radio stays
          // deaf until a later TX succeeds (no RX can re-arm it
          // meanwhile).
          armRx_();
        } else {
          txInFlight_ = true;
#if defined(FLR_M1_VERBOSE) && defined(ARDUINO)
          {  // bench tracing (build flag): every TX started
            char line[112];
            snprintf(line, sizeof(line),
                     "{\"t\":\"tx\",\"ms\":%lu,\"len\":%u,\"b0\":\"%02X\",\"seq\":%02X%02X}",
                     (unsigned long)now, (unsigned)txHead_.len,
                     (unsigned)txHead_.data[0], (unsigned)txHead_.data[1],
                     (unsigned)txHead_.data[2]);
            Serial.println(line);
          }
#endif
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
  while (ring_.pop(&f)) {  // filled by serviceIrq_()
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

void FlrcTransport::armRx_() {
  // Restore the RX maximum length first (TX staging overwrote it), then
  // continuous RX. The chip never leaves its RX/TX flow here: no
  // standby, no finishTransmit, no startReceive.
  traceRl("variablePacketLengthMode",
          FLR_T("varLen", radio_.variablePacketLengthMode(kFlrcMtu)));
  traceRl("setRx",
          FLR_T("setRx", radio_.setRx(RADIOLIB_SX128X_RX_TIMEOUT_INF)));
}

void FLR_IRAM FlrcTransport::dio1Isr_() {
  // Flag-only ISR. RadioLib methods must never run in interrupt
  // context: their SPI busy-waits call Arduino yield(), which is
  // vPortYield() and panics from an ISR (bench 2026-11-24: "stack
  // overflow in task loopTask" on the first TX_DONE). pump() does the
  // radio work via serviceIrq_().
  if (g_self != nullptr) {
    g_self->irqPending_.store(true, std::memory_order_relaxed);
    g_self->isrUs_.store(flrcNowUs(), std::memory_order_relaxed);
  }
}

void FlrcTransport::serviceIrq_() {
  if (!irqPending_.load(std::memory_order_relaxed)) return;
  irqPending_.store(false, std::memory_order_relaxed);
  cycBegin();
#if defined(FLR_M1_PROFILE) && defined(ARDUINO)
  {
    const uint32_t isrUs = isrUs_.load(std::memory_order_relaxed);
    g_cycLatUs = isrUs ? g_cycStartUs - isrUs : 0;
  }
#endif
  const uint16_t flags = FLR_T("irqStatus", radio_.getIrqStatus());
#if defined(FLR_M1_VERBOSE) && defined(ARDUINO)
  {  // bench tracing (build flag): every serviced IRQ, raw
    char line[96];
    snprintf(line, sizeof(line), "{\"t\":\"irq\",\"ms\":%lu,\"f\":\"0x%04X\"}",
             (unsigned long)millis(), flags);
    Serial.println(line);
  }
#endif
  if (flags & RADIOLIB_SX128X_IRQ_TX_DONE) {
    traceRl("clearIrqStatus",
            FLR_T("clrIrq", radio_.clearIrqStatus()));  // flags down
    armRx_();
#if defined(FLR_M1_PROFILE) && defined(ARDUINO)
    cycPrint("tx_done");
#endif
    txDone_.store(true, std::memory_order_relaxed);
  }
  if (!(flags & RADIOLIB_SX128X_IRQ_RX_DONE)) return;
  // A good FLRC packet reports RX_DONE ALONE on the real chip: HEADER_VALID
  // is not raised (bench 2026-11-24, t3s3_diag: flags 0x0002 on every good
  // frame). Requiring it dropped every valid frame in silence.
  const bool bad = (flags & (RADIOLIB_SX128X_IRQ_CRC_ERROR |
                             RADIOLIB_SX128X_IRQ_HEADER_ERROR)) != 0;
  // The chip never leaves RX: read FIFO status, payload and packet
  // status straight out of it, then drop the flags. Four transactions
  // replace the getPacketLength/readData/getRSSI/finishTransmit
  // + startReceive detour (23 before, bench 2026-12-04).
  uint8_t st[2] = {0, 0};  // 0x17: {payloadLength, bufferOffset}
  traceRl("getRxBufferStatus",
          FLR_T("bufStatus", radio_.getMod()->SPIreadStream(
                                 RADIOLIB_SX128X_CMD_GET_RX_BUFFER_STATUS,
                                 st, 2, false)));
  const size_t len = st[0];
  const uint8_t off = st[1];
  if (!bad) {
    // Under kFlrcMinFrame the chip raises RX_DONE with the right length
    // but stores nothing (bench 2026-11-24): stale buffer bytes, so the
    // frame is dropped like a corrupt one, unread and uncounted.
    if (len >= kFlrcMinFrame && len <= kFlrcMtu) {
      uint8_t buf[kFlrcMtu];
      traceRl("readBuffer",
              FLR_T("readBuf",
                    radio_.readBuffer(buf, (uint8_t)len, off)));
      uint8_t ps[2] = {0, 0};  // 0x1D: FLRC packet RSSI is byte 1 / -2
      traceRl("getPacketStatus",
              FLR_T("pktStatus", radio_.getMod()->SPIreadStream(
                                     RADIOLIB_SX128X_CMD_GET_PACKET_STATUS,
                                     ps, 2, false)));
      const int16_t pktRssi = (int16_t)ps[1] / -2;
      ring_.push(buf, (uint16_t)len, pktRssi);  // packet RSSI
#if defined(FLR_M1_VERBOSE) && defined(ARDUINO)
      {  // bench tracing (build flag): every PDU delivered to the ring
        char hx[4 * 12];
        for (size_t k = 0; k < 12 && k < len; ++k) {
          snprintf(hx + 3 * k, 4, "%02X ", (unsigned)buf[k]);
        }
        hx[3 * (len < 12 ? len : 12)] = '\0';
        char line[160];
        snprintf(line, sizeof(line),
                 "{\"t\":\"rx\",\"ms\":%lu,\"len\":%u,\"off\":%u,\"d\":\"%s\"}",
                 (unsigned long)millis(), (unsigned)len, (unsigned)off, hx);
        Serial.println(line);
      }
#endif
    }  // len 0 / > 127: impossible via the variable-length header; guarded
       // anyway so the ring stays clean.
  } else {
    // Corrupt payload / bad header: drop with no counter (LQ is the
    // packet success rate).
#if defined(FLR_M1_VERBOSE) && defined(ARDUINO)
    // Bench tracing (build flag): what the receiver had to drop.
    char line[96];
    snprintf(line, sizeof(line),
             "{\"t\":\"rx_drop\",\"ms\":%lu,\"f\":\"0x%04X\",\"len\":%u}",
             (unsigned long)millis(), flags, (unsigned)len);
    Serial.println(line);
#endif
  }
  // Drop the flags in every case (good, bad or out-of-range length):
  // the chip never left RX, so there is nothing to re-arm.
  traceRl("clearIrqStatus", FLR_T("clrIrq", radio_.clearIrqStatus()));
#if defined(FLR_M1_PROFILE) && defined(ARDUINO)
  cycPrint("rx");
#endif
}

}  // namespace flr
