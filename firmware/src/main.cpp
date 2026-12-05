#include <Arduino.h>
#include <stdio.h>
#include <string.h>

#if defined(FLR_APP_BRIDGE)
#include <EEPROM.h>
#include "bridge_app.h"
#include "core/config_store.h"
#include "led.h"
#if defined(FLR_TRANSPORT_FLRC)
#include <esp_system.h>  // esp_random(): sender_id generation
#include "transport/flrc_transport.h"
#else
#include "transport/espnow_transport.h"

#ifdef ESP8266
#include <ESP8266WiFi.h>
#elif defined(ESP32)
#include <WiFi.h>
#endif
#endif

// Returns what the driver took; BridgeApp counts the rest as dropped.
// <= 256 B per tick: HardwareSerial (ESP32 dev board) takes it all and
// blocks ~2.8 ms at 921600; USB CDC (T3S3) queues it and waits only
// while its TX ring is full (see setTxBufferSize in setup()).
static size_t serialBytesSink(void* /*ctx*/, const uint8_t* d, size_t n) {
  return Serial.write(d, n);
}

// The port for flr::feedSerial(): the next byte, or -1.
static int serialNextByte(void* /*ctx*/) {
  return Serial.available() ? Serial.read() : -1;
}

#ifdef FLR_TRANSPORT_FLRC
static flr::FlrcTransport transport;
// FLRC fragment budget: 127 B radio frame - 6 B L2 PDU overhead (v2).
static flr::BridgeApp s_bridge(transport, nullptr, serialBytesSink,
                               flr::kFlrcMtuPayload);
#else
static flr::EspNowTransport transport;
static flr::BridgeApp s_bridge(transport, nullptr, serialBytesSink);
#endif

static flr::ConfigStore cfgStore;
static flr::Config cfg;
static constexpr size_t kEepromAddr = 0;

// Persist callback (registered via onConfigPersist): serialise the live
// config and write it to EEPROM. Context: loop (CTRL set path) or setup
// (sender_id generation / v1 migration). Blocking: EEPROM commit ~ms.
// Failure: none (best-effort write).
static void persistConfig(const flr::Config& c, void*) {
  uint8_t img[flr::ConfigStore::kImage];
  cfgStore.save(c, img);
  EEPROM.put(kEepromAddr, img);
  EEPROM.commit();
}

#ifndef FLR_TRANSPORT_FLRC
static void macHex(const uint8_t mac[6], char* out /*>=13*/) {
  snprintf(out, 13, "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2],
           mac[3], mac[4], mac[5]);
}
#endif

