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
#define RADIOLIB_SX128X_IRQ_NONE 0x0000
#define RADIOLIB_SX128X_IRQ_ALL 0xFFFF
#define RADIOLIB_SX128X_CMD_GET_RX_BUFFER_STATUS 0x17  // {len, offset}
#define RADIOLIB_SX128X_CMD_GET_PACKET_STATUS 0x1D     // FLRC: RSSI in b1
#define RADIOLIB_SX128X_RX_TIMEOUT_INF 0xFFFF
#define RADIOLIB_SX128X_TX_TIMEOUT_NONE 0x0000
#define RADIOLIB_SX128X_PERIOD_BASE_4_MS 0x03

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
inline uint16_t cmdAt[kLogCap] = {0};  // SPIreadStream cmd per log slot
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
// case) and startReceive()/setRx() leave it alone, so it is never
// restored unless the caller does it. readData()/readBuffer() store
// nothing longer than it.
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
// fast-path primitives (protected in the real RadioLib, lifted by
// flr::FlrcRadio via `using`)
inline int16_t spiReadResult = RADIOLIB_ERR_NONE;
inline int16_t readBufferResult = RADIOLIB_ERR_NONE;
inline int16_t writeBufferResult = RADIOLIB_ERR_NONE;
inline int16_t clearIrqResult = RADIOLIB_ERR_NONE;
inline int16_t setRxResult = RADIOLIB_ERR_NONE;
inline int16_t setTxResult = RADIOLIB_ERR_NONE;
inline int16_t dioIrqResult = RADIOLIB_ERR_NONE;
inline uint16_t dioIrqMask = 0;  // last setDioIrqParams global irq mask
inline uint16_t dioIrqDio1 = 0;  // ... and its DIO1 routing
inline uint16_t dioIrqDio2 = 0;
inline uint16_t dioIrqDio3 = 0;
inline uint16_t rxPeriod = 0;  // last setRx period count
inline uint16_t txPeriod = 0;  // last setTx period count
inline uint8_t readBufOff = 0;  // offset the last read_buffer used
inline uint8_t readBufLen = 0;
inline volatile uint16_t irqFlags = 0;
inline int16_t instantRssi = -80;
inline int16_t packetRssi = -71;
inline uint8_t rxBuf[256] = {0};
inline size_t rxLen = 0;
inline uint8_t rxOff = 0;  // RX FIFO offset the chip reports (0x17 b1)
inline unsigned rxMissedDeaf = 0;  // injectRx() while chip not in RX
inline uint8_t txBuf[256] = {0};
inline size_t txLen = 0;
inline uint8_t chipVersion = 0xA5;
inline uint32_t nowMs = 0;        // transport time source (native)
inline void (*dio1Cb)() = nullptr;
// Chip radio mode ("rx", "tx", "standby"), as the real state machine
// keeps it: startReceive/setRx -> rx, startTransmit/setTx -> tx,
// standby/finishTransmit/readData -> standby.
inline const char* chipMode = "standby";

inline void addLog(const char* name) {
  if (callCount < kLogCap) log[callCount] = name;
  ++callCount;  // counts even past capacity (tests fail the count then)
}

inline void resetStub() {
  callCount = 0;
  for (unsigned i = 0; i < kLogCap; ++i) {
    log[i] = nullptr;
    cmdAt[i] = 0;
  }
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
          finishTransmitResult = standbyResult = spiReadResult =
              readBufferResult = writeBufferResult = clearIrqResult =
                  setRxResult = setTxResult = dioIrqResult =
                      RADIOLIB_ERR_NONE;
  dioIrqMask = dioIrqDio1 = dioIrqDio2 = dioIrqDio3 = 0;
  rxPeriod = txPeriod = 0;
  readBufOff = readBufLen = 0;
  irqFlags = 0;
  instantRssi = -80;
  packetRssi = -71;
  memset(rxBuf, 0, sizeof(rxBuf));
  rxLen = 0;
  rxOff = 0;
  rxMissedDeaf = 0;
  memset(txBuf, 0, sizeof(txBuf));
  txLen = 0;
  chipVersion = 0xA5;
  nowMs = 0;
  dio1Cb = nullptr;
  chipMode = "standby";
}

