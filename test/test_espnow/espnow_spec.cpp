#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>
#include <vector>

#include "BDDTest.h"
#include "esp8266Espnow.hpp"
#include "esp8266EspnowPeers.hpp"
#include "esp8266EspnowSdk.hpp"

// The SDK's espnow.h and simple_pair.h, which the host build has no copy of.
extern "C" {
int esp_now_init();
int esp_now_deinit();
int esp_now_register_recv_cb(void (*callback)(uint8_t* mac, uint8_t* data, uint8_t length));
int esp_now_unregister_recv_cb();
int esp_now_register_send_cb(void (*callback)(uint8_t* mac, uint8_t status));
int esp_now_unregister_send_cb();
int esp_now_send(uint8_t* mac, uint8_t* data, int length);
int esp_now_add_peer(uint8_t* mac, uint8_t role, uint8_t channel, uint8_t* key, uint8_t length);
int esp_now_del_peer(uint8_t* mac);
int esp_now_set_self_role(uint8_t role);
int esp_now_get_self_role();
int esp_now_set_peer_role(uint8_t* mac, uint8_t role);
int esp_now_get_peer_role(uint8_t* mac);
int esp_now_set_peer_channel(uint8_t* mac, uint8_t channel);
int esp_now_get_peer_channel(uint8_t* mac);
int esp_now_set_peer_key(uint8_t* mac, uint8_t* key, uint8_t length);
int esp_now_get_peer_key(uint8_t* mac, uint8_t* key, uint8_t* length);
uint8_t* esp_now_fetch_peer(bool restart);
int esp_now_is_peer_exist(uint8_t* mac);
int esp_now_get_cnt_info(uint8_t* all, uint8_t* encrypted);
int esp_now_set_kok(uint8_t* key, uint8_t length);
int esp_now_encrypt_key(const uint8_t* key, const uint8_t* plain, uint8_t* out);

int register_simple_pair_status_cb(void (*callback)(uint8_t* mac, uint8_t status));
void unregister_simple_pair_status_cb();
int simple_pair_init();
void simple_pair_deinit();
int simple_pair_state_reset();
int simple_pair_ap_enter_announce_mode();
int simple_pair_sta_enter_scan_mode();
int simple_pair_sta_start_negotiate();
int simple_pair_ap_start_negotiate();
int simple_pair_ap_refuse_negotiate();
int simple_pair_set_peer_ref(uint8_t* mac, uint8_t* temporaryKey, uint8_t* lastingKey);
int simple_pair_get_peer_ref(uint8_t* mac, uint8_t* temporaryKey, uint8_t* lastingKey);
uint32_t simple_pair_get_state();
int simple_pair_enter_state(uint32_t next);

alignas(8) uint8_t g_ic[1704];
uint8_t ccmp[24];
uint8_t BcnEb_update;
}

namespace {

  using Bytes = std::vector<uint8_t>;
  using Mac = std::array<uint8_t, 6>;
  using Key = std::array<uint8_t, 16>;

  struct Frame {
    const uint8_t* vif = nullptr;
    Bytes to;
    Bytes element;
    uint32_t callbackId = 0U;
    bool encrypted = false;
  };

  struct Entry {
    bool used = false;
    uint32_t interface = 0U;
    Bytes mac;
    Bytes key;
  };

  struct Event {
    Bytes mac;
    int32_t value = 0;
    Bytes data;
  };

  // The rest of the stack, as far as the library sees it.
  VendorReceive receivers[2];
  VendorGetKey keyLookups[2];
  std::array<bool, 2> protectedOnly = { false, true };
  void (*txCallbacks[10])(void* m);
  std::vector<Frame> sent;
  size_t reported = 0U;                           // of them
  std::array<Entry, 25> entries;
  std::vector<Event> events;
  int32_t allocations;
  std::map<const void*, size_t> sizes;            // of what is allocated
  int32_t keysFreed = 0;                          // how often a block with a key in it was freed
  int32_t failAllocation;                         // the how manieth from now fails; 0: none
  int32_t sendResult;
  int32_t failRegistration;                       // the how manieth from now fails; 0: none
  int32_t freeEntries;
  uint32_t randomCalls;
  std::vector<ETSTimer*> armed;
  uint8_t vifs[2][4];

  void setMode(uint8_t mode, uint8_t interface) {
    g_ic[0x214] = mode;
    const uint8_t* const vif = vifs[interface];
    memcpy(g_ic + (interface == 1U ? 0x14 : 0x10), &vif, sizeof(vif));
  }

  void resetStack() {
    memset(g_ic, 0, sizeof(g_ic));
    sent.clear();
    reported = 0U;
    events.clear();
    entries = {};
    armed.clear();
    failAllocation = 0;
    sendResult = 0;
    failRegistration = 0;
    freeEntries = 100;
    setMode(1U, 0U);
  }

  size_t usedEntries() {
    return static_cast<size_t>(std::count_if(entries.begin(), entries.end(), [](const Entry& entry) -> bool { return entry.used; }));
  }

  const Entry& onlyEntry() {
    return *std::find_if(entries.begin(), entries.end(), [](const Entry& entry) -> bool { return entry.used; });
  }

  // The report of a frame; for simple pair the next one of those sent.
  void acknowledge(int id, const Mac& to, bool ok) {
    alignas(8) uint8_t m[64] = { 0U };
    uint8_t control[16] = { 0U };
    uint8_t header[80] = { 0U };
    memcpy(header + 4, to.data(), to.size());
    control[15] = ok ? 1U : 2U;
    if(id == 9 && reported < sent.size()) {
      const Frame& frame = sent[reported++];
      header[1] = frame.encrypted ? 0x40U : 0U;
      memcpy(header + 4, frame.to.data(), frame.to.size());
      memcpy(header + (frame.encrypted ? 40 : 32), frame.element.data(), frame.element.size());
    }
    const uint8_t* pointer = header;
    memcpy(m + 0x10, &pointer, sizeof(pointer));
    pointer = control;
    memcpy(m + 0x24, &pointer, sizeof(pointer));
    txCallbacks[id](m);
  }

  // An element of its exact size, so that a read past it is caught.
  void deliver(uint32_t slot, const Mac& from, const Bytes& body) {
    Bytes element = { 221U, static_cast<uint8_t>(5U + body.size()), 0x18U, 0xfeU, 0x34U, static_cast<uint8_t>(4U + slot), 1U };
    element.insert(element.end(), body.begin(), body.end());
    receivers[slot](from.data(), element.data(), static_cast<uint8_t>(element[1] + 2U));
  }

  void fireTimer() {
    ETSTimer* const timer = armed.back();
    armed.pop_back();
    timer->timer_func(timer->timer_arg);
  }

  void onReceive(uint8_t* mac, uint8_t* data, uint8_t length) { events.push_back({ Bytes(mac, mac + 6), length, Bytes(data, data + length) }); }
  void onStatus(uint8_t* mac, uint8_t status) { events.push_back({ Bytes(mac, mac + 6), status, {} }); }

  bool registrationFails() { return failRegistration != 0 && --failRegistration == 0; }

  Bytes bytes(const Mac& mac) { return Bytes(mac.begin(), mac.end()); }
  Bytes bytes(const Key& key) { return Bytes(key.begin(), key.end()); }
  Mac macOf(uint8_t last) { return { 2U, 0U, 0U, 0U, 0U, last }; }

