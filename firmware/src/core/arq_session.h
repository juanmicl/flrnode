#pragma once
#include <stdint.h>
#include "core/fragmenter.h"
#include "core/l2_pdu.h"
#include "core/transport.h"

namespace flr {

// ESP-NOW MTU (protocol.md section 4). The largest per-fragment payload
// budget in the tree is this minus the 6-byte PDU overhead.
constexpr size_t L2_ESPNOW_MTU = 250;
// Largest per-fragment payload budget in the tree (ESP-NOW). FLRC's is
// kFlrcMtuPayload (core/flrc_policy.h). Protocol v2: budget = MTU - 6.
constexpr size_t kMtuMaxPayload = L2_ESPNOW_MTU - L2_PDU_OVERHEAD;

struct ArqStats {
  uint32_t txFrames = 0, txFrags = 0, txRetries = 0, txDropped = 0,
           txTooBig = 0, txWindowOverflow = 0, metaConflict = 0;
  uint32_t rxFrags = 0, rxDelivered = 0, rxDups = 0, rxStale = 0,
           rxWindowOverflow = 0, rxCrcFail = 0, rxFrameFail = 0,
           nakSent = 0, ackSent = 0;
};

// Single-peer section 5 session: sender window + receiver reassembly.
// All methods loop-context except onPdu (pump context). Timer math is
// uint32 subtraction (wraparound-safe).
//
// Sender pacing (section 5.1). A frame queued in the window is PENDING
// until it is STARTED: only then are its fragments handed to the
// transport and its retry timers armed. A frame starts while fewer than
// the transport's maxInFlight() frames are started and the peer's
// peerTurnaroundMs() after its last ACK or NAK have elapsed, oldest
// allocation first (from tx(), backlog promotion or tick()). With the
// default limits (8 frames, 0 ms) every frame starts as it is queued.
class ArqSession {
 public:
  using DeliverCb = void (*)(void*, const uint8_t*, size_t);
  // Context: setup. Blocking: never. seedSeq: test seam (P-11 wrap).
  // Reads the transport's pacing limits (maxInFlight, clamped to at
  // least 1; peerTurnaroundMs), so set them on the transport first.
  void begin(Transport* t, uint32_t nowMs);
  void begin(Transport* t, uint32_t nowMs, uint16_t seedSeq);
  // Set the per-fragment payload budget = transport MTU minus the
  // 6-byte PDU overhead of protocol v2 (ESP-NOW 244, FLRC 121; derive
  // from the transport's MTU, never a literal). Call BEFORE begin().
  // Context: setup. Blocking: never. Failure: none — values outside
  // [4, kMtuMaxPayload] snap to the nearest bound.
  void setMtuPayload(size_t m);
  // Queue one L3 frame (<= 512 B). Oversize, or null/empty: false +
  // txTooBig++. The frame gets its CRC-16 trailer appended (in place,
  // in the window slot or backlog slot) and the WIRE frame is what is
  // fragmented and buffered.
  // Window full: parks in the 4-frame backlog (drained in tick).
  // Backlog full: false + txWindowOverflow++ (never silent).
  // The frame starts here only while the pacing limits allow; otherwise
  // it waits in the window for tick() (nothing on air, no timers).
  // Context: loop. Blocking: one fragmentation burst + sends.
  bool tx(const uint8_t* frame, size_t len, uint32_t nowMs);
  // One raw PDU from the transport pump: DATA -> reassembler (+ ACK/NAK
  // emission per section 5.2 triggers; a RETRY-marked stale or overflow
  // fragment is re-ACKed and, from W behind the cum on, wipes the
  // receive slots — section 5.4 resync; a PDU failing its CRC counts
  // rx_crc_fail and is dropped; a completing frame failing its trailer
  // counts rx_frame_fail and is an ordinary loss), ACK -> retire window
  // frames, or — before the first accepted ACK — resync a rebooted
  // sender (foreign-ACK test, re-key in place), NAK -> retransmit of
  // listed fragments: at once, or once the peer's turnaround has
  // elapsed when it has not (tick sends it, counted as the same retry).
  // After an ACK or NAK new frames wait out that turnaround. L2_CTRL
  // drops. Context: pump. Blocking: bounded by one frame.
  void onPdu(const uint8_t* raw, size_t len, uint32_t nowMs);
  // Starts pending frames (pacing, oldest first), then the timer ladder
  // (60 ms << retries, cap 500 ms, max 5 -> DROPPED) over STARTED frames
  // only, deferred NAK retransmissions, backlog promotion, receiver slot
  // GC hand-off.
  // Context: loop. Blocking: bounded by window contents.
  void tick(uint32_t nowMs);
  void onDelivered(DeliverCb cb, void* ctx);
  // Consumes the transport's send-failure flag as retry #1 of the
  // oldest STARTED frame's first unacknowledged fragment (section 7.1):
  // only a started frame was handed to the transport. Nothing is
  // started: no-op. Context: pump.
  void onTransportSendFailed(uint32_t nowMs);
  const ArqStats& stats() const { return stats_; }

