#pragma once

/// @brief What this library offers besides the SDK's espnow.h and simple_pair.h.
namespace Espnow {

  /// @brief Whether a peer that has a key is heard only under it. Off at the start, as in the SDK:
  /// a plain frame in such a peer's name, which anybody can send, then reaches the receive callback
  /// like an encrypted one. On, it is dropped, and so is what the peer sends to everybody, which
  /// ESP-NOW never encrypts. Both sides need the key then. Peers without a key are not affected.
  /// It may be called at any time, and lasts over esp_now_deinit(). A recorded encrypted frame
  /// sent again still passes.
  void requireProtection(bool required);

}  // namespace Espnow