  Mac peerA = macOf(1U);
  Mac peerB = macOf(2U);
  Mac peerC = macOf(3U);
  // FIPS 197, appendix C.1.
  Key fipsKey = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f };
  Key fipsPlain = { 0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff };
  Key fipsCipher = { 0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30, 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a };

  void start() {
    resetStack();
    (void)esp_now_init();
    (void)esp_now_set_self_role(3U);
  }

  // One side of a pairing that knows its peer.
  void startPairing(uint8_t interface) {
    resetStack();
    setMode(static_cast<uint8_t>(interface + 1U), interface);
    (void)simple_pair_init();
    (void)register_simple_pair_status_cb(onStatus);
    (void)simple_pair_set_peer_ref(peerA.data(), fipsKey.data(), fipsPlain.data());
  }

} // namespace

extern "C" {

void* pvPortZalloc(size_t size, const char* /*file*/, int /*line*/) {
  if(failAllocation != 0 && --failAllocation == 0) { return nullptr; }
  allocations++;
  void* const pointer = calloc(1U, size);
  sizes[pointer] = size;
  return pointer;
}

void vPortFree(void* pointer, const char* /*file*/, int /*line*/) {
  if(pointer != nullptr) {
    allocations--;
    const uint8_t* const block = static_cast<const uint8_t*>(pointer);
    for(const Key* key : { &fipsKey, &fipsPlain, &fipsCipher }) {
      if(std::search(block, block + sizes[pointer], key->begin(), key->end()) != block + sizes[pointer]) { keysFreed++; }
    }
    sizes.erase(pointer);
  }
  free(pointer);
}

int register_ieee80211_action_vendor_spec_cb(uint32_t index, VendorReceive callback) {
  if(registrationFails()) { return -1; }
  receivers[index] = callback;
  return 0;
}
void unregister_ieee80211_action_vendor_spec_cb(uint32_t index) { receivers[index] = nullptr; }
int register_ieee80211_action_vendor_get_key_cb(uint32_t index, VendorGetKey callback) {
  if(registrationFails()) { return -1; }
  keyLookups[index] = callback;
  return 0;
}
void unregister_ieee80211_action_vendor_get_key_cb(uint32_t index) { keyLookups[index] = nullptr; }
void ieee80211_action_vendor_require_protection(uint32_t index, bool required) { protectedOnly[index] = required; }

int ieee80211_send_action_vendor_spec(uint8_t* vif, const uint8_t* da, const uint8_t* data, uint32_t length, uint32_t callbackId, uint32_t keyIndex) {
  if(sendResult != 0) { return sendResult; }
  const uint8_t* const key = keyLookups[keyIndex](da);
  const uint8_t* cipher = nullptr;
  if(key != nullptr) { memcpy(&cipher, key + 0x98, sizeof(cipher)); }
  sent.push_back({ vif, Bytes(da, da + 6), Bytes(data, data + length), callbackId, cipher == ccmp && key[0xb1] == 3U && entries[key[0]].used });
  return 0;
}

uint8_t* ieee80211_add_ie_vendor_esp_now(uint8_t* frm, const uint8_t* data, uint8_t length) {
  const uint8_t head[7] = { 221U, static_cast<uint8_t>(length + 5U), 0x18U, 0xfeU, 0x34U, 4U, 1U };
  memcpy(frm, head, sizeof(head));
  memcpy(frm + 7, data, length);
  return frm + 7 + length;
}

uint8_t* ieee80211_add_ie_vendor_esp_simple_pair(uint8_t* frm, uint8_t b7, uint8_t b8, uint8_t b9, uint8_t b10, const uint8_t* data, uint8_t length) {
  const uint8_t head[11] = { 221U, static_cast<uint8_t>(length + 9U), 0x18U, 0xfeU, 0x34U, 5U, 1U, b7, b8, b9, b10 };
  memcpy(frm, head, sizeof(head));
  if(length != 0U) { memcpy(frm + 11, data, length); }
  return frm + 11 + length;
}

int ieee80211_avs_fetch_key_idx() {
  if(freeEntries-- <= 0) { return -1; }
  for(int32_t i = 24; i >= 8; i--) {
    if(!entries[static_cast<size_t>(i)].used) { return i; }
  }
  return -1;
}
void ieee80211_avs_clear_key_idx(int /*index*/) {}

int ic_set_key(uint32_t interface, uint32_t /*algorithm*/, uint32_t /*keyIndex*/, const uint8_t* address, uint32_t entry, const uint8_t* key, uint8_t keyLength) {
  entries[entry] = { true, interface, Bytes(address, address + 6), Bytes(key, key + keyLength) };
  return 0;
}
uint32_t phy_get_rand() { return ++randomCalls * 0x9e3779b9U; }
void ic_remove_key(uint32_t entry) { entries[entry].used = false; }

int wDev_Is_Mac_Key_Exist(const uint8_t* mac, uint32_t /*keyIndex*/) {
  return std::any_of(entries.begin(), entries.end(), [mac](const Entry& entry) -> bool { return entry.used && entry.mac == Bytes(mac, mac + 6); }) ? 1 : 0;
}

int ppRegisterTxCallback(void (*callback)(void* m), int id) {
  if(registrationFails()) { return -1; }
  txCallbacks[id] = callback;
  return 0;
}
int ppUnregisterTxCallback(int id) {
  txCallbacks[id] = nullptr;
  return 0;
}

void ets_timer_setfn(ETSTimer* timer, ETSTimerFunc* function, void* argument) {
  timer->timer_func = function;
  timer->timer_arg = argument;
}
void ets_timer_disarm(ETSTimer* timer) { armed.erase(std::remove(armed.begin(), armed.end(), timer), armed.end()); }
void ets_timer_arm_new(ETSTimer* timer, int time, int /*repeat*/, int /*isMilliseconds*/) {
  ets_timer_disarm(timer);
  timer->timer_period = static_cast<uint32_t>(time);
  armed.push_back(timer);
}
void ets_delay_us(uint32_t /*microseconds*/) {}

} // extern "C"

bool test_not_running() {
  IT("refuses every call until it is started, and a second start");
  resetStack();
  uint8_t n = 0U;
  IS_EQUAL(esp_now_deinit(), -1);
  IS_EQUAL(esp_now_unregister_recv_cb(), -1);
  IS_EQUAL(esp_now_unregister_send_cb(), -1);
  IS_EQUAL(esp_now_encrypt_key(fipsKey.data(), fipsPlain.data(), &n), -1);
  IS_EQUAL(n, 0U);
  IS_EQUAL(esp_now_add_peer(peerA.data(), 1U, 1U, nullptr, 0U), -1);
  IS_EQUAL(esp_now_send(peerA.data(), &n, 1), -1);
  IS_EQUAL(esp_now_is_peer_exist(peerA.data()), -1);
  IS_TRUE(esp_now_fetch_peer(true) == nullptr);
  IS_EQUAL(esp_now_init(), 0);
  IS_EQUAL(esp_now_init(), -4);
  IS_EQUAL(esp_now_get_self_role(), 0);
  IS_EQUAL(esp_now_deinit(), 0);
  IS_TRUE(receivers[0] == nullptr && keyLookups[0] == nullptr && txCallbacks[7] == nullptr);
  END_IT
}

