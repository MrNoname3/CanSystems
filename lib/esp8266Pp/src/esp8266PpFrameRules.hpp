#pragma once

#include <stdint.h>
#include <string.h>

/// @brief What pp reads of a received frame before net80211 gets it, on plain bytes.

namespace Esp8266Pp::FrameRules {

  /// @brief Whether a frame of received bytes, FCS included, reaches past its transmitter address,
  /// which a control frame may end with.
  inline bool holdsTransmitter(uint32_t received) { return received >= 16U + 4U; }

  /// @brief The 802.11 header's length: 30 with four addresses, 2 more for QoS data.
  inline uint32_t headerLengthOf(const uint8_t* frame) {
    uint32_t length = (frame[1] & 3U) == 3U ? 30U : 24U;
    if((frame[0] & 0x8cU) == 0x88U) { length += 2U; }
    return length;
  }

  /// @brief The body length of a frame of received bytes, FCS included; 0 for one too short to
  /// have a body.
  inline uint32_t bodyLengthOf(const uint8_t* frame, uint32_t received) {
    const uint32_t overhead = headerLengthOf(frame) + 4U;
    return received > overhead ? received - overhead : 0U;
  }

  /// @brief What power save needs of a beacon.
  struct Beacon {
    uint32_t interval;                             ///< in microseconds
    const uint8_t* tim;                            ///< the TIM element, nullptr without a whole one
  };

  /// @brief Reads a beacon's interval and TIM from its body.
  /// @return false for one that gives no timing: cut short, an element running past the end, or
  ///         an interval of 0.
  inline bool parseBeacon(const uint8_t* body, const uint8_t* end, Beacon& out) {
    constexpr uint8_t timElement = 5U;
    constexpr uint8_t timShortest = 4U;            // count, period, control and one bitmap byte
    out = {};
    if(end - body < 12) { return false; }
    uint16_t interval = 0U;
    memcpy(&interval, body + 8, sizeof(interval));
    if(interval == 0U) { return false; }
    out.interval = static_cast<uint32_t>(interval) << 10U;
    for(const uint8_t* element = body + 12; end - element >= 2; element += element[1] + 2) {
      if(end - element < element[1] + 2) { return false; }
      if(element[0] == timElement && element[1] >= timShortest) { out.tim = element; }
    }
    return true;
  }

}  // namespace Esp8266Pp::FrameRules
