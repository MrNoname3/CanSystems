// The SDK's libespnow manatick.o, in source. A peer's CCMP key is not the key the application
// gives but that key encrypted under the master key (the SDK's "kok"), so two devices need the
// same master key as well. ESP-NOW has slot 0 of the vendor action frames' receive and key
// callbacks, and transmit callback 7.

#include "esp8266EspnowPeers.hpp"

#include <bearssl/bearssl.h>
#include <pgmspace.h>

#include "esp8266EspnowKey.hpp"
#include "esp8266EspnowSdk.hpp"

namespace {

  using Espnow::VendorKey::keyLength;

  struct Peer {
    Peer* previous;
    Peer* next;
    uint8_t* key;                                 // null: not encrypted
    uint8_t mac[6];
    uint8_t role;
    uint8_t interface;                            // the one its key is installed on
    uint8_t channel;
  };

  struct State {
    Peer* first;
    Peer* last;
    Peer* cursor;                                 // what fetch() gives next
    Espnow::Peers::ReceiveCallback received;
    Espnow::Peers::SendCallback sent;
    uint8_t masterKey[keyLength];
    uint8_t all;
    uint8_t encrypted;
    uint8_t selfRole;
  };

  constexpr uint32_t vendorSlot = 0U;
  constexpr int32_t txCallbackId = Esp8266Pp::txCallbackEspnow;
  constexpr uint8_t elementHeader = 7U;           // id, length, OUI, type, version
  constexpr uint8_t elementOverhead = 5U;         // what of it the element's length counts

  alignas(4) const char sourceFile[] PROGMEM = "esp8266EspnowPeers.cpp";

  State state;

  Peer* find(const uint8_t* mac) {
    if(mac == nullptr) { return nullptr; }
    for(Peer* peer = state.first; peer != nullptr; peer = peer->next) {
      if(memcmp(peer->mac, mac, sizeof(peer->mac)) == 0) { return peer; }
    }
    return nullptr;
  }

  // With both interfaces up, the role decides which one ESP-NOW uses.
  uint8_t ownInterface() {
    const uint8_t mode = Espnow::operatingMode();
    const bool accessPoint = mode == 2U || (mode == 3U && (state.selfRole == Espnow::Peers::roleSlave || state.selfRole == Espnow::Peers::roleCombo));
    return accessPoint ? Espnow::accessPointInterface : Espnow::stationInterface;
  }

  int32_t installKey(Peer& peer, const uint8_t* key) {
    const uint8_t limit = (Espnow::operatingMode() == 1U) ? 10U : 6U;
    if(state.encrypted >= limit) { return Espnow::Peers::errorFull; }
    uint8_t installed[keyLength];
    Espnow::Peers::encryptKey(nullptr, key, installed);
    peer.interface = ownInterface();
    const Espnow::VendorKey::Result result = Espnow::VendorKey::install(peer.key, peer.interface, peer.mac, installed);
    Espnow::VendorKey::wipe(installed, sizeof(installed));
    if(result == Espnow::VendorKey::Result::noMemory) { return Espnow::Peers::errorNoMemory; }
    if(result == Espnow::VendorKey::Result::noEntry) { return Espnow::Peers::errorFull; }
    state.encrypted++;
    return 0;
  }

  void removeKey(Peer& peer) {
    if(peer.key == nullptr) { return; }
    Espnow::VendorKey::remove(peer.key);
    state.encrypted--;
  }

  void removePeer(Peer* peer) {
    if(state.cursor == peer) { state.cursor = peer->next; }
    if(peer->previous != nullptr) {
      peer->previous->next = peer->next;
    } else {
      state.first = peer->next;
    }
    if(peer->next != nullptr) {
      peer->next->previous = peer->previous;
    } else {
      state.last = peer->previous;
    }
    removeKey(*peer);
    vPortFree(peer, sourceFile, __LINE__);
    state.all--;
  }

  // The data's length comes from the element: the one passed along is 8 bits wide and wraps for
  // the two longest frames.
  void receive(const uint8_t* address, const uint8_t* element, uint8_t /*length*/) {
    if(state.received == nullptr || element[1] < elementOverhead) { return; }
    state.received(const_cast<uint8_t*>(address), const_cast<uint8_t*>(element) + elementHeader, static_cast<uint8_t>(element[1] - elementOverhead));
  }