bool test_peers() {
  IT("keeps the peers in the order they came, with their roles and channels");
  start();
  uint8_t all = 0U;
  uint8_t encrypted = 0U;
  IS_EQUAL(esp_now_add_peer(peerA.data(), 1U, 6U, nullptr, 0U), 0);
  IS_EQUAL(esp_now_add_peer(peerB.data(), 2U, 7U, nullptr, 0U), 0);
  IS_EQUAL(esp_now_add_peer(peerC.data(), 3U, 8U, nullptr, 0U), 0);
  IS_EQUAL(esp_now_add_peer(peerB.data(), 2U, 7U, nullptr, 0U), -8);
  IS_EQUAL(esp_now_add_peer(nullptr, 2U, 7U, nullptr, 0U), -3);
  Mac other = macOf(9U);
  IS_EQUAL(esp_now_add_peer(other.data(), 4U, 7U, nullptr, 0U), -3);
  IS_EQUAL(esp_now_get_peer_role(peerB.data()), 2);
  IS_EQUAL(esp_now_get_peer_channel(peerC.data()), 8);
  IS_EQUAL(esp_now_set_peer_role(peerB.data(), 3U), 0);
  IS_EQUAL(esp_now_set_peer_role(peerB.data(), 4U), -3);
  IS_EQUAL(esp_now_set_peer_channel(peerB.data(), 11U), 0);
  IS_EQUAL(esp_now_get_peer_role(peerB.data()), 3);
  IS_EQUAL(esp_now_get_peer_channel(peerB.data()), 11);
  IS_EQUAL(esp_now_get_peer_role(other.data()), -6);
  IS_EQUAL(esp_now_del_peer(other.data()), -6);
  IS_EQUAL(memcmp(esp_now_fetch_peer(true), peerA.data(), 6), 0);
  IS_EQUAL(memcmp(esp_now_fetch_peer(false), peerB.data(), 6), 0);
  IS_EQUAL(memcmp(esp_now_fetch_peer(false), peerC.data(), 6), 0);
  IS_TRUE(esp_now_fetch_peer(false) == nullptr);
  IS_EQUAL(esp_now_get_cnt_info(&all, &encrypted), 0);
  IS_EQUAL(all, 3U);
  IS_EQUAL(encrypted, 0U);
  IS_EQUAL(esp_now_deinit(), 0);
  IS_EQUAL(allocations, 0);
  END_IT
}

bool test_removing_peers() {
  IT("removes the first, a middle and the last peer, and the one a walk stands on");
  start();
  for(uint8_t i = 1U; i <= 5U; i++) { (void)esp_now_add_peer(macOf(i).data(), 1U, 1U, nullptr, 0U); }
  (void)esp_now_fetch_peer(true);
  IS_EQUAL(esp_now_del_peer(macOf(2U).data()), 0);          // the walk's next one
  IS_EQUAL(esp_now_fetch_peer(false)[5], 3U);
  IS_EQUAL(esp_now_del_peer(macOf(1U).data()), 0);
  IS_EQUAL(esp_now_del_peer(macOf(5U).data()), 0);
  IS_EQUAL(esp_now_is_peer_exist(macOf(5U).data()), 0);
  IS_EQUAL(esp_now_add_peer(macOf(6U).data(), 1U, 1U, nullptr, 0U), 0);
  IS_EQUAL(esp_now_del_peer(esp_now_fetch_peer(true)), 0);  // by the address inside the peer itself
  IS_EQUAL(esp_now_fetch_peer(true)[5], 4U);
  IS_EQUAL(esp_now_fetch_peer(false)[5], 6U);
  IS_TRUE(esp_now_fetch_peer(false) == nullptr);
  (void)esp_now_deinit();
  IS_EQUAL(allocations, 0);
  END_IT
}

bool test_limits() {
  IT("holds 20 peers, 10 of them encrypted on a station and 6 with an access point");
  start();
  for(uint8_t i = 1U; i <= 10U; i++) { IS_EQUAL(esp_now_add_peer(macOf(i).data(), 1U, 1U, fipsKey.data(), 16U), 0); }
  const int32_t before = allocations;
  IS_EQUAL(esp_now_add_peer(macOf(11U).data(), 1U, 1U, fipsKey.data(), 16U), -7);
  IS_EQUAL(allocations, before);
  for(uint8_t i = 11U; i <= 20U; i++) { IS_EQUAL(esp_now_add_peer(macOf(i).data(), 1U, 1U, nullptr, 0U), 0); }
  IS_EQUAL(esp_now_set_peer_key(macOf(11U).data(), fipsKey.data(), 16U), -7);
  IS_EQUAL(esp_now_add_peer(macOf(21U).data(), 1U, 1U, nullptr, 0U), -7);
  (void)esp_now_deinit();
  IS_EQUAL(usedEntries(), 0U);
  start();
  setMode(2U, 1U);
  for(uint8_t i = 1U; i <= 6U; i++) { IS_EQUAL(esp_now_add_peer(macOf(i).data(), 1U, 1U, fipsKey.data(), 16U), 0); }
  IS_EQUAL(esp_now_add_peer(macOf(7U).data(), 1U, 1U, fipsKey.data(), 16U), -7);
  (void)esp_now_deinit();
  IS_EQUAL(allocations, 0);
  END_IT
}

bool test_failures_leave_nothing() {
  IT("leaves no peer, key or memory behind when memory or a key entry runs out");
  for(int32_t i = 1; i <= 2; i++) {
    start();
    failAllocation = i;
    IS_EQUAL(esp_now_add_peer(peerA.data(), 1U, 1U, fipsKey.data(), 16U), -2);
    IS_EQUAL(esp_now_is_peer_exist(peerA.data()), 0);
    IS_EQUAL(allocations, 0);
    (void)esp_now_deinit();
  }
  start();
  freeEntries = 0;
  IS_EQUAL(esp_now_add_peer(peerA.data(), 1U, 1U, fipsKey.data(), 16U), -7);
  IS_EQUAL(allocations, 0);
  uint8_t all = 1U;
  uint8_t encrypted = 1U;
  (void)esp_now_get_cnt_info(&all, &encrypted);
  IS_EQUAL(all + encrypted, 0);
  (void)esp_now_deinit();
  END_IT
}

bool test_key_encryption() {
  IT("installs a peer's key encrypted under the master key and gives the original back");
  start();
  Key out = {};
  IS_EQUAL(esp_now_encrypt_key(fipsKey.data(), fipsPlain.data(), out.data()), 0);
  IS_TRUE(out == fipsCipher);
  // The default master key is i * i; computed with OpenSSL's AES-128-ECB.
  const Key underDefault = { 0xb8, 0x53, 0xfa, 0xfe, 0x53, 0x02, 0x44, 0xed, 0xbd, 0xd3, 0xa9, 0x86, 0x48, 0x0b, 0xed, 0xcf };
  IS_EQUAL(esp_now_encrypt_key(nullptr, fipsPlain.data(), out.data()), 0);
  IS_TRUE(out == underDefault);
  IS_EQUAL(esp_now_set_kok(fipsKey.data(), 15U), -3);
  IS_EQUAL(esp_now_set_kok(fipsKey.data(), 16U), 0);
  IS_EQUAL(esp_now_add_peer(peerA.data(), 1U, 1U, fipsPlain.data(), 15U), -3);
  IS_EQUAL(esp_now_add_peer(peerA.data(), 1U, 1U, fipsPlain.data(), 16U), 0);
  IS_EQUAL(usedEntries(), 1U);
  IS_TRUE(onlyEntry().key == bytes(fipsCipher));
  IS_TRUE(onlyEntry().mac == bytes(peerA));
  uint8_t length = 15U;
  IS_EQUAL(esp_now_get_peer_key(peerA.data(), out.data(), &length), -3);
  length = 32U;
  IS_EQUAL(esp_now_get_peer_key(peerA.data(), out.data(), &length), 0);
  IS_EQUAL(length, 16U);
  IS_TRUE(out == fipsPlain);
  (void)esp_now_deinit();
  END_IT
}

