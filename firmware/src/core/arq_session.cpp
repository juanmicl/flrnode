#include "core/arq_session.h"
#include <string.h>

namespace flr {

void ArqSession::reasmDeliver_(void* ctx, const uint8_t* d, size_t n) {
  auto* self = static_cast<ArqSession*>(ctx);
  ++self->stats_.rxDelivered;
  if (self->dcb_) self->dcb_(self->dctx_, d, n - 2);  // strip the trailer:
}                                     // the host gets exactly the L3 frame

// Frame-trailer check (P-36): the last two bytes must be the CRC-16 of
// everything before them.
bool ArqSession::verifyFrame_(void*, const uint8_t* d, size_t n) {
  if (n < 3) return false;
  const uint16_t want = (uint16_t)(((uint16_t)d[n - 2] << 8) | d[n - 1]);
  return want == (uint16_t)l2Crc16(d, n - 2);
}

void ArqSession::begin(Transport* t, uint32_t nowMs, uint16_t seedSeq) {
  t_ = t;
  // Sender pacing (5.1): the transport's limits, read once. One that
  // declares no in-flight bound still gets a frame at a time.
  maxInFlight_ = t->maxInFlight() < 1 ? 1 : t->maxInFlight();
  peerTurnaroundMs_ = t->peerTurnaroundMs();
  notBeforeMs_ = nowMs;  // nobody has held the turn so far
  nextSeq_ = seedSeq;
  firstSeq_ = 0;
  lastCum_ = 0;
  allocCounter_ = 0;
  backlogHead_ = 0;
  backlogCount_ = 0;
  stats_ = ArqStats{};
  for (auto& f : win_) f.seq = 0;
  reasm_.begin(&ArqSession::reasmDeliver_, this);
  reasm_.onVerify(&ArqSession::verifyFrame_, this);
}
void ArqSession::begin(Transport* t, uint32_t nowMs) { begin(t, nowMs, 0); }

ArqSession::TxFrame* ArqSession::freeFrame_() {
  for (auto& f : win_)
    if (f.seq == 0) return &f;
  return nullptr;
}

ArqSession::TxFrame* ArqSession::findBySeq_(uint16_t seq) {
  for (auto& f : win_)
    if (f.seq != 0 && f.seq == seq) return &f;
  return nullptr;
}

uint16_t ArqSession::allocSeq_() {
  do { ++nextSeq_; } while (nextSeq_ == L2_SEQ_SENTINEL);  // skip 0, wrap
  if (firstSeq_ == 0) firstSeq_ = nextSeq_;  // 5.4: foreign-ACK anchor
  return nextSeq_;
}

bool ArqSession::seqWouldOverflow_() const {
  // nextSeq_ is the LAST allocated seq; the next allocation is
  // nextSeq_+1 with the 0 sentinel skipped (section 5.4). The receiver
  // window is rcv_cum+1 .. rcv_cum+W, so anything above lastCum_+W is
  // overflow-dropped there (5.1: never emit SEQ > cumulative_ack + W).
  uint16_t nxt = (uint16_t)(nextSeq_ + 1);
  if (nxt == L2_SEQ_SENTINEL) nxt = 1;
  const uint16_t top = (uint16_t)(lastCum_ + kWindow);
  return (int16_t)(uint16_t)(nxt - top) > 0;
}

bool ArqSession::beyondPeerWindow_(uint16_t seq) const {
  if (lastCum_ == 0) return false;  // peer cum unknown: never hold
  const uint16_t top = (uint16_t)(lastCum_ + kWindow);
  return (int16_t)(uint16_t)(seq - top) > 0;
}

void ArqSession::setMtuPayload(size_t m) {
  if (m < 4) m = 4;  // L2 header alone
  if (m > kMtuMaxPayload) m = kMtuMaxPayload;
  mtuPayload_ = m;
}

void ArqSession::sendFragment_(TxFrame& f, uint8_t idx, bool retry,
                               uint32_t nowMs) {
  L2Pdu h{};
  h.ftype = L2_DATA_FRAG;
  h.flags = retry ? L2_FLAG_RETRY : 0;
  h.seq = f.seq;
  h.fragIdx = idx;
  h.fragCnt = f.cnt;
  uint8_t wire[L2_PDU_OVERHEAD + kMtuMaxPayload];
  const size_t m = mtuPayload_;
  const size_t off = (size_t)idx * m;
  const size_t n = (off + m > f.len) ? (f.len - off) : m;
  const size_t wlen = l2Encode(h, f.frame + off, n, wire, sizeof(wire));
#if defined(FLR_FAULT_PDU_CRC_EVERY) && defined(ARDUINO)
  // FLR_FAULT_PDU_CRC_EVERY=n: every n-th DATA PDU leaves with its
  // first payload byte flipped — the bench expects the peer to count
  // rx_crc_fail and recover it through the ARQ (P-34 path).
  static uint32_t pduCount = 0;
  if ((FLR_FAULT_PDU_CRC_EVERY) > 0 &&
      ++pduCount % (FLR_FAULT_PDU_CRC_EVERY) == 0 &&
      wlen > L2_PDU_OVERHEAD)
    wire[4] ^= 0xFF;
#endif
  if (wlen) t_->send(wire, wlen);
  f.lastSendMs[idx] = nowMs;
}

bool ArqSession::peerDue_(uint32_t nowMs) const {
  return (int32_t)(uint32_t)(nowMs - notBeforeMs_) >= 0;
}

uint8_t ArqSession::startedCount_() const {
  uint8_t n = 0;
  for (const auto& f : win_)
    if (f.seq != 0 && f.started) ++n;
  return n;
}

void ArqSession::startFrame_(TxFrame& f, uint32_t nowMs) {
  f.started = true;
  stats_.txFrags += f.cnt;
  for (uint8_t i = 0; i < f.cnt; ++i) sendFragment_(f, i, false, nowMs);
}

void ArqSession::startPending_(uint32_t nowMs) {
  for (;;) {
    if (startedCount_() >= maxInFlight_ || !peerDue_(nowMs)) return;
    // Oldest allocation first: a younger frame never jumps the queue.
    // A frame beyond the receiver's window edge (wrap band) is never
    // started: it would be overflow-dropped there and its OVERFLOW+RETRY
    // would wipe the slots that witness the cum's advance (5.4).
    TxFrame* next = nullptr;
    for (auto& f : win_)
      if (f.seq != 0 && !f.started && !beyondPeerWindow_(f.seq) &&
          (next == nullptr ||
           (int32_t)(uint32_t)(f.allocOrder - next->allocOrder) < 0))
        next = &f;
    if (next == nullptr) return;
    startFrame_(*next, nowMs);
  }
}

bool ArqSession::retransmit_(TxFrame& f, uint8_t idx, uint32_t nowMs) {
  if (f.retries[idx] >= kMaxRetries) {
    dropFrame_(f);
    return false;
  }
  ++f.retries[idx];
  ++stats_.txRetries;
  f.nakPending &= (uint16_t)~(1u << idx);  // any retransmission answers a NAK
  sendFragment_(f, idx, true, nowMs);
  return true;
}

// One NAK-listed fragment: at once, unless the peer is still deaf from
// transmitting the NAK, in which case tick() sends it once its turn
// comes (the same retry either way).
bool ArqSession::nakRetransmit_(TxFrame& f, uint8_t idx, uint32_t nowMs) {
  if (!peerDue_(nowMs)) {
    f.nakPending |= (uint16_t)(1u << idx);
    return true;
  }
  if (!retransmit_(f, idx, nowMs)) return false;  // frame dropped mid-NAK
  f.covered |= (uint16_t)(1u << idx);
  return true;
}

void ArqSession::dropFrame_(TxFrame& f) {
  ++stats_.txDropped;   // section 5.1: seq stays used; gap is legal
  f.seq = 0;
}

void ArqSession::retireAcked_(uint16_t cumSeq, uint8_t bitmap) {
  // Track the most recent cumulative ACK (monotonic, modular): it bounds
  // SEQ allocation after out-of-order retirements (section 5.1).
  if ((int16_t)(uint16_t)(cumSeq - lastCum_) > 0) lastCum_ = cumSeq;
  for (auto& f : win_) {
    if (f.seq == 0) continue;
    const int16_t d = (int16_t)(f.seq - cumSeq);
    if (d <= 0) {                       // cum or older: fully delivered
      f.seq = 0;
      continue;
    }
    if (d <= 8 && (bitmap & (1u << (7 - (d - 1))))) {
      f.seq = 0;                        // in-window bitmap bit: complete
    }
  }
}

void ArqSession::rekeyWindow_() {
  // Oldest allocation first: allocOrder is strictly increasing, so each
  // pass picks the smallest order above the one re-keyed before it.
  uint32_t prev = 0;
  for (uint8_t r = 0; r < kWindow; ++r) {
    TxFrame* next = nullptr;
    for (auto& f : win_)
      if (f.seq != 0 && f.allocOrder > prev &&
          (next == nullptr || f.allocOrder < next->allocOrder))
        next = &f;
    if (next == nullptr) break;
    prev = next->allocOrder;
    // A started frame's fragments were already counted by startFrame_;
    // subtract so the re-start below does not count them twice.
    if (next->started) stats_.txFrags -= next->cnt;
    next->seq = allocSeq_();            // fresh SEQ; allocOrder kept
    next->covered = 0;
    next->nakPending = 0;
    next->started = false;              // pacing hands it over again
    memset(next->retries, 0, sizeof(next->retries));
    memset(next->lastSendMs, 0, sizeof(next->lastSendMs));
  }
}

// Queue a wire frame already staged in f->frame (with its trailer).
bool ArqSession::enqueueWindow_(size_t wireLen, uint32_t nowMs, TxFrame* f) {
  f->len = (uint16_t)wireLen;
  f->seq = allocSeq_();
  f->cnt = fragSplit(f->frame, wireLen,
                     [](void*, uint8_t, uint8_t, const uint8_t*, size_t) {},
                     nullptr, mtuPayload_);
  f->covered = 0;
  f->nakPending = 0;
  f->started = false;
  memset(f->retries, 0, sizeof(f->retries));
  f->allocOrder = ++allocCounter_;
  // Queued, nothing on air, no timers. It starts here only while the
  // in-flight bound and the peer's turnaround allow it and no older
  // frame is waiting; otherwise tick() starts it.
  startPending_(nowMs);
  return f->cnt != 0;
}

bool ArqSession::tx(const uint8_t* frame, size_t len, uint32_t nowMs) {
  if (len == 0 || len > L3_MAX || frame == nullptr) {
    ++stats_.txTooBig;
    return false;
  }
  const uint16_t c = (uint16_t)l2Crc16(frame, len);
  TxFrame* f = freeFrame_();
  // Park instead of allocating past the ACKed window: after an
  // out-of-order retirement a slot can be free while nextSeq_ still
  // sits beyond lastCum_+W — such a frame would be overflow-dropped by
  // the receiver and burn 5 retries. Park (no seq, no counters beyond
  // admission); promotion re-checks on every ack tick. The CRC trailer
  // is appended in place (protocol v2): no stack temporary.
  if (f == nullptr || seqWouldOverflow_()) {
    if (backlogCount_ >= kBacklog) {
      ++stats_.txWindowOverflow;
      return false;
    }
    const size_t slot = (backlogHead_ + backlogCount_) % kBacklog;
    memcpy(backlog_[slot], frame, len);
    backlog_[slot][len] = (uint8_t)(c >> 8);
    backlog_[slot][len + 1] = (uint8_t)c;
    backlogLen_[slot] = (uint16_t)(len + 2);
    ++backlogCount_;
    ++stats_.txFrames;  // accepted: parked frames count on admission
    return true;
  }
  memcpy(f->frame, frame, len);
  f->frame[len] = (uint8_t)(c >> 8);
  f->frame[len + 1] = (uint8_t)c;
  const bool ok = enqueueWindow_(len + 2, nowMs, f);
  if (ok) ++stats_.txFrames;
  return ok;
}

void ArqSession::promoteBacklog_(uint32_t nowMs) {
  while (backlogCount_ > 0) {
    // Fix (5.1): a parked frame stays parked while its future seq would
    // land outside the ACKed window — wait for the next ACK to advance.
    if (seqWouldOverflow_()) break;
    TxFrame* f = freeFrame_();
    if (f == nullptr) break;
    const size_t slot = backlogHead_;
    const uint16_t len = backlogLen_[slot];
    // Promote into the now-free slot WITHOUT re-counting txFrames (the
    // frame was counted when it was parked). The wire frame (with its
    // trailer) copies from the backlog slot.
    memcpy(f->frame, backlog_[slot], len);
    enqueueWindow_(len, nowMs, f);
    backlogHead_ = (backlogHead_ + 1) % kBacklog;
    --backlogCount_;
  }
}

void ArqSession::onPdu(const uint8_t* raw, size_t len, uint32_t nowMs) {
  L2Pdu h;
  const uint8_t* pl;
  size_t pn;
  bool crcOk = true;
  if (!l2Decode(raw, len, &h, &pl, &pn, &crcOk)) {
    // P-34: a PDU whose trailer does not match is dropped at decode and
    // counted; no other counter or state moves.
    if (!crcOk) ++stats_.rxCrcFail;
    return;
  }
  if (h.ftype == L2_ACK) {
    const uint16_t cum = h.seq;
    const uint8_t bitmap = (uint8_t)((h.fragIdx << 4) | h.fragCnt);
    // Before this session's first allocation there is nothing to retire
    // and the foreign-ACK test has no anchor: an ACK that arrives then
    // (a peer's leftover from before a reboot) only counts for the
    // half-duplex turnaround. lastCum_ stays 0, so the resync below
    // stays armed for the first ACK that follows an allocation.
    if (firstSeq_ == 0) {
      notBeforeMs_ = nowMs + peerTurnaroundMs_;
      return;
    }
    // Section 5.4 resync: until the first accepted ACK, a cum that is
    // LINEARLY farther from our first allocated SEQ than the whole
    // allocation belongs to a peer that kept counting through our
    // reboot. A half-range comparison cannot work here — the distance
    // between the boot numbering and the peer's cum is unbounded.
    if (lastCum_ == 0 &&
        (uint16_t)(cum - firstSeq_) > (uint16_t)(nextSeq_ - firstSeq_)) {
      lastCum_ = cum;  // accepted either way; this also unblocks backlog
      // Wrap band: our SEQs sit within W of the peer's cum, inside its
      // retirement reach — keep them and retire by the ACK as usual.
      const int16_t behind = (int16_t)(uint16_t)(firstSeq_ - cum);
      if (behind >= 1 && behind <= (int16_t)kWindow) {
        retireAcked_(cum, bitmap);
        // Wrap-band tail: frames now beyond the receiver's window edge
        // (they wrap far below the peer's cum) were started on the old
        // numbering — un-start them so their OVERFLOW+RETRY cannot wipe
        // the slots that witness the cum's advance. The start gate keeps
        // them held until the cum advances (5.4).
        for (auto& f : win_)
          if (f.seq != 0 && beyondPeerWindow_(f.seq)) f.started = false;
      } else {
        nextSeq_ = cum;
        rekeyWindow_();
      }
      notBeforeMs_ = nowMs + peerTurnaroundMs_;  // the resync ACK is a
      return;                                    // peer transmission
    }
    retireAcked_(cum, bitmap);
    // The peer just transmitted and is deaf for its turnaround: the
    // frame this ACK frees a place for starts in tick(), not before.
    notBeforeMs_ = nowMs + peerTurnaroundMs_;
    return;
  }
  if (h.ftype == L2_NAK) {
    notBeforeMs_ = nowMs + peerTurnaroundMs_;  // same, after its NAK
    for (size_t e = 0; e + 3 <= pn; e += 3) {
      const uint16_t seq = (uint16_t)((pl[e] << 8) | pl[e + 1]);
      const uint8_t mask = pl[e + 2];
      TxFrame* f = findBySeq_(seq);
      // A pending frame was never on air: there is nothing to repeat.
      if (f == nullptr || !f->started) continue;
      for (uint8_t j = 0; j < 15 && j < f->cnt; ++j) {
        if (mask & (1u << j)) {
          // NAK retransmits REGARDLESS of covered (amended 5.1): the
          // listed fragment may have gone missing after being covered.
          if (!nakRetransmit_(*f, j, nowMs)) return;  // frame dropped mid-NAK
        }
      }
    }
    return;
  }
  if (h.ftype == L2_DATA_FRAG) {
    ++stats_.rxFrags;
    const FragRx r = reasm_.onFragment(h.seq, h.fragIdx, h.fragCnt, pl,
                                       pn, nowMs);
    switch (r) {
      case FragRx::STALE:
        ++stats_.rxStale;                 // still counted (5.5)
        if (h.flags & L2_FLAG_RETRY) {
          // 5.4 resync: a RETRY-marked stale fragment is one the sender
          // still holds — re-ACK it so its ladder stops (a lost final
          // ACK must not cost the frame). From W behind the cum on, no
          // live sender can hold the frame: it rebooted alone, and its
          // re-keyed frames must not merge with our leftovers — wipe.
          if ((uint16_t)(reasm_.rcvCum() - h.seq) >= kWindow)
            reasm_.clearSlots();
          emitAck_();
        }                                 // else silent (P-07)
        return;
      case FragRx::ACCEPTED_DUP:
        ++stats_.rxDups;                 // idempotent re-ACK trigger (5.2)
        emitAck_();
        return;
      case FragRx::OVERFLOW:
        ++stats_.rxWindowOverflow;       // still counted (5.5)
        if (h.flags & L2_FLAG_RETRY) {
          // 5.4 resync: a live sender is never ahead of the window — a
          // RETRY-marked overflow fragment is a rebooted sender. Same
          // answer as the stale case (the wipe always fires here), in
          // place of the empty NAK.
          if ((uint16_t)(reasm_.rcvCum() - h.seq) >= kWindow)
            reasm_.clearSlots();
          emitAck_();
          return;
        }
        emitNak_(RxReport{});            // empty NAK: receiver is ahead
        return;
      case FragRx::META_CONFLICT:
        ++stats_.metaConflict;
        break;                           // fall through to report
      case FragRx::CRC_FAIL:
        ++stats_.rxFrameFail;            // complete frame, bad trailer
        break;   // ordinary partial slot: the common tail NAKs it back
      case FragRx::ACCEPTED:
        break;
    }
    if (reasm_.takeCompleted()) emitAck_();  // 5.2: ANY slot completion
    // 5.3 NAK, burst-safe trigger (arriving lower-gap only; aged slots
    // via the per-slot age latch). report()'s raw NAK list is NOT used
    // here — it would NAK fragments still in flight on every arrival.
    const RxReport rep = reasm_.nakReport(h.seq, h.fragIdx, nowMs);
    if (rep.nakCount > 0) emitNak_(rep);
    return;
  }
  // L2_CTRL: decodes, no M2 handler — drop silently.
}

void ArqSession::tick(uint32_t nowMs) {
  reasm_.tick(nowMs);
  // 5.2: tick-side completions too — a GC-advance or an aged complete
  // slot delivering here moves rcvCum without any DATA arrival; report
  // it so the sender's window keeps moving.
  if (reasm_.takeCompleted()) emitAck_();
  // 5.3, age half of the trigger: a slot that went quiet while partial
  // (burst over, fragment genuinely lost) gets ONE NAK per episode.
  const RxReport aged = reasm_.agedNakReport(nowMs);
  if (aged.nakCount > 0) emitNak_(aged);
  // Pacing (5.1): queued frames start, oldest first, while the in-flight
  // bound and the peer's turnaround allow it. A frame that has not
  // started has no timers, so the ladder below never sees it.
  startPending_(nowMs);
  for (auto& f : win_) {
    if (f.seq == 0 || !f.started) continue;
    if (f.nakPending && peerDue_(nowMs)) {
      // The peer's turn has come: send what its NAK asked for, deferred.
      for (uint8_t j = 0; j < 15 && f.seq != 0; ++j)
        if (f.nakPending & (1u << j)) nakRetransmit_(f, j, nowMs);
      if (f.seq == 0) continue;  // the deferred retry exhausted the frame
    }
    for (uint8_t i = 0; i < f.cnt; ++i) {
      uint32_t tmo = kRetryBaseMs << f.retries[i];
      if (tmo > kRetryCapMs) tmo = kRetryCapMs;
      if (f.covered & (1u << i)) {
        // Covered = ONE ladder skip (amended 5.1): once the fragment's
        // own ladder boundary passes, the bit clears and it rejoins the
        // normal ladder — every fragment stays reachable until
        // MAX_RETRIES.
        if (nowMs - f.lastSendMs[i] < tmo) continue;
        f.covered &= (uint8_t)~(1u << i);
      }
      if (f.retries[i] >= kMaxRetries) { dropFrame_(f); break; }
      if (nowMs - f.lastSendMs[i] >= tmo) retransmit_(f, i, nowMs);
      if (f.seq == 0) break;                  // dropped inside retransmit_
    }
  }
  promoteBacklog_(nowMs);
}

void ArqSession::onDelivered(DeliverCb cb, void* ctx) {
  dcb_ = cb;
  dctx_ = ctx;
}

void ArqSession::onTransportSendFailed(uint32_t nowMs) {
  TxFrame* oldest = nullptr;
  for (auto& f : win_) {
    // Only a started frame was handed to the transport, so only one of
    // those can own the failure.
    if (f.seq == 0 || !f.started) continue;
    if (oldest == nullptr || f.allocOrder < oldest->allocOrder) oldest = &f;
  }
  if (oldest == nullptr) return;
  for (uint8_t i = 0; i < oldest->cnt; ++i) {
    if (!(oldest->covered & (1u << i))) {
      retransmit_(*oldest, i, nowMs);   // retry #1 per section 7.1
      return;
    }
  }
}

void ArqSession::emitAck_() {
  const RxReport rep = reasm_.report();
  uint8_t wire[L2_PDU_OVERHEAD];  // exactly the FLRC minimum (6 bytes)
  const size_t n = l2EncodeAck(reasm_.rcvCum(), rep.ackBitmap, wire,
                               sizeof(wire));
  if (n && t_->send(wire, n)) ++stats_.ackSent;
}

void ArqSession::emitNak_(const RxReport& rep) {
  uint8_t wire[L2_PDU_MAX];  // a 4-entry NAK is 6 + 12 = 18 bytes
  const size_t n = l2EncodeNak(rep.nakSeqs, rep.nakMasks, rep.nakCount,
                               wire, sizeof(wire));
  if (n && t_->send(wire, n)) ++stats_.nakSent;
}

}  // namespace flr
