#include <cstring>
#include <vector>

#include "BDDTest.h"
#include "esp8266Net80211ScanRules.hpp"

namespace {

  namespace Input = Esp8266Net80211::InputRules;
  namespace Scan = Esp8266Net80211::ScanRules;
  using Bytes = std::vector<uint8_t>;

  Bytes element(uint8_t id, const Bytes& body) {
    Bytes b = { id, static_cast<uint8_t>(body.size()) };
    b.insert(b.end(), body.begin(), body.end());
    return b;
  }

  Bytes ssidElement(const char* ssid) { return element(0, Bytes(ssid, ssid + strlen(ssid))); }

  const uint8_t bssidA[6] = { 2, 0, 0, 0, 0, 1 };
  const uint8_t bssidB[6] = { 2, 0, 0, 0, 0, 2 };

  // An RSN element: version 1, group CCMP, one pairwise CCMP, one AKM of the given type.
  Bytes rsnElement(uint8_t akm) { return element(48, { 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, akm }); }

  // A WPA element: version 1, group TKIP, one pairwise TKIP, one AKM PSK.
  const Bytes wpaElement = element(221, { 0x00, 0x50, 0xf2, 1, 1, 0, 0x00, 0x50, 0xf2, 2, 1, 0, 0x00, 0x50, 0xf2, 2, 1, 0, 0x00, 0x50, 0xf2, 2 });

  // A channel table with every channel valid and to be scanned, channel 3 (index 2) passive.
  std::vector<uint8_t> channelTable() {
    std::vector<uint8_t> table(Scan::channelCount * Scan::channelEntrySize, 0U);
    for(uint32_t i = 0U; i < Scan::channelCount; i++) {
      uint32_t flags = Scan::channelValid | Scan::channelToScan;
      if(i == 2U) { flags |= Scan::channelPassive; }
      memcpy(&table[i * Scan::channelEntrySize], &flags, sizeof(flags));
      table[(i * Scan::channelEntrySize) + 6U] = static_cast<uint8_t>(i + 1U);
    }
    return table;
  }

  std::vector<int32_t> walk(const std::vector<uint8_t>& table, uint32_t type, int32_t current, int32_t desired, Scan::ChannelAllowed allowed) {
    std::vector<int32_t> channels;
    uint8_t index = 0U;
    for(int32_t next = Scan::nextChannel(table.data(), index, type, current, desired, allowed); next >= 0; next = Scan::nextChannel(table.data(), index, type, current, desired, allowed)) {
      channels.push_back(next);
    }
    return channels;
  }

} // namespace

bool test_probe_slots() {
  IT("keeps probe SSIDs in their slots and hands out the slots that are on in turn");
  Scan::Filter filter = {};
  const uint8_t ssid[] = { 'n', 'e', 't' };
  Scan::setProbe(filter, 0, nullptr, 0, Scan::probeBroadcast);
  Scan::setProbe(filter, 1, ssid, sizeof(ssid), Scan::probeSsid);
  IS_EQUAL(filter.probes[1].length, 3U);
  IS_EQUAL(memcmp(filter.probes[1].ssid, ssid, 3), 0);
  IS_EQUAL(filter.probes[1].ssid[3], 0U);
  IS_EQUAL(Scan::takeProbe(filter), 0);
  IS_EQUAL(Scan::takeProbe(filter), 1);
  IS_EQUAL(Scan::takeProbe(filter), -1);
  filter.nextProbe = 0U;
  Scan::removeProbe(filter, 0);
  IS_EQUAL(Scan::takeProbe(filter), 1);
  IS_EQUAL(filter.nextProbe, 2U);
  Scan::removeProbe(filter, 1);
  IS_EQUAL(filter.probes[1].length, 0U);
  filter.nextProbe = 0U;
  IS_EQUAL(Scan::takeProbe(filter), -1);
  END_IT
}