bool test_no_key_in_freed_memory() {
  IT("gives no memory back with a key in it: a peer's, a pairing's temporary one or its lasting one");
  start();
  keysFreed = 0;
  IS_EQUAL(esp_now_set_kok(fipsKey.data(), 16U), 0);
  IS_EQUAL(esp_now_add_peer(peerA.data(), 1U, 1U, fipsPlain.data(), 16U), 0);
  IS_TRUE(onlyEntry().key == bytes(fipsCipher));
  IS_EQUAL(esp_now_del_peer(peerA.data()), 0);
  (void)esp_now_deinit();
  startPairing(1U);
  (void)simple_pair_ap_enter_announce_mode();
  (void)simple_pair_ap_start_negotiate();
  acknowledge(9, peerA, true);
  IS_TRUE(onlyEntry().key == bytes(fipsKey));
  simple_pair_deinit();
  IS_EQUAL(allocations, 0);
  IS_EQUAL(keysFreed, 0);
  END_IT
}

bool test_packet_number_start() {
  IT("starts a key's packet numbers at random, with room left before they wrap");
  uint64_t starts[2] = { 0U, 0U };
  for(uint64_t& number : starts) {                // the same key after each start
    start();
    (void)esp_now_add_peer(peerA.data(), 1U, 1U, fipsKey.data(), 16U);
    const uint8_t* const block = keyLookups[0](peerA.data());
    memcpy(&number, block + 0x90, sizeof(number));
    (void)esp_now_deinit();
  }
  IS_TRUE(starts[0] != 0U && starts[1] != 0U);
  IS_TRUE(starts[0] != starts[1]);
  IS_TRUE((starts[0] >> 46U) == 0U && (starts[1] >> 46U) == 0U);
  END_IT
}

bool test_changing_keys() {
  IT("gives a peer a key, another one and none, on the interface ESP-NOW uses");
  start();
  setMode(2U, 1U);
  uint8_t all = 0U;
  uint8_t encrypted = 0U;
  uint8_t length = 16U;
  Key out = {};
  (void)esp_now_add_peer(peerA.data(), 1U, 1U, nullptr, 0U);
  IS_EQUAL(esp_now_get_peer_key(peerA.data(), out.data(), &length), -9);
  IS_EQUAL(esp_now_set_peer_key(peerA.data(), nullptr, 0U), 0);
  IS_EQUAL(esp_now_set_peer_key(peerA.data(), fipsKey.data(), 16U), 0);
  IS_EQUAL(onlyEntry().interface, 1U);
  const Bytes first = onlyEntry().key;
  IS_EQUAL(esp_now_set_peer_key(peerA.data(), fipsPlain.data(), 16U), 0);
  IS_EQUAL(usedEntries(), 1U);
  IS_TRUE(onlyEntry().key != first);
  (void)esp_now_get_peer_key(peerA.data(), out.data(), &length);
  IS_TRUE(out == fipsPlain);
  (void)esp_now_get_cnt_info(&all, &encrypted);
  IS_EQUAL(encrypted, 1U);
  IS_EQUAL(esp_now_set_peer_key(peerA.data(), nullptr, 0U), 0);
  (void)esp_now_get_cnt_info(&all, &encrypted);
  IS_EQUAL(encrypted, 0U);
  IS_EQUAL(usedEntries(), 0U);
  (void)esp_now_deinit();
  IS_EQUAL(allocations, 0);
  END_IT
}

bool test_sending() {
  IT("sends to one peer or to all, encrypted for a peer with a key");
  start();
  Bytes data = { 'h', 'i' };
  IS_EQUAL(esp_now_send(nullptr, data.data(), 2), -6);
  (void)esp_now_add_peer(peerA.data(), 1U, 1U, fipsKey.data(), 16U);
  (void)esp_now_add_peer(peerB.data(), 1U, 1U, nullptr, 0U);
  IS_EQUAL(esp_now_send(peerA.data(), data.data(), 2), 0);
  IS_EQUAL(sent.size(), 1U);
  IS_TRUE(sent[0].vif == vifs[0]);
  IS_TRUE(sent[0].encrypted);
  IS_EQUAL(sent[0].callbackId, 7U);                                 // Also with no callback: 0 is the probe requests' number.
  IS_TRUE((sent[0].element == Bytes{ 221U, 7U, 0x18U, 0xfeU, 0x34U, 4U, 1U, 'h', 'i' }));
  (void)esp_now_register_send_cb(onStatus);
  IS_EQUAL(esp_now_send(nullptr, data.data(), 2), 0);
  IS_EQUAL(sent.size(), 3U);
  IS_TRUE(sent[1].to == bytes(peerA) && sent[2].to == bytes(peerB));
  IS_EQUAL(sent[2].callbackId, 7U);
  IS_FALSE(sent[2].encrypted);
  Bytes large(251U);
  IS_EQUAL(esp_now_send(peerB.data(), large.data(), 250), 0);
  IS_EQUAL(esp_now_send(peerB.data(), large.data(), 251), -3);
  IS_EQUAL(esp_now_send(peerB.data(), large.data(), 0), -3);
  IS_EQUAL(esp_now_send(peerB.data(), nullptr, 1), -3);
  sendResult = 1;
  IS_EQUAL(esp_now_send(peerB.data(), data.data(), 2), -5);
  sendResult = 0;
  (void)esp_now_set_self_role(0U);
  IS_EQUAL(esp_now_send(peerB.data(), data.data(), 2), -3);
  (void)esp_now_deinit();
  IS_EQUAL(allocations, 0);
  END_IT
}

bool test_interface_by_role() {
  IT("uses the access point as a slave or combo when both interfaces are up");
  start();
  uint8_t data = 1U;
  setMode(3U, 1U);
  (void)esp_now_set_self_role(2U);
  (void)esp_now_send(peerA.data(), &data, 1);
  IS_TRUE(sent.back().vif == vifs[1]);
  (void)esp_now_set_self_role(3U);
  (void)esp_now_send(peerA.data(), &data, 1);
  IS_TRUE(sent.back().vif == vifs[1]);
  setMode(3U, 0U);
  (void)esp_now_set_self_role(1U);
  (void)esp_now_send(peerA.data(), &data, 1);
  IS_TRUE(sent.back().vif == vifs[0]);
  (void)esp_now_deinit();
  END_IT
}

bool test_receiving() {
  IT("hands on a frame's data at every length and drops an element too short for its header");
  start();
  deliver(0U, peerA, { 1U });
  IS_EQUAL(esp_now_register_recv_cb(nullptr), -3);
  (void)esp_now_register_recv_cb(onReceive);
  for(const size_t length : { static_cast<size_t>(0U), static_cast<size_t>(1U), static_cast<size_t>(248U), static_cast<size_t>(249U), static_cast<size_t>(250U) }) {
    const Bytes data(length, 0x5aU);
    deliver(0U, peerA, data);
    IS_EQUAL(static_cast<size_t>(events.back().value), length);
    IS_TRUE(events.back().data == data);
    IS_TRUE(events.back().mac == bytes(peerA));
  }
  IS_EQUAL(events.size(), 5U);
  const Bytes shortElement = { 221U, 4U, 0x18U, 0xfeU, 0x34U, 4U };
  receivers[0](peerA.data(), shortElement.data(), 6U);
  IS_EQUAL(events.size(), 5U);
  (void)esp_now_unregister_recv_cb();
  deliver(0U, peerA, { 1U });
  IS_EQUAL(events.size(), 5U);
  (void)esp_now_deinit();
  END_IT
}

