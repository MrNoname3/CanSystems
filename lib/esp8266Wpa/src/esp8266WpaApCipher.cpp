#include "esp8266Net80211Bytes.hpp"
#include "esp8266WpaApCipher.hpp"

#include <algorithm>
#include <iterator>
#include <new>
#include <string.h>

#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaPmf.hpp"

using Esp8266Net80211::isGroup;

namespace Esp8266Wpa {

  namespace {

    constexpr uint8_t typeMask = 0x0cU;
    constexpr uint8_t typeManagement = 0x00U;
    constexpr uint8_t typeData = 0x08U;
    constexpr uint8_t subtypeQos = 0x80U;
    constexpr uint8_t subtypeNoData = 0x40U;      // null data: nothing to protect
    constexpr uint8_t directionMask = 0x03U;      // ToDS, FromDS
    constexpr uint8_t toDs = 0x01U;
    constexpr uint8_t fcProtected = 0x40U;
    constexpr uint8_t fcOrder = 0x80U;
    constexpr uint8_t extIv = 0x20U;
    constexpr size_t ccmpHeaderLength = 8U;
    constexpr size_t nonQosSlot = 16U;
    constexpr size_t managementSlot = 17U;

    // The CCMP header's key ID and packet number, or false without the ExtIV bit.
    bool readCcmpHeader(const uint8_t* header, uint8_t& keyId, uint64_t& pn) {
      if((header[3] & extIv) == 0U) { return false; }
      keyId = static_cast<uint8_t>(header[3] >> 6);
      pn = static_cast<uint64_t>(header[0]) | (static_cast<uint64_t>(header[1]) << 8U) | (static_cast<uint64_t>(header[4]) << 16U) |
           (static_cast<uint64_t>(header[5]) << 24U) | (static_cast<uint64_t>(header[6]) << 32U) | (static_cast<uint64_t>(header[7]) << 40U);
      return true;
    }

  }  // namespace

  void ApCipher::wipe(Station* station) {
    Crypto::secureZero(station, sizeof(*station));
    delete station;
  }

  ApCipher::Station* ApCipher::find(const uint8_t address[addressLength]) const {
    Station* const* const found = std::find_if(std::begin(stations), std::end(stations), [address](const Station* station) -> bool {
      return (station != nullptr) && (memcmp(station->address, address, addressLength) == 0);
    });
    return (found != std::end(stations)) ? *found : nullptr;
  }

  bool ApCipher::hasStation(const uint8_t address[addressLength]) const { return find(address) != nullptr; }

  bool ApCipher::setPairwise(const uint8_t address[addressLength], const uint8_t key[keyLength], bool managementProtected) {
    removeStation(address);
    for(Station*& slot : stations) {
      if(slot == nullptr) {
        slot = new(std::nothrow) Station();
        if(slot == nullptr) { return false; }
        memcpy(slot->address, address, addressLength);
        memcpy(slot->key, key, keyLength);
        slot->protectManagement = managementProtected;
        return true;
      }
    }
    return false;
  }

  bool ApCipher::protectsManagement(const uint8_t address[addressLength]) const {
    const Station* const station = find(address);
    return (station != nullptr) && station->protectManagement;
  }

  bool ApCipher::setIntegrityGroup(uint16_t keyId, const uint8_t key[keyLength]) {
    if((keyId != 4U) && (keyId != 5U)) { return false; }
    memcpy(integrityKey, key, keyLength);
    integrityKeyId = keyId;
    integrityLastSent = 0U;
    return true;
  }

  void ApCipher::integritySequence(uint8_t ipn[6]) const {
    for(size_t i = 0U; i < 6U; i++) {
      ipn[i] = static_cast<uint8_t>(integrityLastSent >> (8U * i));
    }
  }

  void ApCipher::removeStation(const uint8_t address[addressLength]) {
    for(Station*& slot : stations) {
      if((slot != nullptr) && (memcmp(slot->address, address, addressLength) == 0)) {
        wipe(slot);
        slot = nullptr;
      }
    }
  }

  bool ApCipher::setGroup(uint8_t keyId, const uint8_t key[keyLength]) {
    if((keyId < 1U) || (keyId > 3U)) { return false; }
    memcpy(groupKey, key, keyLength);
    groupKeyId = keyId;
    groupLastSent = 0U;
    groupSent = false;
    return true;
  }

  void ApCipher::clear() {
    for(Station*& slot : stations) {
      if(slot != nullptr) {
        wipe(slot);
        slot = nullptr;
      }
    }
    Crypto::secureZero(groupKey, sizeof(groupKey));
    groupKeyId = 0U;
    groupLastSent = 0U;
    groupSent = false;
    Crypto::secureZero(integrityKey, sizeof(integrityKey));
    integrityKeyId = 0U;
    integrityLastSent = 0U;
  }

  bool ApCipher::admitsPlain(const uint8_t* frame, size_t length) const {
    if(length < 24U) { return true; }
    if((frame[0] & typeMask) == typeManagement) { return !Pmf::isRobust(frame, length) || !protectsManagement(frame + 10); }
    if(((frame[0] & typeMask) != typeData) || ((frame[0] & subtypeNoData) != 0U)) { return true; }
    return find(frame + 10) == nullptr;
  }

