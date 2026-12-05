#include "core/fragmenter.h"
#include "core/l2_pdu.h"
#include <string.h>

namespace flr {

uint8_t fragSplit(const uint8_t* frame, size_t len, FragSink sink, void* ctx,
                  size_t mtuPayload) {
  if (frame == nullptr || sink == nullptr) return 0;
  if (len == 0 || len > L3_WIRE_MAX) return 0;  // wire bound: L3 + trailer
  if (mtuPayload == 0) return 0;
  // Overflow-free ceil: len + mtuPayload - 1 could wrap size_t for a
  // large caller-supplied mtuPayload; divide-then-add cannot.
  const size_t cntSz = len / mtuPayload + (len % mtuPayload ? 1 : 0);
  if (cntSz > 15) return 0;
  const uint8_t cnt = (uint8_t)cntSz;
  for (uint8_t i = 0; i < cnt; ++i) {
    const size_t off = (size_t)i * mtuPayload;
    const size_t n = (off + mtuPayload > len) ? (len - off) : mtuPayload;
    sink(ctx, i, cnt, frame + off, n);
  }
  return cnt;
}

// ---- Reassembler ----

void Reassembler::begin(Deliver d, void* ctx) {
  deliver_ = d; dctx_ = ctx; rcvCum_ = 0; haveBase_ = false;
  completedSince_ = false;
  for (auto& s : slots_) { s.cnt = 0; s.agedNakLatch = false; }
}

void Reassembler::onVerify(Verify v, void* ctx) {
  verify_ = v;
  vctx_ = ctx;
}
void Reassembler::tick(uint32_t nowMs) {
  // GC: aged PARTIAL slots are discarded. Aged COMPLETE slots are kept —
  // delivering a complete frame is always correct, and GC-advance needs
  // them as the aging witness for the skip below.
  for (auto& s : slots_) {
    if (s.cnt == 0 || nowMs - s.lastTouchMs <= kSlotGcMs) continue;
    const uint16_t all = (uint16_t)((1u << s.cnt) - 1);
    if (s.recvBits != all) s.cnt = 0;  // partial → discard
  }
  // GC-advance (section 6.5 amendment): while the head-of-window slot is
  // ABSENT and the oldest existing slot has aged past T_slot_gc, advance
  // rcvCum past it (MODULAR, sentinel-skipping). Partial heads are never
  // skipped; a present head stops the advance; tryAdvance_ below then
  // delivers contiguous completes. Baseline guard: before the first
  // delivery (haveBase_ false) the advance never runs — a restarted
  // sender's early seqs must not desync rcvCum.
  for (;;) {
    if (!haveBase_) break;
    uint16_t head = (uint16_t)(rcvCum_ + 1);
    if (head == L2_SEQ_SENTINEL) head = 1;  // sentinel skip
    if (findSlot_(head) != nullptr) break;
    bool any = false;
    uint32_t oldestAge = 0;
    for (auto& s : slots_) {
      if (s.cnt == 0) continue;
      const uint32_t age = nowMs - s.lastTouchMs;  // modular delta
      if (!any || age > oldestAge) { oldestAge = age; any = true; }
    }
    if (!any || oldestAge <= kSlotGcMs) break;
    rcvCum_ = head;
    completedSince_ = true;  // 5.2: the advance is ACK-worthy
  }
  tryAdvance_();
}

Reassembler::Slot* Reassembler::findSlot_(uint16_t seq) {
  for (auto& s : slots_)
    if (s.cnt != 0 && s.seq == seq) return &s;
  return nullptr;
}

Reassembler::Slot* Reassembler::allocSlot_(uint16_t seq, uint32_t nowMs) {
  for (auto& s : slots_)
    if (s.cnt == 0) {
      s.seq = seq; s.cnt = 1;  // cnt set by caller; mark in use
      s.recvBits = 0; s.fragSize = 0; s.lastLen = 0;
      s.lastTouchMs = nowMs; s.agedNakLatch = false;
      return &s;
    }
  // no free slot: evict the least recently touched (MODULAR "older
  // than": the delta-negative slot wins, wrap-safe at 49.7 days)
  Slot* victim = &slots_[0];
  for (auto& s : slots_)
    if ((int32_t)(uint32_t)(s.lastTouchMs - victim->lastTouchMs) < 0)
      victim = &s;
  victim->seq = seq; victim->cnt = 1; victim->recvBits = 0;
  victim->fragSize = 0; victim->lastLen = 0;
  victim->lastTouchMs = nowMs; victim->agedNakLatch = false;
  return victim;
}

void Reassembler::tryAdvance_() {
  // The FIRST completed frame baselines a booting receiver (rcvCum_ jumps
  // to its seq — there is no earlier history to wait for); any partial
  // slots at or below the new rcvCum are stale zombies and are freed.
  // Afterwards the advance is strictly contiguous, MODULAR, and skips the
  // 0 sentinel (senders never use it): a complete slot above a gap stays
  // blocked and shows up in the ACK bitmap / NAK instead.
  bool advanced = true;
  while (advanced) {
    advanced = false;
    for (auto& s : slots_) {
      if (s.cnt == 0) continue;
      const uint16_t all = (uint16_t)((1u << s.cnt) - 1);
      if (s.recvBits != all) continue;
      if (haveBase_) {
        uint16_t expected = (uint16_t)(rcvCum_ + 1);
        if (expected == L2_SEQ_SENTINEL) expected = 1;
        if (s.seq != expected) continue;
      }
      const size_t total = (s.cnt == 1)
          ? s.lastLen
          : (size_t)(s.cnt - 1) * s.fragSize + s.lastLen;
      if (deliver_) deliver_(dctx_, s.buf, total);
      rcvCum_ = s.seq;
      completedSince_ = true;  // 5.2: a completion/delivery ACKs
      if (!haveBase_) {
        haveBase_ = true;
        for (auto& z : slots_)
          if (z.cnt != 0 && (uint16_t)(z.seq - rcvCum_) >= 32768) z.cnt = 0;
      }
      s.cnt = 0;  // free
      advanced = true;
    }
  }
}

FragRx Reassembler::onFragment(uint16_t seq, uint8_t idx, uint8_t cnt,
                               const uint8_t* data, size_t n,
                               uint32_t nowMs) {
  // Stale/window classification is baseline-gated and MODULAR (P-11: a
  // booting receiver accepts the first frame wherever its seq starts).
  // Post-baseline: behind (>= 32768 modular) = stale, ahead > window =
  // overflow. PRE-baseline: everything is accepted — the first
  // COMPLETION baselines rcvCum wherever the live sender happens to be,
  // so a rebooted receiver resyncs on first contact (CCMP peer auth
  // bounds who can reach us); a magnitude check here would wedge the
  // link until seq wraparound instead.
  if (haveBase_) {
    const uint16_t relRaw = (uint16_t)(seq - rcvCum_);
    if (relRaw == 0 || relRaw >= 32768) return FragRx::STALE;  // seq <= cum
    if (relRaw > (uint16_t)kSlots) return FragRx::OVERFLOW;
  }

  FragRx outcome = FragRx::ACCEPTED;
  Slot* s = findSlot_(seq);
  if (s != nullptr && s->cnt != cnt) {
    // P-13: the ARRIVING fragmentation wins (a re-fragmented resend
    // may use a different, even smaller, cnt). Reset under new cnt;
    // the arriving fragment is stored under the new layout and
    // META_CONFLICT is reported so the caller can count the event.
    s->recvBits = 0; s->fragSize = 0; s->lastLen = 0;
    s->cnt = cnt; s->lastTouchMs = nowMs; s->agedNakLatch = false;
    outcome = FragRx::META_CONFLICT;
  } else if (s == nullptr) {
    s = allocSlot_(seq, nowMs);
    s->cnt = cnt;
  }
  const uint16_t bit = (uint16_t)(1u << idx);
  if (s->recvBits & bit) return FragRx::ACCEPTED_DUP;  // idempotent merge
  s->lastTouchMs = nowMs;
  s->agedNakLatch = false;  // a stored fragment re-arms the aged NAK

  // Placement: non-last fragments are full and define fragSize; the
  // last fragment sits at (cnt-1)*fragSize. A last-fragment arriving
  // before any non-last (fragSize unknown) is accepted but not stored
  // — its bytes are not held, so the NAK mask keeps requesting it, and
  // completeness still waits for the re-received tail (converges, P-05).
  if (idx + 1 == cnt && cnt > 1) {
    if (s->fragSize == 0) return FragRx::ACCEPTED;      // unplaceable yet
    if ((size_t)(cnt - 1) * s->fragSize + n > L3_WIRE_MAX)
      return FragRx::ACCEPTED;
    memcpy(s->buf + (size_t)(cnt - 1) * s->fragSize, data, n);
    s->lastLen = (uint16_t)n;
  } else {
    s->fragSize = (uint16_t)n;                           // full fragment
    if ((size_t)idx * n + n > L3_WIRE_MAX) return FragRx::ACCEPTED;
    memcpy(s->buf + (size_t)idx * n, data, n);
    if (cnt == 1) s->lastLen = (uint16_t)n;
  }
  s->recvBits |= (uint16_t)(1u << idx);
  if (s->recvBits == (uint16_t)((1u << s->cnt) - 1)) {
    // Completion verification (protocol v2, P-36), BEFORE anything
    // reports the frame: a bad trailer clears the slot (it must receive
    // every fragment again), leaves the completion latch alone and
    // never reaches tryAdvance_ — the ordinary gap/aged NAK brings the
    // fragments back.
    const size_t total = (s->cnt == 1)
        ? s->lastLen
        : (size_t)(s->cnt - 1) * s->fragSize + s->lastLen;
#if defined(FLR_FAULT_FRAME_CRC_EVERY) && defined(ARDUINO)
    // FLR_FAULT_FRAME_CRC_EVERY=n: every n-th completion flips one byte
    // in the middle of the reassembly buffer — the bench expects
    // rx_frame_fail to count it and the ARQ to recover (P-36 path).
    static uint32_t completions = 0;
    if ((FLR_FAULT_FRAME_CRC_EVERY) > 0 &&
        ++completions % (FLR_FAULT_FRAME_CRC_EVERY) == 0)
      s->buf[total / 2] ^= 0xFF;
#endif
    if (verify_ != nullptr && !verify_(vctx_, s->buf, total)) {
      s->recvBits = 0;
      s->fragSize = 0;
      s->lastLen = 0;
      return FragRx::CRC_FAIL;
    }
    completedSince_ = true;
  }
  tryAdvance_();
  return outcome;
}

RxReport Reassembler::report() const {
  RxReport r{};
  r.ackBitmap = 0;
  r.nakCount = 0;
  // Section 5.2: the bitmap window is ALWAYS rcvCum+1 .. rcvCum+8; the
  // cumulative count itself rides in the ACK's SEQ field, not the bitmap.
  for (uint8_t i = 0; i < kSlots; ++i) {
    const uint16_t seq = (uint16_t)(rcvCum_ + 1 + i);
    const Slot* found = nullptr;
    for (auto& s : slots_)
      if (s.cnt != 0 && s.seq == seq) { found = &s; break; }
    if (found == nullptr) continue;
    const uint16_t all = (uint16_t)((1u << found->cnt) - 1);
    if (found->recvBits == all) {
      r.ackBitmap |= (uint8_t)(1u << (7 - i));
    } else if (r.nakCount < 4) {
      r.nakSeqs[r.nakCount] = seq;
      r.nakMasks[r.nakCount] = (uint8_t)(~found->recvBits & all);
      ++r.nakCount;
    }
  }
  return r;
}

RxReport Reassembler::nakReport(uint16_t arrSeq, uint8_t arrIdx,
                                uint32_t nowMs) {
  RxReport r{};
  r.ackBitmap = 0;
  r.nakCount = 0;
  // Section 5.3 trigger, burst-safe (walks the bitmap window so entries
  // stay lowest-seq-first like report()):
  //  - the ARRIVING slot NAKs only when arrIdx > 0 AND a lower-index
  //    fragment of that same slot is missing, listing ONLY those lower
  //    bits — higher fragments may still be inbound (back-to-back burst,
  //    2-4 ms apart), and NAKing them burns unspaced sender retries;
  //  - any OTHER slot NAKs only once it has stayed partial > kNakAgeMs
  //    (one entry per gap episode — the latch re-arms on the next touch).
  for (uint8_t i = 0; i < kSlots; ++i) {
    const uint16_t seq = (uint16_t)(rcvCum_ + 1 + i);
    Slot* found = findSlot_(seq);
    if (found == nullptr) continue;
    const uint16_t all = (uint16_t)((1u << found->cnt) - 1);
    const uint16_t missing = (uint16_t)(~found->recvBits & all);
    if (missing == 0) continue;
    if (seq == arrSeq) {
      if (arrIdx == 0 || arrIdx >= found->cnt) continue;
      const uint16_t m = (uint16_t)(missing & ((1u << arrIdx) - 1));
      if (m == 0 || r.nakCount >= 4) continue;
      r.nakSeqs[r.nakCount] = seq;
      r.nakMasks[r.nakCount] = (uint8_t)m;
      ++r.nakCount;
    } else if ((uint32_t)(nowMs - found->lastTouchMs) > kNakAgeMs &&
               !found->agedNakLatch && r.nakCount < 4) {
      r.nakSeqs[r.nakCount] = seq;
      r.nakMasks[r.nakCount] = (uint8_t)missing;
      ++r.nakCount;
      found->agedNakLatch = true;
    }
  }
  return r;
}

RxReport Reassembler::agedNakReport(uint32_t nowMs) {
  RxReport r{};
  r.ackBitmap = 0;
  r.nakCount = 0;
  for (uint8_t i = 0; i < kSlots; ++i) {
    const uint16_t seq = (uint16_t)(rcvCum_ + 1 + i);
    Slot* found = findSlot_(seq);
    if (found == nullptr || found->agedNakLatch) continue;
    const uint16_t all = (uint16_t)((1u << found->cnt) - 1);
    const uint16_t missing = (uint16_t)(~found->recvBits & all);
    if (missing == 0) continue;
    if ((uint32_t)(nowMs - found->lastTouchMs) <= kNakAgeMs) continue;
    if (r.nakCount >= 4) break;
    r.nakSeqs[r.nakCount] = seq;
    r.nakMasks[r.nakCount] = (uint8_t)missing;
    ++r.nakCount;
    found->agedNakLatch = true;
  }
  return r;
}

bool Reassembler::takeCompleted() {
  const bool c = completedSince_;
  completedSince_ = false;
  return c;
}

void Reassembler::clearSlots() {
  for (auto& s : slots_) s.cnt = 0;  // latch / baseline / rcvCum untouched
}

}  // namespace flr
