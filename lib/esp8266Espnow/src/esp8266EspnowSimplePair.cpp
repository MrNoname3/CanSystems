// The SDK's libespnow simple_pair.o, in source: the API of the SDK's simple_pair.h. An access
// point and a station that share a temporary key agree on a lasting one in three vendor action
// frames. The station asks (request), the access point accepts or refuses (answer), and from then
// on under the temporary key the station confirms and the access point sends the lasting key.
//
//   station:      idle -> scan -> requesting -> requested -> confirming -> confirmed -> done
//   access point: idle -> announce -> accepting -> accepted -> sendingKey -> keySent, or refusing
//
// A state that sends moves on when its frame is acknowledged and sends again otherwise. Every
// ending goes through the timeout timer, whose callback returns to idle and reports `outcome`.
// Simple pair has slot 1 of the vendor action frames' receive and key callbacks, and transmit
// callback 9.

#include <pgmspace.h>

#include "esp8266EspnowKey.hpp"
#include "esp8266EspnowSdk.hpp"

#ifdef ARDUINO_ARCH_ESP8266
extern "C" {
#include <c_types.h>
#include <simple_pair.h>
}
#else
extern "C" void simple_pair_deinit();
#endif

extern "C" {
int32_t simple_pair_enter_state(uint32_t next);
uint32_t simple_pair_get_state();
uint8_t* simple_pair_get_peer_mac();
}

namespace {

  using Espnow::accessPointInterface;
  using Espnow::stationInterface;
  using Espnow::VendorKey::keyLength;

  enum : uint32_t {  // NOLINT(performance-enum-size): the width the SDK's callers pass
    idle = 0U,
    scan,
    requesting,
    requested,
    confirming,
    confirmed,
    done,
    announce,
    refusing,
    accepting,
    accepted,
    sendingKey,
    keySent,
  };

  // What the status callback gets, the SDK's SP_ST_t.
  enum Outcome : uint8_t {
    finished = 0U,
    requestReceived,
    refused,
    timedOut,
    sendError,
    keyInstallError,
    keyOverlap,
    operationError,
    unknownError,
    none,
  };

  enum Frame : uint8_t {
    frameRequest = 2U,
    frameAnswer,
    frameConfirm,
    frameKey,
  };

  using StatusCallback = void (*)(uint8_t* mac, uint8_t status);

  struct Pairing {
    uint32_t state = idle;
    uint8_t* key = nullptr;                       // the temporary key, while installed
    StatusCallback callback = nullptr;
    ETSTimer timeout = {};
    ETSTimer resend = {};
    uint8_t interface = 0U;                       // noInterface until a scan or an announcement
    uint8_t resends = 0U;
    uint8_t outcome = finished;
    uint8_t temporaryKey[keyLength] = {};
    uint8_t lastingKey[keyLength] = {};
    uint8_t mac[6] = {};
    bool peerSet = false;
  };

  // What the beacon, probe and scan code finds at g_ic + 0x1e0.
  struct Functions {
    uint32_t (*state)();
    int32_t (*enterState)(uint32_t next);
    uint8_t* (*peerMac)();
  };

  constexpr uint32_t vendorSlot = 1U;
  constexpr int32_t txCallbackId = Esp8266Pp::txCallbackSimplePair;
  constexpr uint8_t noInterface = 2U;
  constexpr uint32_t keyIndex = 3U;
  constexpr uint8_t maxResends = 3U;
  constexpr int32_t resendMs = 500;
  constexpr int32_t endMs = 100;                  // an ending is reported this much later
  constexpr int32_t answerMs = 120000;            // for the other side's application to decide
  constexpr int32_t stepMs = 10000;
  constexpr uint32_t keySettleUs = 20000U;        // for the access point to install the key too
  constexpr size_t functionsOffset = 0x1e0U;

  // The element: + 1 its length, + 7 the frame, + 8 a flag (set on a request and a confirmation,
  // set on an answer that refuses, clear with the key), + 10 set on the two frames of the key
  // exchange, + 11 the key.
  constexpr size_t headerLength = 11U;
  constexpr size_t elementOffset = 24U + 8U;      // behind the 802.11 and the vendor action header
  constexpr uint8_t ccmpHeader = 8U;
  constexpr uint8_t minElement = 9U;
  constexpr uint8_t minKeyElement = 9U + keyLength;

  constexpr int32_t errorTransition = -1;
  constexpr int32_t errorSending = -2;
  constexpr int32_t errorOverlap = -3;

  alignas(4) const char sourceFile[] PROGMEM = "esp8266EspnowSimplePair.cpp";

  Pairing* pairing;

  void arm(ETSTimer& timer, int32_t milliseconds) { ets_timer_arm_new(&timer, milliseconds, 0, 1); }

