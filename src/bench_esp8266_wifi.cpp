// Bench sketch for lib/wifiSecurity on an ESP8266: joins a network, keeps traffic going, prints
// the stack's status every few seconds and takes one-letter commands on the serial port. The
// steps and what each should show are in docs/development.md, "Bench tools".
#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESP8266WiFi.h>
#include <LittleFS.h>
#include <WiFiUdp.h>

#include "wifiSecurityEsp8266.hpp"

namespace {

  constexpr uint32_t reportIntervalMs = 3000U;
  constexpr uint16_t discardPort = 9U;            // the keepalive goes to the gateway's discard port
#ifndef BENCH_BROADCAST_PORT
#define BENCH_BROADCAST_PORT 4445U
#endif
  constexpr uint16_t broadcastPort = BENCH_BROADCAST_PORT;   // the access point's broadcast, to an unprivileged port

  bool keepalive = true;
  uint32_t longestGapMs = 0U;                     // the longest time loop() did not run, per report
  uint32_t rawBeacons = 0U;                       // raw beacons still to send through wifi_send_pkt_freedom()
  uint32_t rawBeaconsSent = 0U;

  // A beacon of the open network "wsfreedom" on the current channel, from the station's address.
  void sendRawBeacon() {
    static const char ssid[] = "wsfreedom";
    uint8_t frame[24 + 12 + 2 + sizeof(ssid) - 1U + 6 + 3] = { 0x80U, 0U, 0U, 0U, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU };
    (void)wifi_get_macaddr(STATION_IF, frame + 10);
    memcpy(frame + 16, frame + 10, 6);
    uint8_t* body = frame + 24 + 8;               // the hardware fills in the timestamp
    body[0] = 100U;                               // beacon interval, TU
    body[2] = 0x01U;                              // ESS
    body += 4;
    *body++ = 0U;
    *body++ = static_cast<uint8_t>(sizeof(ssid) - 1U);
    memcpy(body, ssid, sizeof(ssid) - 1U);
    body += sizeof(ssid) - 1U;
    static const uint8_t rates[] = { 1U, 4U, 0x82U, 0x84U, 0x8bU, 0x96U, 3U, 1U };
    memcpy(body, rates, sizeof(rates));
    body[sizeof(rates)] = wifi_get_channel();
    if(wifi_send_pkt_freedom(frame, sizeof(frame), true) == 0) { rawBeaconsSent++; }
  }

  // A /24 address given at build time, its .1 the gateway, in place of DHCP.
  void useStaticAddress() {
    static const char benchStaticIp[] = BENCH_STATIC_IP;
    IPAddress address;
    if((benchStaticIp[0] == '\0') || !address.fromString(benchStaticIp)) { return; }
    const IPAddress gateway(address[0], address[1], address[2], 1U);
    (void)WiFi.config(address, gateway, IPAddress(255U, 255U, 255U, 0U), gateway);
    Serial.printf("bench: static address %s\n", address.toString().c_str());
  }

  // The access point given at build time as aa:bb:cc:dd:ee:ff, which pins the join to it.
  // @return false when none is given or it does not parse.
  bool pinnedBssid(uint8_t bssid[6]) {
    static const char benchBssid[] = BENCH_BSSID;
    if(strlen(benchBssid) != 17U) { return false; }
    for(size_t i = 0U; i < 6U; i++) {
      char octet[3] = { benchBssid[i * 3U], benchBssid[(i * 3U) + 1U], '\0' };
      char* end = nullptr;
      bssid[i] = static_cast<uint8_t>(strtoul(octet, &end, 16));
      if((end != octet + 2) || ((i < 5U) && (benchBssid[(i * 3U) + 2U] != ':'))) { return false; }
    }
    Serial.printf("bench: pinned to access point %s\n", benchBssid);
    return true;
  }

  // The network given at build time, or else the one the device is configured for.
  bool begin() {
    useStaticAddress();
    uint8_t bssid[6] = { 0U };
    const bool pinned = pinnedBssid(bssid);
    static const char benchSsid[] = BENCH_SSID;
    static const char benchPassword[] = BENCH_PASSWORD;
    if(benchSsid[0] != '\0') {
      Serial.printf("bench: joining the build-time network %s\n", benchSsid);
      WiFi.begin(benchSsid, benchPassword, 0, pinned ? bssid : nullptr);
      return true;
    }
    if(!LittleFS.begin()) { return false; }
    File file = LittleFS.open("/config/server.json", "r");
    if(!file) { return false; }
    JsonDocument config;
    const DeserializationError error = deserializeJson(config, file);
    file.close();
    if(error || !config["ssid"].is<const char*>() || !config["password"].is<const char*>()) { return false; }
    Serial.printf("bench: joining the configured network %s\n", config["ssid"].as<const char*>());
    WiFi.begin(config["ssid"].as<const char*>(), config["password"].as<const char*>(), 0, pinned ? bssid : nullptr);
    return true;
  }

  void report() {
    const WifiSecurity::Esp8266::Status s = WifiSecurity::Esp8266::status();
    Serial.printf("t=%lu wifi %d ip %s akm %u pmf %d h2e %d done %d sae %lums/%u deauth %u drop plain %lu replay %lu frag %lu rejected %lu stack %u heap %lu\n",
                  static_cast<unsigned long>(millis() / 1000U), static_cast<int>(WiFi.status()), WiFi.localIP().toString().c_str(), s.akm, s.pmf ? 1 : 0, s.h2e ? 1 : 0,
                  s.completed ? 1 : 0, static_cast<unsigned long>(s.saeMs), s.lastSaeStatus, s.lastDeauthReason, static_cast<unsigned long>(s.droppedUnprotected),
                  static_cast<unsigned long>(s.droppedReplays), static_cast<unsigned long>(s.droppedFragments), static_cast<unsigned long>(s.rejectedBss),
                  s.altStackPeak, static_cast<unsigned long>(ESP.getFreeHeap()));
    Serial.printf("bench: loop gap %lu ms\n", static_cast<unsigned long>(longestGapMs));
    longestGapMs = 0U;
  }

