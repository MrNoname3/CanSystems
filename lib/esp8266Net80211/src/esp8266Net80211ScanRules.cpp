#include "esp8266Net80211ScanRules.hpp"

#include <string.h>

#include "esp8266Net80211ScanIe.hpp"

namespace Esp8266Net80211::ScanRules {

  namespace {

    constexpr uint16_t capabilityIbss = 0x0002U;
    constexpr uint16_t capabilityPrivacy = 0x0010U;
    constexpr uint8_t rate1MbpsBasic = 0x82U;
    constexpr uint8_t rate6Mbps = 0x0cU;
    constexpr uint8_t rate6MbpsBasic = 0x8cU;
    constexpr uint32_t phy11b = 1U;
    constexpr uint32_t phy11g = 2U;
    constexpr uint32_t phy11n = 4U;

    // The SDK's AUTH_MODE.
    constexpr uint32_t authOpen = 0U;
    constexpr uint32_t authWep = 1U;
    constexpr uint32_t authWpaPsk = 2U;
    constexpr uint32_t authWpa2Psk = 3U;
    constexpr uint32_t authWpaWpa2Psk = 4U;
    constexpr uint32_t authWpa2Enterprise = 5U;

    constexpr uint32_t protoWpa = static_cast<uint32_t>(ScanIe::protoWpa);
    constexpr uint32_t protoRsn = static_cast<uint32_t>(ScanIe::protoRsn);

    bool sameSsid(const uint8_t* ssid, uint32_t length, const uint8_t* ssidIe) { return length == ssidIe[1] && memcmp(ssid, ssidIe + 2, length) == 0; }

    bool sameBssid(const uint8_t* a, const uint8_t* b) { return memcmp(a, b, 6U) == 0; }

  } // namespace

  void setProbe(Filter& filter, uint32_t slot, const uint8_t* ssid, uint32_t length, uint8_t mode) {
    if(slot >= probeSlots) { return; }
    if(mode == probeSsid) {
      ProbeSsid& probe = filter.probes[slot];
      probe.length = (length > ssidMax) ? static_cast<uint32_t>(ssidMax) : length;
      memset(probe.ssid, 0, sizeof(probe.ssid));
      if(probe.length != 0U) { memcpy(probe.ssid, ssid, probe.length); }
    }
    filter.probeMode[slot] = mode;
  }

  void removeProbe(Filter& filter, uint32_t slot) {
    if(slot >= probeSlots) { return; }
    filter.probeMode[slot] = probeOff;
    filter.probes[slot].length = 0U;
  }

  int32_t takeProbe(Filter& filter) {
    while(filter.nextProbe < probeSlots) {
      const uint8_t slot = filter.nextProbe;
      if(filter.probeMode[slot] != probeOff) {
        filter.nextProbe = static_cast<uint8_t>(slot + 1U);
        return slot;
      }
      filter.nextProbe = static_cast<uint8_t>(slot + 1U);
    }
    return -1;
  }

  bool listAccepts(const Filter& filter, const uint8_t* ssidIe, const uint8_t* bssid) {
    const bool bssidMatches = filter.bssidOn != 1U || sameBssid(filter.bssid, bssid);
    if(filter.probeMode[1] != probeSsid) { return bssidMatches; }
    const ProbeSsid& probe = filter.probes[1];
    // strncmp() as the SDK compares: an SSID is equal up to a NUL both have.
    return probe.length == ssidIe[1] && strncmp(reinterpret_cast<const char*>(probe.ssid), reinterpret_cast<const char*>(ssidIe + 2), probe.length) == 0 && bssidMatches;
  }

  bool matchesProbe(const Filter& filter, const uint8_t* ssidIe) {
    // cppcheck-suppress useStlAlgorithm ; std::any_of costs a hundred bytes more here
    for(const ProbeSsid& probe : filter.probes) {
      if(probe.length != 0U && sameSsid(probe.ssid, probe.length, ssidIe)) { return true; }
    }
    return false;
  }

  bool isCandidate(const Target& target, const uint8_t* ssidIe, const uint8_t* bssid) {
    return sameSsid(target.ssid, target.ssidLength, ssidIe) || (target.bssidSet != 0U && sameBssid(target.bssid, bssid));
  }

  bool profileMatches(const Target& target, const InputRules::Beacon& beacon, const uint8_t* bssid) {
    if(!isHidden(beacon.ssid) && !sameSsid(target.ssid, target.ssidLength, beacon.ssid)) { return false; }
    if(target.bssidSet == 1U && !sameBssid(target.bssid, bssid)) { return false; }
    return (beacon.capability & capabilityIbss) == 0U;
  }

