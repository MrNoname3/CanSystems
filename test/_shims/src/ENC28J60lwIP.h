#pragma once
// Native-test shim for the ESP8266 core's ENC28J60 driver; see networkModel.h.
#include "networkModel.h"

struct netif {
  netif* next;
  const char* hostname;
};

inline netif ethernetNetif = { nullptr, nullptr };
inline netif* netif_list = nullptr;                                 // The driver's interface joins it in begin().

class ENC28J60lwIP final : public NetworkModel::Interface {
public:
  explicit ENC28J60lwIP(uint8_t csPin) { NetworkModel::calls.emplace_back("chip select " + std::to_string(csPin)); }
  static void setDefault() { NetworkModel::calls.emplace_back("default route"); }
  static bool begin(const uint8_t* mac) {
    NetworkModel::calls.emplace_back((memcmp(mac, NetworkModel::mac, sizeof(NetworkModel::mac)) == 0) ? "ethernet, own MAC" : "ethernet, other MAC");
    ethernetNetif = { nullptr, nullptr };
    netif_list = NetworkModel::starts ? &ethernetNetif : nullptr;
    return NetworkModel::starts;
  }
  [[nodiscard]] static bool connected() { return NetworkModel::status == WL_CONNECTED; }
  [[nodiscard]] static wl_status_t status() { return NetworkModel::status; }
};
