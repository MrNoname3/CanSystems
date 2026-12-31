#pragma once
// Native-test shim for the ESP32's own addresses; see networkModel.h.
#include "networkModel.h"

enum esp_mac_type_t : uint8_t {
  ESP_MAC_WIFI_STA,
  ESP_MAC_ETH,
};

inline int32_t esp_read_mac(uint8_t* mac, esp_mac_type_t type) {
  if(type != ESP_MAC_WIFI_STA) { return -1; }
  memcpy(mac, NetworkModel::mac, sizeof(NetworkModel::mac));
  return 0;
}
