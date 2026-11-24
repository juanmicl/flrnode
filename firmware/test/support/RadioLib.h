// RadioLib 8.0.0 API stub (test/support) — native_flrc env only.
// Mimics the exact SX1280/Module/ConfigFLRC_t surface flrc_transport
// uses, records the ordered call log and exposes injectable returns
// and radio state. NOT production code; never shipped.
//
// Layout note (ruling 2026-11-16): everything is C++17 `inline` —
// PlatformIO's Unity runner builds each test suite as its own program
// and compiles nothing under test/support/, so a separate .cpp would
// never link. Inline definitions ODR-fold across the suite and the
// transport object file.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// ---- units / constants (values match RadioLib 8.0.0) ----
#define RADIOLIB_UNIT_MEGA(x) ((uint32_t)(x) * 1000000UL)
#define RADIOLIB_UNIT_KILO(x) ((uint32_t)(x) * 1000UL)

#define RADIOLIB_ERR_NONE 0
#define RADIOLIB_ERR_INVALID_FREQUENCY (-3)
#define RADIOLIB_ERR_CHIP_NOT_FOUND (-4)
#define RADIOLIB_ERR_CRC_MISMATCH (-7)

#define RADIOLIB_SHAPING_0_5 0x02

#define RADIOLIB_SX128X_IRQ_TX_DONE 0x0001
#define RADIOLIB_SX128X_IRQ_RX_DONE 0x0002
#define RADIOLIB_SX128X_IRQ_HEADER_VALID 0x0010
#define RADIOLIB_SX128X_IRQ_HEADER_ERROR 0x0020
#define RADIOLIB_SX128X_IRQ_CRC_ERROR 0x0040
#define RADIOLIB_SX128X_IRQ_ALL 0xFFFF
#define RADIOLIB_SX128X_RX_TIMEOUT_INF 0xFFFF

// SPI mode constants Arduino provides natively (values unused by the
// stub; real builds get them from <SPI.h>).
#define MSBFIRST 1
#define SPI_MODE0 0

struct ConfigFLRC_t {
  uint32_t frequency = RADIOLIB_UNIT_MEGA(434);
  uint32_t bitRate = RADIOLIB_UNIT_KILO(650);
  uint8_t codingRate = 3;
  int8_t power = 10;
  uint16_t preambleLength = 16;
  uint8_t dataShaping = RADIOLIB_SHAPING_0_5;
};

// ---- knobs the tests drive (all inline: see layout note) ----
namespace radiolib_stub {
// Fits test_flrc_tx's 5-frame burst at 5 logged calls per frame (33).
inline constexpr unsigned kLogCap = 64;

inline const char* log[kLogCap] = {nullptr};  // ordered call names
inline unsigned callCount = 0;
inline ConfigFLRC_t cfg;          // captured beginFLRC config
inline int8_t spiPins[4] = {-1, -1, -1, -1};  // sck, miso, mosi, ss
inline uint8_t modPins[4] = {0, 0, 0, 0};     // cs, irq, rst, busy
inline bool highSens = false;
inline uint8_t syncWord[4] = {0, 0, 0, 0};
inline size_t syncLen = 0;
inline uint8_t crcLen = 0;
inline size_t varLenMax = 0;
// Packet-length field (setPacketParams payLen), as the real chip keeps
// it: TX staging writes the sent length into it (SX128x::stageMode TX
// case) and startReceive() leaves it alone, so it is never restored
// unless the caller does it. readData() stores nothing longer than it.
inline size_t lenCfg = 0;
inline int16_t beginFlrcResult = RADIOLIB_ERR_NONE;
inline int16_t highSensResult = RADIOLIB_ERR_NONE;
inline int16_t syncResult = RADIOLIB_ERR_NONE;
inline int16_t crcResult = RADIOLIB_ERR_NONE;
inline int16_t varLenResult = RADIOLIB_ERR_NONE;
inline int16_t startReceiveResult = RADIOLIB_ERR_NONE;
inline int16_t startTransmitResult = RADIOLIB_ERR_NONE;
inline int16_t finishTransmitResult = RADIOLIB_ERR_NONE;
inline int16_t standbyResult = RADIOLIB_ERR_NONE;
inline volatile uint16_t irqFlags = 0;
inline int16_t instantRssi = -80;
inline int16_t packetRssi = -71;
inline uint8_t rxBuf[256] = {0};
inline size_t rxLen = 0;
inline uint8_t txBuf[256] = {0};
inline size_t txLen = 0;
inline uint8_t chipVersion = 0xA5;
inline uint32_t nowMs = 0;        // transport time source (native)
inline void (*dio1Cb)() = nullptr;

inline void addLog(const char* name) {
  if (callCount < kLogCap) log[callCount] = name;
  ++callCount;  // counts even past capacity (tests fail the count then)
}

inline void resetStub() {
  callCount = 0;
  for (unsigned i = 0; i < kLogCap; ++i) log[i] = nullptr;
  cfg = ConfigFLRC_t{};
  for (int i = 0; i < 4; ++i) spiPins[i] = -1;
  memset(modPins, 0, sizeof(modPins));
  highSens = false;
  memset(syncWord, 0, sizeof(syncWord));
  syncLen = 0;
  crcLen = 0;
  varLenMax = 0;
  lenCfg = 0;
  beginFlrcResult = highSensResult = syncResult = crcResult =
      varLenResult = startReceiveResult = startTransmitResult =
      finishTransmitResult = standbyResult = RADIOLIB_ERR_NONE;
  irqFlags = 0;
  instantRssi = -80;
  packetRssi = -71;
  memset(rxBuf, 0, sizeof(rxBuf));
  rxLen = 0;
  memset(txBuf, 0, sizeof(txBuf));
  txLen = 0;
  chipVersion = 0xA5;
  nowMs = 0;
  dio1Cb = nullptr;
}

inline void fireDio1() {
  if (dio1Cb) dio1Cb();
}

inline void injectRx(size_t len, const uint8_t* d) {
  if (len > sizeof(rxBuf)) len = sizeof(rxBuf);
  memcpy(rxBuf, d, len);
  rxLen = len;
}
}  // namespace radiolib_stub

