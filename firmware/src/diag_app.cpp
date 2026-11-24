// Interactive SX1280 FLRC bench diagnostic (M4 bring-up).
//
// One board per USB CDC port, driven by newline-terminated text lines;
// every reply is one JSON-ish line. The DIO1 ISR only latches a flag:
// RadioLib calls are not ISR-safe on Arduino (their SPI busy-waits call
// yield(), which is vPortYield()), so all radio work runs in loop().
//
// Commands:
//   x            stats since the last x (counters, last IRQ flags, RSSI range)
//   i            identity: packet type and sync word registers 0x9CE-0x9D3
//   r / R        continuous RX on / off
//   t / T        TX test on / off (one packet every 300 ms)
//   qN           TX period N ms (1 = back-to-back, the bridge's burst cadence)
//   L            toggle an RSSI-inst read right before each TX (the LBT probe)
//   lN           TX payload length N bytes (1..127); also the fixed-mode length
//   sA / sB      sync word A = 2D 01 4B 1D (RadioLib default),
//                B = 14 24 C5 A9 (project default, protocol.md 7.2)
//   v / f        variable / fixed packet length mode
//   c0 / c2 / c3 radio CRC off / 2 B / 3 B
//   h            toggle high-sensitivity mode
//   pN           TX power N dBm (0..12, the project's compliance clamp)
//   b260 | b520 | b1040   bit rate in kbps (1040 is the chip's br=1000)
//   gN           frequency N MHz (2400..2483)
//   d            last RX buffer, raw, first 40 B
// Setting changes re-run the whole init (apply()), which leaves the
// radio in standby: send r again afterwards.

#include <Arduino.h>
#include <SPI.h>
#include <RadioLib.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

constexpr uint8_t kSyncA[4] = {0x2D, 0x01, 0x4B, 0x1D};
constexpr uint8_t kSyncB[4] = {0x14, 0x24, 0xC5, 0xA9};
constexpr uint32_t kTxPeriodMs = 300;
constexpr uint32_t kTxTimeoutMs = 200;
constexpr size_t kDumpBytes = 40;
uint32_t txPeriodMs = kTxPeriodMs;
bool lbtProbe = false;  // 'L': read RSSI-inst right before startTransmit, as
                        // the transport's LBT does
// 'e': echo mode — after each good RX, answer with echoLen bytes (default
// 4: [EE 00 00 rxN]); 'kN' sets the length, 'K' mirrors the received length
// 'oN': delay before that answer, in ms (0..1000)
bool dumpOnRx = false;    // 'Y': dump the chip data buffer after each RX
bool rssiPoll = false;  // 'P': sample RSSI-inst every ms while in RX (stats only)
bool echoOn = false;
bool echoPending = false;
uint32_t echoAtMs = 0;
uint32_t echoDelayMs = 2;
uint8_t echoBuf[127];     // [EE 00 00 rxN] + filler; echoLen bytes sent
uint8_t echoLen = 4;       // 'kN': echo length in bytes (1..127)
uint8_t echoMirror = 0;    // 'K': echo length = received length
bool echoStandby = false;  // 'S': radio.standby() right before the echo TX
// RadioLib keeps the raw register helpers protected (and its Module
// pointer private); lift only what the diagnostic reads.
class DiagRadio : public SX1280 {
 public:
  explicit DiagRadio(Module* m) : SX1280(m) {}
  using SX128x::getPacketType;
  using SX128x::readRegister;
  using SX128x::readBuffer;
  uint8_t reg(uint16_t addr) {
    uint8_t v = 0;
    (void)readRegister(addr, &v, 1);
    return v;
  }
};

Module mod(7, 9, 8, 36, SPI, SPISettings(8000000, MSBFIRST, SPI_MODE0));
DiagRadio radio(&mod);

// (Re)arm RX. TX staging overwrites the chip's packet-length field with
// the frame's length and RadioLib's RX staging does not restore it: until
// this call, a frame longer than the last TX is announced but never
// stored (bench 2026-11-24). The SX1280 also never stores FLRC payloads
// shorter than one 6-byte block, whatever the configuration.
// Context: loop. Blocking: two SPI transactions. Failure: ignored (bench
// tool; 'x' shows the error counters).
void rxArm() {
  (void)radio.variablePacketLengthMode(127);
  (void)radio.startReceive();
}

volatile bool irqPending = false;

void IRAM_ATTR dio1Isr() { irqPending = true; }

