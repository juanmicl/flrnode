#pragma once
#include <stdint.h>
#include <atomic>
#include <RadioLib.h>

#include "core/flrc_policy.h"
#include "core/ring_buffer.h"
#include "core/transport.h"

// IRAM attribution: ESP32-family ISR flash constraint; harmless elsewhere.
#if defined(ARDUINO_ARCH_ESP32)
#define FLR_IRAM IRAM_ATTR
#else
#define FLR_IRAM
#endif

namespace flr {

// RadioLib keeps the chip-level primitives protected: lift only what
// the fast path needs (getMod for the raw stream reads, readBuffer/
// writeBuffer/clearIrqStatus/setRx/setTx/setDioIrqParams).
class FlrcRadio : public SX1280 {
 public:
  using SX1280::SX1280;
  using SX128x::getMod;
  using SX128x::readBuffer;
  using SX128x::writeBuffer;
  using SX128x::clearIrqStatus;
  using SX128x::setRx;
  using SX128x::setTx;
  using SX128x::setDioIrqParams;
};

// FLRC transport over the SX1280 (RadioLib 8.0.0), LilyGO T3S3
// "Without PA" variant. Pins are fixed per docs/wiring.md: SPI SCK 5 /
// MISO 3 / MOSI 6, NSS 7, RST 8, BUSY 36, DIO1 9; NO RF switch on this
// variant (compliance.md). Mirrors the EspNowTransport shape: SPSC RX
// ring filled by pump() from the DIO1 latch (the ISR itself only sets
// a flag: RadioLib calls are not ISR-safe on Arduino), a send-failure
// flag consumed by the bridge
// (or by pump()'s own retry in ping-pong builds), and — because
// RadioLib has no internal send queue — a static TX FIFO (flr::
// RingBuffer reuse, 8 usable frames) drained one frame per pump() with
// LBT before each TX staging (protocol.md section 7.2).
class FlrcTransport : public Transport {
 public:
  FlrcTransport();
  // Set the operating frequency in MHz (default kFlrcFreqDefault).
  // Call BEFORE begin(); begin() applies it to the radio.
  // Context: setup. Blocking: never. Failure: none — bounds are the
  // caller's duty (ConfigStore clamps to 2400-2483).
  void setFrequency(uint16_t mhz) { freqMhz_ = mhz; }
  // Set the rate in kbps: 260/520/1040 (default 260). Call BEFORE
  // begin(). Context: setup. Blocking: never. Failure: none — the
  // CTRL layer rejects other values before they get here.
  void setRate(uint16_t kbps) { rateKbps_ = kbps; }
  // Set TX power in dBm conducted (default kFlrcMaxPower; RadioLib's
  // API is integer-only, chip ceiling 13). Call BEFORE begin().
  // Context: setup. Blocking: never. Failure: none — begin() clamps
  // to [0, kFlrcMaxPower] (EIRP basis, compliance.md).
  void setTxPower(int8_t dbm) { txPower_ = dbm; }
  // Radio bring-up in the M4 spec order (SPI pins -> module wiring ->
  // beginFLRC -> high-sensitivity -> validated sync word -> CRC-3 ->
  // variable length 127 -> DIO1 ISR -> continuous RX).
  // Context: setup. Blocking: < 200 ms of SPI config writes.
  // Failure: false on the first RadioLib error; lastInitStage() and
  // lastInitErr() name it (main prints the boot error line and keeps
  // CTRL alive for diagnostics).
  bool begin() override;
  // Queue one frame. Context: any task. Blocking: never (FIFO copy).
  // Failure: false when len > kFlrcMtu (RadioLib would wrap the 7-bit
  // FLRC header silently), len < kFlrcMinFrame (the far-end chip would
  // announce such a frame but never store its payload) or the TX FIFO
  // is full (ARQ ladder recovers, arq_session.cpp ignores the return by
  // design).
  bool send(const uint8_t* data, size_t len) override;
  // Registers the RX callback invoked by pump().
  // Context: setup. Blocking: never. Failure: none.
  void onFrame(FrameCb cb, void* ctx) override;
  // Loop-side work: service the DIO1 latch (read the RX packet in
  // place, clear the TX flags, re-arm RX), drain the RX ring into the
  // callback and run one TX step (LBT -> stage from RX -> setTx ->
  // TX_DONE bookkeeping). After a TX_DONE the next TX waits
  // kFlrcTurnaroundMs: the far end is still deaf.
  // Context: main loop. Blocking: bounded by ring capacity plus a few
  // SPI transactions (< 2 ms) when a packet arrived.
  // Failure: none.
  void pump() override;
  // See Transport interface. Context: any. Blocking: never.
  const TransportStats& stats() const override { return stats_; }
  // Shortest frame this tier can deliver: kFlrcMinFrame (the chip
  // stores no shorter FLRC payload; the L2 sender pads to it).
  // Context: any. Blocking: never. Failure: none.
  uint8_t minFrameLen() const override { return kFlrcMinFrame; }
  // Sender pacing (Transport contract, read by ArqSession): one frame
  // in transit at a time, and 3 ms after an ACK or NAK from the peer.
  // Context: any. Blocking: never. Failure: none.
  uint8_t maxInFlight() const override { return kFlrcMaxInFlight; }
  uint32_t peerTurnaroundMs() const override {
    return kFlrcPeerTurnaroundMs;
  }
  // Returns-and-clears a pending RADIO send failure (TX staging error:
  // packet params, buffer write or setTx). LBT give-up never sets this.
  // Context: loop. Blocking: never. Bridge consumes it as retry #1
  // (protocol.md 7.1).
  bool takeSendFailed() override;
  // Init diagnostics for main's boot error line.
  // Context: any. Blocking: never. Failure: none.
  int16_t lastInitErr() const { return initErr_; }
  const char* lastInitStage() const { return initStage_; }
  // True when the §16.4 validator repaired the sync word (boot warn).
  // Context: any after begin(). Blocking: never. Failure: none.
  bool syncRepaired() const { return syncRepaired_; }
  // Test seam: LBT RNG source. Production default wraps the ESP32
  // hardware RNG (RadioLib randomByte() returns 0 on SX128x).
  // Context: setup (tests). Blocking: never. Failure: none.
  using RngFn = uint8_t (*)();
  void setRngForTest(RngFn r) { rng_ = r; }