  uint8_t securityOf(const InputRules::Beacon& beacon) {
    if(beacon.rsn != nullptr) { return securityRsn; }
    if(beacon.wpa != nullptr) { return securityWpa; }
    return ((beacon.capability & capabilityPrivacy) != 0U) ? securityWep : securityOpen;
  }

  bool isHidden(const uint8_t* ssidIe) {
    for(uint32_t i = 0U; i < ssidIe[1]; i++) {
      if(ssidIe[2U + i] != 0U) { return false; }
    }
    return true;
  }

  uint32_t cipherType(int32_t cipher) {
    switch(cipher) {
      case ScanIe::cipherNone: return 0U;
      case ScanIe::cipherWep40: return 1U;
      case ScanIe::cipherWep104: return 2U;
      case ScanIe::cipherTkip: return 3U;
      case ScanIe::cipherCcmp: return 4U;
      case ScanIe::cipherTkip + ScanIe::cipherCcmp: return 5U;
      default: return 6U;
    }
  }

  uint32_t phyModes(const uint8_t* rates, const uint8_t* xrates, const uint8_t* htcap) {
    uint32_t modes = 0U;
    for(uint32_t i = 0U; i < rates[1]; i++) {
      const uint8_t rate = rates[2U + i];
      if(rate == rate1MbpsBasic) {
        modes |= phy11b;
      } else if(rate == rate6Mbps || rate == rate6MbpsBasic) {
        modes |= phy11g;
      }
    }
    if(xrates != nullptr) { modes |= phy11g; }
    if(htcap != nullptr) { modes |= phy11n; }
    return modes;
  }

  EntrySecurity entrySecurity(const InputRules::Beacon& beacon) {
    EntrySecurity security = { authOpen, 0U, 0U };
    uint32_t proto = 0U;
    int32_t keyMgmt = 0;
    const uint8_t* const elements[] = { beacon.wpa, beacon.rsn };
    for(const uint8_t* ie : elements) {
      if(ie == nullptr) { continue; }
      // The fields of a failed parse are taken as they are, as the SDK does; zeroed first, they
      // are never stale.
      ScanIe::Data data = {};
      (void)ScanIe::parse(ie, ie[1] + 2U, data);
      proto |= static_cast<uint32_t>(data.proto);
      keyMgmt = data.keyMgmt;
      security.pairwise = cipherType(data.pairwise);
      security.group = cipherType(data.group);
    }
    if(keyMgmt == 0 || keyMgmt == ScanIe::keyMgmtPsk) {
      switch(proto) {
        case 0U: security.authMode = ((beacon.capability & capabilityPrivacy) != 0U) ? authWep : authOpen; break;
        case protoWpa: security.authMode = authWpaPsk; break;
        case protoRsn: security.authMode = authWpa2Psk; break;
        case protoWpa | protoRsn: security.authMode = authWpaWpa2Psk; break;
        default: break;
      }
    } else if(keyMgmt == ScanIe::keyMgmtIeee8021x && proto == protoRsn) {
      security.authMode = authWpa2Enterprise;
    }
    return security;
  }

  size_t espElementLength(const uint8_t* ie) {
    const size_t length = ie[1] + 2U;
    return (length < espElementSize) ? length : espElementSize;
  }

  bool listHasRoom(size_t entries, size_t freeHeap) { return entries < listAlways || freeHeap >= listHeapReserve; }

  int32_t nextChannel(const uint8_t* table, uint8_t& index, uint32_t type, int32_t current, int32_t desired, ChannelAllowed allowed) {
    while(index < channelCount) {
      const int32_t candidate = index;
      index = static_cast<uint8_t>(index + 1U);
      const uint8_t* const entry = table + (static_cast<size_t>(candidate) * channelEntrySize);
      if(allowed != nullptr && !allowed(entry[6])) { continue; }
      uint32_t flags = 0U;
      memcpy(&flags, entry, sizeof(flags));
      if((flags & channelValid) == 0U || (flags & channelToScan) == 0U) { continue; }
      if((type & typeSkipCurrent) != 0U && candidate == current) { continue; }
      if((type & typeDesiredOnly) != 0U && candidate != desired) { continue; }
      if((type & typeActiveOnly) != 0U && (flags & channelPassive) != 0U) { continue; }
      return candidate;
    }
    return -1;
  }

} // namespace Esp8266Net80211::ScanRules