void setup() {
#if defined(ARDUINO_ARCH_ESP32)
  // The UART/CDC driver keeps 256 B by default; one 512 B L3 frame is up
  // to ~1030 B on the wire (HDLC escaping) and the host writes it in one
  // burst, so anything longer than ~250 B was truncated or lost on the
  // T3S3 (bench 2026-11-24: a 400 B frame reached ARQ as 286 B).
  Serial.setRxBufferSize(2048);
  // The TX side too (same 256 B default). HWCDC::write() queues what the
  // ring holds at once, then blocks until the host drains room for the
  // rest: with 256 B, every output frame longer than that stalled the
  // loop for about one USB polling interval on its second chunk, and a
  // host reading nothing stalled it for up to 100 ms per write (bench
  // 2026-11-25: periodic stats lines on an unread port).
  Serial.setTxBufferSize(2048);
#endif
  Serial.begin(921600);  // AGENTS.md SerialInterface rule (CDC nominal)
  ledInit();
#if defined(FLR_TRANSPORT_FLRC)
  // FLRC EIRP ceiling BEFORE load: a stored v1 tx_power of 17 (a legal
  // ESP-NOW value) clamps to 12 on this tier (compliance.md).
  cfgStore.setMaxPower(flr::kFlrcMaxPower);
#endif
  // Load + clamp the stored config BEFORE the radio starts so the
  // applied channel/frequency/rate/power are the persisted ones from
  // the very first transmit.
  EEPROM.begin(flr::ConfigStore::kImage);
  uint8_t img[flr::ConfigStore::kImage];
  EEPROM.get(kEepromAddr, img);
#if defined(FLR_TRANSPORT_FLRC)
  bool migratedV1 = false;
  const bool stored = cfgStore.load(img, sizeof(img), &cfg, &migratedV1);
  // Identity: generated once (first boot or v1 migration), persisted;
  // the persist also re-saves a migrated v1 image as v2.
  if (cfg.senderId == 0) {
    cfg.senderId = (uint16_t)esp_random();
    persistConfig(cfg, nullptr);
  }
#else
  const bool stored = cfgStore.load(img, sizeof(img), &cfg);
#endif
  s_bridge.setConfig(cfg);
  s_bridge.onConfigPersist(persistConfig, nullptr);
#if defined(FLR_TRANSPORT_FLRC)
  // CCMP keys are an ESP-NOW concept; rate/freq are FLRC-only keys.
  s_bridge.setCaps(true, true, false);
  s_bridge.setMaxPower(flr::kFlrcMaxPower);
  transport.setFrequency(cfg.freq);   // begin() applies all three
  transport.setRate(cfg.rate);
  transport.setTxPower((int8_t)cfg.txPower);
  if (!transport.begin()) {
    // Spec decision 3: NO SOS halt — the bridge must answer flrn for
    // diagnostics with the radio down.
    char err[96];
    snprintf(err, sizeof(err),
             "{\"t\":\"error\",\"init\":\"flrc\",\"stage\":\"%s\","
             "\"code\":%d}",
             transport.lastInitStage(), (int)transport.lastInitErr());
    Serial.println(err);
    while (true) {  // CTRL-only loop: serial + tick, radio dead
      const uint32_t now = millis();
      while (Serial.available())
        s_bridge.onSerialByte((uint8_t)Serial.read(), now);
      s_bridge.tick(now);
      ledSosStep();  // visible error; CTRL stays alive
      yield();
    }
  }
  // Node identity from the efuse MAC — no WiFi stack on this tier.
  const uint64_t efuseMac = ESP.getEfuseMac();
  const uint8_t ownMac[6] = {(uint8_t)(efuseMac >> 40),
                             (uint8_t)(efuseMac >> 32),
                             (uint8_t)(efuseMac >> 24),
                             (uint8_t)(efuseMac >> 16),
                             (uint8_t)(efuseMac >> 8),
                             (uint8_t)efuseMac};
  s_bridge.setNodeId(ownMac);
  const char* flrcWarn =
      transport.syncRepaired() ? "sync word repaired" : "flrc";
  const char* cfgNote = "";
  char cfgNoteBuf[24];
  if (!stored) {
    cfgNote = ",\"cfg\":\"default\"";
  } else if (migratedV1) {
    strcpy(cfgNoteBuf, ",\"cfg\":\"v1_migrated\"");
    cfgNote = cfgNoteBuf;
  }
  char boot[192];
  snprintf(boot, sizeof(boot),
           "{\"t\":\"boot\",\"fw\":\"m3\",\"mode\":\"bridge\","
           "\"tp\":\"flrc\",\"freq\":%u,\"rate\":%u,\"sid\":%u,"
           "\"warn\":\"%s\"%s}",
           (unsigned)cfg.freq, (unsigned)cfg.rate, (unsigned)cfg.senderId,
           flrcWarn, cfgNote);
  Serial.println(boot);
#else
  // Configured PMK (flrn config set pmk): hand it to the transport so
  // begin() applies it to the radio; all-zero means "no configured key"
  // and begin() keeps the compiled dev-key fallback (dev_keys.h).
  bool hasPmk = false;
  for (int i = 0; i < 16; ++i) hasPmk = hasPmk || (cfg.pmk[i] != 0);
  if (hasPmk) transport.setKeys(cfg.pmk);
  transport.setChannel(cfg.channel);        // begin() applies both
  transport.setTxPower((float)cfg.txPower);
  if (!transport.begin()) {
    Serial.println(F("{\"t\":\"error\",\"init\":\"esp_now\"}"));
    while (true) ledSosStep();  // halted error loop; delay() allowed here
  }
  uint8_t ownMac[6] = {0};
  if (sscanf(WiFi.macAddress().c_str(),
             "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx", &ownMac[0], &ownMac[1],
             &ownMac[2], &ownMac[3], &ownMac[4], &ownMac[5]) != 6) {
    Serial.println(F("{\"t\":\"error\",\"init\":\"mac_parse\"}"));
    while (true) { delay(1000); yield(); }
  }
  char own[13], peer[13];
  macHex(ownMac, own);
  s_bridge.setNodeId(ownMac);  // node identity for get node_id
  macHex(transport.peerMac(), peer);
  // Key status only — a configured key is never echoed. Same JSON keys
  // as before; hosts parse the schema, the "warn" VALUE reports state.
  const char* keyWarn = hasPmk ? "pmk configured" : "dev keys";
  char boot[160];
  snprintf(boot, sizeof(boot),
           "{\"t\":\"boot\",\"fw\":\"m3\",\"mode\":\"bridge\",\"channel\":%d,"
           "\"mac\":\"%s\",\"peer\":\"%s\",\"warn\":\"%s\"%s}",
           cfg.channel, own,
           transport.peerMacConfigured() ? peer : "UNSET-read-mac-above",
           keyWarn,
           stored ? "" : ",\"cfg\":\"default\"");
  Serial.println(boot);
  if (!transport.peerMacConfigured()) {
    Serial.println(F("{\"t\":\"idle\",\"reason\":\"no peer mac\"}"));
    while (true) { delay(1000); yield(); }  // halted provisioning idle
  }
#endif
  s_bridge.begin(millis());
}