// ---- SPI shim (native only; ARDUINO builds use real <SPI.h>) ----
class SPISettings {
 public:
  SPISettings(uint32_t, uint8_t, uint8_t) {}
};
class SPIClass {
 public:
  void begin(int8_t sck, int8_t miso, int8_t mosi, int8_t ss) {
    radiolib_stub::addLog("spi_begin");
    radiolib_stub::spiPins[0] = sck; radiolib_stub::spiPins[1] = miso;
    radiolib_stub::spiPins[2] = mosi; radiolib_stub::spiPins[3] = ss;
  }
};
inline SPIClass SPI;

class Module {
 public:
  Module(uint8_t cs, uint8_t irq, uint8_t rst, uint8_t busy, SPIClass&,
         SPISettings) {
    radiolib_stub::addLog("module");
    radiolib_stub::modPins[0] = cs; radiolib_stub::modPins[1] = irq;
    radiolib_stub::modPins[2] = rst; radiolib_stub::modPins[3] = busy;
  }
};

class SX1280 {
 public:
  explicit SX1280(Module* mod) { (void)mod; }
  int16_t beginFLRC(const ConfigFLRC_t& config) {
    radiolib_stub::addLog("beginFLRC");
    radiolib_stub::cfg = config;
    return radiolib_stub::beginFlrcResult;
  }
  int16_t setHighSensitivityMode(bool on) {
    radiolib_stub::addLog("high_sens");
    radiolib_stub::highSens = on;
    return radiolib_stub::highSensResult;
  }
  int16_t setSyncWord(uint8_t* sync, size_t len) {
    radiolib_stub::addLog("sync_word");
    radiolib_stub::syncLen = len;
    for (size_t i = 0; i < len && i < 4; ++i)
      radiolib_stub::syncWord[i] = sync[i];
    return radiolib_stub::syncResult;
  }
  int16_t setCRC(uint8_t len, uint32_t initial = 0x1D0F,
                 uint16_t poly = 0x1021) {
    (void)initial; (void)poly;
    radiolib_stub::addLog("crc3");
    radiolib_stub::crcLen = len;
    return radiolib_stub::crcResult;
  }
  int16_t variablePacketLengthMode(size_t maxLen) {
    radiolib_stub::addLog("var_len_127");
    radiolib_stub::varLenMax = maxLen;
    radiolib_stub::lenCfg = maxLen;
    return radiolib_stub::varLenResult;
  }
  void setDio1Action(void (*func)(void)) {
    radiolib_stub::addLog("dio1_action");
    radiolib_stub::dio1Cb = func;
  }
  int16_t startReceive() {
    radiolib_stub::addLog("start_receive");
    return radiolib_stub::startReceiveResult;
  }
  int16_t startTransmit(const uint8_t* data, size_t len) {
    radiolib_stub::addLog("start_transmit");
    radiolib_stub::txLen = len;
    radiolib_stub::lenCfg = len;  // staged TX length lands in the chip
    for (size_t i = 0; i < len && i < sizeof(radiolib_stub::txBuf); ++i)
      radiolib_stub::txBuf[i] = data[i];
    return radiolib_stub::startTransmitResult;
  }
  int16_t finishTransmit() {
    radiolib_stub::addLog("finish_transmit");
    radiolib_stub::irqFlags = 0;  // real impl: clearIrqStatus(ALL)+standby
    return radiolib_stub::finishTransmitResult;
  }
  int16_t standby() {
    radiolib_stub::addLog("standby");
    return radiolib_stub::standbyResult;
  }
  uint16_t getIrqStatus() { return radiolib_stub::irqFlags; }
  // NOTE: real RadioLib 8.0.0 keeps clearIrqStatus() protected — the
  // public clear path is finishTransmit(); the stub mirrors that.
  size_t getPacketLength(bool updateLen = true) {
    (void)updateLen;
    return radiolib_stub::rxLen;
  }
  int16_t readData(uint8_t* data, size_t len) {
    radiolib_stub::addLog("read_data");
    const size_t n = len < radiolib_stub::rxLen ? len : radiolib_stub::rxLen;
    // Longer than the packet-length field: the chip stored nothing, so
    // the shared data buffer still holds the last TX bytes.
    const uint8_t* src = radiolib_stub::rxLen > radiolib_stub::lenCfg
                             ? radiolib_stub::txBuf : radiolib_stub::rxBuf;
    for (size_t i = 0; i < n; ++i) data[i] = src[i];
    return RADIOLIB_ERR_NONE;
  }
  float getRSSI(bool packet = false) {
    return (float)(packet ? radiolib_stub::packetRssi
                          : radiolib_stub::instantRssi);
  }
  uint8_t getChipVersion() { return radiolib_stub::chipVersion; }
};
