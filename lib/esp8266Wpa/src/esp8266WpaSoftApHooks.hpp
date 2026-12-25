#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Esp8266Wpa {

  /// @brief The soft access point's CCMP, which the frame path calls; see ApCipher.
  struct SoftApCipherHooks {
    /// A protected management frame from a station: decrypted in place, or false to drop it.
    bool (*receive)(uint8_t* frame, size_t length);
    /// A data frame from a station that the hardware decrypted: false to drop it.
    bool (*accept)(const uint8_t* frame, size_t length);
    bool (*admitsPlain)(const uint8_t* frame, size_t length);
    size_t (*transmit)(uint8_t* frame, size_t length);
    /// An SAE Authentication frame (header and body, no FCS). Returns false to drop it; true
    /// once it has been rewritten, in place and with `length` updated, into the open-system
    /// request that moves the SDK on to association.
    bool (*authenticate)(uint8_t* frame, size_t& length);
    /// A management frame on its way out, which the buffer has room for up to `capacity`:
    /// protected in place if it must be. Returns its new length, or 0 when it must not leave.
    size_t (*protectManagement)(uint8_t* frame, size_t length, size_t capacity);
    /// A station's management frame that passed the cipher, decrypted, other than an SAE
    /// Authentication frame. Returns false when it has been dealt with and the SDK must not see it.
    bool (*management)(const uint8_t* frame, size_t length);
  };

  /// @brief Sends a management frame of this subtype and body from the access point to `peer`.
  bool sendAccessPointManagement(const uint8_t peer[6], uint8_t subtype, const uint8_t* body, size_t length);

  /// @brief Runs `fn` on the stack the SAE computations need. @return false without one.
  bool runOnSaeStack(void (*fn)(void*), void* arg);

  /// @brief Set by enableSoftApAuthenticator(); until then the frame path leaves the access
  /// point's frames alone.
  void setSoftApCipherHooks(const SoftApCipherHooks* hooks);

  /// @brief Gives the hardware a CCMP key of the access point's. Its management frames stay
  /// with ApCipher.
  void installAccessPointKey(uint32_t keyIndex, const uint8_t address[6], uint32_t hardwareIndex, const uint8_t key[16]);

}  // namespace Esp8266Wpa