// Settings, re-applied as a whole by apply().
uint16_t freqMhz = 2440;
uint16_t rateKbps = 260;
uint8_t txPower = 12;
uint8_t syncSel = 1;  // 0 = A, 1 = B
uint8_t crcLen = 3;
bool fixedMode = false;
bool highSens = true;
uint8_t payloadLen = 16;

// Run state.
bool rxOn = false;
bool txOn = false;
bool txBusy = false;
uint32_t txStartMs = 0;
uint32_t lastTxMs = 0;
uint32_t lastRssiMs = 0;
uint8_t txSeq = 0;

// Observations.
uint32_t isrFires = 0, rxN = 0, crcErrN = 0, hdrErrN = 0, hdrValidN = 0;
uint32_t syncValidN = 0, syncErrN = 0, txDoneN = 0, txTimeoutN = 0, rxTimeoutN = 0;
uint16_t lastFlags = 0;
int16_t lastPktRssi = 0;
int16_t instMin = 0, instMax = -999;  // GetRssiInst range since the last x
uint8_t lastOff = 0;
size_t lastLen = 0;
uint8_t lastBuf[128] = {0};

void hex(const uint8_t* d, size_t n, char* out, size_t cap) {
  size_t o = 0;
  out[0] = '\0';
  for (size_t i = 0; i < n && o + 4 < cap; ++i) {
    o += (size_t)snprintf(out + o, cap - o, "%02X ", d[i]);
  }
  if (o) out[o - 1] = '\0';  // drop the trailing space
}

void printStats() {
  char line[256];
  snprintf(line, sizeof(line),
           "{\"t\":\"stats\",\"isr\":%lu,\"rx\":%lu,\"crc_err\":%lu,\"hdr_err\":%lu,"
           "\"hdr_valid\":%lu,\"sync_valid\":%lu,\"sync_err\":%lu,\"tx_done\":%lu,"
           "\"tx_timeout\":%lu,\"rx_timeout\":%lu,\"last_flags\":\"0x%04X\","
           "\"last_rssi\":%d,\"inst_min\":%d,\"inst_max\":%d,\"rx_on\":%d,\"tx_on\":%d}",
           (unsigned long)isrFires, (unsigned long)rxN, (unsigned long)crcErrN,
           (unsigned long)hdrErrN, (unsigned long)hdrValidN,
           (unsigned long)syncValidN, (unsigned long)syncErrN,
           (unsigned long)txDoneN, (unsigned long)txTimeoutN,
           (unsigned long)rxTimeoutN, lastFlags, lastPktRssi, instMin, instMax,
           rxOn ? 1 : 0, txOn ? 1 : 0);
  Serial.println(line);
  instMin = 0;
  instMax = -999;
}

void printIdent() {
  char line[160];
  snprintf(line, sizeof(line),
           "{\"t\":\"ident\",\"fw\":\"diag\",\"pt\":%u,\"regs\":\"9CE=%02X 9CF=%02X "
           "9D0=%02X 9D1=%02X 9D2=%02X 9D3=%02X\"}",
           (unsigned)radio.getPacketType(), radio.reg(0x9CE), radio.reg(0x9CF),
           radio.reg(0x9D0), radio.reg(0x9D1), radio.reg(0x9D2), radio.reg(0x9D3));
  Serial.println(line);
}

void printDump() {
  char hx[4 * kDumpBytes];
  hex(lastBuf, lastLen < kDumpBytes ? lastLen : kDumpBytes, hx, sizeof(hx));
  char line[200];
  snprintf(line, sizeof(line),
           "{\"t\":\"dump\",\"len\":%u,\"off\":%u,\"data\":\"%s\"}",
           (unsigned)lastLen, (unsigned)lastOff, hx);
  Serial.println(line);
}

