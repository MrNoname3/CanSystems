#include "esp8266Net80211Bytes.hpp"
#include "esp8266WpaSaeResponder.hpp"

#include <algorithm>
#include <iterator>
#include <new>
#include <string.h>

#include "esp8266WpaCrypto.hpp"

using Esp8266Net80211::le16;
using Esp8266Net80211::putLe16;

namespace Esp8266Wpa {

  namespace {

    constexpr uint16_t seqCommit = 1U;
    constexpr uint16_t seqConfirm = 2U;
    constexpr uint8_t elementExtension = 255U;
    constexpr uint8_t extTokenContainer = 93U;

    // The Anti-Clogging Token Container element among a commit's trailing elements, or nullptr.
    const uint8_t* findToken(const uint8_t* p, const uint8_t* end, size_t* length) {
      while(end - p >= 2) {
        const size_t elementLength = p[1];
        if(static_cast<size_t>(end - p) < 2U + elementLength) { return nullptr; }
        if((p[0] == elementExtension) && (elementLength >= 1U) && (p[2] == extTokenContainer)) {
          *length = elementLength - 1U;
          return p + 3;
        }
        p += 2U + elementLength;
      }
      return nullptr;
    }

  }  // namespace

  bool SaeResponder::begin(const uint8_t own[addressLength], const uint8_t passwordPt[Sae::pointLength]) {
    end();
    if((callbacks.send == nullptr) || (callbacks.random == nullptr)) { return false; }
    memcpy(ownAddress, own, addressLength);
    memcpy(pt, passwordPt, Sae::pointLength);
    callbacks.random(tokenKey, sizeof(tokenKey));
    serving = true;
    return true;
  }

  void SaeResponder::end() {
    for(Exchange*& exchange : exchanges) { drop(exchange); }
    Crypto::secureZero(accepted, sizeof(accepted));
    Crypto::secureZero(pt, sizeof(pt));
    Crypto::secureZero(tokenKey, sizeof(tokenKey));
    Crypto::secureZero(frame, sizeof(frame));
    commitCount = 0U;
    commitNext = 0U;
    serving = false;
  }

  void SaeResponder::drop(Exchange*& exchange) {
    if(exchange == nullptr) { return; }
    exchange->sae.clear();
    Crypto::secureZero(exchange, sizeof(*exchange));
    delete exchange;
    exchange = nullptr;
  }

  SaeResponder::Exchange** SaeResponder::findExchange(const uint8_t peer[addressLength]) {
    Exchange** const found = std::find_if(std::begin(exchanges), std::end(exchanges), [peer](const Exchange* exchange) -> bool {
      return (exchange != nullptr) && (memcmp(exchange->peer, peer, addressLength) == 0);
    });
    return (found != std::end(exchanges)) ? found : nullptr;
  }

  // A free place for an exchange, that of an accepted one when there is no other, or nullptr.
  SaeResponder::Exchange** SaeResponder::vacate() {
    Exchange** found = std::find(std::begin(exchanges), std::end(exchanges), nullptr);
    if(found == std::end(exchanges)) {
      found = std::find_if(std::begin(exchanges), std::end(exchanges), [](const Exchange* exchange) -> bool { return exchange->step == Step::Accepted; });
      if(found == std::end(exchanges)) { return nullptr; }
      drop(*found);
    }
    return found;
  }

  size_t SaeResponder::openExchanges() const {
    return static_cast<size_t>(std::count_if(std::begin(exchanges), std::end(exchanges), [](const Exchange* exchange) -> bool { return (exchange != nullptr) && (exchange->step != Step::Accepted); }));
  }

  bool SaeResponder::tokenValid(const uint8_t peer[addressLength], const uint8_t* elements, const uint8_t* last) const {
    uint8_t expected[tokenLength];
    makeToken(peer, expected);
    size_t tokenSize = 0U;
    const uint8_t* const token = findToken(elements, last, &tokenSize);
    const bool valid = (token != nullptr) && (tokenSize == tokenLength) && Crypto::constantTimeEqual(token, expected, tokenLength);
    Crypto::secureZero(expected, sizeof(expected));
    return valid;
  }

