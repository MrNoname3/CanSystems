#pragma once
// Native-test shim for the ESP32 core's Ethernet driver; see networkModel.h.
#include "networkModel.h"

enum eth_phy_type_t : uint8_t { ETH_PHY_LAN8720 };
enum eth_clock_mode_t : uint8_t { ETH_CLOCK_GPIO0_IN };

class ETHClass final : public NetworkModel::Interface {
public:
  static bool begin(eth_phy_type_t /*type*/, int32_t address, int32_t mdc, int32_t mdio, int32_t power, eth_clock_mode_t /*clock*/) {
    NetworkModel::calls.emplace_back("ethernet " + std::to_string(address) + " " + std::to_string(mdc) + " " + std::to_string(mdio) + " " + std::to_string(power));
    return NetworkModel::starts;
  }
  static void setHostname(const char* name) { NetworkModel::calls.emplace_back(std::string("hostname ") + name); }
};

inline ETHClass ETH;
