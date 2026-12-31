// The real NetworkHandler as the ESP8266 builds it, on modelled interfaces: Wi-Fi and the ENC28J60.
#include "bootProgress.hpp"
#include "common.hpp"
#include "configHandler.hpp"
#include "esp8266Wpa.hpp"
#include <Arduino.h>

#define ESP8266
#undef yield
#define yield() passTime()
static void passTime();
#include "../../lib/networkHandler/src/networkHandler.cpp"
#include "networkRig.hpp"

namespace {
  Esp8266Wpa::Status security;                                      // What the Wi-Fi stack says of the connection.

  void resetEsp8266() {
    resetRig();
    security = {};
  }
}  // namespace

Esp8266Wpa::Status Esp8266Wpa::status() { return security; }

bool test_wifi_comes_up() {
  IT("joins the configured network under its own name, with nothing kept in the core's flash");
  resetEsp8266();
  const LogReader log;
  NetworkHandler network(Interface::WIFI);
  uint8_t mac[6] = { 0U };
  IS_FALSE(network.getMacAddress(mac));
  IS_EQUAL(network.connect(), 0U);
  const Calls expected = { "disconnect, off", "not persistent", "station", "reconnects", "hostname native_test_aabb0c", "join net secret-word" };
  IS_TRUE(NetworkModel::calls == expected);
  IS_TRUE(network.getMacAddress(mac));
  IS_EQUAL(memcmp(mac, NetworkModel::mac, sizeof(mac)), 0);
  IS_TRUE(network.isNetworkAvailable());
  IS_TRUE(BootProgress::getCurrent() == BootStage::AddressWait);
  IS_TRUE(log.has("192.0.2.7"));
  IS_TRUE(log.has("192.0.2.1\r"));
  IS_TRUE(log.has("198.51.100.0"));
  IS_FALSE(log.has("secret-word"));
  IS_FALSE(log.has("Status changed"));
  END_IT
}

bool test_wifi_waits_for_the_address() {
  IT("waits for the network, and gives up after its thirty seconds and not before");
  resetEsp8266();
  NetworkModel::status = WL_DISCONNECTED;
  whileWaiting = []() -> void {
    if(waitedMs() >= (NetworkHandler::connectTimeoutMs - 100U)) { NetworkModel::status = WL_CONNECTED; }
  };
  NetworkHandler late(Interface::WIFI);
  IS_EQUAL(late.connect(), 0U);

  resetEsp8266();
  NetworkModel::status = WL_DISCONNECTED;
  NetworkHandler never(Interface::WIFI);
  IS_EQUAL(never.connect(), error(7U));
  IS_TRUE(waitedMs() > NetworkHandler::connectTimeoutMs);
  IS_TRUE(waitedMs() < (NetworkHandler::connectTimeoutMs + 100U));
  END_IT
}

bool test_wifi_start_fails() {
  IT("tries no network when the radio does not start, the configuration is bad or there is no MAC address");
  resetEsp8266();
  NetworkModel::starts = false;
  NetworkHandler noRadio(Interface::WIFI);
  IS_EQUAL(noRadio.connect(), error(1U));
  IS_FALSE(wasTold("join net secret-word"));

  resetEsp8266();
  LittleFS.setFile(FileName::getMqttServerCredentialsLocation(), R"({"ssid":"net"})");
  NetworkHandler noPassword(Interface::WIFI);
  IS_EQUAL(noPassword.connect(), error(2U));
  IS_TRUE(NetworkModel::calls.back() == "reconnects");

  resetEsp8266();
  memset(NetworkModel::mac, 0, sizeof(NetworkModel::mac));
  NetworkHandler noAddress(Interface::WIFI);
  IS_EQUAL(noAddress.connect(), error(6U));
  END_IT
}

bool test_wifi_goes_and_comes_back() {
  IT("follows the network as it goes and comes back, and logs each change once");
  resetEsp8266();
  NetworkHandler network(Interface::WIFI);
  IS_EQUAL(network.connect(), 0U);
  struct Change {
    wl_status_t status;
    const char* text;
  };
  static constexpr Change changes[] = {
    { WL_NO_SHIELD, "WL_CONNECTED -> WL_NO_SHIELD" },
    { WL_IDLE_STATUS, "WL_NO_SHIELD -> WL_IDLE_STATUS" },
    { WL_NO_SSID_AVAIL, "WL_IDLE_STATUS -> WL_NO_SSID_AVAIL" },
    { WL_SCAN_COMPLETED, "WL_NO_SSID_AVAIL -> WL_SCAN_COMPLETED" },
    { WL_CONNECT_FAILED, "WL_SCAN_COMPLETED -> WL_CONNECT_FAILED" },
    { WL_CONNECTION_LOST, "WL_CONNECT_FAILED -> WL_CONNECTION_LOST" },
    { WL_WRONG_PASSWORD, "WL_CONNECTION_LOST -> WL_WRONG_PASSWORD" },
    { WL_DISCONNECTED, "WL_WRONG_PASSWORD -> WL_DISCONNECTED" },
    { static_cast<wl_status_t>(99U), "WL_DISCONNECTED -> WL_UNKNOWN_STATUS" },
    { WL_CONNECTED, "WL_UNKNOWN_STATUS -> WL_CONNECTED" },
  };
  LogReader log;
  for(const Change& change : changes) {
    log.clear();
    NetworkModel::status = change.status;
    IS_EQUAL(network.isNetworkAvailable(), change.status == WL_CONNECTED);
    IS_TRUE(log.has(change.text));
    log.clear();
    IS_EQUAL(network.isNetworkAvailable(), change.status == WL_CONNECTED);
    IS_FALSE(log.has("Status changed"));
  }
  END_IT
}

