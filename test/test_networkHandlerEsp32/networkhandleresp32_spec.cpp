// The real NetworkHandler as the ESP32 builds it, on modelled interfaces: what its Wi-Fi does its
// own way, and the LAN8720. What both parts share is tested in test_networkHandler.
#include "bootProgress.hpp"
#include "common.hpp"
#include "configHandler.hpp"
#include <Arduino.h>

#define ESP32
#undef yield
#define yield() passTime()
static void passTime();
#include "../../lib/networkHandler/src/networkHandler.cpp"
#include "networkRig.hpp"

namespace {
  void tell(WiFiEvent_t event) { WiFi.onNetworkEvent(event); }

  void getAddress() {
    tell(ARDUINO_EVENT_ETH_START);
    tell(ARDUINO_EVENT_ETH_CONNECTED);
    tell(ARDUINO_EVENT_ETH_GOT_IP);
  }
}  // namespace

bool test_wifi_comes_up() {
  IT("joins the configured network with the chip's own MAC address, and none weaker than WPA2");
  resetRig();
  NetworkHandler network(Interface::WIFI);
  IS_EQUAL(network.connect(), 0U);
  const Calls expected = { "disconnect, off", "not persistent", "station", "reconnects", "hostname native_test_aabb0c", "WPA2 or better", "join net secret-word" };
  IS_TRUE(NetworkModel::calls == expected);
  uint8_t mac[6] = { 0U };
  IS_TRUE(network.getMacAddress(mac));
  IS_EQUAL(memcmp(mac, NetworkModel::mac, sizeof(mac)), 0);
  IS_TRUE(network.isNetworkAvailable());
  NetworkModel::status = WL_CONNECTION_LOST;
  IS_FALSE(network.isNetworkAvailable());
  END_IT
}

bool test_ethernet_comes_up() {
  IT("starts the LAN8720 and is connected from its address on");
  resetRig();
  whileWaiting = []() -> void {
    if(waitedMs() < 1000U) {
      tell(ARDUINO_EVENT_ETH_START);
      tell(ARDUINO_EVENT_ETH_CONNECTED);
    } else {
      tell(ARDUINO_EVENT_ETH_GOT_IP);
    }
  };
  NetworkHandler network(Interface::LAN8720);
  IS_EQUAL(network.connect(), 0U);
  IS_EQUAL(waitedMs(), 1000U);
  const Calls expected = { "Wi-Fi off", "ethernet 1 23 18 17", "hostname native_test_aabb0c" };
  IS_TRUE(NetworkModel::calls == expected);
  IS_TRUE(network.isNetworkAvailable());
  uint8_t mac[6] = { 0U };
  IS_TRUE(network.getMacAddress(mac));
  tell(ARDUINO_EVENT_ETH_STOP);                                     // Its state outlives the object.
  END_IT
}

bool test_ethernet_goes_and_comes_back() {
  IT("is without a network once the cable, the driver or the address is gone, until there is an address again");
  resetRig();
  whileWaiting = getAddress;
  NetworkHandler network(Interface::LAN8720);
  IS_EQUAL(network.connect(), 0U);
  whileWaiting = nullptr;
  for(const WiFiEvent_t event : { ARDUINO_EVENT_ETH_DISCONNECTED, ARDUINO_EVENT_ETH_LOST_IP, ARDUINO_EVENT_ETH_STOP }) {
    IS_TRUE(network.isNetworkAvailable());
    tell(event);
    IS_FALSE(network.isNetworkAvailable());
    tell(ARDUINO_EVENT_ETH_START);
    tell(ARDUINO_EVENT_ETH_CONNECTED);
    IS_FALSE(network.isNetworkAvailable());
    tell(ARDUINO_EVENT_ETH_GOT_IP);
  }
  tell(ARDUINO_EVENT_ETH_STOP);
  END_IT
}

bool test_ethernet_start_fails() {
  IT("says why the LAN8720 did not start: no chip or no address");
  resetRig();
  NetworkModel::starts = false;
  NetworkHandler noChip(Interface::LAN8720);
  IS_EQUAL(noChip.connect(), error(5U));

  resetRig();
  NetworkHandler noAddress(Interface::LAN8720);
  IS_EQUAL(noAddress.connect(), error(9U));
  IS_TRUE(waitedMs() > NetworkHandler::connectTimeoutMs);
  IS_TRUE(waitedMs() < (NetworkHandler::connectTimeoutMs + 100U));
  IS_TRUE(BootProgress::getCurrent() == BootStage::AddressWait);
  IS_FALSE(noAddress.isNetworkAvailable());

  resetRig();
  NetworkHandler otherPart(Interface::ENC28J60, 15U);
  IS_EQUAL(otherPart.connect(), error(0U));
  IS_FALSE(otherPart.isNetworkAvailable());
  END_IT
}

int main() {
  SUITE("NetworkHandler (ESP32)");
  test_wifi_comes_up();
  test_ethernet_comes_up();
  test_ethernet_goes_and_comes_back();
  test_ethernet_start_fails();
  FINISH
}