  // cppcheck-suppress constParameterCallback ; the SDK's callback type
  void transmitted(void* m) {
    const int32_t acknowledged = Espnow::acknowledged(m);
    if(state.sent == nullptr || acknowledged < 0) { return; }
    state.sent(Espnow::field<uint8_t*>(m, 0x10) + 4, (acknowledged == 1) ? 0U : 1U);
  }

  uint8_t* keyOf(const uint8_t* address) {
    const Peer* const peer = find(address);
    return (peer == nullptr) ? nullptr : peer->key;
  }

}  // namespace

namespace Espnow::Peers {

  int32_t init() {
    if(register_ieee80211_action_vendor_spec_cb(vendorSlot, receive) != 0) { return errorSend; }
    if(ppRegisterTxCallback(transmitted, txCallbackId) != 0) {
      unregister_ieee80211_action_vendor_spec_cb(vendorSlot);
      return errorSend;
    }
    if(register_ieee80211_action_vendor_get_key_cb(vendorSlot, keyOf) != 0) {
      unregister_ieee80211_action_vendor_spec_cb(vendorSlot);
      (void)ppUnregisterTxCallback(txCallbackId);
      return errorSend;
    }
    state = State();
    for(uint8_t i = 0U; i < keyLength; i++) { state.masterKey[i] = static_cast<uint8_t>(i * i); }
    return 0;
  }

  void deinit() {
    unregister_ieee80211_action_vendor_spec_cb(vendorSlot);
    (void)ppUnregisterTxCallback(txCallbackId);
    unregister_ieee80211_action_vendor_get_key_cb(vendorSlot);
    while(state.first != nullptr) { removePeer(state.first); }
    state = State();
  }

  int32_t setReceiveCallback(ReceiveCallback callback) {
    if(callback == nullptr) { return errorArgument; }
    state.received = callback;
    return 0;
  }

  void clearReceiveCallback() { state.received = nullptr; }

  int32_t setSendCallback(SendCallback callback) {
    if(callback == nullptr) { return errorArgument; }
    state.sent = callback;
    return 0;
  }

  void clearSendCallback() { state.sent = nullptr; }

  int32_t setSelfRole(uint8_t role) {
    if(role >= roleCount) { return errorArgument; }
    state.selfRole = role;
    return 0;
  }

  uint8_t selfRole() { return state.selfRole; }

  int32_t add(const uint8_t* mac, uint8_t role, uint8_t channel, const uint8_t* key, uint8_t length) {
    if(mac == nullptr || role >= roleCount || (key != nullptr && length != keyLength)) { return errorArgument; }
    if(state.all >= maxPeers) { return errorFull; }
    if(find(mac) != nullptr) { return errorExists; }
    Peer* const peer = static_cast<Peer*>(pvPortZalloc(sizeof(Peer), sourceFile, __LINE__));
    if(peer == nullptr) { return errorNoMemory; }
    memcpy(peer->mac, mac, sizeof(peer->mac));
    peer->role = role;
    peer->channel = channel;
    const int32_t result = (key == nullptr) ? 0 : installKey(*peer, key);
    if(result != 0) {
      vPortFree(peer, sourceFile, __LINE__);
      return result;
    }
    peer->previous = state.last;
    if(state.last != nullptr) {
      state.last->next = peer;
    } else {
      state.first = peer;
    }
    state.last = peer;
    state.all++;
    return 0;
  }

  int32_t remove(const uint8_t* mac) {
    if(mac == nullptr) { return errorArgument; }
    Peer* const peer = find(mac);
    if(peer == nullptr) { return errorUnknownPeer; }
    removePeer(peer);
    return 0;
  }

  bool exists(const uint8_t* mac) { return find(mac) != nullptr; }

  uint8_t* fetch(bool restart) {
    Peer* const peer = restart ? state.first : state.cursor;
    state.cursor = (peer == nullptr) ? nullptr : peer->next;
    return (peer == nullptr) ? nullptr : peer->mac;
  }

  int32_t count(uint8_t* all, uint8_t* encrypted) {
    if(all == nullptr || encrypted == nullptr) { return errorArgument; }
    *all = state.all;
    *encrypted = state.encrypted;
    return 0;
  }

