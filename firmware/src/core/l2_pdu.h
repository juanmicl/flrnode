#pragma once
#include <stddef.h>
#include <stdint.h>

namespace flr {

constexpr uint8_t L2_VER = 2;
enum L2Ftype : uint8_t {
  L2_DATA_FRAG = 0,
  L2_ACK = 1,
  L2_NAK = 2,
  L2_CTRL = 3  // decodes (section 4-complete); no M2 handler delivers it
};
constexpr uint16_t L2_SEQ_SENTINEL = 0;
constexpr uint8_t L2_FLAG_RETRY = 0x01;  // DATA-FRAG retransmission mark
// Protocol v2: EVERY PDU on air is [4-byte header][payload][CRC-16
// big-endian over header + payload] — DATA-FRAG, ACK, NAK and CTRL
// alike. ACK and the empty NAK are exactly 6 bytes, the smallest DATA
// PDU is 7: no padded forms exist.
constexpr size_t L2_PDU_OVERHEAD = 6;      // 4-byte header + 2-byte CRC
constexpr size_t L2_PDU_MAX = 6 + 3 * 4;   // a 4-entry NAK: 18 bytes

struct L2Pdu {
  uint8_t ver = L2_VER;
  uint8_t ftype;
  uint8_t flags;   // DATA-FRAG: bit0 RETRY
  uint16_t seq;    // never 0 on air (sentinel, section 5.4)
  uint8_t fragIdx; // DATA-FRAG: fragment index; ACK: bitmap hi nibble
  uint8_t fragCnt; // DATA-FRAG: fragment count; ACK: bitmap lo nibble
};

// CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, no reflection, xorout
// 0), bitwise — no table (ESP8266 target). Check value of "123456789"
// is 0x29B1; golden vectors live in test_hdlc_golden/golden/l2crc.txt.
// Context: any. Blocking: O(n) bitwise. Failure: none.
size_t l2Crc16(const uint8_t* d, size_t n);

// Build one DATA-FRAG wire PDU: 4-byte big-endian header + payload +
// CRC-16 trailer. Context: any. Blocking: O(n). Failure: 0 on invalid
// header fields, seq == sentinel, or cap < 6 + n.
size_t l2Encode(const L2Pdu& h, const uint8_t* payload, size_t n,
                uint8_t* out, size_t cap);

// ACK PDU (section 5.2): SEQ = cumulative N, B3 = 8-bit bitmap. Exactly
// 6 bytes on the wire (header + CRC). Context: any. Blocking: O(1).
// Failure: 0 if cap < 6.
size_t l2EncodeAck(uint16_t cumSeq, uint8_t bitmap, uint8_t* out,
                   size_t cap);

// NAK PDU (section 5.3): payload entries [seq u16 BE][missing_mask u8],
// 6 + 3k bytes with the trailer (k <= 4; zero entries = empty NAK,
// 6 bytes). Context: any. Blocking: O(1). Failure: 0 if entries > 4 or
// cap < 6 + 3k.
size_t l2EncodeNak(const uint16_t* seqs, const uint8_t* masks, size_t entries,
                   uint8_t* out, size_t cap);

// Decode one wire PDU; payload points INTO in on success. The CRC is
// checked FIRST: len < 6 is false (crcOk untouched); a trailer mismatch
// is false with *crcOk = false when given; the structural checks
// (ver == 2, ACK at exactly 6 bytes, NAK payload 3*k with k <= 4,
// DATA-FRAG cnt/idx/seq fields) run after and leave crcOk true.
// Context: any. Blocking: O(len). Failure: false as above.
bool l2Decode(const uint8_t* in, size_t len, L2Pdu* h,
              const uint8_t** payload, size_t* n,
              bool* crcOk = nullptr);

}  // namespace flr