bool test_security_is_logged_once_a_connection() {
  IT("logs the security of each connection once, and only after its handshake");
  resetEsp8266();
  LogReader log;
  NetworkHandler network(Interface::WIFI);
  security.akm = Esp8266Wpa::Ie::akmPsk;
  IS_EQUAL(network.connect(), 0U);
  IS_FALSE(log.has("Wi-Fi security"));
  struct Kind {
    uint8_t akm;
    bool pmf;
    const char* text;
  };
  static constexpr Kind kinds[] = {
    { Esp8266Wpa::Ie::akmPsk, false, "security: WPA2-PSK, PMF: off" },
    { Esp8266Wpa::Ie::akmPsk, true, "security: WPA2-PSK, PMF: on" },
    { Esp8266Wpa::Ie::akmPskSha256, true, "security: WPA2-PSK-SHA256, PMF: on" },
    { Esp8266Wpa::Ie::akmSae, true, "security: WPA3-SAE, PMF: on" },
    { 99U, true, "security: unknown, PMF: on" },
  };
  for(const Kind& kind : kinds) {
    security.akm = kind.akm;
    security.pmf = kind.pmf;
    security.completed = true;
    log.clear();
    IS_TRUE(network.isNetworkAvailable());
    IS_TRUE(log.has(kind.text));
    log.clear();
    IS_TRUE(network.isNetworkAvailable());
    IS_FALSE(log.has("Wi-Fi security"));
  }
  // The same kind again, after a connection in between was lost.
  security.completed = false;
  IS_TRUE(network.isNetworkAvailable());
  IS_FALSE(log.has("Wi-Fi security"));
  security.completed = true;
  IS_TRUE(network.isNetworkAvailable());
  IS_TRUE(log.has("security: unknown"));
  END_IT
}

bool test_ethernet_comes_up() {
  IT("starts the ENC28J60 with the chip's MAC address and names it without asking for the address again");
  resetEsp8266();
  security.akm = Esp8266Wpa::Ie::akmSae;                            // Left over from Wi-Fi: not this connection's.
  security.completed = true;
  const LogReader log;
  NetworkHandler network(Interface::ENC28J60, 15U);
  IS_EQUAL(network.connect(), 0U);
  const Calls expected = { "chip select 15", "Wi-Fi off", "default route", "ethernet, own MAC" };
  IS_TRUE(NetworkModel::calls == expected);
  IS_TRUE(ethernetNetif.hostname != nullptr);
  IS_EQUAL(strcmp(ethernetNetif.hostname, "native_test_aabb0c"), 0);
  IS_TRUE(network.isNetworkAvailable());
  IS_TRUE(log.has("192.0.2.7"));
  IS_FALSE(log.has("Wi-Fi security"));
  NetworkModel::status = WL_DISCONNECTED;
  IS_FALSE(network.isNetworkAvailable());
  END_IT
}

bool test_ethernet_start_fails() {
  IT("says why the ENC28J60 did not start: no pin, no chip or no cable");
  resetEsp8266();
  NetworkHandler noPin(Interface::ENC28J60);
  IS_EQUAL(noPin.connect(), error(3U));
  IS_FALSE(noPin.isNetworkAvailable());

  resetEsp8266();
  NetworkModel::starts = false;
  NetworkHandler noChip(Interface::ENC28J60, 15U);
  IS_EQUAL(noChip.connect(), error(4U));

  resetEsp8266();
  NetworkModel::status = WL_DISCONNECTED;
  NetworkHandler noCable(Interface::ENC28J60, 15U);
  IS_EQUAL(noCable.connect(), error(8U));
  IS_TRUE(waitedMs() > NetworkHandler::connectTimeoutMs);
  IS_TRUE(waitedMs() < (NetworkHandler::connectTimeoutMs + 100U));
  IS_TRUE(BootProgress::getCurrent() == BootStage::AddressWait);
  END_IT
}

bool test_an_interface_the_part_does_not_have() {
  IT("does not connect without an interface, and takes one set later");
  resetEsp8266();
  NetworkHandler network(Interface::UNKNOWN);
  IS_EQUAL(network.connect(), error(0U));
  IS_FALSE(network.isNetworkAvailable());
  network.setNetworkInterface(Interface::LAN8720);
  IS_EQUAL(network.connect(), error(0U));
  network.setNetworkInterface(Interface::WIFI, 15U);
  IS_FALSE(wasTold("chip select 15"));                              // The pin is the ENC28J60's alone.
  network.setNetworkInterface(Interface::UNKNOWN);                  // No interface at all: the one before stays.
  IS_EQUAL(network.connect(), 0U);
  IS_TRUE(network.isNetworkAvailable());
  END_IT
}

int main() {
  SUITE("NetworkHandler (ESP8266)");
  test_wifi_comes_up();
  test_wifi_waits_for_the_address();
  test_wifi_start_fails();
  test_wifi_goes_and_comes_back();
  test_security_is_logged_once_a_connection();
  test_ethernet_comes_up();
  test_ethernet_start_fails();
  test_an_interface_the_part_does_not_have();
  FINISH
}