bool test_probe_bounds() {
  IT("cuts a probe SSID to 32 bytes and ignores a slot past the second");
  Scan::Filter filter = {};
  memset(filter.bssid, 0x5a, sizeof(filter.bssid));
  uint8_t ssid[40];
  memset(ssid, 'x', sizeof(ssid));
  Scan::setProbe(filter, 1, ssid, sizeof(ssid), Scan::probeSsid);
  IS_EQUAL(filter.probes[1].length, 32U);
  IS_EQUAL(filter.probeMode[0], 0U);
  IS_EQUAL(filter.probeMode[1], Scan::probeSsid);
  IS_EQUAL(filter.desiredChannel, 0U);
  IS_EQUAL(filter.bssid[0], 0x5aU);
  Scan::setProbe(filter, 2, ssid, 4, Scan::probeSsid);
  Scan::removeProbe(filter, 2);
  IS_EQUAL(filter.nextProbe, 0U);
  IS_EQUAL(filter.bssid[0], 0x5aU);
  END_IT
}

bool test_list_filter() {
  IT("takes beacons into the scan list by slot 1's SSID and the BSSID filter");
  Scan::Filter filter = {};
  const Bytes home = ssidElement("home");
  const Bytes other = ssidElement("other");
  const Bytes homeLonger = ssidElement("homes");
  IS_TRUE(Scan::listAccepts(filter, home.data(), bssidA));
  memcpy(filter.bssid, bssidA, 6);
  filter.bssidOn = 1U;
  IS_TRUE(Scan::listAccepts(filter, home.data(), bssidA));
  IS_FALSE(Scan::listAccepts(filter, home.data(), bssidB));
  Scan::setProbe(filter, 1, home.data() + 2, 4, Scan::probeSsid);
  IS_TRUE(Scan::listAccepts(filter, home.data(), bssidA));
  IS_FALSE(Scan::listAccepts(filter, home.data(), bssidB));
  IS_FALSE(Scan::listAccepts(filter, other.data(), bssidA));
  IS_FALSE(Scan::listAccepts(filter, homeLonger.data(), bssidA));
  filter.bssidOn = 0U;
  IS_TRUE(Scan::listAccepts(filter, home.data(), bssidB));
  IS_TRUE(Scan::matchesProbe(filter, home.data()));
  IS_FALSE(Scan::matchesProbe(filter, other.data()));
  Scan::setProbe(filter, 0, other.data() + 2, 5, Scan::probeSsid);
  IS_TRUE(Scan::matchesProbe(filter, other.data()));
  END_IT
}

bool test_target() {
  IT("recognises the configured access point by SSID or BSSID, and checks its profile");
  const Bytes home = ssidElement("home");
  const Bytes other = ssidElement("other");
  const Bytes hidden = element(0, { 0, 0, 0, 0 });
  Scan::Target target = { 4, home.data() + 2, 0, bssidA };
  IS_TRUE(Scan::isCandidate(target, home.data(), bssidB));
  IS_FALSE(Scan::isCandidate(target, other.data(), bssidA));
  target.bssidSet = 1U;
  IS_TRUE(Scan::isCandidate(target, other.data(), bssidA));
  Input::Beacon beacon = {};
  beacon.ssid = home.data();
  IS_TRUE(Scan::profileMatches(target, beacon, bssidA));
  IS_FALSE(Scan::profileMatches(target, beacon, bssidB));
  beacon.ssid = hidden.data();
  IS_TRUE(Scan::profileMatches(target, beacon, bssidA));
  beacon.ssid = other.data();
  IS_FALSE(Scan::profileMatches(target, beacon, bssidA));
  beacon.ssid = home.data();
  beacon.capability = 0x0002U;
  IS_FALSE(Scan::profileMatches(target, beacon, bssidA));
  END_IT
}

bool test_security_kind() {
  IT("prefers RSN over WPA over WEP for the station's security");
  const Bytes rsn = rsnElement(2);
  Input::Beacon beacon = {};
  IS_EQUAL(Scan::securityOf(beacon), Scan::securityOpen);
  beacon.capability = 0x0010U;
  IS_EQUAL(Scan::securityOf(beacon), Scan::securityWep);
  beacon.wpa = wpaElement.data();
  IS_EQUAL(Scan::securityOf(beacon), Scan::securityWpa);
  beacon.rsn = rsn.data();
  IS_EQUAL(Scan::securityOf(beacon), Scan::securityRsn);
  END_IT
}

