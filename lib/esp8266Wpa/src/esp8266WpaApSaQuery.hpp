#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief The access point's SA Query procedure (IEEE 802.11-2020 11.13) for stations with
/// management frame protection. It answers a station's SA Query request, and keeps an
/// unprotected (re)association request from tearing down a protected association: the request is
/// refused for now (status 30, with a comeback time) while the access point queries the station.
/// A station that answers keeps its association; one that stays silent until the query times out
/// is reported expired, so that its next attempt starts afresh. An Authentication frame does not
/// touch a protected association either: an open-system request is answered and the association
/// kept, any other is dropped. It works on management frames
/// (header and body, no FCS) that have passed the cipher, decrypted.
namespace Esp8266Wpa {

  class ApSaQuery final {
  public:
    static constexpr size_t addressLength = 6U;
    static constexpr size_t maxQueries = 8U;        ///< the SDK's station limit
    static constexpr uint32_t retryMs = 201U;       ///< dot11AssociationSAQueryRetryTimeout
    static constexpr uint32_t timeoutMs = 1000U;    ///< dot11AssociationSAQueryMaximumTimeout
    static constexpr uint16_t statusRejectedTemporarily = 30U;
    static constexpr size_t comebackLength = 13U;   ///< comebackResponse()'s body
    static constexpr size_t queryLength = 4U;       ///< an SA Query action body
    static constexpr size_t authResponseLength = 6U;   ///< authResponse()'s body

    struct Callbacks {
      void* context = nullptr;
      /// Sends a protected action frame with this body to the station.
      /// @return False when it cannot go out now, as away from the soft AP's channel.
      bool (*send)(void* context, const uint8_t peer[addressLength], const uint8_t* body, size_t length) = nullptr;
      void (*random)(uint8_t* out, size_t length) = nullptr;
      /// The station did not answer the access point's query in time.
      void (*expired)(void* context, const uint8_t peer[addressLength]) = nullptr;
    };

    enum class Verdict : uint8_t {
      Pass,                                         ///< for the SDK
      Consumed,                                     ///< handled here
      Comeback,                                     ///< refuse with comebackResponse()
      Authenticated,                                ///< answer with authResponse()
    };

    explicit ApSaQuery(const Callbacks& callbacks) :
      callbacks(callbacks) {}

    /// @brief Takes a management frame from a station.
    /// @param managementProtected whether the station holds a key with management frame protection.
    Verdict receive(const uint8_t* frame, size_t length, bool managementProtected, uint32_t nowMs);

    /// @brief Retransmits queries and expires the unanswered ones. @return whether any runs on.
    bool tick(uint32_t nowMs);

    /// @brief Drops the query to a station that has left.
    void forget(const uint8_t peer[addressLength]);

    [[nodiscard]] bool running(const uint8_t peer[addressLength]) const;

    /// @brief The body of the (re)association response that refuses a request for now:
    /// capability, status 30, AID, and a Timeout Interval element with the comeback time.
    static void comebackResponse(uint8_t body[comebackLength]);

    /// @brief The body of the successful open-system Authentication response.
    static void authResponse(uint8_t body[authResponseLength]);

  private:
    struct Query {
      uint8_t address[addressLength];
      uint8_t id[2];
      uint32_t startedMs;
      uint32_t sentMs;
      bool active;
    };

    Query* find(const uint8_t peer[addressLength]);
    void start(const uint8_t peer[addressLength], uint32_t nowMs);
    [[nodiscard]] bool send(const Query& query, uint8_t action, const uint8_t id[2]) const;
    void answer(const uint8_t* frame, size_t length, bool managementProtected);

    Callbacks callbacks;
    Query queries[maxQueries] = {};
  };

}  // namespace Esp8266Wpa