 private:
  static void FLR_IRAM dio1Isr_();  // flag-only: latches irqPending_
  // Loop-context radio work latched by dio1Isr_: read the RX packet
  // into the ring, clear the TX flags, re-arm continuous RX.
  void serviceIrq_();
  // Back to continuous RX with the packet-length field restored first:
  // TX staging writes the sent length into it and the chip then stores
  // no longer frame, so every re-arm stages kFlrcMtu back before
  // setRx (bench 2026-11-24). Two transactions, no standby detour.
  // Context: loop (serviceIrq_, TX error path). Blocking: two SPI
  // transactions. Failure: RadioLib errors are traced and otherwise
  // ignored, as before.
  void armRx_();

  std::atomic<bool> irqPending_{false};  // DIO1 ISR -> loop
  std::atomic<uint32_t> isrUs_{0};      // micros() at the latch (profiler)

  uint16_t freqMhz_ = kFlrcFreqDefault;
  uint16_t rateKbps_ = 260;
  int8_t txPower_ = kFlrcMaxPower;
  // T3S3 Without-PA wiring (wiring.md): NSS 7, DIO1 9, RST 8, BUSY 36.
  Module mod_;
  FlrcRadio radio_;    // SX1280 with the fast-path primitives lifted
  RingBuffer ring_;    // RX: serviceIrq_ producer, pump consumer
  RingBuffer txFifo_;  // TX: send producer, pump consumer (8 usable)
  TransportStats stats_{};
  FrameCb cb_ = nullptr;
  void* ctx_ = nullptr;
  std::atomic<bool> sendFailed_{false};  // TX staging error -> consumer
  std::atomic<bool> txDone_{false};      // serviceIrq_ -> TX bookkeeping
  bool txInFlight_ = false;              // setTx sent, TX_DONE pend
  RingFrame txHead_{};                   // FIFO head being transmitted
  bool txHeadValid_ = false;
  uint8_t lbtAttempt_ = 0;
  uint32_t lbtRetryAtMs_ = 0;
  // Turnaround hold: txDoneAtMs_ is when pump() last serviced a TX_DONE
  // and txHold_ stays true until kFlrcTurnaroundMs has passed since
  // then (unsigned elapsed time, so the millis() wrap is harmless).
  // Only the TX start waits: the RX re-arm, the ring drain and the LBT
  // budget do not, and an RX never holds (an ACK goes out at once).
  // Context: loop (pump). Blocking: never; the frame stays queued.
  // Failure: none.
  uint32_t txDoneAtMs_ = 0;
  bool txHold_ = false;
  int16_t initErr_ = 0;
  const char* initStage_ = "";
  bool syncRepaired_ = false;
  RngFn rng_ = nullptr;
  uint32_t airtimeUs_ = 0;  // TX airtime summed in us (reported in ms)
};

}  // namespace flr