  void waitFor(Outcome outcome, int32_t milliseconds) {
    pairing->outcome = outcome;
    ets_timer_disarm(&pairing->timeout);
    arm(pairing->timeout, milliseconds);
  }

  // Reports a status for the peer agreed on, or for another sender's address.
  void report(uint8_t status, const uint8_t* mac = nullptr) {
    if(pairing == nullptr || pairing->callback == nullptr) { return; }
    pairing->callback((mac != nullptr) ? const_cast<uint8_t*>(mac) : pairing->mac, status);
  }

  // Writes the current state's frame, up to headerLength + keyLength bytes; its length, 0 in a
  // state that sends none.
  uint8_t buildFrame(uint8_t* element) {
    Frame frame = frameRequest;
    uint8_t flag = 1U;
    uint8_t withKey = 0U;
    switch(pairing->state) {
      case requesting: break;
      case confirming:
        frame = frameConfirm;
        withKey = 1U;
        break;
      case refusing: frame = frameAnswer; break;
      case accepting:
        frame = frameAnswer;
        flag = 0U;
        break;
      case sendingKey:
        frame = frameKey;
        flag = 0U;
        withKey = 1U;
        break;
      default: return 0U;
    }
    const uint8_t length = (frame == frameKey) ? keyLength : 0U;
    (void)ieee80211_add_ie_vendor_esp_simple_pair(element, frame, flag, 0U, withKey, (length != 0U) ? pairing->lastingKey : nullptr, length);
    return static_cast<uint8_t>(headerLength + length);
  }

  // The current state's frame; 0 when it is on its way.
  int32_t sendFrame() {
    if(pairing->interface == noInterface) { return errorSending; }
    uint8_t element[headerLength + keyLength];
    const uint8_t length = buildFrame(element);
    if(length == 0U) { return errorSending; }
    const int32_t result = ieee80211_send_action_vendor_spec(Espnow::interfaceOf(pairing->interface), pairing->mac, element, length, static_cast<uint32_t>(txCallbackId), vendorSlot);
    Espnow::VendorKey::wipe(element, sizeof(element));
    return result;
  }

  // Whether a reported packet is the current state's frame. The report of one that the peer has
  // answered already, or of an earlier pairing, can still come.
  bool isCurrentFrame(const void* m) {
    const uint8_t* const header = Espnow::field<const uint8_t*>(m, 0x10);
    if(header == nullptr || memcmp(header + 4, pairing->mac, sizeof(pairing->mac)) != 0) { return false; }
    uint8_t element[headerLength + keyLength];
    const uint8_t length = buildFrame(element);
    const bool isProtected = (header[1] & 0x40U) != 0U;
    const bool same = length != 0U && memcmp(header + elementOffset + (isProtected ? ccmpHeader : 0U), element, length) == 0;
    Espnow::VendorKey::wipe(element, sizeof(element));
    return same;
  }

  int32_t sendOrRetry() {
    if(sendFrame() == 0) { return 0; }
    arm(pairing->resend, resendMs);
    return errorSending;
  }

  // Installs the temporary key; on an error the pairing ends with it.
  int32_t installKey() {
    if(wDev_Is_Mac_Key_Exist(pairing->mac, keyIndex) != 0) {
      waitFor(keyOverlap, endMs);
      return errorOverlap;
    }
    if(pairing->key != nullptr || Espnow::VendorKey::install(pairing->key, pairing->interface, pairing->mac, pairing->temporaryKey) != Espnow::VendorKey::Result::ok) {
      waitFor(keyInstallError, endMs);
      return errorSending;
    }
    return 0;
  }

  void enterIdle() {
    pairing->state = idle;
    pairing->resends = 0U;
    pairing->outcome = none;
    ets_timer_disarm(&pairing->timeout);
    ets_timer_disarm(&pairing->resend);
    Espnow::VendorKey::remove(pairing->key);
  }

  // The only state each one can be entered from.
  bool follows(uint32_t next, uint32_t current) {
    switch(next) {
      case scan:
      case announce: return current == idle;
      case refusing:
      case accepting: return current == announce;
      default: return current == next - 1U;
    }
  }

  void timeoutExpired(void* /*argument*/) {
    if(pairing == nullptr) { return; }
    const uint8_t outcome = pairing->outcome;
    enterIdle();
    report(outcome);
  }

  void resendExpired(void* /*argument*/) {
    if(pairing == nullptr) { return; }
    if(pairing->resends++ >= maxResends) {
      enterIdle();
      report(sendError);
      return;
    }
    if(sendFrame() != 0) { arm(pairing->resend, resendMs); }
  }

