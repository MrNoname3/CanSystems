#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief The CCMP key of a vendor action peer: the 184-byte block the send and receive paths of
/// lib/esp8266Net80211 read, and its hardware key entry.
namespace Espnow::VendorKey {

  constexpr uint8_t keyLength = 16U;

  enum class Result : uint8_t {
    ok,
    noMemory,
    noEntry,                                      ///< every hardware entry is taken
  };

  /// @brief Allocates a block and an entry and installs the key. `block` stays null on an error.
  Result install(uint8_t*& block, uint8_t interface, const uint8_t* mac, const uint8_t key[keyLength]);

  /// @brief Puts another key into an installed block's entry. The packet numbers go on.
  void replace(uint8_t* block, uint8_t interface, const uint8_t* mac, const uint8_t key[keyLength]);

  /// @brief Wipes and frees the block, frees the entry and sets `block` to null; nothing for a null one.
  void remove(uint8_t*& block);

  /// @brief Overwrites key material with zeros, also where nothing reads it afterwards.
  void wipe(void* data, size_t length);

  /// @brief The installed key's keyLength bytes.
  const uint8_t* bytes(const uint8_t* block);

}  // namespace Espnow::VendorKey
