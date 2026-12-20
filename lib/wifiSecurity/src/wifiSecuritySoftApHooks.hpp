#pragma once

#include <stddef.h>
#include <stdint.h>

namespace WifiSecurity::Esp8266 {

  /// @brief The soft access point's CCMP, which the frame path calls; see ApCipher.
  struct SoftApCipherHooks {
    bool (*receive)(uint8_t* frame, size_t length);
    bool (*admitsPlain)(const uint8_t* frame, size_t length);
    size_t (*transmit)(uint8_t* frame, size_t length);
  };

  /// @brief Set by enableSoftApAuthenticator(); until then the frame path leaves the access
  /// point's frames alone.
  void setSoftApCipherHooks(const SoftApCipherHooks* hooks);

}  // namespace WifiSecurity::Esp8266