// Full init from the current settings. Context: setup or loop (command
// handler). Blocking: < 200 ms of SPI config writes. Failure: reports the
// first RadioLib error code and leaves the radio in standby.
void apply() {
  rxOn = false;
  txOn = false;
  txBusy = false;
  SPI.begin(5, 3, 6, 7);
  ConfigFLRC_t cfg;
  cfg.frequency = RADIOLIB_UNIT_MEGA(freqMhz);
  cfg.bitRate = RADIOLIB_UNIT_KILO(rateKbps >= 1000 ? 1000 : rateKbps);
  cfg.codingRate = 3;  // CR 3/4, FEC on
  cfg.power = txPower;
  cfg.preambleLength = 32;  // matches the project (kFlrcPreambleBits)
  cfg.dataShaping = RADIOLIB_SHAPING_0_5;
  int16_t st = radio.beginFLRC(cfg);
  if (st == RADIOLIB_ERR_NONE) st = radio.setHighSensitivityMode(highSens);
  uint8_t sw[4];
  memcpy(sw, syncSel ? kSyncB : kSyncA, 4);
  if (st == RADIOLIB_ERR_NONE) st = radio.setSyncWord(sw, 4);
  if (st == RADIOLIB_ERR_NONE) st = radio.setCRC(crcLen);
  if (st == RADIOLIB_ERR_NONE) {
    st = fixedMode ? radio.fixedPacketLengthMode(payloadLen)
                   : radio.variablePacketLengthMode(127);
  }
  radio.setDio1Action(dio1Isr);
  irqPending = false;
  char line[224];
  snprintf(line, sizeof(line),
           "{\"t\":\"apply\",\"st\":%d,\"freq\":%u,\"br\":%u,\"pw\":%u,\"sync\":\"%s\","
           "\"crc\":%u,\"len_mode\":\"%s\",\"hs\":%d,\"payload\":%u}",
           (int)st, (unsigned)freqMhz, (unsigned)rateKbps, (unsigned)txPower,
           syncSel ? "B" : "A", (unsigned)crcLen, fixedMode ? "fixed" : "variable",
           highSens ? 1 : 0, (unsigned)payloadLen);
  Serial.println(line);
}

void dumpChipBuffer(uint8_t tag) {
  // Raw chip data buffer, 256 B in 4 lines: where did the payload land?
  for (uint8_t base = 0; base < 256; base += 64) {
    uint8_t raw[64];
    memset(raw, 0, sizeof(raw));
    (void)radio.readBuffer(raw, sizeof(raw), base);
    char hx[3 * 64 + 1];
    hex(raw, sizeof(raw), hx, sizeof(hx));
    char line[240];
    snprintf(line, sizeof(line), "{\"t\":\"buf\",\"tag\":%u,\"base\":%u,\"d\":\"%s\"}",
             (unsigned)tag, (unsigned)base, hx);
    Serial.println(line);
  }
}

void serviceIrq() {
  if (!irqPending) return;
  irqPending = false;
  ++isrFires;
  const uint16_t f = radio.getIrqStatus();
  lastFlags = f;
  if (f & RADIOLIB_SX128X_IRQ_TX_DONE) {
    ++txDoneN;
    txBusy = false;
    radio.finishTransmit();  // clears the flags, back to standby
    if (rxOn) rxArm();  // re-arm BEFORE the serial write:
    char line[112];                  // the print must not deafen RX
    snprintf(line, sizeof(line),
             "{\"t\":\"tx_done\",\"n\":%lu,\"ms\":%lu,\"f\":\"0x%04X\"}",
             (unsigned long)txDoneN, (unsigned long)(millis() - txStartMs), f);
    Serial.println(line);
    return;
  }
  if (f & RADIOLIB_SX128X_IRQ_RX_DONE) {
    const bool bad = (f & (RADIOLIB_SX128X_IRQ_CRC_ERROR |
                           RADIOLIB_SX128X_IRQ_HEADER_ERROR)) != 0;
    ++rxN;
    crcErrN += (f & RADIOLIB_SX128X_IRQ_CRC_ERROR) != 0;
    hdrErrN += (f & RADIOLIB_SX128X_IRQ_HEADER_ERROR) != 0;
    hdrValidN += (f & RADIOLIB_SX128X_IRQ_HEADER_VALID) != 0;
    syncValidN += (f & RADIOLIB_SX128X_IRQ_SYNC_WORD_VALID) != 0;
    syncErrN += (f & RADIOLIB_SX128X_IRQ_SYNC_WORD_ERROR) != 0;
    lastPktRssi = (int16_t)radio.getRSSI(true);  // packet RSSI
    uint8_t off = 0;
    lastLen = radio.getPacketLength(true, &off);
    lastOff = off;
    const size_t n = lastLen < sizeof(lastBuf) ? lastLen : sizeof(lastBuf);
    memset(lastBuf, 0, sizeof(lastBuf));
    if (n) (void)radio.readData(lastBuf, n);  // raw bytes from the chip's offset
    char hx[4 * 24];
    hex(lastBuf, n < 24 ? n : 24, hx, sizeof(hx));
    char line[200];
    snprintf(line, sizeof(line),
             "{\"t\":\"rx\",\"n\":%lu,\"f\":\"0x%04X\",\"len\":%u,\"off\":%u,\"rssi\":%d,"
             "\"data\":\"%s\"}",
             (unsigned long)rxN, f, (unsigned)lastLen, (unsigned)lastOff,
             lastPktRssi, hx);
    if (f & RADIOLIB_SX128X_IRQ_RX_TX_TIMEOUT) ++rxTimeoutN;
    radio.finishTransmit();
    if (rxOn) rxArm();  // re-arm BEFORE the serial write (see
    Serial.println(line);            // above): keeps the deaf window minimal
    if (dumpOnRx) dumpChipBuffer((uint8_t)rxN);
    if (echoOn && !bad) {
      memset(echoBuf, 0x5C, sizeof(echoBuf));
      echoBuf[0] = 0xEE;  // unmistakable echo marker
      echoBuf[3] = (uint8_t)rxN;  // tag the answer with the RX count
      if (echoMirror) echoLen = (uint8_t)(lastLen > 0 && lastLen <= 127 ? lastLen : 4);
      echoAtMs = millis() + echoDelayMs;
      echoPending = true;
    }
    return;
  }
  if (f & RADIOLIB_SX128X_IRQ_RX_TX_TIMEOUT) ++rxTimeoutN;
  radio.finishTransmit();
  if (rxOn) rxArm();
}