  // cppcheck-suppress constParameterCallback ; the SDK's callback type
  void transmitted(void* m) {
    const int32_t acknowledged = Espnow::acknowledged(m);
    if(pairing == nullptr || acknowledged < 0 || !isCurrentFrame(m)) { return; }
    if(acknowledged == 0) {
      arm(pairing->resend, resendMs);
      return;
    }
    pairing->resends = 0U;
    if(pairing->state == refusing) {
      enterIdle();
    } else {
      (void)simple_pair_enter_state(pairing->state + 1U);
    }
  }

  // The peer's answer to a frame says that it arrived, whether its transmit report is still on
  // its way or said that no acknowledgment came: the state moves on as if it had been reported.
  void answered(uint8_t frame) {
    const bool early = (frame == frameAnswer && pairing->state == requesting) || (frame == frameKey && pairing->state == confirming);
    if(!early) { return; }
    ets_timer_disarm(&pairing->resend);
    pairing->resends = 0U;
    (void)simple_pair_enter_state(pairing->state + 1U);
  }

  // Whether the peer's frame is the one the current state waits for, its answer to a frame that has
  // not been reported yet included.
  bool isTurnOf(uint8_t frame) {
    switch(frame) {
      case frameAnswer: return pairing->state == requesting || pairing->state == requested;
      case frameConfirm: return pairing->state == accepted;
      case frameKey: return pairing->state == confirming || pairing->state == confirmed;
      default: return false;
    }
  }

  // A frame out of turn changes nothing: outside the key exchange there is no temporary key, and
  // anybody can send one in the peer's name.
  void receive(const uint8_t* address, const uint8_t* element, uint8_t /*length*/) {
    if(pairing == nullptr || element[1] < minElement) { return; }
    const uint8_t frame = element[7];
    if(frame < frameRequest || frame > frameKey) { return; }
    const uint8_t receiver = (frame == frameRequest || frame == frameConfirm) ? accessPointInterface : stationInterface;
    if(pairing->interface != receiver) {
      report(operationError, address);
      return;
    }
    const bool flag = element[8] != 0U;
    if(frame == frameRequest) {
      if(!flag) { return; }
      if(pairing->state == announce) { ets_timer_disarm(&pairing->timeout); }   // later on it is the chosen peer's, and anybody can ask
      report(requestReceived, address);
      return;
    }
    if(memcmp(pairing->mac, address, sizeof(pairing->mac)) != 0 || !isTurnOf(frame)) { return; }
    if(frame == frameKey && (flag || element[10] == 0U || element[1] < minKeyElement)) { return; }
    answered(frame);
    ets_timer_disarm(&pairing->timeout);
    if(frame == frameAnswer) {
      if(!flag) {
        (void)simple_pair_enter_state(confirming);
        return;
      }
      enterIdle();
      report(refused);
    } else if(frame == frameConfirm) {
      (void)simple_pair_enter_state(flag ? sendingKey : idle);
    } else {
      Espnow::VendorKey::remove(pairing->key);
      memcpy(pairing->lastingKey, element + headerLength, keyLength);
      (void)simple_pair_enter_state(done);
    }
  }

  uint8_t* keyOf(const uint8_t* /*address*/) { return (pairing == nullptr) ? nullptr : pairing->key; }

  int32_t restart(uint32_t next) {
    const int32_t result = simple_pair_enter_state(idle);
    return (result != 0) ? result : simple_pair_enter_state(next);
  }

  // The application's decision, which only makes sense on one kind of interface.
  int32_t decide(uint32_t next, uint8_t excludedMode, bool needsPeer) {
    if(Espnow::operatingMode() == excludedMode) { return -1; }
    if(pairing == nullptr || pairing->interface == noInterface) { return -2; }
    if(needsPeer && !pairing->peerSet) { return -3; }
    return simple_pair_enter_state(next);
  }

  void freeAll() {
    vPortFree(Espnow::field<Functions*>(g_ic, functionsOffset), sourceFile, __LINE__);
    Espnow::setField<Functions*>(g_ic, functionsOffset, nullptr);
    Espnow::VendorKey::wipe(pairing, sizeof(*pairing));
    vPortFree(pairing, sourceFile, __LINE__);
    pairing = nullptr;
  }

}  // namespace

