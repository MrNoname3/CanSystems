#pragma once
// Native-test shim for networkHandler, whose drivers exist on the ESP parts only: a network that is
// up or down as the test says.
#include <stdint.h>
#include <string.h>
#include "common.hpp"

class NetworkHandler final {
public:
  static constexpr uint32_t connectTimeoutMs = 30000U;

  [[nodiscard]] uint16_t connect() const { return available ? 0U : 1U; }
  [[nodiscard]] bool isNetworkAvailable() const { return available; }
  [[nodiscard]] bool getMacAddress(uint8_t (&mac)[6]) const {
    static constexpr uint8_t address[6] = { 0xAAU, 0xBBU, 0xCCU, 0xDDU, 0xEEU, 0xFFU };
    memcpy(mac, address, sizeof(address));
    return hasMac;
  }

  bool available = true;
  bool hasMac = true;
};