int num(const char* s, int lo, int hi, int dflt) {
  const long v = strtol(s, nullptr, 10);
  return (v < lo || v > hi) ? dflt : (int)v;
}

void ack(const char* cmd) {
  char line[96];
  snprintf(line, sizeof(line), "{\"ok\":\"%s\",\"rx_on\":%d,\"tx_on\":%d}", cmd,
           rxOn ? 1 : 0, txOn ? 1 : 0);
  Serial.println(line);
}

// Context: loop only (never from the ISR). Blocking: apply() < 200 ms.
void exec(const char* c) {
  switch (c[0]) {
    case 'x': printStats(); return;
    case 'i': printIdent(); return;
    case 'd': printDump(); return;
    case 'm': {
      // RSSI-instant profile right after an RX (re)start: is the first
      // reading trustworthy? [microseconds since startReceive, dBm]
      (void)rxArm();
      const uint32_t t0 = micros();
      char line[400];
      size_t o = (size_t)snprintf(line, sizeof(line), "{\"t\":\"settle\",\"samples\":[");
      for (int k = 0; k < 14 && o + 24 < sizeof(line); ++k) {
        const int16_t r = (int16_t)radio.getRSSI(false);
        o += (size_t)snprintf(line + o, sizeof(line) - o, "%s[%lu,%d]",
                              k ? "," : "", (unsigned long)(micros() - t0), r);
        delayMicroseconds(120);
      }
      snprintf(line + o, sizeof(line) - o, "]}");
      Serial.println(line);
      rxOn = true;
      return;
    }
    case 'r':
      rxOn = true;
      instMin = 0;
      instMax = -999;
      (void)rxArm();
      break;
    case 'R':
      rxOn = false;
      txOn = false;
      (void)radio.standby();
      break;
    case 't':
      txOn = true;
      lastTxMs = millis() - txPeriodMs;
      break;
    case 'T': txOn = false; break;
    case 'L': lbtProbe = !lbtProbe; break;  // RSSI-inst read before each TX
    case 'e': echoOn = !echoOn; echoPending = false; break;
    case 'P': rssiPoll = !rssiPoll; break;
    case 'Y': dumpOnRx = !dumpOnRx; break;
    case 'o': echoDelayMs = (uint32_t)num(c + 1, 0, 1000, (int)echoDelayMs); break;
    case 'k': echoMirror = 0; echoLen = (uint8_t)num(c + 1, 1, 127, (int)echoLen); break;
    case 'K': echoMirror = 1; break;  // echo as long as what was received
    case 'S': echoStandby = !echoStandby; break;
    case 'q':
      txPeriodMs = (uint32_t)num(c + 1, 1, 60000, (int)txPeriodMs);
      break;
    case 'l': {
      const int n = num(c + 1, 1, 127, payloadLen);
      if (n != payloadLen) {
        payloadLen = (uint8_t)n;
        if (fixedMode) return apply();
      }
      break;
    }
    case 's':
      syncSel = (c[1] == 'A') ? 0 : 1;
      return apply();
    case 'v':
      if (fixedMode) {
        fixedMode = false;
        return apply();
      }
      break;
    case 'f':
      if (!fixedMode) {
        fixedMode = true;
        return apply();
      }
      break;
    case 'c': {
      const int n = num(c + 1, 0, 3, crcLen);
      if (n != crcLen) {
        crcLen = (uint8_t)n;
        return apply();
      }
      break;
    }
    case 'h':
      highSens = !highSens;
      return apply();
    case 'p': {
      const int n = num(c + 1, 0, 12, txPower);
      if (n != txPower) {
        txPower = (uint8_t)n;
        return apply();
      }
      break;
    }
    case 'b': {
      const long n = strtol(c + 1, nullptr, 10);
      if ((n != 260) && (n != 520) && (n != 1040)) break;  // bad rate: no change
      if ((uint16_t)n != rateKbps) {
        rateKbps = (uint16_t)n;
        return apply();
      }
      break;
    }
    case 'g': {
      const int n = num(c + 1, 2400, 2483, (int)freqMhz);
      if (n != (int)freqMhz) {
        freqMhz = (uint16_t)n;
        return apply();
      }
      break;
    }
    default:
      Serial.println("{\"err\":\"unknown_cmd\"}");
      return;
  }
  ack(c);
}