  // The same commit again: ours went missing, so both frames go out once more.
  SaeResponder::Outcome SaeResponder::repeatCommit(Exchange*& exchange, uint32_t nowMs) {
    if(exchange->step != Step::Done) { return Outcome::Ignored; }   // its answer is still being computed
    if(exchange->sync >= maxSync) {
      drop(exchange);
      return Outcome::Ignored;
    }
    exchange->sync++;
    return sendCommitAndConfirm(*exchange, nowMs) ? Outcome::Sent : Outcome::Ignored;
  }

  void SaeResponder::makeToken(const uint8_t peer[addressLength], uint8_t token[tokenLength]) const {
    const Crypto::Chunk chunk = { peer, addressLength };
    Crypto::hmacSha256(tokenKey, sizeof(tokenKey), &chunk, 1U, token);
  }

  bool SaeResponder::rateAllows(uint32_t nowMs) const {
    if(commitCount < maxCommitsPerSecond) { return true; }
    return static_cast<uint32_t>(nowMs - commitTimes[commitNext]) >= 1000U;   // the oldest of the window
  }

  SaeResponder::Outcome SaeResponder::receive(const uint8_t peer[addressLength], const uint8_t* body, size_t length, uint32_t nowMs) {
    if(!serving || (length < 6U) || (le16(body) != algorithmSae) || ((peer[0] & 0x01U) != 0U)) { return Outcome::Ignored; }
    const uint16_t seq = le16(body + 2);
    const uint16_t status = le16(body + 4);
    if(seq == seqCommit) { return handleCommit(peer, status, body + 6, length - 6U, nowMs); }
    if(seq == seqConfirm) { return handleConfirm(peer, status, body + 6, length - 6U, nowMs); }
    return Outcome::Ignored;
  }

  SaeResponder::Outcome SaeResponder::handleCommit(const uint8_t peer[addressLength], uint16_t status, const uint8_t* data, size_t length, uint32_t nowMs) {
    // Hash-to-element only: a hunting-and-pecking commit is not answered.
    if((status != statusHashToElement) || (length < 2U)) { return Outcome::Ignored; }
    if(le16(data) != Sae::group19) { return sendStatus(peer, statusUnsupportedGroup, nullptr) ? Outcome::Sent : Outcome::Ignored; }
    if(length < 2U + Sae::scalarLength + Sae::elementLength) { return Outcome::Ignored; }
    const uint8_t* const scalar = data + 2;
    const uint8_t* const element = scalar + Sae::scalarLength;
    const uint8_t* const elements = element + Sae::elementLength;
    const uint8_t* const last = data + length;

    Exchange** const existing = findExchange(peer);
    if(existing != nullptr) {
      if(memcmp((*existing)->peerScalar, scalar, Sae::scalarLength) == 0) { return repeatCommit(*existing, nowMs); }
      drop(*existing);
    }

    if((openExchanges() >= antiCloggingThreshold) && !tokenValid(peer, elements, last)) {
      uint8_t token[tokenLength];
      makeToken(peer, token);
      const bool sent = sendStatus(peer, statusAntiClogging, token);
      Crypto::secureZero(token, sizeof(token));
      return sent ? Outcome::Sent : Outcome::Ignored;
    }
    if(!rateAllows(nowMs)) { return Outcome::Ignored; }

    Exchange** const slot = vacate();
    const uint8_t* salt = nullptr;
    size_t saltLength = 0U;
    if((slot == nullptr) || !Sae::findRejectedGroups(elements, last, &salt, &saltLength) || (saltLength > maxRejectedGroupsLength)) { return Outcome::Ignored; }
    *slot = new(std::nothrow) Exchange();
    if(*slot == nullptr) { return Outcome::Ignored; }
    Exchange& exchange = **slot;
    memcpy(exchange.peer, peer, addressLength);
    memcpy(exchange.peerScalar, scalar, Sae::scalarLength);
    memcpy(exchange.peerElement, element, Sae::elementLength);
    exchange.hasRejectedGroups = salt != nullptr;
    exchange.rejectedGroupsLength = saltLength;
    if(salt != nullptr) { memcpy(exchange.rejectedGroups, salt, saltLength); }

    commitTimes[commitNext] = nowMs;
    commitNext = static_cast<uint8_t>((commitNext + 1U) % maxCommitsPerSecond);
    if(commitCount < maxCommitsPerSecond) { commitCount++; }
    return Outcome::Queued;
  }