bool test_send_status() {
  IT("reports whether a frame was acknowledged");
  start();
  acknowledge(7, peerA, true);
  (void)esp_now_register_send_cb(onStatus);
  acknowledge(7, peerA, true);
  acknowledge(7, peerB, false);
  IS_EQUAL(events.size(), 2U);
  IS_TRUE(events[0].mac == bytes(peerA) && events[0].value == 0);
  IS_TRUE(events[1].mac == bytes(peerB) && events[1].value == 1);
  txCallbacks[7](nullptr);
  (void)esp_now_unregister_send_cb();
  acknowledge(7, peerB, false);
  IS_EQUAL(events.size(), 2U);
  (void)esp_now_deinit();
  END_IT
}

bool test_pairing_station() {
  IT("pairs as a station: request, confirmation under the temporary key, the lasting key taken over");
  startPairing(0U);
  IS_EQUAL(simple_pair_sta_start_negotiate(), -2);
  IS_EQUAL(simple_pair_sta_enter_scan_mode(), 0);
  IS_EQUAL(simple_pair_sta_start_negotiate(), 0);
  IS_TRUE((sent.back().element == Bytes{ 221U, 9U, 0x18U, 0xfeU, 0x34U, 5U, 1U, 2U, 1U, 0U, 0U }));
  IS_EQUAL(sent.back().callbackId, 9U);
  IS_FALSE(sent.back().encrypted);
  acknowledge(9, peerA, true);
  IS_EQUAL(armed.back()->timer_period, 120000U);
  deliver(1U, peerB, { 3U, 0U, 0U, 0U });                   // another sender's answer
  IS_EQUAL(simple_pair_get_state(), 3U);
  deliver(1U, peerA, { 3U, 0U, 0U, 0U });
  IS_TRUE((sent.back().element == Bytes{ 221U, 9U, 0x18U, 0xfeU, 0x34U, 5U, 1U, 4U, 1U, 0U, 1U }));
  IS_TRUE(sent.back().encrypted);
  IS_TRUE(onlyEntry().key == bytes(fipsKey));
  acknowledge(9, peerA, true);
  IS_EQUAL(simple_pair_get_state(), 5U);
  Bytes keyFrame = { 5U, 0U, 0U, 1U };
  deliver(1U, peerA, keyFrame);                             // no key in it
  IS_EQUAL(simple_pair_get_state(), 5U);
  const Bytes lasting = bytes(fipsCipher);
  keyFrame.insert(keyFrame.end(), lasting.begin(), lasting.end());
  deliver(1U, peerA, keyFrame);
  IS_EQUAL(simple_pair_get_state(), 6U);
  IS_EQUAL(usedEntries(), 0U);
  IS_EQUAL(events.size(), 0U);
  fireTimer();
  IS_EQUAL(events.size(), 1U);
  IS_EQUAL(events[0].value, 0);
  IS_EQUAL(simple_pair_get_state(), 0U);
  Mac mac = {};
  Key key = {};
  IS_EQUAL(simple_pair_get_peer_ref(mac.data(), nullptr, key.data()), 0);
  IS_TRUE(mac == peerA);
  IS_TRUE(key == fipsCipher);
  simple_pair_deinit();
  IS_EQUAL(allocations, 0);
  END_IT
}

bool test_pairing_access_point() {
  IT("pairs as an access point: the request reported, the acceptance, the lasting key sent");
  startPairing(1U);
  BcnEb_update = 0U;
  IS_EQUAL(simple_pair_ap_enter_announce_mode(), 0);
  IS_EQUAL(BcnEb_update, 1U);
  deliver(1U, peerA, { 2U, 1U, 0U, 0U });
  IS_EQUAL(events.back().value, 1);
  IS_EQUAL(simple_pair_ap_start_negotiate(), 0);
  IS_TRUE((sent.back().element == Bytes{ 221U, 9U, 0x18U, 0xfeU, 0x34U, 5U, 1U, 3U, 0U, 0U, 0U }));
  IS_TRUE(sent.back().vif == vifs[1]);
  acknowledge(9, peerA, true);
  IS_EQUAL(simple_pair_get_state(), 10U);
  IS_EQUAL(onlyEntry().interface, 1U);
  deliver(1U, peerA, { 4U, 1U, 0U, 1U });
  IS_EQUAL(sent.back().element.size(), 27U);
  IS_TRUE(Bytes(sent.back().element.begin() + 11, sent.back().element.end()) == bytes(fipsPlain));
  IS_TRUE(sent.back().encrypted);
  acknowledge(9, peerA, true);
  IS_EQUAL(usedEntries(), 0U);
  fireTimer();
  IS_EQUAL(events.back().value, 0);
  IS_EQUAL(events.size(), 2U);
  simple_pair_deinit();
  IS_EQUAL(allocations, 0);
  END_IT
}

bool test_pairing_refused() {
  IT("refuses as an access point and reports a refusal as a station");
  startPairing(1U);
  (void)simple_pair_ap_enter_announce_mode();
  IS_EQUAL(simple_pair_ap_refuse_negotiate(), 0);
  IS_TRUE((sent.back().element == Bytes{ 221U, 9U, 0x18U, 0xfeU, 0x34U, 5U, 1U, 3U, 1U, 0U, 0U }));
  acknowledge(9, peerA, true);
  IS_EQUAL(simple_pair_get_state(), 0U);
  simple_pair_deinit();
  startPairing(0U);
  (void)simple_pair_sta_enter_scan_mode();
  (void)simple_pair_sta_start_negotiate();
  acknowledge(9, peerA, true);
  deliver(1U, peerA, { 3U, 1U, 0U, 0U });
  IS_EQUAL(events.back().value, 2);
  IS_EQUAL(simple_pair_get_state(), 0U);
  simple_pair_deinit();
  END_IT
}

bool test_pairing_resends() {
  IT("sends an unacknowledged frame three times more, then gives up");
  startPairing(0U);
  (void)simple_pair_sta_enter_scan_mode();
  (void)simple_pair_sta_start_negotiate();
  for(size_t i = 0U; i < 3U; i++) {
    acknowledge(9, peerA, false);
    IS_EQUAL(armed.back()->timer_period, 500U);
    fireTimer();
    IS_EQUAL(sent.size(), i + 2U);
  }
  acknowledge(9, peerA, false);
  fireTimer();
  IS_EQUAL(sent.size(), 4U);
  IS_EQUAL(events.back().value, 4);
  IS_EQUAL(simple_pair_get_state(), 0U);
  sendResult = 1;                                           // the frame does not even leave
  (void)simple_pair_sta_enter_scan_mode();
  IS_EQUAL(simple_pair_sta_start_negotiate(), -2);
  sendResult = 0;
  fireTimer();
  IS_EQUAL(sent.size(), 5U);
  simple_pair_deinit();
  END_IT
}