bool test_entry_fields() {
  IT("describes a BSS for the scan list as the SDK does");
  IS_TRUE(Scan::isHidden(element(0, {}).data()));
  IS_TRUE(Scan::isHidden(element(0, { 0, 0 }).data()));
  IS_FALSE(Scan::isHidden(ssidElement("a").data()));
  IS_EQUAL(Scan::cipherType(0x01), 0U);
  IS_EQUAL(Scan::cipherType(0x80), 1U);
  IS_EQUAL(Scan::cipherType(0x100), 2U);
  IS_EQUAL(Scan::cipherType(0x02), 3U);
  IS_EQUAL(Scan::cipherType(0x08), 4U);
  IS_EQUAL(Scan::cipherType(0x0a), 5U);
  IS_EQUAL(Scan::cipherType(0x10), 6U);
  const Bytes bRates = element(1, { 0x82, 0x84, 0x8b, 0x96 });
  const Bytes gRates = element(1, { 0x8c, 0x12, 0x98, 0x24 });
  const Bytes xrates = element(50, { 0x30 });
  const Bytes htcap = element(45, Bytes(26, 0));
  IS_EQUAL(Scan::phyModes(bRates.data(), nullptr, nullptr), 1U);
  IS_EQUAL(Scan::phyModes(gRates.data(), nullptr, nullptr), 2U);
  IS_EQUAL(Scan::phyModes(bRates.data(), xrates.data(), htcap.data()), 7U);
  END_IT
}

bool test_entry_security() {
  IT("takes the auth mode and ciphers of a scan list entry from the WPA and RSN elements");
  const Bytes rsnPsk = rsnElement(2);
  const Bytes rsnEap = rsnElement(1);
  const Bytes rsnSae = rsnElement(8);
  Input::Beacon beacon = {};
  Scan::EntrySecurity s = Scan::entrySecurity(beacon);
  IS_EQUAL(s.authMode, 0U);
  IS_EQUAL(s.pairwise, 0U);
  beacon.capability = 0x0010U;
  IS_EQUAL(Scan::entrySecurity(beacon).authMode, 1U);
  beacon.wpa = wpaElement.data();
  s = Scan::entrySecurity(beacon);
  IS_EQUAL(s.authMode, 2U);
  IS_EQUAL(s.pairwise, 3U);
  IS_EQUAL(s.group, 3U);
  beacon.rsn = rsnPsk.data();
  s = Scan::entrySecurity(beacon);
  IS_EQUAL(s.authMode, 4U);
  IS_EQUAL(s.pairwise, 4U);
  IS_EQUAL(s.group, 4U);
  beacon.wpa = nullptr;
  IS_EQUAL(Scan::entrySecurity(beacon).authMode, 3U);
  beacon.rsn = rsnSae.data();
  IS_EQUAL(Scan::entrySecurity(beacon).authMode, 3U);
  beacon.rsn = rsnEap.data();
  IS_EQUAL(Scan::entrySecurity(beacon).authMode, 5U);
  END_IT
}

bool test_esp_element_length() {
  IT("copies no more of the ESP element than it has");
  const Bytes shortElement = element(221, { 0x18, 0xfe, 0x34, 1 });
  const Bytes longElement = element(221, Bytes(40, 1));
  IS_EQUAL(Scan::espElementLength(shortElement.data()), 6U);
  IS_EQUAL(Scan::espElementLength(longElement.data()), 27U);
  END_IT
}

bool test_list_room() {
  IT("keeps heap free once the list has its first entries");
  IS_TRUE(Scan::listHasRoom(0U, 0U));
  IS_TRUE(Scan::listHasRoom(Scan::listAlways - 1U, 0U));
  IS_FALSE(Scan::listHasRoom(Scan::listAlways, Scan::listHeapReserve - 1U));
  IS_TRUE(Scan::listHasRoom(Scan::listAlways, Scan::listHeapReserve));
  END_IT
}

