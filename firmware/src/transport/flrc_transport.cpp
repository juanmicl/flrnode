#include "transport/flrc_transport.h"
#include <string.h>

#ifdef ARDUINO
#include <SPI.h>
#endif

namespace flr {
namespace {
FlrcTransport* g_self = nullptr;  // DIO1 C callback carries no context
}

// First-failure gate: records the RadioLib stage + code for main's
// boot error line and aborts begin().
#define FLR_STAGE(call, stage)                            \
  do {                                                    \
    const int16_t _r = (call);                            \
    if (_r != RADIOLIB_ERR_NONE) {                        \
      initErr_ = _r;                                      \
      initStage_ = stage;                                 \
      return false;                                       \
    }                                                     \
  } while (0)

FlrcTransport::FlrcTransport()
    : mod_(7, 9, 8, 36, SPI, SPISettings(8000000, MSBFIRST, SPI_MODE0)),
      radio_(&mod_) {}

bool FlrcTransport::begin() {
  initStage_ = "";
  initErr_ = 0;
  syncRepaired_ = false;
  g_self = this;
  // T3S3 wiring (wiring.md): SCK 5, MISO 3, MOSI 6, NSS 7. The Module
  // bound to those pins was constructed with the object (RadioLib
  // pattern); SPI itself is opened here, before any radio command.
  SPI.begin(5, 3, 6, 7);
  ConfigFLRC_t cfg;
  cfg.frequency = RADIOLIB_UNIT_MEGA(freqMhz_);
  cfg.bitRate = RADIOLIB_UNIT_KILO(flrcRateToBr(rateKbps_));
  cfg.codingRate = 3;  // CR 3/4, FEC on. NEVER the struct default: the
                       // generic RADIOLIB_FLRC_CR_2_3 is invalid on SX1280.
  cfg.power = txPower_ < 0 ? 0 : (txPower_ > kFlrcMaxPower ? kFlrcMaxPower
                                                           : txPower_);
  cfg.preambleLength = 16;
  cfg.dataShaping = RADIOLIB_SHAPING_0_5;
  FLR_STAGE(radio_.beginFLRC(cfg), "beginFLRC");
  FLR_STAGE(radio_.setHighSensitivityMode(true), "setHighSensitivityMode");
  uint8_t sw[4];
  memcpy(sw, kFlrcSyncDefault, 4);
  syncRepaired_ = flrcSyncValidate(sw);  // §16.4 trap; default is clean
  FLR_STAGE(radio_.setSyncWord(sw, 4), "setSyncWord");
  FLR_STAGE(radio_.setCRC(3), "setCRC");  // 3 B radio CRC (ELRS choice);
                                          // HDLC CRC stays authoritative
  FLR_STAGE(radio_.variablePacketLengthMode(kFlrcMtu),
            "variablePacketLengthMode");
  radio_.setDio1Action(&FlrcTransport::dio1Isr_);
  FLR_STAGE(radio_.startReceive(), "startReceive");  // continuous RX
  return true;
}

#undef FLR_STAGE

bool FlrcTransport::send(const uint8_t* /*data*/, size_t /*len*/) {
  return false;  // implemented in Task 4
}

void FlrcTransport::onFrame(FrameCb cb, void* ctx) {
  cb_ = cb;
  ctx_ = ctx;
}

void FlrcTransport::pump() {
  // Implemented in Tasks 4/5 (TX state machine + RX drain).
}

bool FlrcTransport::takeSendFailed() { return false; }  // Task 4

void FLR_IRAM FlrcTransport::dio1Isr_() {}  // Task 4 (TX) / Task 5 (RX)

void FlrcTransport::rxIsrBody_() {}         // Task 5

}  // namespace flr