bool test_pairing_early_answers() {
  IT("takes an answer that comes before the report of the frame it answers, and then not that report for the next one's");
  startPairing(0U);
  (void)simple_pair_sta_enter_scan_mode();
  (void)simple_pair_sta_start_negotiate();
  deliver(1U, peerA, { 3U, 0U, 0U, 0U });
  IS_EQUAL(simple_pair_get_state(), 4U);
  acknowledge(9, peerA, true);                              // of the request
  IS_EQUAL(simple_pair_get_state(), 4U);
  Bytes keyFrame = { 5U, 0U, 0U, 1U };
  const Bytes lasting = bytes(fipsCipher);
  keyFrame.insert(keyFrame.end(), lasting.begin(), lasting.end());
  deliver(1U, peerA, keyFrame);
  IS_EQUAL(simple_pair_get_state(), 6U);
  acknowledge(9, peerA, true);                              // of the confirmation
  IS_EQUAL(simple_pair_get_state(), 6U);
  IS_EQUAL(events.size(), 0U);
  fireTimer();
  IS_EQUAL(events.back().value, 0);
  (void)simple_pair_sta_enter_scan_mode();
  (void)simple_pair_sta_start_negotiate();
  acknowledge(9, peerA, false);                             // only the acknowledgment was lost
  deliver(1U, peerA, { 3U, 0U, 0U, 0U });
  acknowledge(9, peerA, true);
  IS_EQUAL(simple_pair_get_state(), 5U);
  simple_pair_deinit();
  END_IT
}

bool test_pairing_late_reports() {
  IT("takes no report of an earlier pairing's frame for its own");
  startPairing(1U);
  (void)simple_pair_ap_enter_announce_mode();
  (void)simple_pair_ap_start_negotiate();
  acknowledge(9, peerA, true);
  deliver(1U, peerA, { 4U, 1U, 0U, 1U });
  IS_EQUAL(simple_pair_get_state(), 11U);                   // the lasting key goes out, and then:
  (void)simple_pair_ap_enter_announce_mode();
  (void)simple_pair_ap_start_negotiate();
  acknowledge(9, peerA, true);                              // of that key
  IS_EQUAL(simple_pair_get_state(), 9U);
  acknowledge(9, peerA, true);
  IS_EQUAL(simple_pair_get_state(), 10U);
  (void)simple_pair_state_reset();
  (void)simple_pair_ap_enter_announce_mode();
  (void)simple_pair_ap_start_negotiate();
  (void)simple_pair_state_reset();
  acknowledge(9, peerA, true);                              // while there is no pairing
  IS_EQUAL(events.size(), 0U);
  simple_pair_deinit();
  END_IT
}

bool test_pairing_errors() {
  IT("ends on a timeout, a step out of order, a key already there and a missing entry");
  startPairing(0U);
  (void)simple_pair_sta_enter_scan_mode();
  (void)simple_pair_sta_start_negotiate();
  acknowledge(9, peerA, true);
  fireTimer();
  IS_EQUAL(events.back().value, 3);
  (void)simple_pair_sta_enter_scan_mode();
  (void)simple_pair_sta_start_negotiate();
  IS_EQUAL(simple_pair_sta_start_negotiate(), -1);
  fireTimer();
  IS_EQUAL(events.back().value, 7);
  deliver(1U, peerB, { 2U, 1U, 0U, 0U });                   // a request to a station
  IS_EQUAL(events.back().value, 7);
  IS_TRUE(events.back().mac == bytes(peerB));
  (void)simple_pair_sta_enter_scan_mode();
  (void)simple_pair_sta_start_negotiate();
  acknowledge(9, peerA, true);
  entries[10] = { true, 0U, bytes(peerA), {} };
  size_t before = sent.size();
  deliver(1U, peerA, { 3U, 0U, 0U, 0U });
  IS_EQUAL(sent.size(), before);                            // no confirmation without the temporary key
  fireTimer();
  IS_EQUAL(events.back().value, 6);
  entries[10].used = false;
  (void)simple_pair_sta_enter_scan_mode();
  (void)simple_pair_sta_start_negotiate();
  acknowledge(9, peerA, true);
  freeEntries = 0;
  before = sent.size();
  deliver(1U, peerA, { 3U, 0U, 0U, 0U });
  IS_EQUAL(sent.size(), before);
  fireTimer();
  IS_EQUAL(events.back().value, 5);
  const Bytes shortElement = { 221U, 5U, 0x18U, 0xfeU, 0x34U, 5U, 1U };
  receivers[1](peerA.data(), shortElement.data(), 7U);
  simple_pair_deinit();
  IS_EQUAL(allocations, 0);
  END_IT
}

bool test_pairing_stranger() {
  IT("times out as an access point although a stranger keeps asking");
  startPairing(1U);
  (void)simple_pair_ap_enter_announce_mode();
  (void)simple_pair_ap_start_negotiate();
  acknowledge(9, peerA, true);
  IS_EQUAL(simple_pair_get_state(), 10U);
  deliver(1U, peerB, { 2U, 1U, 0U, 0U });
  IS_TRUE(events.back().mac == bytes(peerB));
  IS_EQUAL(armed.size(), 1U);
  fireTimer();
  IS_EQUAL(events.back().value, 3);
  IS_EQUAL(simple_pair_get_state(), 0U);
  IS_EQUAL(usedEntries(), 0U);
  simple_pair_deinit();
  END_IT
}

bool test_pairing_out_of_turn_station() {
  IT("as a station takes no frame out of turn: the lasting key stays, and so does the pairing");
  Bytes forged = { 5U, 0U, 0U, 1U };
  forged.insert(forged.end(), 16U, 0x66U);
  startPairing(0U);
  Key key = {};
  (void)simple_pair_sta_enter_scan_mode();
  deliver(1U, peerA, { 3U, 0U, 0U, 0U });                   // an answer nobody asked for
  deliver(1U, peerA, forged);
  IS_EQUAL(simple_pair_get_state(), 1U);
  (void)simple_pair_sta_start_negotiate();
  deliver(1U, peerA, forged);
  IS_EQUAL(simple_pair_get_state(), 2U);
  acknowledge(9, peerA, true);
  deliver(1U, peerA, forged);
  IS_EQUAL(simple_pair_get_state(), 3U);
  IS_EQUAL(armed.size(), 1U);
  IS_EQUAL(armed.back()->timer_period, 120000U);
  deliver(1U, peerA, { 3U, 0U, 0U, 0U });
  acknowledge(9, peerA, true);
  deliver(1U, peerA, { 3U, 1U, 0U, 0U });                   // refused after all
  IS_EQUAL(simple_pair_get_state(), 5U);
  Bytes keyFrame = { 5U, 0U, 0U, 1U };
  const Bytes lasting = bytes(fipsCipher);
  keyFrame.insert(keyFrame.end(), lasting.begin(), lasting.end());
  deliver(1U, peerA, keyFrame);
  deliver(1U, peerA, forged);                               // the temporary key is gone: anybody can send it
  fireTimer();
  IS_EQUAL(events.size(), 1U);
  IS_EQUAL(events[0].value, 0);
  deliver(1U, peerA, forged);
  IS_EQUAL(armed.size(), 0U);
  IS_EQUAL(simple_pair_get_peer_ref(nullptr, nullptr, key.data()), 0);
  IS_TRUE(key == fipsCipher);
  simple_pair_deinit();
  END_IT
}

