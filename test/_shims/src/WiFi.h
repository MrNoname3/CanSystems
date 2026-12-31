#pragma once
// Native-test shim for the ESP32 core's Wi-Fi station and network events; see networkModel.h.
#include "networkModel.h"

enum wifi_auth_mode_t : uint8_t {
  WIFI_AUTH_WPA_PSK = 2U,
  WIFI_AUTH_WPA2_PSK = 3U,
};

enum WiFiEvent_t : uint8_t {
  ARDUINO_EVENT_ETH_START,
  ARDUINO_EVENT_ETH_STOP,
  ARDUINO_EVENT_ETH_CONNECTED,
  ARDUINO_EVENT_ETH_DISCONNECTED,
  ARDUINO_EVENT_ETH_GOT_IP,
  ARDUINO_EVENT_ETH_LOST_IP,
};

class WiFiClass final : public NetworkModel::Station {
public:
  /// @brief As the ESP32's: the interface has no address yet when it is asked this early.
  // cppcheck-suppress duplInheritedMember ; it takes the place of the one every other interface has
  static uint8_t* macAddress(uint8_t* out) {
    memset(out, 0, sizeof(NetworkModel::mac));
    return out;
  }
  static void setHostname(const char* name) { NetworkModel::calls.emplace_back(std::string("hostname ") + name); }
  static void setMinSecurity(wifi_auth_mode_t mode) { NetworkModel::calls.emplace_back((mode >= WIFI_AUTH_WPA2_PSK) ? "WPA2 or better" : "WPA"); }
  static void onEvent(void (*handler)(WiFiEvent_t)) { onNetworkEvent = handler; }

  static inline void (*onNetworkEvent)(WiFiEvent_t) = nullptr;
};

inline WiFiClass WiFi;
