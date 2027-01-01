#include "esp8266Net80211Bytes.hpp"
#include "esp8266WpaPmf.hpp"

#include <string.h>

#include "esp8266WpaCrypto.hpp"

using Esp8266Net80211::isGroup;

namespace Esp8266Wpa {

  namespace {

    constexpr uint8_t subtypeDisassoc = 0xa0U;
    constexpr uint8_t subtypeDeauth = 0xc0U;
    constexpr uint8_t subtypeAction = 0xd0U;
    constexpr uint32_t fcProtected = 0x40U;
    constexpr uint8_t categorySaQuery = 8U;
    constexpr uint8_t saQueryRequest = 0U;
    constexpr uint8_t saQueryResponse = 1U;
    constexpr uint16_t reasonClass2 = 6U;
    constexpr uint16_t reasonClass3 = 7U;

    // Whether `when` has come, for a time not further off than half the counter's range.
    bool reached(uint32_t now, uint32_t when) {
      return static_cast<int32_t>(now - when) >= 0;
    }

  }  // namespace

  void Pmf::begin(const uint8_t ownAddress[6], const uint8_t apAddress[6], const uint8_t key[16]) {
    reset();
    memcpy(own, ownAddress, sizeof(own));
    memcpy(ap, apAddress, sizeof(ap));
    memcpy(tk, key, sizeof(tk));
    active = true;
  }

  void Pmf::rekeyPairwise(const uint8_t key[16]) {
    if(!active) { return; }
    memcpy(tk, key, sizeof(tk));
    txPn = 0U;
    rxPn = 0U;
    rxPnSet = false;
  }

  bool Pmf::setIgtk(uint16_t keyId, const uint8_t start[6], const uint8_t key[16]) {
    if((keyId != 4U) && (keyId != 5U)) { return false; }
    const size_t slot = keyId - 4U;
    memcpy(igtk[slot], key, 16U);
    uint64_t value = 0U;
    for(size_t i = 0U; i < 6U; i++) {
      value |= static_cast<uint64_t>(start[i]) << (8U * i);
    }
    ipn[slot] = value;
    igtkSet[slot] = true;
    return true;
  }

  void Pmf::reset() {
    Crypto::secureZero(tk, sizeof(tk));
    Crypto::secureZero(igtk, sizeof(igtk));
    active = false;
    txPn = 0U;
    rxPn = 0U;
    rxPnSet = false;
    ipn[0] = 0U;
    ipn[1] = 0U;
    igtkSet[0] = false;
    igtkSet[1] = false;
    saQueryCount = 0U;
    triggered = false;
  }

  // Robust management frames (Table 9-51): deauthentication, disassociation, and action frames
  // outside the categories Linux mac80211 treats as unprotected.
  bool Pmf::isRobust(const uint8_t* frame, size_t length) {
    if(length < headerLength) { return false; }
    const uint8_t subtype = static_cast<uint8_t>(frame[0] & 0xfcU);
    if((subtype == subtypeDeauth) || (subtype == subtypeDisassoc)) { return true; }
    if(subtype != subtypeAction) { return false; }
    if((frame[1] & fcProtected) != 0U) { return true; }
    if(length < headerLength + 1U) { return false; }
    switch(frame[headerLength]) {
      case 4U:                                      // Public
      case 7U:                                      // HT
      case 11U:                                     // Unprotected WNM
      case 15U:                                     // Self-protected
      case 20U:                                     // Unprotected DMG
      case 21U:                                     // VHT
      case 22U:                                     // Unprotected S1G
      case 127U:                                    // Vendor-specific
        return false;
      default:
        return true;
    }
  }

  bool Pmf::isPeerProtected(const uint8_t* frame, size_t length) {
    if((length < headerLength + overhead) || (frame[0] != subtypeAction) || ((frame[1] & fcProtected) == 0U)) { return false; }
    constexpr uint8_t extIv = 0x20U;
    constexpr uint8_t peerKeyId = 3U;
    const uint8_t flags = frame[headerLength + 3U];
    return ((flags & extIv) != 0U) && ((flags >> 6) == peerKeyId);
  }

  Pmf::Rx Pmf::receive(uint8_t* frame, size_t& length, uint32_t nowMs) {
    if((length < headerLength) || ((frame[0] & 0x0cU) != 0U)) { return Rx::Pass; }
    // Without a key a protected frame cannot be checked: it belongs to an association that is gone.
    if(!active) { return (((frame[1] & fcProtected) != 0U) && isRobust(frame, length)) ? Rx::Drop : Rx::Pass; }
    if(memcmp(frame + 10, ap, sizeof(ap)) != 0) { return Rx::Pass; }   // only the AP's frames
    if(!isRobust(frame, length)) { return Rx::Pass; }
    const uint8_t subtype = static_cast<uint8_t>(frame[0] & 0xfcU);

    if(isGroup(frame + 4)) { return receiveGroup(frame, length); }
    if(memcmp(frame + 4, own, sizeof(own)) != 0) { return Rx::Drop; }   // the SDK would take it for ours

    if((frame[1] & fcProtected) == 0U) {
      receiveUnprotected(frame, length, nowMs);
      return Rx::Drop;
    }

    uint64_t pn = 0U;
    const size_t plainLength = Crypto::ccmpUnprotectManagement(tk, frame, length, &pn);
    if(plainLength == 0U) { return Rx::Drop; }
    if(rxPnSet && (pn <= rxPn)) { return Rx::Drop; }
    rxPn = pn;
    rxPnSet = true;
    length = plainLength;
    if(subtype == subtypeAction) {
      const Rx handled = handleAction(frame, length);
      if(handled != Rx::Pass) { return handled; }
    }
    return Rx::Decrypted;
  }

