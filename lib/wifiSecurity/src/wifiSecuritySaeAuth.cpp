#include "wifiSecuritySaeAuth.hpp"

#include <string.h>

#include "wifiSecurityCrypto.hpp"

namespace WifiSecurity {

  namespace {

    constexpr uint16_t seqCommit = 1U;
    constexpr uint16_t seqConfirm = 2U;
    constexpr uint8_t elementExtension = 255U;
    constexpr uint8_t extRejectedGroups = 92U;
    constexpr uint8_t extTokenContainer = 93U;
    constexpr uint16_t statusUnspecified = 1U;

    uint16_t le16(const uint8_t* p) {
      return static_cast<uint16_t>(p[0] | (static_cast<uint32_t>(p[1]) << 8U));
    }

    void putLe16(uint8_t* p, uint16_t value) {
      p[0] = static_cast<uint8_t>(value & 0xffU);
      p[1] = static_cast<uint8_t>(value >> 8);
    }

    // Finds the Rejected Groups element among the elements after the commit's own fields.
    // @return false for a malformed element list, or for a list that names group 19: that one
    //   is the station's own offer, so it could only be a downgrade (hostap).
    bool findRejectedGroups(const uint8_t* p, const uint8_t* end, const uint8_t** salt, size_t* saltLength) {
      while(end - p >= 2) {
        const size_t elementLength = p[1];
        if(static_cast<size_t>(end - p) < 2U + elementLength) { return false; }
        if((p[0] == elementExtension) && (elementLength >= 1U) && (p[2] == extRejectedGroups)) {
          const size_t listLength = elementLength - 1U;
          if((listLength == 0U) || ((listLength % 2U) != 0U)) { return false; }
          for(size_t i = 0U; i < listLength; i += 2U) {
            if(le16(p + 3 + i) == Sae::group19) { return false; }
          }
          *salt = p + 3;
          *saltLength = listLength;
        }
        p += 2U + elementLength;
      }
      return true;
    }

  }  // namespace

  SaeAuth::Outcome SaeAuth::start(const uint8_t pwe[Sae::pointLength], bool hashToElement) {
    reset();
    if((callbacks.send == nullptr) || (callbacks.random == nullptr)) { return fail(statusUnspecified); }
    if(!exchange.makeCommit(pwe, callbacks.random)) { return fail(statusUnspecified); }
    h2e = hashToElement;
    state = State::Committed;
    return sendCommit() ? Outcome::Sent : fail(statusUnspecified);
  }

  void SaeAuth::reset() {
    exchange.clear();
    Crypto::secureZero(frame, sizeof(frame));
    Crypto::secureZero(token, sizeof(token));
    tokenLength = 0U;
    state = State::Nothing;
    h2e = false;
    sync = 0U;
    sendConfirmCounter = 0U;
    failure = 0U;
  }

  // Commit body: group, then for hunting-and-pecking the token, scalar and element; with
  // hash-to-element the token follows in an Anti-Clogging Token Container element (12.4.7).
  bool SaeAuth::sendCommit() {
    uint8_t* p = frame;
    putLe16(p, algorithmSae);
    putLe16(p + 2, seqCommit);
    putLe16(p + 4, h2e ? statusHashToElement : statusSuccess);
    putLe16(p + 6, Sae::group19);
    p += 8;
    if(!h2e && (tokenLength > 0U)) {
      memcpy(p, token, tokenLength);
      p += tokenLength;
    }
    memcpy(p, exchange.ownScalar(), Sae::scalarLength);
    p += Sae::scalarLength;
    memcpy(p, exchange.ownElement(), Sae::elementLength);
    p += Sae::elementLength;
    if(h2e && (tokenLength > 0U)) {
      *p++ = elementExtension;
      *p++ = static_cast<uint8_t>(1U + tokenLength);
      *p++ = extTokenContainer;
      memcpy(p, token, tokenLength);
      p += tokenLength;
    }
    return callbacks.send(callbacks.context, frame, static_cast<size_t>(p - frame));
  }

  bool SaeAuth::sendConfirm() {
    sendConfirmCounter++;
    putLe16(frame, algorithmSae);
    putLe16(frame + 2, seqConfirm);
    putLe16(frame + 4, statusSuccess);
    putLe16(frame + 6, sendConfirmCounter);
    exchange.makeConfirm(sendConfirmCounter, frame + 8);
    return callbacks.send(callbacks.context, frame, 8U + Sae::keyLength);
  }