  void command(int key) {
    switch(key) {
      case 'q':
        Serial.println("bench: SA Query");
        WifiSecurity::Esp8266::debugStartSaQuery();
        break;
      case 'h': {
        static bool huntingAndPecking = false;
        huntingAndPecking = !huntingAndPecking;
        WifiSecurity::Esp8266::debugHuntingAndPecking(huntingAndPecking);
        Serial.printf("bench: hunting-and-pecking %d\n", huntingAndPecking ? 1 : 0);
        break;
      }
      case 'n': {
        const int found = WiFi.scanNetworks();
        for(int i = 0; i < found; i++) {
          Serial.printf("bench: scan %s ch %d enc %u\n", WiFi.SSID(i).c_str(), static_cast<int>(WiFi.channel(i)), static_cast<unsigned>(WiFi.encryptionType(i)));
        }
        WiFi.scanDelete();
        break;
      }
      case 'd':
        Serial.println("bench: disconnect");
        WiFi.disconnect();
        break;
      case 'r':
        Serial.println("bench: reconnect");
        if(!begin()) { Serial.println("bench: no network to join"); }
        break;
      case 'k':
        keepalive = !keepalive;
        Serial.printf("bench: keepalive %s\n", keepalive ? "on" : "off");
        break;
      case 's':
        report();
        break;
      case 'a':
        Serial.printf("bench: open access point %d\n", WiFi.softAP("wsbench-open") ? 1 : 0);
        break;
      case 'w': {
        static const char apPassword[] = BENCH_AP_PASSWORD;
        if(apPassword[0] == '\0') {
          Serial.println("bench: no access point password at build time");
          break;
        }
        Serial.printf("bench: WPA2 access point %d\n", WiFi.softAP("wsbench-psk", apPassword) ? 1 : 0);
        break;
      }
      case 'x':
        Serial.printf("bench: access point off %d\n", WiFi.softAPdisconnect(true) ? 1 : 0);
        break;
#ifdef BENCH_SOFTAP_AUTHENTICATOR
      case 'g':
        Serial.println("bench: group rekey");
        WifiSecurity::Esp8266::debugRekeyGroup();
        break;
#endif
      case 'f':
        rawBeacons = 300U;
        rawBeaconsSent = 0U;
        Serial.printf("bench: raw beacons on channel %u\n", static_cast<unsigned>(wifi_get_channel()));
        break;
      case 'm':
        Serial.printf("bench: mode %d stations %d\n", static_cast<int>(WiFi.getMode()), WiFi.softAPgetStationNum());
        break;
      default:
        break;
    }
  }

}  // namespace

void setup() {
  Serial.begin(115200);
  Serial.setDebugOutput(true);
#ifdef BENCH_TX_DBM
  WiFi.setOutputPower(static_cast<float>(BENCH_TX_DBM));
#endif
  Serial.println("\nwifiSecurity bench: q SA Query, h H&P, n scan, d disconnect, r reconnect, k keepalive, s status, a open AP, w WPA2 AP, x AP off, g group rekey, f raw beacons, m mode");
#ifdef BENCH_SOFTAP_AUTHENTICATOR
  WifiSecurity::Esp8266::SoftApSettings softAp;
#ifdef BENCH_SOFTAP_SAE
  softAp.sae = true;                            // WPA3 transition mode
#endif
#ifdef BENCH_SOFTAP_REKEY_MINUTES
  softAp.groupRekeyMinutes = BENCH_SOFTAP_REKEY_MINUTES;
#endif
  WifiSecurity::Esp8266::enableSoftApAuthenticator(softAp);
  Serial.println("bench: soft AP authenticator on");
#endif
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  if(!begin()) { Serial.println("bench: no network to join"); }
}

void loop() {
  static uint32_t previous = millis();
  const uint32_t now = millis();
  if(now - previous > longestGapMs) { longestGapMs = now - previous; }
  previous = now;
  if(Serial.available() > 0) { command(Serial.read()); }
  static uint32_t lastBeacon = 0U;
  if(rawBeacons > 0U && millis() - lastBeacon >= 100U) {
    lastBeacon = millis();
    sendRawBeacon();
    if(--rawBeacons == 0U) { Serial.printf("bench: raw beacons sent %lu of 300\n", static_cast<unsigned long>(rawBeaconsSent)); }
  }
  static uint32_t last = 0U;
  if(millis() - last < reportIntervalMs) { return; }
  last = millis();
  report();
  static WiFiUDP udp;
  if(keepalive && (WiFi.status() == WL_CONNECTED)) {
    udp.beginPacket(WiFi.gatewayIP(), discardPort);
    udp.write("ka", 2U);
    udp.endPacket();
  }
  // A broadcast from the access point reaches its stations only under the current group key.
  if(keepalive && (WiFi.softAPgetStationNum() > 0U)) {
    IPAddress all = WiFi.softAPIP();
    all[3] = 255U;
    udp.beginPacket(all, broadcastPort);
    udp.write("ab", 2U);
    udp.endPacket();
  }
}
