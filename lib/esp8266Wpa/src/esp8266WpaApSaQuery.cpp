#include "esp8266WpaApSaQuery.hpp"

#include <string.h>

#include <algorithm>
#include <iterator>

#include "esp8266WpaIe.hpp"

namespace Esp8266Wpa {

  namespace {

    constexpr size_t headerLength = 24U;
    constexpr uint8_t subtypeAssocRequest = 0x00U;
    constexpr uint8_t subtypeReassocRequest = 0x20U;
    constexpr uint8_t subtypeAuthentication = 0xb0U;
    constexpr uint16_t algorithmOpen = 0U;
    constexpr uint8_t authLength = 6U;              // algorithm, transaction, status
    constexpr uint8_t subtypeAction = 0xd0U;
    constexpr uint8_t categorySaQuery = 8U;
    constexpr uint8_t actionRequest = 0U;
    constexpr uint8_t actionResponse = 1U;
    constexpr uint32_t comebackTu = 1300U;          // past timeoutMs by more than a tick, in 1024 us units

  }  // namespace

  ApSaQuery::Query* ApSaQuery::find(const uint8_t peer[addressLength]) {
    Query* const query = std::find_if(std::begin(queries), std::end(queries), [peer](const Query& q) -> bool { return q.active && (memcmp(q.address, peer, addressLength) == 0); });
    return (query != std::end(queries)) ? query : nullptr;
  }

  bool ApSaQuery::running(const uint8_t peer[addressLength]) const {
    return std::any_of(std::begin(queries), std::end(queries), [peer](const Query& q) -> bool { return q.active && (memcmp(q.address, peer, addressLength) == 0); });
  }

  bool ApSaQuery::send(const Query& query, uint8_t action, const uint8_t id[2]) const {
    const uint8_t body[queryLength] = { categorySaQuery, action, id[0], id[1] };
    return callbacks.send(callbacks.context, query.address, body, sizeof(body));
  }

  void ApSaQuery::start(const uint8_t peer[addressLength], uint32_t nowMs) {
    Query* const query = std::find_if(std::begin(queries), std::end(queries), [](const Query& q) -> bool { return !q.active; });
    if(query == std::end(queries)) { return; }
    memcpy(query->address, peer, addressLength);
    callbacks.random(query->id, sizeof(query->id));
    query->startedMs = nowMs;
    query->sentMs = nowMs;
    query->active = true;
    (void)send(*query, actionRequest, query->id);
  }

  // A request is answered only over a protected association: the cipher has dropped an
  // unprotected one from such a station, and one from any other station gets no answer.
  void ApSaQuery::answer(const uint8_t* frame, size_t length, bool managementProtected) {
    if(length < headerLength + queryLength) { return; }
    const uint8_t* const body = frame + headerLength;
    if((body[1] == actionRequest) && managementProtected) {
      Query reply = {};
      memcpy(reply.address, frame + 10, addressLength);
      (void)send(reply, actionResponse, body + 2);
    } else if(body[1] == actionResponse) {
      Query* const query = find(frame + 10);
      if((query != nullptr) && (memcmp(query->id, body + 2, sizeof(query->id)) == 0)) { query->active = false; }
    }
  }

  ApSaQuery::Verdict ApSaQuery::receive(const uint8_t* frame, size_t length, bool managementProtected, uint32_t nowMs) {
    if(length < headerLength) { return Verdict::Pass; }
    const uint8_t subtype = frame[0];
    if((subtype == subtypeAction) && (length > headerLength) && (frame[headerLength] == categorySaQuery)) {
      answer(frame, length, managementProtected);
      return Verdict::Consumed;
    }
    if((subtype == subtypeAuthentication) && managementProtected) {
      const uint8_t* const body = frame + headerLength;
      const bool openRequest = (length >= headerLength + authLength) && (body[0] == algorithmOpen) && (body[1] == 0U) && (body[2] == 1U) && (body[3] == 0U);
      return openRequest ? Verdict::Authenticated : Verdict::Consumed;
    }
    if(((subtype == subtypeAssocRequest) || (subtype == subtypeReassocRequest)) && managementProtected) {
      if(find(frame + 10) == nullptr) { start(frame + 10, nowMs); }
      return Verdict::Comeback;
    }
    return Verdict::Pass;
  }

  bool ApSaQuery::tick(uint32_t nowMs) {
    bool any = false;
    for(Query& query : queries) {
      if(!query.active) { continue; }
      if(nowMs - query.startedMs >= timeoutMs) {
        query.active = false;
        if(callbacks.expired != nullptr) { callbacks.expired(callbacks.context, query.address); }
        continue;
      }
      if(nowMs - query.sentMs >= retryMs) {
        query.sentMs = nowMs;
        // Not sent: the radio is on another channel, where no answer arrives either.
        if(!send(query, actionRequest, query.id)) { query.startedMs = nowMs; }
      }
      any = true;
    }
    return any;
  }

  void ApSaQuery::forget(const uint8_t peer[addressLength]) {
    Query* const query = find(peer);
    if(query != nullptr) { query->active = false; }
  }

  void ApSaQuery::authResponse(uint8_t body[authResponseLength]) {
    const uint8_t response[authResponseLength] = { static_cast<uint8_t>(algorithmOpen), 0x00U, 0x02U, 0x00U, 0x00U, 0x00U };
    memcpy(body, response, authResponseLength);
  }

  void ApSaQuery::comebackResponse(uint8_t body[comebackLength]) {
    // clang-format off
    const uint8_t response[comebackLength] = {
      0x11U, 0x00U,                                 // capability: ESS, privacy
      static_cast<uint8_t>(statusRejectedTemporarily), 0x00U,
      0x00U, 0x00U,                                 // no AID
      Ie::elementTimeoutInterval, 5U, Ie::intervalComeback,
      static_cast<uint8_t>(comebackTu), static_cast<uint8_t>(comebackTu >> 8), 0x00U, 0x00U,
    };
    // clang-format on
    memcpy(body, response, comebackLength);
  }

}  // namespace Esp8266Wpa