 private:
  static constexpr size_t kWindow = 8;
  static constexpr size_t kBacklog = 4;
  static constexpr uint32_t kRetryBaseMs = 60;
  static constexpr uint32_t kRetryCapMs = 500;
  static constexpr uint8_t kMaxRetries = 5;

  struct TxFrame {
    uint16_t seq = 0;        // 0 = free
    uint16_t len = 0;        // wire length: frame + CRC-16 trailer
    uint8_t cnt = 0;
    uint32_t allocOrder = 0; // oldest-unacked tiebreak
    uint16_t covered = 0;    // fragments accounted by last ACK/NAK
    uint16_t nakPending = 0; // NAK-listed fragments awaiting the peer's
                             // turnaround (retransmitted by tick)
    bool started = false;    // fragments handed to the transport
    uint8_t retries[15] = {0};
    uint32_t lastSendMs[15] = {0};
    uint8_t frame[L3_WIRE_MAX];  // wire frame: L3 bytes + trailer
  };

  TxFrame* freeFrame_();
  TxFrame* findBySeq_(uint16_t seq);
  uint16_t allocSeq_();  // pre-increments past the 0 sentinel; the first
                         // SEQ it returns after begin() latches firstSeq_
                         // (the 5.4 foreign-ACK anchor)
  // True when the NEXT seq to allocate would land beyond the receiver's
  // window top (lastCum_ + W, section 5.1). Modular: handles SEQ wrap.
  // Context: loop/pump. Blocking: never. Failure: none.
  bool seqWouldOverflow_() const;
  // True when `seq` already sits beyond the receiver's window top
  // (lastCum_ + W, section 5.1) — a frame there would be overflow-
  // dropped by the receiver. False while lastCum_ == 0 (the peer's cum
  // is unknown; nothing has been accepted). Modular: handles SEQ wrap.
  // Context: loop/pump. Blocking: never. Failure: none.
  bool beyondPeerWindow_(uint16_t seq) const;
  // Frame-trailer check registered as the reassembler's completion
  // verifier (P-36): the last two bytes must be the CRC-16 of
  // everything before them (n >= 3). Context: pump, at completion.
  // Blocking: O(n) bitwise. Failure: false = ordinary loss (the slot
  // restarts empty).
  static bool verifyFrame_(void* ctx, const uint8_t* d, size_t n);
  // True once the peer's turnaround after its last ACK or NAK to us has
  // elapsed (wrap-safe). Context: loop/pump. Blocking: never. Failure:
  // none.
  bool peerDue_(uint32_t nowMs) const;
  // Frames in the window that are started. Context: loop/pump.
  // Blocking: never. Failure: none (0..kWindow).
  uint8_t startedCount_() const;
  // Hands a frame's fragments to the transport and arms its retry
  // timers. Context: loop/pump. Blocking: one frame's sends.
  // Failure: none (a refused send is the ladder's, as for any fragment).
  void startFrame_(TxFrame& f, uint32_t nowMs);
  // Starts pending frames, oldest allocation first, while fewer than
  // maxInFlight_ are started and the peer's turnaround has elapsed.
  // Context: loop/pump. Blocking: bounded by the window's sends.
  // Failure: none; what cannot start stays pending.
  void startPending_(uint32_t nowMs);
  // Queue a wire frame ALREADY in f->frame (with its trailer): assigns
  // the SEQ, counts the fragments, and leaves the frame pending.
  // Context: loop/pump. Blocking: never. Failure: false only if the
  // fragment count would exceed 15 (cannot happen for <= 514 bytes).
  bool enqueueWindow_(size_t wireLen, uint32_t nowMs, TxFrame* f);
  void sendFragment_(TxFrame& f, uint8_t idx, bool retry, uint32_t nowMs);
  bool retransmit_(TxFrame& f, uint8_t idx, uint32_t nowMs);
  // One NAK-listed fragment: retransmitted at once, or deferred to tick
  // while the peer is deaf from sending the NAK. Context: pump/loop.
  // Blocking: one send. Failure: false when the retry exhausted the
  // frame (dropped); true otherwise, whether sent now or deferred.
  bool nakRetransmit_(TxFrame& f, uint8_t idx, uint32_t nowMs);
  void dropFrame_(TxFrame& f);
  void retireAcked_(uint16_t cumSeq, uint8_t bitmap);
  // Section 5.4 resync: re-key every window frame in place, oldest
  // allocation first — a fresh SEQ each (allocation resumes from the
  // foreign ACK's cum), retries, covered bits, last-send times, started
  // flag and pending NAKs reset; allocOrder, payload and fragmentation
  // kept; a frame that was started has its fragment count subtracted
  // from tx_frags (startFrame_ adds it back when the pacing starts the
  // re-keyed frame). Counters otherwise untouched (nothing dropped).
  // Context: pump (from onPdu). Blocking: bounded by the window.
  // Failure: none (a re-keyed frame can land beyond the receiver's
  // window edge at the wrap — the 8th frame at cum 65528 sits at
  // distance 9 until the cum reaches 65535; such a frame is held
  // unstarted by the start gate until the cum advances).
  void rekeyWindow_();
  void promoteBacklog_(uint32_t nowMs);
  void emitAck_();
  void emitNak_(const RxReport& rep);
  static void reasmDeliver_(void* ctx, const uint8_t* d, size_t n);