inline void fireDio1() {
  if (dio1Cb) dio1Cb();
}

inline void injectRx(size_t len, const uint8_t* d) {
  if (len > sizeof(rxBuf) - rxOff) len = sizeof(rxBuf) - rxOff;
  memcpy(rxBuf + rxOff, d, len);  // the chip stores at its FIFO offset
  rxLen = len;
  // A frame latched while the chip is not listening is lost on the
  // real radio; counting it keeps the deaf-window bugs visible.
  if (strcmp(chipMode, "rx") != 0) ++rxMissedDeaf;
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
  // Public on the real Module (Module.h): the raw stream read the fast
  // RX path uses for 0x17/0x1D. waitForGpio/verify are modelled as
  // always-fine (the stub has no GPIO to wait for).
  int16_t SPIreadStream(uint16_t cmd, uint8_t* data, size_t numBytes,
                        bool waitForGpio = true, bool verify = true) {
    (void)waitForGpio;
    (void)verify;
    radiolib_stub::addLog("spi_read_stream");
    if (radiolib_stub::callCount &&
        radiolib_stub::callCount <= radiolib_stub::kLogCap)
      radiolib_stub::cmdAt[radiolib_stub::callCount - 1] = cmd;
    if (cmd == RADIOLIB_SX128X_CMD_GET_RX_BUFFER_STATUS && numBytes >= 2) {
      data[0] = (uint8_t)radiolib_stub::rxLen;
      data[1] = radiolib_stub::rxOff;
    } else if (cmd == RADIOLIB_SX128X_CMD_GET_PACKET_STATUS &&
               numBytes >= 2) {
      data[0] = 0;
      data[1] = (uint8_t)(-2 * radiolib_stub::packetRssi);
    }
    return radiolib_stub::spiReadResult;
  }
};

// Chip-level primitives the real RadioLib keeps protected (SX128x.h
// 905-943); flr::FlrcRadio lifts exactly these with `using`.
class SX128x {
 public:
  explicit SX128x(Module* mod) : mod_(mod) {}
  uint16_t getIrqStatus() { return radiolib_stub::irqFlags; }
  float getRSSI(bool packet = false) {
    radiolib_stub::addLog("get_rssi");
    return (float)(packet ? radiolib_stub::packetRssi
                          : radiolib_stub::instantRssi);
  }
  size_t getPacketLength(bool updateLen = true) {
    (void)updateLen;
    return radiolib_stub::rxLen;
  }
  int16_t readData(uint8_t* data, size_t len) {
    radiolib_stub::addLog("read_data");
    radiolib_stub::chipMode = "standby";  // real readData() passes through
    const size_t n = len < radiolib_stub::rxLen ? len : radiolib_stub::rxLen;
    // Longer than the packet-length field: the chip stored nothing, so
    // the shared data buffer still holds the last TX bytes.
    const uint8_t* src = radiolib_stub::rxLen > radiolib_stub::lenCfg
                             ? radiolib_stub::txBuf : radiolib_stub::rxBuf;
    for (size_t i = 0; i < n; ++i) data[i] = src[i];
    return RADIOLIB_ERR_NONE;
  }