  Pmf::Rx Pmf::receiveGroup(const uint8_t* frame, size_t length) {
    // Group-addressed robust frames need a valid MME with a fresh IPN (the BIP receive rules of 12.5.4).
    uint16_t keyId = 0U;
    uint64_t frameIpn = 0U;
    if((frame[1] & fcProtected) != 0U) { return Rx::Drop; }
    if(length < headerLength + Crypto::mmeLength) { return Rx::Drop; }
    const uint8_t* const mme = frame + length - Crypto::mmeLength;
    const uint16_t announced = static_cast<uint16_t>(mme[2] | (static_cast<uint32_t>(mme[3]) << 8U));
    if((announced != 4U) && (announced != 5U)) { return Rx::Drop; }
    const size_t slot = announced - 4U;
    if(!igtkSet[slot]) { return Rx::Drop; }
    if(!Crypto::bipVerify(igtk[slot], frame, length, &keyId, &frameIpn)) { return Rx::Drop; }
    if(frameIpn <= ipn[slot]) { return Rx::Drop; }
    ipn[slot] = frameIpn;
    return Rx::Pass;
  }

  void Pmf::receiveUnprotected(const uint8_t* frame, size_t length, uint32_t nowMs) {
    // An unprotected deauthentication or disassociation is dropped. Reasons 6 and 7 are what
    // an AP that lost the association sends, so an SA Query asks it (hostap
    // sme_event_unprot_disconnect).
    const uint8_t subtype = static_cast<uint8_t>(frame[0] & 0xfcU);
    if(((subtype != subtypeDeauth) && (subtype != subtypeDisassoc)) || (length < headerLength + 2U)) { return; }
    const uint16_t reason = static_cast<uint16_t>(frame[headerLength] | (static_cast<uint32_t>(frame[headerLength + 1U]) << 8U));
    if((reason == reasonClass2) || (reason == reasonClass3)) { startSaQuery(nowMs); }
  }

  Pmf::Rx Pmf::handleAction(const uint8_t* frame, size_t length) {
    if((length < headerLength + 4U) || (frame[headerLength] != categorySaQuery)) { return Rx::Pass; }
    const uint8_t* const id = frame + headerLength + 2;
    if(frame[headerLength + 1U] == saQueryRequest) {
      const uint8_t response[4] = { categorySaQuery, saQueryResponse, id[0], id[1] };
      if(callbacks.sendAction != nullptr) { (void)callbacks.sendAction(callbacks.context, response, sizeof(response)); }
      return Rx::Consumed;
    }
    if(frame[headerLength + 1U] == saQueryResponse) {
      for(uint8_t i = 0U; i < saQueryCount; i++) {
        if(memcmp(saQueryIds[i], id, 2U) == 0) {
          saQueryCount = 0U;                        // the AP still knows us: stay
          break;
        }
      }
      return Rx::Consumed;
    }
    return Rx::Pass;
  }

  size_t Pmf::protect(uint8_t* frame, size_t length, size_t capacity) {
    if(!active || (length < headerLength) || (capacity < length + overhead) || isGroup(frame + 4)) { return 0U; }
    txPn++;
    return Crypto::ccmpProtectManagement(tk, txPn, 0U, frame, length);
  }

  size_t Pmf::protect(uint8_t* frame, size_t length, size_t capacity, uint64_t pn) {
    if(!active || (pn <= txPn) || (length < headerLength) || (capacity < length + overhead) || isGroup(frame + 4)) { return 0U; }
    txPn = pn;
    return Crypto::ccmpProtectManagement(tk, txPn, 0U, frame, length);
  }

  void Pmf::startSaQuery(uint32_t nowMs) {
    if(saQueryCount > 0U) { return; }
    if(triggered && (nowMs - lastTrigger < saQueryHoldoffMs)) { return; }
    triggered = true;
    lastTrigger = nowMs;
    saQueryStart = nowMs;
    sendSaQueryRequest(nowMs);
  }

  void Pmf::sendSaQueryRequest(uint32_t nowMs) {
    if((saQueryCount >= maxQueries) || (callbacks.random == nullptr)) { return; }
    uint8_t* const id = saQueryIds[saQueryCount];
    callbacks.random(id, 2U);
    saQueryCount++;
    saQueryNext = nowMs + saQueryRetryMs;
    const uint8_t request[4] = { categorySaQuery, saQueryRequest, id[0], id[1] };
    if((callbacks.sendAction != nullptr) && !callbacks.sendAction(callbacks.context, request, sizeof(request))) {
      // The radio is on another channel, where no answer arrives either: the query starts over.
      saQueryCount = 1U;
      saQueryStart = nowMs;
    }
  }

  void Pmf::poll(uint32_t nowMs) {
    if(!active || (saQueryCount == 0U)) { return; }
    if(reached(nowMs, saQueryStart + saQueryMaxMs)) {
      saQueryCount = 0U;
      if(callbacks.disconnect != nullptr) { callbacks.disconnect(callbacks.context, reasonPreviousAuthNotValid); }
      return;
    }
    if(reached(nowMs, saQueryNext)) { sendSaQueryRequest(nowMs); }
  }

}  // namespace Esp8266Wpa
