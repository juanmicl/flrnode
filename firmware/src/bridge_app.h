#pragma once
#include <stddef.h>
#include <stdint.h>
#include "core/arq_session.h"
#include "core/config_store.h"
#include "core/hdlc.h"
#include "core/transport.h"

namespace flr {

using ByteSink = size_t (*)(void*, const uint8_t*, size_t);

// Serial HDLC <-> L2 <-> radio bridge (M2). Serial bytes in via
// onSerialByte; framed serial bytes out via the injected sink, at most
// 256 B per tick (remaining bytes park in a static output ring sized
// for one worst-case wire frame plus headroom — a full ring means the
// host stopped draining; dropped bytes are counted in
// droppedOutputBytes()). The sink returns how many bytes it took; the
// rest of the chunk is dropped and counted the same way.
// The RNS wire format has NO type byte: CTRL is detected by a content
// heuristic (payload starts with `{"` and is < 96 B); everything else
// is DATA for the ARQ layer. CTRL is request/reply only; the bridge
// never originates unsolicited wire frames (decision 1).
class BridgeApp {
 public:
  // Context: setup. Blocking: never. mtuPayload: per-fragment budget
  // forwarded to the ARQ session before begin (kMtuMaxPayload = 244 =
  // the ESP-NOW budget; FLRC builds pass flr::kFlrcMtuPayload = 121).
  BridgeApp(Transport& t, void* sinkCtx, ByteSink sink,
            size_t mtuPayload = kMtuMaxPayload);
  // Context: setup. Registers the radio callback, starts the session.
  void begin(uint32_t nowMs);
  // Context: main-loop serial poll. Blocking: never.
  void onSerialByte(uint8_t b, uint32_t nowMs);
  // Context: main loop. Polls takeSendFailed, drives session timers,
  // emits one <=256 B chunk from the output ring (bytes the sink does
  // not take are dropped and counted).
  void tick(uint32_t nowMs);
  uint32_t droppedOutputBytes() const { return oDropped_; }

  // Register the persist callback (main does the EEPROM write).
  // Context: setup. Blocking: never. Failure: none.
  void onConfigPersist(void (*cb)(const Config&, void*), void* ctx);
  // Seed the live config (main loads EEPROM once at boot).
  // Context: setup, before serving requests. Blocking: never.
  void setConfig(const Config& c) { cfg_ = c; }
  // Store the node identity (own MAC) for get node_id replies (upper-case
  // hex on the wire). Context: setup. Blocking: never.
  void setNodeId(const uint8_t mac[6]);
  // The live config; get/set mutations land here (main wiring owns
  // persistence via onConfigPersist). Context: pump/loop. Blocking: O(1).
  const Config& config() const { return cfg_; }
  // M4: transport capability caps. Defaults are the ESP-NOW tier
  // (rate/freq unsupported, pmk = CCMP keys); the FLRC main wiring sets
  // (true, true, false). Runtime flags — the core stays transport-
  // agnostic. Context: setup, before serving CTRL. Blocking: never.
  // Failure: none.
  void setCaps(bool rate, bool freq, bool pmk) {
    caps_.rate = rate;
    caps_.freq = freq;
    caps_.pmk = pmk;
  }
  // EIRP ceiling for the tx_power set path, transport-dependent
  // (ESP-NOW 17 default, FLRC 12 — compliance.md).
  // Context: setup. Blocking: never. Failure: none.
  void setMaxPower(uint8_t dbm) { maxPower_ = dbm; }

 private:
  static void onRadio_(void* ctx, const uint8_t* d, size_t n, int16_t);
  static void onDelivered_(void* ctx, const uint8_t* d, size_t n);
  static void onSerialFrame_(void* ctx, const uint8_t* p, size_t n);
  void emitFrame_(const uint8_t* payload, size_t n);
  void handleCtrl_(const uint8_t* payload, size_t n);
  void handleGetSet_(const char* buf);
  void replyRaw_(const char* s);
  Transport& t_;
  void* sinkCtx_;
  ByteSink sink_;
  ArqSession arq_;
  HdlcDeframer def_;
  Config cfg_{};
  uint8_t nodeId_[6] = {0};
  void (*persistCb_)(const Config&, void*) = nullptr;
  void* persistCtx_ = nullptr;
  uint32_t nowMs_ = 0;
  uint8_t oring_[1300];
  size_t oHead_ = 0, oTail_ = 0;
  uint32_t oDropped_ = 0;
  struct {
    bool rate = false;  // rate key supported (FLRC tier)
    bool freq = false;  // freq key supported (FLRC tier)
    bool pmk = true;    // pmk key supported (ESP-NOW CCMP)
  } caps_;
  uint8_t maxPower_ = ConfigStore::kMaxPower;
  size_t mtuPayload_ = kMtuMaxPayload;  // ARQ fragment budget (ctor)
};

// Bytes taken from the serial port per loop pass. The loop pumps the
// radio once per pass, and on FLRC the receiver must be re-armed within
// a quarter of a millisecond after a TX ends or the peer's ACK is
// missed: a 512-byte frame read in one pass kept pump() away for about
// a millisecond and cost one ACK in ten (bench 2026-12-05). The
// driver's receive buffer absorbs what waits.
constexpr size_t kSerialBytesPerPass = 16;

// The port as feedSerial() reads it: the next byte, or a negative
// value when nothing is left.
using ByteSource = int (*)(void*);
// Read at most maxBytes from the port into the bridge; returns how
// many were taken. Context: main loop. Blocking: O(maxBytes).
// Failure: none.
size_t feedSerial(BridgeApp& app, void* ctx, ByteSource next,
                  size_t maxBytes, uint32_t nowMs);

}  // namespace flr