  bool SaeResponder::work(uint32_t nowMs) {
    for(Exchange*& exchange : exchanges) {
      if((exchange == nullptr) || (exchange->step >= Step::Done)) { continue; }
      // A reflected commit, a bad scalar or an element off the curve is silently discarded (12.4.5).
      if(!advance(*exchange, nowMs)) { drop(exchange); }
      break;
    }
    return std::any_of(std::begin(exchanges), std::end(exchanges), [](const Exchange* exchange) -> bool { return (exchange != nullptr) && (exchange->step < Step::Done); });
  }

  bool SaeResponder::advance(Exchange& exchange, uint32_t nowMs) {
    switch(exchange.step) {
      case Step::Pwe:
        exchange.step = Step::Commit;
        return Sae::derivePweFromPt(pt, ownAddress, exchange.peer, exchange.pwe);
      case Step::Commit:
        exchange.step = Step::Partial;
        return exchange.sae.makeCommit(exchange.pwe, callbacks.random);
      case Step::Partial:
        exchange.step = Step::Key;
        return exchange.sae.startPeerCommit(exchange.peerScalar, exchange.peerElement, exchange.pwe);
      case Step::Key: {
        exchange.step = Step::Done;
        const uint8_t* const salt = exchange.hasRejectedGroups ? exchange.rejectedGroups : nullptr;
        const bool keyed = exchange.sae.finishPeerCommit(exchange.pwe, salt, exchange.rejectedGroupsLength);
        Crypto::secureZero(exchange.pwe, sizeof(exchange.pwe));
        return keyed && sendCommitAndConfirm(exchange, nowMs);
      }
      case Step::Done:
      case Step::Accepted:
        break;
    }
    return true;
  }

  SaeResponder::Outcome SaeResponder::handleConfirm(const uint8_t peer[addressLength], uint16_t status, const uint8_t* data, size_t length, uint32_t nowMs) {
    Exchange** const exchange = findExchange(peer);
    if((exchange == nullptr) || ((*exchange)->step < Step::Done) || (status != statusSuccess) || (length < 2U + Sae::keyLength)) { return Outcome::Ignored; }
    // A confirm that does not verify could come from anyone: it is dropped, not acted on.
    const uint16_t peerSendConfirm = le16(data);
    if(!(*exchange)->sae.checkConfirm(peerSendConfirm, data + 2)) { return Outcome::Ignored; }
    if((*exchange)->step == Step::Accepted) { return repeatConfirm(**exchange, peerSendConfirm, nowMs); }
    accept(**exchange);
    (*exchange)->step = Step::Accepted;
    (*exchange)->peerSendConfirm = peerSendConfirm;
    (*exchange)->sync = 0U;
    (*exchange)->lastSentMs = nowMs;
    return Outcome::Accepted;
  }

  // A verified confirm in the accepted state: the own one went missing, so it goes out once more.
  // One not newer than the last is a replay, and one with the accepted state's counter an answer.
  SaeResponder::Outcome SaeResponder::repeatConfirm(Exchange& exchange, uint16_t peerSendConfirm, uint32_t nowMs) {
    if((peerSendConfirm <= exchange.peerSendConfirm) || (peerSendConfirm == acceptedSendConfirm) || (exchange.sync >= maxSync)) { return Outcome::Ignored; }
    exchange.peerSendConfirm = peerSendConfirm;
    exchange.sync++;
    exchange.sendConfirm = acceptedSendConfirm - 1U;   // sendConfirm() counts it up
    return sendConfirm(exchange, nowMs) ? Outcome::Sent : Outcome::Ignored;
  }