  SaeAuth::Outcome SaeAuth::fail(uint16_t status) {
    exchange.clear();
    Crypto::secureZero(token, sizeof(token));
    tokenLength = 0U;
    state = State::Nothing;
    failure = status;
    return Outcome::Failed;
  }

  SaeAuth::Outcome SaeAuth::receive(const uint8_t* body, size_t length) {
    if(!isActive() || (length < 6U) || (le16(body) != algorithmSae)) { return Outcome::Ignored; }
    const uint16_t seq = le16(body + 2);
    const uint16_t status = le16(body + 4);
    if(seq == seqCommit) { return handleCommit(status, body + 6, length - 6U); }
    if(seq == seqConfirm) { return handleConfirm(status, body + 6, length - 6U); }
    return Outcome::Ignored;
  }

  SaeAuth::Outcome SaeAuth::handleCommit(uint16_t status, const uint8_t* data, size_t length) {
    // A commit is only expected in Committed; a repeated one in Confirmed is answered by the
    // retransmission timer (hostap sme_sae_auth).
    if(state != State::Committed) { return Outcome::Ignored; }

    if(status == statusAntiClogging) { return handleAntiClogging(data, length); }
    if((status != statusSuccess) && (status != statusHashToElement)) { return fail(status); }
    // The AP must use the password element derivation the station chose.
    if((status == statusHashToElement) != h2e) { return fail(statusUnspecified); }
    if((length < 2U + Sae::scalarLength + Sae::elementLength) || (le16(data) != Sae::group19)) { return fail(statusUnspecified); }
    const uint8_t* const scalar = data + 2;
    const uint8_t* const element = scalar + Sae::scalarLength;

    // With hash-to-element, a Rejected Groups element salts the keyseed.
    const uint8_t* salt = nullptr;
    size_t saltLength = 0U;
    if(h2e && !findRejectedGroups(element + Sae::elementLength, data + length, &salt, &saltLength)) { return fail(statusUnspecified); }
    // A reflected commit, a bad scalar or an element off the curve is silently discarded
    // (12.4.5, processing a peer's commit); the retransmission timer then runs on.
    if(!exchange.processPeerCommit(scalar, element, salt, saltLength)) { return Outcome::Ignored; }
    Crypto::secureZero(token, sizeof(token));
    tokenLength = 0U;
    state = State::Confirmed;
    sync = 0U;
    return sendConfirm() ? Outcome::Sent : fail(statusUnspecified);
  }

  SaeAuth::Outcome SaeAuth::handleAntiClogging(const uint8_t* data, size_t length) {
    if((length < 2U) || (le16(data) != Sae::group19)) { return fail(statusUnspecified); }
    const uint8_t* tokenStart = data + 2;
    size_t tokenSize = length - 2U;
    if(h2e) {
      if((tokenSize < 3U) || (tokenStart[0] != elementExtension) || (tokenStart[1] == 0U) || (tokenStart[1] > tokenSize - 2U) || (tokenStart[2] != extTokenContainer)) {
        return fail(statusUnspecified);
      }
      tokenSize = static_cast<size_t>(tokenStart[1]) - 1U;
      tokenStart += 3;
    }
    if((tokenSize == 0U) || (tokenSize > maxTokenLength)) { return fail(statusUnspecified); }
    if(sync >= maxSync) { return fail(statusAntiClogging); }
    sync++;
    memcpy(token, tokenStart, tokenSize);
    tokenLength = tokenSize;
    return sendCommit() ? Outcome::Sent : fail(statusUnspecified);
  }

  SaeAuth::Outcome SaeAuth::handleConfirm(uint16_t status, const uint8_t* data, size_t length) {
    if(state != State::Confirmed) { return Outcome::Ignored; }
    if(status != statusSuccess) { return fail(status); }
    if(length < 2U + Sae::keyLength) { return Outcome::Ignored; }
    // A confirm that does not verify could come from anyone: it is dropped, not acted on.
    if(!exchange.checkConfirm(le16(data), data + 2)) { return Outcome::Ignored; }
    state = State::Accepted;
    return Outcome::Accepted;
  }

  SaeAuth::Outcome SaeAuth::timeout() {
    if(!isActive()) { return Outcome::Ignored; }
    if(sync >= maxSync) { return fail(statusUnspecified); }
    sync++;
    const bool sent = (state == State::Committed) ? sendCommit() : sendConfirm();
    return sent ? Outcome::Sent : fail(statusUnspecified);
  }

}  // namespace WifiSecurity