bool test_next_channel() {
  IT("walks the channels the scan type and the regulatory domain allow");
  const std::vector<uint8_t> table = channelTable();
  IS_EQUAL(walk(table, 0, -1, -1, nullptr).size(), 14U);
  const std::vector<int32_t> skipCurrent = walk(table, Scan::typeSkipCurrent, 5, -1, nullptr);
  IS_EQUAL(skipCurrent.size(), 13U);
  IS_EQUAL(skipCurrent[5], 6);
  const std::vector<int32_t> desired = walk(table, Scan::typeDesiredOnly, -1, 7, nullptr);
  IS_EQUAL(desired.size(), 1U);
  IS_EQUAL(desired[0], 7);
  IS_EQUAL(walk(table, Scan::typeDesiredOnly, -1, -1, nullptr).size(), 0U);
  const std::vector<int32_t> active = walk(table, Scan::typeActiveOnly, -1, -1, nullptr);
  IS_EQUAL(active.size(), 13U);
  IS_EQUAL(active[2], 3);
  const std::vector<int32_t> allowed = walk(table, 0, -1, -1, [](uint8_t ieee) -> bool { return ieee <= 11U; });
  IS_EQUAL(allowed.size(), 11U);
  std::vector<uint8_t> cleared = table;
  cleared[4U * Scan::channelEntrySize] = static_cast<uint8_t>(Scan::channelValid);
  IS_EQUAL(walk(cleared, 0, -1, -1, nullptr).size(), 13U);
  uint8_t index = 14U;
  IS_EQUAL(Scan::nextChannel(table.data(), index, 0, -1, -1, nullptr), -1);
  END_IT
}

bool test_probe_kinds() {
  IT("keeps an SSID only for a probe of that kind, and matches no network with an empty one");
  Scan::Filter filter = {};
  const Bytes home = ssidElement("home");
  Scan::setProbe(filter, 1, home.data() + 2, 4, Scan::probeBroadcast);
  IS_EQUAL(filter.probes[1].length, 0U);
  const Bytes none = element(0, {});
  IS_FALSE(Scan::matchesProbe(filter, none.data()));
  Scan::setProbe(filter, 1, nullptr, 0, Scan::probeSsid);
  IS_EQUAL(filter.probes[1].length, 0U);
  Scan::setProbe(filter, 1, home.data() + 2, 4, Scan::probeSsid);
  const Bytes same = ssidElement("hose");
  const Bytes start = ssidElement("hom");
  const Bytes longer = ssidElement("homes");
  for(const Bytes* other : { &same, &start, &longer }) {
    IS_FALSE(Scan::listAccepts(filter, other->data(), bssidA));
    IS_FALSE(Scan::matchesProbe(filter, other->data()));
  }
  END_IT
}

bool test_target_limits() {
  IT("holds the access point to its BSSID only when one is set, and to the whole SSID");
  const Bytes home = ssidElement("home");
  const Bytes longer = ssidElement("homes");
  const Bytes same = ssidElement("hose");
  const Scan::Target target = { 4, home.data() + 2, 0, bssidA };
  Input::Beacon beacon = {};
  beacon.ssid = home.data();
  IS_TRUE(Scan::profileMatches(target, beacon, bssidB));
  for(const Bytes* other : { &longer, &same }) {
    beacon.ssid = other->data();
    IS_FALSE(Scan::profileMatches(target, beacon, bssidA));
    IS_FALSE(Scan::isCandidate(target, other->data(), bssidA));
  }
  END_IT
}

bool test_entry_limits() {
  IT("knows 6 Mbit/s as an 802.11g rate, basic or not, and no enterprise network under WPA alone");
  IS_EQUAL(Scan::phyModes(element(1, { 0x0c }).data(), nullptr, nullptr), 2U);
  IS_EQUAL(Scan::phyModes(element(1, { 0x8c }).data(), nullptr, nullptr), 2U);
  Bytes wpaEap = wpaElement;
  wpaEap.back() = 1U;
  Input::Beacon beacon = {};
  beacon.wpa = wpaEap.data();
  IS_EQUAL(Scan::entrySecurity(beacon).authMode, 0U);
  Bytes wpaNone = wpaElement;
  wpaNone.back() = 0U;
  beacon.wpa = wpaNone.data();
  IS_EQUAL(Scan::entrySecurity(beacon).authMode, 0U);
  END_IT
}

bool test_channel_flags() {
  IT("visits no channel that is not valid, and skips the current one only when told to");
  std::vector<uint8_t> table = channelTable();
  table[4U * Scan::channelEntrySize] = static_cast<uint8_t>(Scan::channelToScan);
  IS_EQUAL(walk(table, 0, 7, -1, nullptr).size(), 13U);
  END_IT
}

int main() {
  SUITE("WifiNet80211Scan");
  test_probe_slots();
  test_probe_bounds();
  test_list_filter();
  test_target();
  test_security_kind();
  test_entry_fields();
  test_entry_security();
  test_esp_element_length();
  test_list_room();
  test_next_channel();
  test_probe_kinds();
  test_target_limits();
  test_entry_limits();
  test_channel_flags();
  FINISH
}