  int32_t setRole(const uint8_t* mac, uint8_t role) {
    if(mac == nullptr || role >= roleCount) { return errorArgument; }
    Peer* const peer = find(mac);
    if(peer == nullptr) { return errorUnknownPeer; }
    peer->role = role;
    return 0;
  }

  int32_t getRole(const uint8_t* mac) {
    if(mac == nullptr) { return errorArgument; }
    const Peer* const peer = find(mac);
    return (peer == nullptr) ? static_cast<int32_t>(errorUnknownPeer) : peer->role;
  }

  int32_t setChannel(const uint8_t* mac, uint8_t channel) {
    if(mac == nullptr) { return errorArgument; }
    Peer* const peer = find(mac);
    if(peer == nullptr) { return errorUnknownPeer; }
    peer->channel = channel;
    return 0;
  }

  int32_t getChannel(const uint8_t* mac) {
    if(mac == nullptr) { return errorArgument; }
    const Peer* const peer = find(mac);
    return (peer == nullptr) ? static_cast<int32_t>(errorUnknownPeer) : peer->channel;
  }

  int32_t setKey(const uint8_t* mac, const uint8_t* key, uint8_t length) {
    if(mac == nullptr || (key != nullptr && length != keyLength)) { return errorArgument; }
    Peer* const peer = find(mac);
    if(peer == nullptr) { return errorUnknownPeer; }
    if(key == nullptr) {
      removeKey(*peer);
      return 0;
    }
    if(peer->key == nullptr) { return installKey(*peer, key); }
    uint8_t installed[keyLength];
    encryptKey(nullptr, key, installed);
    VendorKey::replace(peer->key, peer->interface, peer->mac, installed);
    VendorKey::wipe(installed, sizeof(installed));
    return 0;
  }

  int32_t getKey(const uint8_t* mac, uint8_t* key, uint8_t* length) {
    if(mac == nullptr || key == nullptr || length == nullptr || *length < keyLength) { return errorArgument; }
    const Peer* const peer = find(mac);
    if(peer == nullptr) { return errorUnknownPeer; }
    if(peer->key == nullptr) { return errorNoKey; }
    br_aes_ct_cbcdec_keys aes;
    uint8_t iv[keyLength] = { 0U };
    br_aes_ct_cbcdec_init(&aes, state.masterKey, keyLength);
    memcpy(key, VendorKey::bytes(peer->key), keyLength);
    br_aes_ct_cbcdec_run(&aes, iv, key, keyLength);
    VendorKey::wipe(&aes, sizeof(aes));
    VendorKey::wipe(iv, sizeof(iv));
    *length = keyLength;
    return 0;
  }

  int32_t setMasterKey(const uint8_t* key, uint8_t length) {
    if(key == nullptr || length != keyLength) { return errorArgument; }
    memcpy(state.masterKey, key, keyLength);
    return 0;
  }

  void encryptKey(const uint8_t* key, const uint8_t* plain, uint8_t* out) {
    br_aes_ct_cbcenc_keys aes;
    uint8_t iv[keyLength] = { 0U };
    br_aes_ct_cbcenc_init(&aes, (key != nullptr) ? key : state.masterKey, keyLength);
    memmove(out, plain, keyLength);
    br_aes_ct_cbcenc_run(&aes, iv, out, keyLength);
    VendorKey::wipe(&aes, sizeof(aes));
    VendorKey::wipe(iv, sizeof(iv));
  }

  int32_t send(const uint8_t* mac, const uint8_t* data, int32_t length) {
    if(mac == nullptr || data == nullptr || length < 1 || length > maxData) { return errorArgument; }
    if(operatingMode() == 0U || state.selfRole == roleIdle) { return errorArgument; }
    const uint32_t elementLength = static_cast<uint32_t>(length) + elementHeader;
    uint8_t* const element = static_cast<uint8_t*>(pvPortZalloc(elementLength, sourceFile, __LINE__));
    if(element == nullptr) { return errorNoMemory; }
    (void)ieee80211_add_ie_vendor_esp_now(element, data, static_cast<uint8_t>(length));
    const int32_t result = ieee80211_send_action_vendor_spec(interfaceOf(ownInterface()), mac, element, elementLength, static_cast<uint32_t>(txCallbackId), vendorSlot);
    vPortFree(element, sourceFile, __LINE__);
    return (result == 0) ? 0 : static_cast<int32_t>(errorSend);
  }

}  // namespace Espnow::Peers