bool test_pairing_out_of_turn_access_point() {
  IT("as an access point takes no confirmation out of turn, of either kind");
  for(uint8_t flag = 0U; flag <= 1U; flag++) {
    const Bytes confirmation = { 4U, flag, 0U, 1U };
    startPairing(1U);
    (void)simple_pair_ap_enter_announce_mode();
    deliver(1U, peerA, confirmation);
    IS_EQUAL(simple_pair_get_state(), 7U);
    (void)simple_pair_ap_start_negotiate();
    deliver(1U, peerA, confirmation);
    IS_EQUAL(simple_pair_get_state(), 9U);
    acknowledge(9, peerA, true);
    deliver(1U, peerA, { 4U, 1U, 0U, 1U });
    acknowledge(9, peerA, true);
    IS_EQUAL(simple_pair_get_state(), 12U);
    deliver(1U, peerA, confirmation);
    fireTimer();
    IS_EQUAL(events.size(), 1U);
    IS_EQUAL(events[0].value, 0);
    simple_pair_deinit();
  }
  END_IT
}

bool test_pairing_start_and_stop() {
  IT("starts once, stops with a key installed, and undoes a failed start");
  startPairing(1U);
  IS_EQUAL(simple_pair_init(), -1);
  IS_EQUAL(simple_pair_sta_start_negotiate(), -1);
  (void)simple_pair_ap_enter_announce_mode();
  (void)simple_pair_ap_start_negotiate();
  acknowledge(9, peerA, true);
  IS_EQUAL(usedEntries(), 1U);
  simple_pair_deinit();
  IS_EQUAL(usedEntries(), 0U);
  IS_EQUAL(armed.size(), 0U);
  IS_EQUAL(allocations, 0);
  IS_EQUAL(Espnow::field<uint64_t>(g_ic, 0x1e0), 0U);
  IS_EQUAL(simple_pair_ap_start_negotiate(), -2);
  IS_EQUAL(simple_pair_set_peer_ref(peerA.data(), fipsKey.data(), nullptr), -1);
  for(int32_t i = 1; i <= 2; i++) {
    failAllocation = i;
    IS_EQUAL(simple_pair_init(), -1 - i);
    IS_EQUAL(allocations, 0);
  }
  for(int32_t i = 1; i <= 3; i++) {
    failRegistration = i;
    IS_EQUAL(simple_pair_init(), -3 - i);
    IS_EQUAL(allocations, 0);
    IS_TRUE(receivers[1] == nullptr && keyLookups[1] == nullptr && txCallbacks[9] == nullptr);
    failRegistration = i;
    IS_TRUE(esp_now_init() != 0);
    IS_EQUAL(esp_now_deinit(), -1);               // it does not run
    IS_TRUE(receivers[0] == nullptr && keyLookups[0] == nullptr && txCallbacks[7] == nullptr);
  }
  IS_EQUAL(simple_pair_init(), 0);
  (void)simple_pair_ap_enter_announce_mode();
  IS_EQUAL(simple_pair_ap_start_negotiate(), -3);
  simple_pair_deinit();
  END_IT
}

bool test_require_protection() {
  IT("asks for protected frames alone from ESP-NOW's peers, and leaves simple pair's rule as it is");
  Espnow::requireProtection(true);
  IS_TRUE(protectedOnly[0]);
  IS_TRUE(protectedOnly[1]);
  Espnow::requireProtection(false);
  IS_FALSE(protectedOnly[0]);
  IS_TRUE(protectedOnly[1]);
  END_IT
}

bool test_wrong_arguments() {
  IT("refuses a call without an address, a place for the answer or a role there is, and one for a stranger");
  start();
  uint8_t key[16] = { 0U };
  uint8_t length = sizeof(key);
  uint8_t count = 0U;
  IS_EQUAL(esp_now_add_peer(peerA.data(), 1U, 1U, fipsKey.data(), 16U), 0);
  const int32_t argument = esp_now_add_peer(nullptr, 1U, 1U, nullptr, 0U);
  IS_TRUE(argument != 0);
  IS_EQUAL(esp_now_register_recv_cb(nullptr), argument);
  IS_EQUAL(esp_now_register_send_cb(nullptr), argument);
  IS_EQUAL(esp_now_set_self_role(4U), argument);
  IS_EQUAL(esp_now_get_self_role(), 3);
  IS_EQUAL(esp_now_del_peer(nullptr), argument);
  IS_EQUAL(esp_now_get_cnt_info(nullptr, &count), argument);
  IS_EQUAL(esp_now_get_cnt_info(&count, nullptr), argument);
  IS_EQUAL(esp_now_set_peer_role(nullptr, 1U), argument);
  IS_EQUAL(esp_now_set_peer_role(peerA.data(), 4U), argument);
  IS_EQUAL(esp_now_get_peer_role(nullptr), argument);
  IS_EQUAL(esp_now_set_peer_channel(nullptr, 1U), argument);
  IS_EQUAL(esp_now_get_peer_channel(nullptr), argument);
  IS_EQUAL(esp_now_set_peer_key(nullptr, fipsKey.data(), 16U), argument);
  IS_EQUAL(esp_now_set_peer_key(peerA.data(), fipsKey.data(), 15U), argument);
  IS_EQUAL(esp_now_get_peer_key(nullptr, key, &length), argument);
  IS_EQUAL(esp_now_get_peer_key(peerA.data(), nullptr, &length), argument);
  IS_EQUAL(esp_now_get_peer_key(peerA.data(), key, nullptr), argument);
  IS_EQUAL(esp_now_set_kok(nullptr, 16U), argument);
  IS_EQUAL(esp_now_is_peer_exist(nullptr), 0);

  const int32_t stranger = esp_now_del_peer(peerB.data());
  IS_TRUE(stranger != 0 && stranger != argument);
  IS_EQUAL(esp_now_set_peer_role(peerB.data(), 1U), stranger);
  IS_EQUAL(esp_now_get_peer_role(peerB.data()), stranger);
  IS_EQUAL(esp_now_set_peer_channel(peerB.data(), 1U), stranger);
  IS_EQUAL(esp_now_get_peer_channel(peerB.data()), stranger);
  IS_EQUAL(esp_now_set_peer_key(peerB.data(), fipsKey.data(), 16U), stranger);
  IS_EQUAL(esp_now_get_peer_key(peerB.data(), key, &length), stranger);
  IS_EQUAL(esp_now_is_peer_exist(peerB.data()), 0);
  IS_EQUAL(esp_now_is_peer_exist(peerA.data()), 1);

  setMode(0U, 0U);
  IS_TRUE(esp_now_send(peerA.data(), key, 1) != 0);
  setMode(1U, 0U);
  failAllocation = 1;
  IS_TRUE(esp_now_send(peerA.data(), key, 1) != 0);
  IS_EQUAL(sent.size(), 0U);
  IS_EQUAL(esp_now_send(peerA.data(), key, 1), 0);
  (void)esp_now_deinit();
  END_IT
}

bool test_removal_beside_a_walk() {
  IT("leaves a walk where it stands when another peer is removed");
  start();
  for(Mac* peer : { &peerA, &peerB, &peerC }) { (void)esp_now_add_peer(peer->data(), 1U, 1U, nullptr, 0U); }
  IS_TRUE(memcmp(esp_now_fetch_peer(true), peerA.data(), 6) == 0);
  IS_EQUAL(esp_now_del_peer(peerA.data()), 0);
  const uint8_t* const next = esp_now_fetch_peer(false);
  IS_TRUE(next != nullptr && memcmp(next, peerB.data(), 6) == 0);
  (void)esp_now_fetch_peer(true);
  IS_EQUAL(esp_now_add_peer(peerA.data(), 1U, 1U, nullptr, 0U), 0);
  IS_EQUAL(esp_now_del_peer(peerA.data()), 0);              // the last one; the walk stands on the one before
  const uint8_t* const last = esp_now_fetch_peer(false);
  IS_TRUE(last != nullptr && memcmp(last, peerC.data(), 6) == 0);
  (void)esp_now_deinit();
  END_IT
}

