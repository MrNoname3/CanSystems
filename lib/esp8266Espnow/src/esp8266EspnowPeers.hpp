#pragma once

#include <stdint.h>

/// @brief ESP-NOW's peers, roles, keys and frames: what the esp_now_* API does once it is running.
/// Functions that return an int give 0 or a value on success, one of the negative errors otherwise.
namespace Espnow::Peers {

  enum Error : int8_t {
    errorNoMemory = -2,
    errorArgument = -3,
    errorSend = -5,                               ///< also a callback that cannot be registered
    errorUnknownPeer = -6,
    errorFull = -7,
    errorExists = -8,
    errorNoKey = -9,
  };

  enum Role : uint8_t {
    roleIdle = 0U,
    roleController,
    roleSlave,
    roleCombo,
    roleCount,
  };

  constexpr uint8_t maxPeers = 20U;
  constexpr int32_t maxData = 250;

  using ReceiveCallback = void (*)(uint8_t* mac, uint8_t* data, uint8_t length);
  /// @brief `status` is 0 for an acknowledged frame, 1 otherwise.
  using SendCallback = void (*)(uint8_t* mac, uint8_t status);

  int32_t init();
  void deinit();

  int32_t setReceiveCallback(ReceiveCallback callback);
  void clearReceiveCallback();
  int32_t setSendCallback(SendCallback callback);
  void clearSendCallback();

  int32_t setSelfRole(uint8_t role);
  uint8_t selfRole();

  /// @param key 16 bytes, or null for a peer without encryption.
  int32_t add(const uint8_t* mac, uint8_t role, uint8_t channel, const uint8_t* key, uint8_t length);
  int32_t remove(const uint8_t* mac);
  bool exists(const uint8_t* mac);
  /// @brief The next peer's address, the first one's with `restart`; null after the last.
  uint8_t* fetch(bool restart);
  int32_t count(uint8_t* all, uint8_t* encrypted);

  int32_t setRole(const uint8_t* mac, uint8_t role);
  int32_t getRole(const uint8_t* mac);
  int32_t setChannel(const uint8_t* mac, uint8_t channel);
  int32_t getChannel(const uint8_t* mac);
  /// @param key 16 bytes, or null to take the peer's key away.
  int32_t setKey(const uint8_t* mac, const uint8_t* key, uint8_t length);
  /// @param length In: the room at `key`, at least 16. Out: the key's length.
  int32_t getKey(const uint8_t* mac, uint8_t* key, uint8_t* length);

  /// @brief Sets the key every peer's key is encrypted with before it is installed.
  int32_t setMasterKey(const uint8_t* key, uint8_t length);
  /// @brief One AES-128 block of `plain` under `key`, or under the master key when that is null.
  void encryptKey(const uint8_t* key, const uint8_t* plain, uint8_t* out);

  int32_t send(const uint8_t* mac, const uint8_t* data, int32_t length);

}  // namespace Espnow::Peers
