#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Esp8266Wpa {

  /// @brief Fills a buffer from an HMAC-DRBG seeded afresh from the hardware generator.
  void randomBytes(uint8_t* out, size_t length);

}  // namespace Esp8266Wpa