extern "C" {

// Moves to `next`; 0, or a negative error. A step that does not follow the current state ends the
// pairing with an operation error.
int32_t simple_pair_enter_state(uint32_t next) {
  if(pairing == nullptr) { return errorTransition; }
  if(next > keySent) { return 0; }
  if(next == idle) {
    enterIdle();
    return 0;
  }
  if(!follows(next, pairing->state)) {
    pairing->outcome = operationError;
    arm(pairing->timeout, endMs);
    return errorTransition;
  }
  pairing->state = next;
  switch(next) {
    case scan: pairing->interface = stationInterface; break;
    case announce:
      pairing->interface = accessPointInterface;
      BcnEb_update = 1U;
      break;
    case requested: waitFor(timedOut, answerMs); break;
    case confirmed: waitFor(timedOut, stepMs); break;
    case done: waitFor(finished, endMs); break;
    case keySent:
      Espnow::VendorKey::remove(pairing->key);
      waitFor(finished, endMs);
      break;
    case confirming: {
      const int32_t result = installKey();
      if(result != 0) { return result; }
      ets_delay_us(keySettleUs);
      return sendOrRetry();
    }
    case accepted: {
      const int32_t result = installKey();
      if(result != 0) { return result; }
      waitFor(timedOut, stepMs);
      break;
    }
    case accepting: ets_timer_disarm(&pairing->timeout); return sendOrRetry();
    default: return sendOrRetry();
  }
  return 0;
}

uint32_t simple_pair_get_state() { return (pairing == nullptr) ? static_cast<uint32_t>(idle) : pairing->state; }

uint8_t* simple_pair_get_peer_mac() { return (pairing == nullptr) ? nullptr : pairing->mac; }

int32_t simple_pair_init() {
  if(pairing != nullptr) { return -1; }
  pairing = static_cast<Pairing*>(pvPortZalloc(sizeof(Pairing), sourceFile, __LINE__));
  if(pairing == nullptr) { return -2; }
  Functions* const functions = static_cast<Functions*>(pvPortZalloc(sizeof(Functions), sourceFile, __LINE__));
  if(functions == nullptr) {
    freeAll();
    return -3;
  }
  functions->state = simple_pair_get_state;
  functions->enterState = simple_pair_enter_state;
  functions->peerMac = simple_pair_get_peer_mac;
  Espnow::setField<Functions*>(g_ic, functionsOffset, functions);
  pairing->interface = noInterface;
  pairing->outcome = none;
  ets_timer_setfn(&pairing->timeout, timeoutExpired, nullptr);
  ets_timer_setfn(&pairing->resend, resendExpired, nullptr);
  int32_t result = 0;
  if(register_ieee80211_action_vendor_spec_cb(vendorSlot, receive) != 0) {
    result = -4;
  } else if(register_ieee80211_action_vendor_get_key_cb(vendorSlot, keyOf) != 0) {
    result = -5;
  } else if(ppRegisterTxCallback(transmitted, txCallbackId) != 0) {
    result = -6;
  }
  if(result != 0) { simple_pair_deinit(); }
  return result;
}

void simple_pair_deinit() {
  if(pairing == nullptr) { return; }
  enterIdle();
  unregister_ieee80211_action_vendor_spec_cb(vendorSlot);
  unregister_ieee80211_action_vendor_get_key_cb(vendorSlot);
  (void)ppUnregisterTxCallback(txCallbackId);
  freeAll();
}

int32_t simple_pair_state_reset() { return simple_pair_enter_state(idle); }

int32_t simple_pair_ap_enter_announce_mode() { return restart(announce); }

int32_t simple_pair_sta_enter_scan_mode() { return restart(scan); }

int32_t simple_pair_sta_start_negotiate() { return decide(requesting, 2U, true); }

int32_t simple_pair_ap_start_negotiate() { return decide(accepting, 1U, true); }

int32_t simple_pair_ap_refuse_negotiate() { return decide(refusing, 1U, false); }

// cppcheck-suppress constParameterPointer ; the SDK's prototype
int32_t simple_pair_set_peer_ref(uint8_t* mac, uint8_t* temporaryKey, uint8_t* lastingKey) {
  if(pairing == nullptr) { return -1; }
  if(mac == nullptr || temporaryKey == nullptr) { return -2; }
  memcpy(pairing->mac, mac, sizeof(pairing->mac));
  memcpy(pairing->temporaryKey, temporaryKey, keyLength);
  if(lastingKey != nullptr) { memcpy(pairing->lastingKey, lastingKey, keyLength); }
  pairing->peerSet = true;
  return 0;
}

// Copies out whichever of the three is asked for.
int32_t simple_pair_get_peer_ref(uint8_t* mac, uint8_t* temporaryKey, uint8_t* lastingKey) {
  if(pairing == nullptr) { return -1; }
  if(mac != nullptr) { memcpy(mac, pairing->mac, sizeof(pairing->mac)); }
  if(temporaryKey != nullptr) { memcpy(temporaryKey, pairing->temporaryKey, keyLength); }
  if(lastingKey != nullptr) { memcpy(lastingKey, pairing->lastingKey, keyLength); }
  return 0;
}

int32_t register_simple_pair_status_cb(StatusCallback callback) {
  if(pairing == nullptr) { return -1; }
  pairing->callback = callback;
  return 0;
}

void unregister_simple_pair_status_cb() {
  if(pairing != nullptr) { pairing->callback = nullptr; }
}

int32_t simple_pair_get_version() { return 0x105; }

}  // extern "C"
