#pragma once

#include <stddef.h>
#include <stdint.h>

namespace Esp8266Net80211::Cnx {

  /// @brief Admits a station to the soft AP as the SDK's cnx_node_join does, the authenticator
  ///        checking `element`, the station's RSN or WPA element, rather than its node's copy.
  /// @param dbm the strength its request came with.
  void joinStation(uint8_t* vif, uint8_t* node, int32_t subtype, const uint8_t* element, size_t length, int32_t dbm);

} // namespace Esp8266Net80211::Cnx
