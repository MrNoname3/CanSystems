#include "wifiSecurityApCipher.hpp"

#include <algorithm>
#include <iterator>
#include <new>
#include <string.h>

#include "wifiSecurityCrypto.hpp"

namespace WifiSecurity {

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

    bool isGroup(const uint8_t* address) { return (address[0] & 0x01U) != 0U; }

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

  bool ApCipher::setPairwise(const uint8_t address[addressLength], const uint8_t key[keyLength]) {
    removeStation(address);
    for(Station*& slot : stations) {
      if(slot == nullptr) {
        slot = new(std::nothrow) Station();
        if(slot == nullptr) { return false; }
        memcpy(slot->address, address, addressLength);
        memcpy(slot->key, key, keyLength);
        return true;
      }
    }
    return false;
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
  }

  bool ApCipher::admitsPlain(const uint8_t* frame, size_t length) const {
    if((length < 24U) || ((frame[0] & typeMask) != typeData) || ((frame[0] & subtypeNoData) != 0U)) { return true; }
    return find(frame + 10) == nullptr;
  }

  bool ApCipher::receive(uint8_t* frame, size_t length) {
    if((length < 24U) || ((frame[1] & fcProtected) == 0U) || isGroup(frame + 4)) { return false; }
    const uint8_t type = static_cast<uint8_t>(frame[0] & typeMask);
    size_t slot = managementSlot;
    if(type == typeData) {
      if((frame[1] & directionMask) != toDs) { return false; }
      slot = nonQosSlot;
      if((frame[0] & subtypeQos) != 0U) {
        const size_t qc = Crypto::macHeaderLength(frame) - (((frame[1] & fcOrder) != 0U) ? 6U : 2U);
        if(length <= qc) { return false; }
        slot = frame[qc] & 0x0fU;
      }
    } else if(type != typeManagement) {
      return false;
    }
    Station* const station = find(frame + 10);
    const size_t macHeader = Crypto::macHeaderLength(frame);
    if((station == nullptr) || (length < macHeader + ccmpHeaderLength + micLength)) { return false; }
    uint8_t keyId = 0U;
    uint64_t pn = 0U;
    if(!readCcmpHeader(frame + macHeader, keyId, pn) || (keyId != 0U)) { return false; }
    const uint32_t seenBit = static_cast<uint32_t>(1U) << slot;
    if(((station->receivedSeen & seenBit) != 0U) && (pn <= station->received[slot])) { return false; }
    uint64_t verified = 0U;
    if(!Crypto::ccmpDecrypt(station->key, frame, length, &verified)) { return false; }
    station->received[slot] = verified;
    station->receivedSeen |= seenBit;
    return true;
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

}  // namespace WifiSecurity