bool test_pairing_without_it() {
  IT("answers every pairing call with an error before the start, and runs without a status callback");
  resetStack();
  uint8_t out[16] = { 0U };
  IS_TRUE(simple_pair_state_reset() != 0);
  IS_TRUE(simple_pair_sta_enter_scan_mode() != 0);
  IS_TRUE(simple_pair_sta_start_negotiate() != 0);
  IS_TRUE(simple_pair_set_peer_ref(peerA.data(), fipsKey.data(), nullptr) != 0);
  IS_TRUE(simple_pair_get_peer_ref(out, nullptr, nullptr) != 0);
  IS_TRUE(register_simple_pair_status_cb(onStatus) != 0);
  unregister_simple_pair_status_cb();
  IS_EQUAL(simple_pair_get_state(), 0U);

  IS_EQUAL(simple_pair_init(), 0);
  IS_TRUE(simple_pair_set_peer_ref(nullptr, fipsKey.data(), nullptr) != 0);
  IS_TRUE(simple_pair_set_peer_ref(peerA.data(), nullptr, nullptr) != 0);
  IS_EQUAL(simple_pair_sta_enter_scan_mode(), 0);
  IS_TRUE(simple_pair_sta_start_negotiate() != 0);        // no peer yet
  IS_EQUAL(sent.size(), 0U);
  IS_EQUAL(simple_pair_set_peer_ref(peerA.data(), fipsKey.data(), fipsPlain.data()), 0);
  IS_EQUAL(simple_pair_set_peer_ref(peerA.data(), fipsKey.data(), nullptr), 0);
  IS_EQUAL(simple_pair_get_peer_ref(nullptr, nullptr, out), 0);
  IS_TRUE(memcmp(out, fipsPlain.data(), 16) == 0);        // the lasting key given before stays
  IS_EQUAL(simple_pair_get_peer_ref(nullptr, out, nullptr), 0);
  IS_TRUE(memcmp(out, fipsKey.data(), 16) == 0);
  IS_EQUAL(simple_pair_get_peer_ref(nullptr, nullptr, nullptr), 0);
  IS_EQUAL(simple_pair_sta_start_negotiate(), 0);
  deliver(1U, peerA, { 3U, 1U, 0U, 0U });                 // refused, with nobody to tell
  IS_EQUAL(simple_pair_get_state(), 0U);
  IS_EQUAL(register_simple_pair_status_cb(onStatus), 0);
  unregister_simple_pair_status_cb();
  IS_EQUAL(simple_pair_sta_enter_scan_mode(), 0);
  IS_EQUAL(simple_pair_sta_start_negotiate(), 0);
  deliver(1U, peerA, { 3U, 1U, 0U, 0U });
  IS_EQUAL(events.size(), 0U);
  simple_pair_deinit();
  END_IT
}

bool test_pairing_steps() {
  IT("enters a scan or an announcement from the idle state alone, and no state past the last");
  startPairing(0U);
  IS_EQUAL(simple_pair_enter_state(1U), 0);
  IS_TRUE(simple_pair_enter_state(1U) != 0);
  IS_EQUAL(simple_pair_get_state(), 1U);
  IS_EQUAL(simple_pair_enter_state(100U), 0);
  IS_EQUAL(simple_pair_get_state(), 1U);
  simple_pair_deinit();
  END_IT
}

bool test_pairing_unknown_frames() {
  IT("takes no frame number below the request or above the key, and no request without its flag");
  startPairing(1U);
  IS_EQUAL(simple_pair_ap_enter_announce_mode(), 0);
  for(const uint8_t frame : { 0U, 1U, 6U, 255U }) { deliver(1U, peerA, { frame, 1U, 0U, 0U }); }
  deliver(1U, peerA, { 2U, 0U, 0U, 0U });
  IS_EQUAL(events.size(), 0U);
  deliver(1U, peerA, { 2U, 1U, 0U, 0U });
  IS_EQUAL(events.size(), 1U);
  simple_pair_deinit();
  END_IT
}

bool test_pairing_foreign_reports() {
  IT("takes no report of another peer's frame or without its control words, and decides nothing before an announcement");
  startPairing(1U);
  (void)simple_pair_ap_enter_announce_mode();
  (void)simple_pair_state_reset();
  IS_TRUE(simple_pair_ap_start_negotiate() != 0);           // nobody asked
  IS_EQUAL(sent.size(), 0U);
  (void)simple_pair_ap_enter_announce_mode();
  (void)simple_pair_ap_start_negotiate();
  (void)simple_pair_ap_enter_announce_mode();
  (void)simple_pair_set_peer_ref(peerB.data(), fipsKey.data(), fipsPlain.data());
  (void)simple_pair_ap_start_negotiate();
  acknowledge(9, peerA, true);                              // the same frame, to the peer before
  IS_EQUAL(simple_pair_get_state(), 9U);
  alignas(8) uint8_t m[64] = { 0U };
  uint8_t header[80] = { 0U };
  memcpy(header + 4, peerB.data(), 6);
  memcpy(header + 32, sent.back().element.data(), sent.back().element.size());
  const uint8_t* const pointer = header;
  memcpy(m + 0x10, &pointer, sizeof(pointer));
  txCallbacks[9](m);
  IS_EQUAL(simple_pair_get_state(), 9U);
  acknowledge(9, peerB, true);
  IS_EQUAL(simple_pair_get_state(), 10U);
  simple_pair_deinit();
  END_IT
}

bool test_refusal_without_a_peer() {
  IT("can refuse without the keys of a peer, but not accept");
  resetStack();
  setMode(2U, 1U);
  (void)simple_pair_init();
  (void)simple_pair_ap_enter_announce_mode();
  IS_TRUE(simple_pair_ap_start_negotiate() != 0);
  IS_EQUAL(sent.size(), 0U);
  IS_EQUAL(simple_pair_ap_refuse_negotiate(), 0);
  IS_EQUAL(sent.size(), 1U);
  simple_pair_deinit();
  END_IT
}

int main() {
  test_not_running();
  test_peers();
  test_removing_peers();
  test_limits();
  test_failures_leave_nothing();
  test_key_encryption();
  test_no_key_in_freed_memory();
  test_packet_number_start();
  test_changing_keys();
  test_sending();
  test_interface_by_role();
  test_receiving();
  test_require_protection();
  test_send_status();
  test_pairing_station();
  test_pairing_access_point();
  test_pairing_refused();
  test_pairing_resends();
  test_pairing_early_answers();
  test_pairing_late_reports();
  test_pairing_errors();
  test_pairing_stranger();
  test_pairing_out_of_turn_station();
  test_pairing_out_of_turn_access_point();
  test_pairing_start_and_stop();
  test_wrong_arguments();
  test_removal_beside_a_walk();
  test_pairing_without_it();
  test_pairing_steps();
  test_pairing_unknown_frames();
  test_pairing_foreign_reports();
  test_refusal_without_a_peer();
  FINISH
}