void loop() {
  const uint32_t now = millis();
  // At most kSerialBytesPerPass per pass, then the radio: see the
  // constant (a 512-byte frame read in one pass cost one ACK in ten).
  flr::feedSerial(s_bridge, nullptr, serialNextByte,
                  flr::kSerialBytesPerPass, now);
  transport.pump();
  s_bridge.tick(now);
  yield();  // ESP8266 watchdog
}

#elif defined(FLR_ROLE_PINGER) || defined(FLR_ROLE_PONGER)
#include "core/stats.h"
#include "led.h"
#include "ping_app.h"
#include "pong_app.h"
#if defined(FLR_TRANSPORT_FLRC)
#include "transport/flrc_transport.h"
static flr::FlrcTransport transport;
#else
#include "transport/espnow_transport.h"

#ifdef ESP8266
#include <ESP8266WiFi.h>
#elif defined(ESP32)
#include <WiFi.h>
#endif

static flr::EspNowTransport transport;
#endif

#ifndef FLR_CHANNEL
#define FLR_CHANNEL 1
#endif

static void serialSink(void* /*ctx*/, const char* line) { Serial.println(line); }

static flr::PingApp s_ping(transport, nullptr, serialSink);
static flr::PongApp s_pong(transport, nullptr, serialSink);

static void pingFrameCb(void* ctx, const uint8_t* d, size_t n, int16_t r) {
  static_cast<flr::PingApp*>(ctx)->onFrame(d, n, r);
}
static void pongFrameCb(void* ctx, const uint8_t* d, size_t n, int16_t r) {
  static_cast<flr::PongApp*>(ctx)->onFrame(d, n, r);
}
#ifndef FLR_TRANSPORT_FLRC
static void macHex(const uint8_t mac[6], char* out /*>=13*/) {
  snprintf(out, 13, "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2],
           mac[3], mac[4], mac[5]);
}
#endif

void setup() {
  Serial.begin(115200);
  ledInit();
#if defined(FLR_TRANSPORT_FLRC)
  // FLRC: the sync word is the peer filter — no MAC provisioning step.
  if (!transport.begin()) {
    Serial.println(F("{\"t\":\"error\",\"init\":\"flrc\"}"));
    while (true) ledSosStep();  // halted error loop; delay() allowed here
  }
  Serial.println(F("{\"t\":\"boot\",\"fw\":\"m1\",\"tp\":\"flrc\"}"));
#else
  if (!transport.begin()) {
    Serial.println(F("{\"t\":\"error\",\"init\":\"esp_now\"}"));
    while (true) ledSosStep();  // halted error loop; delay() allowed here
  }
  char own[13], peer[13];
  // WiFi.macAddress() returns "AA:BB:CC:DD:EE:FF"; parse it to bytes.
  uint8_t ownMac[6] = {0};
  // Garbage boot MAC would mislead provisioning; fail loud and idle.
  if (sscanf(WiFi.macAddress().c_str(),
             "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx",
             &ownMac[0], &ownMac[1], &ownMac[2], &ownMac[3], &ownMac[4],
             &ownMac[5]) != 6) {
    Serial.println(F("{\"t\":\"error\",\"init\":\"mac_parse\"}"));
    while (true) { delay(1000); yield(); }  // halted idle; delay() allowed
  }
  macHex(ownMac, own);
  macHex(transport.peerMac(), peer);
  char boot[160];
  snprintf(boot, sizeof(boot),
           "{\"t\":\"boot\",\"fw\":\"m1\",\"channel\":%d,\"mac\":\"%s\","
           "\"peer\":\"%s\",\"warn\":\"dev keys\"}",
           FLR_CHANNEL, own,
           transport.peerMacConfigured() ? peer : "UNSET-read-mac-above");
  Serial.println(boot);

  if (!transport.peerMacConfigured()) {
    // Provisioning step: flash, read MAC, rebuild with -DFLR_PEER_MAC.
    Serial.println(F("{\"t\":\"idle\",\"reason\":\"no peer mac\"}"));
    while (true) { delay(1000); yield(); }  // halted provisioning idle
  }
#endif

#if defined(FLR_ROLE_PINGER)
  transport.onFrame(pingFrameCb, &s_ping);
  s_ping.begin(millis());
#elif defined(FLR_ROLE_PONGER)
  transport.onFrame(pongFrameCb, &s_pong);
  s_pong.begin(millis());
#else
#error "Define FLR_ROLE_PINGER or FLR_ROLE_PONGER"
#endif
}

void loop() {
  const uint32_t now = millis();
  transport.pump();
#if defined(FLR_ROLE_PINGER)
  s_ping.tick(now);
#else
  s_pong.tick(now);
#endif
  yield();  // ESP8266 watchdog
}
#elif defined(FLR_APP_DIAG)
// M4 bench radio diagnostic: interactive FLRC tester (diag_app.cpp).
void flrDiagSetup();
void flrDiagLoop();

void setup() {
  flrDiagSetup();
}

void loop() {
  flrDiagLoop();
  yield();
}
#else
#error "Define FLR_APP_BRIDGE, FLR_ROLE_PINGER/FLR_ROLE_PONGER or FLR_APP_DIAG"
#endif