char cmdbuf[24];
size_t cmdlen = 0;

void handleSerial() {
  while (Serial.available()) {
    const int ch = Serial.read();
    if (ch == '\r') continue;
    if (ch == '\n') {
      cmdbuf[cmdlen] = '\0';
      if (cmdlen) exec(cmdbuf);
      cmdlen = 0;
      continue;
    }
    if (cmdlen + 1 < sizeof(cmdbuf)) cmdbuf[cmdlen++] = (char)ch;
  }
}

}  // namespace

void flrDiagSetup() {
  Serial.begin(115200);
  Serial.println("{\"t\":\"boot\",\"fw\":\"diag\",\"tp\":\"flrc\"}");
  apply();
}

void flrDiagLoop() {
  handleSerial();
  serviceIrq();
  if (echoPending && !txBusy && (int32_t)(millis() - echoAtMs) >= 0) {
    echoPending = false;
    // 'S': leave RX before staging the echo (RadioLib's own transmit() does
    // this; its async startTransmit() does not).
    if (echoStandby) (void)radio.standby();
    (void)radio.startTransmit(echoBuf, echoLen);
    txBusy = true;
    txStartMs = millis();
    if (dumpOnRx) {  // did the echo actually land in the chip's TX buffer?
      uint8_t raw[8];
      memset(raw, 0, sizeof(raw));
      (void)radio.readBuffer(raw, sizeof(raw), 0);
      char hx[3 * 8 + 1];
      hex(raw, sizeof(raw), hx, sizeof(hx));
      char line[112];
      snprintf(line, sizeof(line), "{\"t\":\"txbuf\",\"d\":\"%s\"}", hx);
      Serial.println(line);
    }
  }
  if (txOn && !txBusy && millis() - lastTxMs >= txPeriodMs) {
    lastTxMs = millis();
    uint8_t buf[128];
    for (uint8_t i = 0; i < payloadLen; ++i) buf[i] = (uint8_t)(i * 7 + txSeq);
    buf[0] = 0xA5;
    buf[1] = 0x5A;
    buf[2] = txSeq++;
    buf[3] = payloadLen;
    if (lbtProbe) (void)radio.getRSSI(false);
    const int16_t st = radio.startTransmit(buf, payloadLen);
    txBusy = st == RADIOLIB_ERR_NONE;
    txStartMs = millis();
    if (!txBusy) {
      char line[112];
      snprintf(line, sizeof(line), "{\"t\":\"tx_err\",\"st\":%d,\"seq\":%u}", (int)st,
               (unsigned)buf[2]);
      Serial.println(line);
    }
  }
  if (txBusy && millis() - txStartMs > kTxTimeoutMs) {
    txBusy = false;
    ++txTimeoutN;
    radio.finishTransmit();
    Serial.println("{\"t\":\"tx_timeout\"}");
    if (rxOn) rxArm();
  }
  // Instantaneous RSSI, valid only while the chip is in RX: this is the
  // "is any RF energy arriving at all" sensor, independent of decoding.
  if (rssiPoll && rxOn && !txBusy && millis() - lastRssiMs >= 1) {
    lastRssiMs = millis();
    const int16_t r = (int16_t)radio.getRSSI(false);
    if (r < instMin) instMin = r;
    if (r > instMax) instMax = r;
  }
}