 protected:
  Module* getMod() { return mod_; }
  int16_t readBuffer(uint8_t* data, uint8_t numBytes, uint8_t offset = 0x00) {
    radiolib_stub::addLog("read_buffer");
    radiolib_stub::readBufOff = offset;
    radiolib_stub::readBufLen = numBytes;
    const bool stale = radiolib_stub::rxLen > radiolib_stub::lenCfg;
    const uint8_t* src = stale ? radiolib_stub::txBuf
                               : radiolib_stub::rxBuf + offset;
    size_t n = numBytes < radiolib_stub::rxLen ? numBytes
                                               : radiolib_stub::rxLen;
    if (n > sizeof(radiolib_stub::rxBuf) - offset)
      n = sizeof(radiolib_stub::rxBuf) - offset;
    for (size_t i = 0; i < n; ++i) data[i] = src[i];
    return radiolib_stub::readBufferResult;
  }
  int16_t writeBuffer(const uint8_t* data, uint8_t numBytes,
                      uint8_t offset = 0x00) {
    (void)offset;
    radiolib_stub::addLog("write_buffer");
    radiolib_stub::txLen = numBytes;
    for (size_t i = 0; i < numBytes && i < sizeof(radiolib_stub::txBuf); ++i)
      radiolib_stub::txBuf[i] = data[i];
    return radiolib_stub::writeBufferResult;
  }
  int16_t clearIrqStatus(uint16_t clearIrqParams = RADIOLIB_SX128X_IRQ_ALL) {
    radiolib_stub::addLog("clear_irq");
    radiolib_stub::irqFlags &= ~clearIrqParams;
    return radiolib_stub::clearIrqResult;
  }
  int16_t setRx(uint16_t periodBaseCount,
                uint8_t periodBase = RADIOLIB_SX128X_PERIOD_BASE_4_MS) {
    (void)periodBase;
    radiolib_stub::addLog("set_rx");
    radiolib_stub::rxPeriod = periodBaseCount;
    radiolib_stub::chipMode = "rx";
    return radiolib_stub::setRxResult;
  }
  int16_t setTx(uint16_t periodBaseCount = RADIOLIB_SX128X_TX_TIMEOUT_NONE,
                uint8_t periodBase = RADIOLIB_SX128X_PERIOD_BASE_4_MS) {
    (void)periodBase;
    radiolib_stub::addLog("set_tx");
    radiolib_stub::txPeriod = periodBaseCount;
    radiolib_stub::chipMode = "tx";
    return radiolib_stub::setTxResult;
  }
  int16_t setDioIrqParams(uint16_t irqMask, uint16_t dio1Mask,
                          uint16_t dio2Mask = RADIOLIB_SX128X_IRQ_NONE,
                          uint16_t dio3Mask = RADIOLIB_SX128X_IRQ_NONE) {
    radiolib_stub::addLog("dio_irq_params");
    radiolib_stub::dioIrqMask = irqMask;
    radiolib_stub::dioIrqDio1 = dio1Mask;
    radiolib_stub::dioIrqDio2 = dio2Mask;
    radiolib_stub::dioIrqDio3 = dio3Mask;
    return radiolib_stub::dioIrqResult;
  }

 private:
  Module* mod_;
};

class SX1280 : public SX128x {
 public:
  explicit SX1280(Module* mod) : SX128x(mod) {}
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
  // Log token kept ("var_len_127") for log continuity; the true length
  // of each call lands in varLenMax/lenCfg.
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
    radiolib_stub::chipMode = "rx";
    return radiolib_stub::startReceiveResult;
  }
  int16_t startTransmit(const uint8_t* data, size_t len) {
    radiolib_stub::addLog("start_transmit");
    radiolib_stub::chipMode = "tx";
    radiolib_stub::txLen = len;
    radiolib_stub::lenCfg = len;  // staged TX length lands in the chip
    for (size_t i = 0; i < len && i < sizeof(radiolib_stub::txBuf); ++i)
      radiolib_stub::txBuf[i] = data[i];
    return radiolib_stub::startTransmitResult;
  }
  int16_t finishTransmit() {
    radiolib_stub::addLog("finish_transmit");
    radiolib_stub::chipMode = "standby";  // real impl: standby + clear IRQs
    radiolib_stub::irqFlags = 0;
    return radiolib_stub::finishTransmitResult;
  }
  int16_t standby() {
    radiolib_stub::addLog("standby");
    radiolib_stub::chipMode = "standby";
    return radiolib_stub::standbyResult;
  }
  uint8_t getChipVersion() { return radiolib_stub::chipVersion; }
};