  Transport* t_ = nullptr;
  size_t mtuPayload_ = L2_ESPNOW_MTU - L2_PDU_OVERHEAD;  // budget
  // Sender pacing limits, read from the transport in begin().
  uint8_t maxInFlight_ = 8;        // started frames allowed at once
  uint32_t peerTurnaroundMs_ = 0;  // peer is deaf this long after it
                                   // transmitted an ACK or NAK to us
  uint32_t notBeforeMs_ = 0;       // no new transmission before (wrap-safe)
  TxFrame win_[kWindow];
  uint8_t backlog_[kBacklog][L3_WIRE_MAX];
  uint16_t backlogLen_[kBacklog] = {0};
  size_t backlogHead_ = 0, backlogCount_ = 0;
  uint16_t nextSeq_ = 0;
  uint16_t firstSeq_ = 0;  // first SEQ allocSeq_() returned since begin()
                           // (5.4 foreign-ACK anchor); 0 = none allocated
  uint16_t lastCum_ = 0;  // cumulative ACK of the most recent ACK (5.1
                          // window bound for new SEQ allocation)
  uint32_t allocCounter_ = 0;
  Reassembler reasm_;
  DeliverCb dcb_ = nullptr;
  void* dctx_ = nullptr;
  ArqStats stats_;
};

}  // namespace flr
