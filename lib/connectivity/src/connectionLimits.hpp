#pragma once

#include "networkHandler.hpp"                                       /// The time an interface gets to come up.
#include "wdtHandler.hpp"                                           /// The watchdog's time outside of connecting.
#include <PubSubClient.h>                                           /// The time a broker's answer gets.
#include "common.hpp"                                               /// Common definitions and functions.

/// @brief How long each step of connecting may take, and the watchdog's time around them.
/// @details A step that gets no answer ends by its own limit, which names what failed; the
/// watchdog, which is not fed meanwhile, is for a step that does not come back at all.
namespace ConnectionLimits {

  constexpr uint32_t clockSyncMs = Time::secToMs(15U);              // NTP.
#ifdef ESP8266
  constexpr uint32_t nameLookupMs = Time::secToMs(10U);             // The core's own limit.
  constexpr uint32_t tcpConnectMs = Time::secToMs(15U);             // The TLS client's own limit.
  constexpr uint32_t sendMs = Time::secToMs(5U);                    // The TLS client's own limit once connected.
#else
  constexpr uint32_t nameLookupMs = Time::secToMs(21U);             // lwIP's: 7 s for each of up to three name servers.
  constexpr uint32_t tcpConnectMs = Time::secToMs(15U);
  constexpr uint32_t sendMs = tcpConnectMs;                         // The TLS client has one limit for both.
#endif
  constexpr uint32_t tlsHandshakeMs = Time::secToMs(15U);           // The broker drops an unfinished handshake after as long.
  // The wait for an answer to begin and the wait for the rest of it, once for CONNECT and once for SUBSCRIBE.
  constexpr uint32_t brokerAnswersMs = 4U * Time::secToMs(MQTT_SOCKET_TIMEOUT);

  constexpr uint32_t connectWatchdogMs = Time::secToMs(90U);        // While connecting.
  constexpr uint32_t runWatchdogMs = WdtHandler::defaultTimeMs;     // Otherwise.

  static_assert((NetworkHandler::connectTimeoutMs + clockSyncMs) < connectWatchdogMs, "The watchdog bites before the network or the clock gives up!");
  // One stalled send is enough: it ends the attempt, or the announcing of the entities.
  static_assert((nameLookupMs + tcpConnectMs + tlsHandshakeMs + sendMs + brokerAnswersMs) < connectWatchdogMs, "The watchdog bites before the broker is given up!");
  static_assert(sendMs < runWatchdogMs, "The watchdog bites before a stalled send is given up!");

} // namespace ConnectionLimits