  void SaeResponder::accept(const Exchange& exchange) {
    Accepted* slot = nullptr;
    for(Accepted& candidate : accepted) {
      if(candidate.valid && (memcmp(candidate.peer, exchange.peer, addressLength) == 0)) { slot = &candidate; }
    }
    for(Accepted& candidate : accepted) {
      if((slot == nullptr) && !candidate.valid) { slot = &candidate; }
    }
    if(slot == nullptr) {                         // full: the oldest goes
      slot = &accepted[0];
      for(Accepted& candidate : accepted) {
        if(candidate.serial < slot->serial) { slot = &candidate; }
      }
    }
    memcpy(slot->peer, exchange.peer, addressLength);
    memcpy(slot->pmk, exchange.sae.pmk(), Sae::keyLength);
    memcpy(slot->pmkid, exchange.sae.pmkid(), Sae::pmkidLength);
    slot->serial = ++acceptedSerial;
    slot->valid = true;
  }

  bool SaeResponder::pmkFor(const uint8_t peer[addressLength], const uint8_t** pmk, const uint8_t** pmkid) const {
    const Accepted* const found = std::find_if(std::begin(accepted), std::end(accepted), [peer](const Accepted& candidate) -> bool {
      return candidate.valid && (memcmp(candidate.peer, peer, addressLength) == 0);
    });
    if(found == std::end(accepted)) { return false; }
    *pmk = found->pmk;
    *pmkid = found->pmkid;
    return true;
  }

  void SaeResponder::forget(const uint8_t peer[addressLength]) {
    Exchange** const exchange = findExchange(peer);
    if(exchange != nullptr) { drop(*exchange); }
    for(Accepted& candidate : accepted) {
      if(candidate.valid && (memcmp(candidate.peer, peer, addressLength) == 0)) { Crypto::secureZero(&candidate, sizeof(candidate)); }
    }
  }

  bool SaeResponder::tick(uint32_t nowMs) {
    for(Exchange*& exchange : exchanges) {
      if((exchange == nullptr) || (exchange->step < Step::Done)) { continue; }
      const uint32_t since = nowMs - exchange->lastSentMs;
      if(exchange->step == Step::Accepted) {
        if(since >= acceptedHoldMs) { drop(exchange); }
        continue;
      }
      if(since < retransmitMs) { continue; }
      if(exchange->sync >= maxSync) {
        drop(exchange);
        continue;
      }
      exchange->sync++;
      if(!sendConfirm(*exchange, nowMs)) { drop(exchange); }
    }
    return std::any_of(std::begin(exchanges), std::end(exchanges), [](const Exchange* exchange) -> bool { return exchange != nullptr; });
  }

  bool SaeResponder::sendCommitAndConfirm(Exchange& exchange, uint32_t nowMs) {
    putLe16(frame, algorithmSae);
    putLe16(frame + 2, seqCommit);
    putLe16(frame + 4, statusHashToElement);
    putLe16(frame + 6, Sae::group19);
    memcpy(frame + 8, exchange.sae.ownScalar(), Sae::scalarLength);
    memcpy(frame + 8 + Sae::scalarLength, exchange.sae.ownElement(), Sae::elementLength);
    if(!callbacks.send(callbacks.context, exchange.peer, frame, maxBodyLength)) { return false; }
    return sendConfirm(exchange, nowMs);
  }

  bool SaeResponder::sendConfirm(Exchange& exchange, uint32_t nowMs) {
    exchange.sendConfirm++;
    putLe16(frame, algorithmSae);
    putLe16(frame + 2, seqConfirm);
    putLe16(frame + 4, statusSuccess);
    putLe16(frame + 6, exchange.sendConfirm);
    exchange.sae.makeConfirm(exchange.sendConfirm, frame + 8);
    exchange.lastSentMs = nowMs;
    return callbacks.send(callbacks.context, exchange.peer, frame, 8U + Sae::keyLength);
  }

  // A rejection or token request: the status, group 19 and, for a token, its container.
  bool SaeResponder::sendStatus(const uint8_t peer[addressLength], uint16_t status, const uint8_t* token) {
    putLe16(frame, algorithmSae);
    putLe16(frame + 2, seqCommit);
    putLe16(frame + 4, status);
    putLe16(frame + 6, Sae::group19);
    size_t length = 8U;
    if(token != nullptr) {
      frame[length++] = elementExtension;
      frame[length++] = static_cast<uint8_t>(1U + tokenLength);
      frame[length++] = extTokenContainer;
      memcpy(frame + length, token, tokenLength);
      length += tokenLength;
    }
    return callbacks.send(callbacks.context, peer, frame, length);
  }

}  // namespace Esp8266Wpa
