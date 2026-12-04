#pragma once
#include "core/ring_buffer.h"
#include "core/transport.h"

// Test-only Transport. Models the real split: send() fills the PEER's RX
// ring (producer side, like the radio callback); pump() drains OWN ring
// into the registered callback (consumer side, like the main loop).
class MockTransport : public flr::Transport {
 public:
  void wire(MockTransport* peer) { peer_ = peer; }
  void setDropEvery(size_t n) { dropEvery_ = n; }  // 0 = deliver all
  // Set the minimum like Transport::minFrameLen(). Context: tests.
  // Blocking: never. Failure: none. Non-zero makes the mock honest: a
  // frame below it is sent fine but never reaches the peer's ring, which
  // is what the SX1280 does with a sub-6-byte FLRC payload.
  void setMinFrameLen(uint8_t m) { minFrameLen_ = m; }
  uint8_t minFrameLen() const override { return minFrameLen_; }
  // Sender pacing limits, like Transport::maxInFlight() and
  // peerTurnaroundMs() (FlrcTransport: 1 and 3). Context: tests.
  // Blocking: never. Failure: none.
  void setMaxInFlight(uint8_t n) { maxInFlight_ = n; }
  uint8_t maxInFlight() const override { return maxInFlight_; }
  void setPeerTurnaroundMs(uint32_t ms) { peerTurnaroundMs_ = ms; }
  uint32_t peerTurnaroundMs() const override { return peerTurnaroundMs_; }

  bool begin() override { return peer_ != nullptr; }

  bool send(const uint8_t* data, size_t len) override {
    if (!peer_) return false;
    ++sentCount_;
    if (dropEvery_ != 0 && sentCount_ % dropEvery_ == 0) {
      ++stats_.txFail;  // deterministic bench drop; counts as loss
      return true;
    }
    ++stats_.txOk;
    if (minFrameLen_ != 0 && len < minFrameLen_) return true;  // lost on air
    return peer_->ring_.push(data, (uint16_t)len, -60);
  }

  void onFrame(FrameCb cb, void* ctx) override { cb_ = cb; ctx_ = ctx; }

  void pump() override {
    flr::RingFrame f;
    while (ring_.pop(&f)) {
      ++stats_.rx;
      if (cb_) cb_(ctx_, f.data, f.len, f.rssi);
    }
    stats_.ringOverflow = ring_.overflowCount();
  }

  const flr::TransportStats& stats() const override { return stats_; }

  // Test hook: expose a transport-reported RSSI (FLRC-style) without
  // pumping frames. Context: tests. Blocking: never.
  void setLastRssi(int16_t dbm) { stats_.lastRssi = dbm; }

  // Test helper: deliver a crafted frame to this transport as if the radio
  // received it (producer side of OWN ring).
  void inject(const uint8_t* data, size_t len) {
    ring_.push(data, (uint16_t)len, -60);
  }

 private:
  MockTransport* peer_ = nullptr;
  flr::RingBuffer ring_;
  flr::TransportStats stats_{};
  FrameCb cb_ = nullptr;
  void* ctx_ = nullptr;
  size_t dropEvery_ = 0;
  size_t sentCount_ = 0;
  uint8_t minFrameLen_ = 0;
  uint8_t maxInFlight_ = 8;
  uint32_t peerTurnaroundMs_ = 0;
};