  ApCipher::Station* ApCipher::admit(const uint8_t* frame, size_t length, size_t& slot, uint64_t& pn) const {
    if((length < 24U) || ((frame[1] & fcProtected) == 0U) || isGroup(frame + 4)) { return nullptr; }
    const uint8_t type = static_cast<uint8_t>(frame[0] & typeMask);
    const size_t macHeader = Crypto::macHeaderLength(frame);
    slot = managementSlot;
    if(type == typeData) {
      if((frame[1] & directionMask) != toDs) { return nullptr; }
      slot = nonQosSlot;
      if((frame[0] & subtypeQos) != 0U) {
        // An HT Control field, which the Order bit announces, is never taken: the bit is outside
        // the MIC, and set by anyone it would shift where the packet number is read.
        if(((frame[1] & fcOrder) != 0U) || (length < macHeader)) { return nullptr; }
        slot = frame[macHeader - 2U] & 0x0fU;
      }
    } else if(type != typeManagement) {
      return nullptr;
    }
    Station* const station = find(frame + 10);
    if((station == nullptr) || (length < macHeader + ccmpHeaderLength + micLength)) { return nullptr; }
    if((slot == managementSlot) && !station->protectManagement) { return nullptr; }
    uint8_t keyId = 0U;
    if(!readCcmpHeader(frame + macHeader, keyId, pn) || (keyId != 0U)) { return nullptr; }
    if(((station->receivedSeen & (static_cast<uint32_t>(1U) << slot)) != 0U) && (pn <= station->received[slot])) { return nullptr; }
    return station;
  }

  bool ApCipher::receive(uint8_t* frame, size_t length) {
    size_t slot = 0U;
    uint64_t pn = 0U;
    Station* const station = admit(frame, length, slot, pn);
    uint64_t verified = 0U;
    if((station == nullptr) || !Crypto::ccmpDecrypt(station->key, frame, length, &verified)) { return false; }
    station->received[slot] = verified;
    station->receivedSeen |= static_cast<uint32_t>(1U) << slot;
    return true;
  }

  bool ApCipher::accept(const uint8_t* frame, size_t length) {
    size_t slot = 0U;
    uint64_t pn = 0U;
    Station* const station = admit(frame, length, slot, pn);
    if((station == nullptr) || (slot == managementSlot)) { return false; }
    station->received[slot] = pn;
    station->receivedSeen |= static_cast<uint32_t>(1U) << slot;
    return true;
  }

  size_t ApCipher::protectManagement(uint8_t* frame, size_t length, size_t capacity, uint64_t pn) {
    if((length < 24U) || ((frame[0] & typeMask) != typeManagement)) { return 0U; }
    if(isGroup(frame + 4)) {
      if((integrityKeyId == 0U) || (capacity < length + mmeLength)) { return 0U; }
      integrityLastSent++;
      return Crypto::bipProtect(integrityKey, integrityKeyId, integrityLastSent, frame, length);
    }
    Station* const station = find(frame + 4);
    if((station == nullptr) || !station->protectManagement || (capacity < length + overhead)) { return 0U; }
    if(station->sent && (pn <= station->lastSent)) { return 0U; }
    const size_t protectedLength = Crypto::ccmpProtectManagement(station->key, pn, 0U, frame, length);
    if(protectedLength != 0U) {
      station->lastSent = pn;
      station->sent = true;
    }
    return protectedLength;
  }

  size_t ApCipher::stripManagement(uint8_t* frame, size_t length) {
    constexpr size_t headerLength = 24U;
    if(length < headerLength + overhead) { return length; }
    const size_t bodyLength = length - headerLength - overhead;
    memmove(frame + headerLength, frame + headerLength + ccmpHeaderLength, bodyLength);
    frame[1] = static_cast<uint8_t>(frame[1] & ~static_cast<uint32_t>(fcProtected));
    return headerLength + bodyLength;
  }

  size_t ApCipher::transmit(uint8_t* frame, size_t length) {
    if(length < 24U) { return 0U; }
    const size_t macHeader = Crypto::macHeaderLength(frame);
    uint8_t keyId = 0U;
    uint64_t pn = 0U;
    if((length < macHeader + ccmpHeaderLength) || !readCcmpHeader(frame + macHeader, keyId, pn)) { return 0U; }
    const uint8_t* key = nullptr;
    uint64_t* lastSent = nullptr;
    bool* sent = nullptr;
    if(isGroup(frame + 4)) {
      if((groupKeyId == 0U) || (keyId != groupKeyId)) { return 0U; }
      key = groupKey;
      lastSent = &groupLastSent;
      sent = &groupSent;
    } else {
      Station* const station = find(frame + 4);
      if((station == nullptr) || (keyId != 0U)) { return 0U; }
      key = station->key;
      lastSent = &station->lastSent;
      sent = &station->sent;
    }
    if(*sent && (pn <= *lastSent)) { return 0U; }
    const size_t protectedLength = Crypto::ccmpEncrypt(key, frame, length);
    if(protectedLength != 0U) {
      *lastSent = pn;
      *sent = true;
    }
    return protectedLength;
  }

}  // namespace Esp8266Wpa
