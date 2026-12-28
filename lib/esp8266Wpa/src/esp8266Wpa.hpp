#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp8266WpaPolicy.hpp"

/// @brief Station security for the ESP8266 NonOS SDK 2.2.x (NONOSDK22x_190703): WPA3-Personal
/// (SAE, hash-to-element and hunting-and-pecking), WPA2-Personal with CCMP (PSK and PSK-SHA256),
/// management frame protection, and a receive filter against plaintext injection, fragment and
/// A-MSDU attacks and CCMP replays. It defines every libwpa and libnet80211 function the rest of
/// the SDK calls, so the firmware links without either. Its net80211 sources hand it every frame
/// received, sent and allocated, and its ppTxPkt() stands in front of lib/esp8266Pp's transmission.
///
/// The SSID and password come from the station configuration as usual (WiFi.begin()). Nothing
/// here needs a call for the defaults; configure() changes the policy.
///
/// WEP and WPA (version 1) networks are never joined, an open one only without a password. With
/// ESP8266_WPA_NO_LEGACY defined the station joins WPA2 and WPA3 alone, open networks and TKIP
/// group keys are refused whatever the settings are, and the code for TKIP and WEP is not linked.

namespace Esp8266Wpa {

  struct Settings {
    Policy::Mode mode = Policy::Mode::Auto;
    Policy::Pmf pmf = Policy::Pmf::Optional;
    bool allowTkipGroup = false;                  ///< join WPA/WPA2 mixed APs (CCMP pairwise, TKIP group); no effect with ESP8266_WPA_NO_LEGACY
  };

  /// @brief Replaces the policy; it applies from the next connection attempt.
  void configure(const Settings& settings);

  /// @brief Called when the AP of the configured SSID disables WPA2 for it (Transition
  /// Disable, WPA3 9.3). Persist the state and restore it with setTransitionDisabled() at boot.
  using TransitionDisableHandler = void (*)(uint8_t bitmap);
  void onTransitionDisable(TransitionDisableHandler handler);

  /// @brief Sets whether WPA2 is off for the configured SSID. It is cleared when the
  /// configured SSID changes.
  void setTransitionDisabled(bool disabled);
  bool transitionDisabled();

  struct Status {
    uint8_t akm = 0U;                             ///< of the current association: 2, 6, 8, or 0
    bool pmf = false;
    bool h2e = false;
    bool completed = false;                       ///< the 4-way handshake finished
    uint16_t lastSaeStatus = 0U;                  ///< status of the last failed SAE exchange
    uint16_t lastDeauthReason = 0U;               ///< reason the stack last deauthenticated with
    uint32_t droppedUnprotected = 0U;             ///< plaintext data frames on a protected link
    uint32_t droppedReplays = 0U;                 ///< data frames with a stale packet number
    uint32_t droppedFragments = 0U;               ///< fragments and A-MSDUs
    uint32_t rejectedBss = 0U;                    ///< beacons of the configured SSID the policy refused
    uint32_t saeMs = 0U;                          ///< duration of the last SAE exchange
    uint16_t altStackPeak = 0U;                   ///< deepest use of the SAE stack, in bytes
  };

  Status status();

  struct SoftApSettings {
    bool psk = true;                              ///< WPA2-PSK
    bool sae = false;                             ///< WPA3-SAE (hash-to-element, PMF); with psk, transition mode
    uint16_t groupRekeyMinutes = 1440U;           ///< between group key replacements; 0: never
  };

  /// @brief Serves WPA2-PSK and WPA3-SAE, with CCMP, on a soft access point with a password
  /// (WiFi.softAP()). The hardware runs the access point's CCMP, except that beside a station
  /// interface what the access point sends is encrypted in software, which bounds its throughput
  /// to a few Mbit/s. Without this call the authenticator stays out of the image: an open access point
  /// works, and one with a password admits no station.
  void enableSoftApAuthenticator(const SoftApSettings& wanted = SoftApSettings());

#ifdef ESP8266_WPA_DEBUG
  /// @brief Bench aid: feeds the stack an unprotected deauthentication from the AP, which
  /// starts an SA Query on a PMF link.
  void debugStartSaQuery();

  /// @brief Bench aid: SAE uses hunting-and-pecking from the next scan on, even where the AP
  /// offers hash-to-element.
  void debugHuntingAndPecking(bool on);

  /// @brief Bench aid: starts a group rekey on the soft access point now. Links the soft
  /// access point's authenticator.
  void debugRekeyGroup();
#endif

} // namespace Esp8266Wpa
