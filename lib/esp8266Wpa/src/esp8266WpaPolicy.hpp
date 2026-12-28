#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp8266WpaIe.hpp"

/// @brief Which BSS a station joins and how: the AKM, the ciphers and management frame
/// protection, from the AP's RSN element and RSNXE and the station's settings.

namespace Esp8266Wpa::Policy {

  enum class Mode : uint8_t {
    Auto,                                         ///< SAE where offered, else WPA2-PSK
    Wpa3Only,                                     ///< SAE only
  };

  enum class Pmf : uint8_t {
    Optional,                                     ///< used whenever the AP offers it
    Required,                                     ///< APs without it are not joined
  };

  struct Settings {
    Mode mode = Mode::Auto;
    Pmf pmf = Pmf::Optional;
    bool allowTkipGroup = false;                  ///< join WPA/WPA2 mixed APs (CCMP pairwise, TKIP group); no effect with ESP8266_WPA_NO_LEGACY
    bool transitionDisabled = false;              ///< the AP turned off WPA2 for this SSID (WPA3 13)
    bool havePassword = true;
    bool pskOnly = false;                         ///< the password is a 64-digit PSK, which SAE cannot use
  };

  enum class Verdict : uint8_t {
    Reject,                                       ///< not joined
    Open,                                         ///< open network, joined as it is
    Rsn,                                          ///< joined with `akm` and the fields below
  };

  struct Decision {
    Verdict verdict = Verdict::Reject;
    uint8_t akm = 0U;
    uint8_t groupCipher = 0U;
    bool pmf = false;                             ///< management frame protection in use
    bool h2e = false;                             ///< SAE with hash-to-element
    uint16_t ownCapabilities = 0U;                ///< RSN capabilities the station sends
  };

  /// @brief Decides for one BSS.
  /// @param rsn The AP's RSN element (header included), or nullptr.
  /// @param rsnx The AP's RSNXE (header included), or nullptr.
  /// @param privacy The Privacy bit of the AP's capability information.
  Decision decide(const Settings& settings, const uint8_t* rsn, size_t rsnLength, const uint8_t* rsnx, size_t rsnxLength, bool privacy);

} // namespace Esp8266Wpa::Policy
