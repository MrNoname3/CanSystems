#ifdef ARDUINO_ARCH_ESP8266

// Every offset, register bit and function signature below was taken from this one SDK build;
// under another one they could point at something else without any error, so another SDK has
// to be checked against them first.
#ifndef NONOSDK22x_190703
#error "esp8266Wpa reads the internals of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include "esp8266MainSdk.hpp"
#include "esp8266Net80211Bytes.hpp"
#include "esp8266MainApi.hpp"
#include "esp8266Net80211Api.hpp"
#include "esp8266PpApi.hpp"
#include "esp8266WpaApi.hpp"
#include "esp8266Wpa.hpp"

#include <Arduino.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <iterator>
#include <new>

#include <bearssl/bearssl.h>

#include "esp8266WpaApCipher.hpp"
#include "esp8266WpaApSaQuery.hpp"
#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaDataFilter.hpp"
#include "esp8266WpaIe.hpp"
#include "esp8266WpaPmf.hpp"
#include "esp8266WpaRandom.hpp"
#include "esp8266WpaSae.hpp"
#include "esp8266WpaSaeAuth.hpp"
#include "esp8266WpaSoftApHooks.hpp"
#include "esp8266WpaSupplicant.hpp"

using Esp8266Net80211::le16;
using Esp8266Net80211::putLe16;

extern "C" {
#include <osapi.h>
#include <user_interface.h>

// The closed stack's own functions and data. Layouts used below (NONOSDK22x_190703):
//  - g_ic + 0x10 -> the station interface `vif`: vif + 0 the netif, vif + 4 its connection
//    timer (auth, assoc and handshake timeouts), vif + 0x90 the current BSS node (BSSID first,
//    node + 0xe8 the index of its pairwise key in g_ic + 0x18c);
//  - a key there: key + 0x90 the 64-bit transmit packet number its data frames take;
//  - a received packet `m`: m + 4 -> descriptor, descriptor + 4 -> 802.11 frame;
//    m + 0x10 -> the receive control words that hold the length (FCS included);
//  - a packet to send `m`: m + 4 -> descriptor, word 0 bits 12-23 the frame length,
//    word 1 the frame; m + 0x16 the body length; m + 0x24 -> the transmit control words:
//    word 0 bit 6 asks the hardware to encrypt, word 3 bits 0-7 the hardware key and 8-11 its
//    cipher;
//  - a pbuf: + 4 payload, + 10 length, + 13 flags (0x40 marks message 4 for the tx callback);
//  - g_ic + 0x148 / 0x14c -> the WPA / RSN element of the association request, as a 16-bit
//    length and the element; g_ic + 0x188 + 4 * entry -> the key entries ppInstallKey() keeps;
//  - g_ic + 0x218 the SSID length, + 0x21c the SSID, + 0x2b6 the saved BSSID with its
//    "BSSID set" flag at + 0x2b5, + 0x57c / + 0x580 the fast-reconnect state;
//  - a BSS node: + 8 bit 0 "authorized", + 24 a retry count, + 120 -> its channel record
//    (channel at + 6), + 233 the group key slot toggled per install, + 235 + n its slot per key;
//  - a key entry (160 bytes): + 0 the hardware index + 1, + 0x90 the packet number,
//    + 0x98 -> the cipher's operations.
extern uint8_t info[];                          // the static IP configuration, station's at + 0x0c
extern void* event_cb;
extern uint8_t sdkCipherTkip[] asm("tkip");      // each cipher's operations
extern uint8_t sdkCipherCcmp[] asm("ccmp");
extern uint8_t sdkCipherWep[] asm("wep");
// The SDK's receive, send and allocation entry points in source (esp8266Net80211Sta, Hostap, Output
// and Ieee80211.cpp, and lib/esp8266Pp's ppSendPkt), which the filters below stand in front of
// under the SDK's names.
// The SDK-facing pbuf allocator of the lwIP glue (lwIP 1.4 layer and type numbering); lwIP 2's
// cc.h renames the plain name to its own allocator by a macro, so it is bound by its symbol.
// lwIP 2's cc.h renames these to its own functions too; the SDK's versions take its netif.
void sdkNetifSetAddr(void* netif, const void* ip, const void* mask, const void* gateway) asm("netif_set_addr");

// The station half of the SDK's libwpa, replaced by the definitions at the end of this file.
void dhcp_bind_check();

// Runs fn(arg) with the stack pointer at `top` (Xtensa call0 ABI).
void esp8266WpaRunOnStack(void (*fn)(void*), void* arg, void* top);
}

// a12 keeps the caller's stack pointer across the call; it is callee-saved, so fn preserves it.
asm(R"(
    .section .irom0.text.esp8266WpaRunOnStack,"ax",@progbits
    .align 4
    .global esp8266WpaRunOnStack
    .type esp8266WpaRunOnStack,@function
esp8266WpaRunOnStack:
    addi    a1, a1, -16
    s32i.n  a0, a1, 0
    s32i.n  a12, a1, 4
    mov.n   a12, a1
    mov.n   a8, a2
    mov.n   a2, a3
    mov.n   a1, a4
    callx0  a8
    mov.n   a1, a12
    l32i.n  a12, a1, 4
    l32i.n  a0, a1, 0
    addi    a1, a1, 16
    ret.n
    .size esp8266WpaRunOnStack, .-esp8266WpaRunOnStack
)");

#ifdef ESP8266_WPA_DEBUG
#define SECURITY_LOG(...) ets_printf("wifisec: " __VA_ARGS__)
#else
#define SECURITY_LOG(...) ((void)0)
#endif

namespace Esp8266Wpa {

  // --- Randomness: HMAC-DRBG over the hardware generator -------------------------------

  namespace {

    uint32_t hardwareWord() {
      delayMicroseconds(1);
      return RANDOM_REG32;
    }

    EntropyPool entropy(hardwareWord, esp_get_cycle_count);

  }  // namespace

  void randomBytes(uint8_t* out, size_t length) { entropy.generate(out, length); }

  namespace {

    // --- 802.11 ---------------------------------------------------------------------------

    constexpr uint8_t subtypeAssocRequest = 0x00U;
    constexpr uint8_t subtypeAssocResponse = 0x10U;
    constexpr uint8_t subtypeReassocRequest = 0x20U;
    constexpr uint8_t subtypeReassocResponse = 0x30U;
    constexpr uint8_t subtypeProbeResponse = 0x50U;
    constexpr uint8_t subtypeBeacon = 0x80U;
    constexpr uint8_t subtypeDisassoc = 0xa0U;
    constexpr uint8_t subtypeAuth = 0xb0U;
    constexpr uint8_t subtypeDeauth = 0xc0U;
    constexpr uint8_t subtypeAction = 0xd0U;
    constexpr uint8_t subtypeActionNoAck = 0xe0U;
    constexpr uint8_t typeMask = 0x0cU;
    constexpr uint8_t typeManagement = 0x00U;
    constexpr uint8_t typeData = 0x08U;
    constexpr uint32_t flagFromDs = 0x02U;
    constexpr uint32_t flagToDs = 0x01U;
    constexpr uint8_t flagProtected = 0x40U;
    constexpr size_t headerLength = 24U;
    constexpr size_t fcsLength = 4U;
    constexpr size_t beaconFixedLength = 12U;
    constexpr uint16_t capabilityPrivacy = 0x0010U;
    constexpr uint16_t statusUnspecified = 1U;
    constexpr uint16_t algorithmOpen = 0U;

    constexpr int32_t pairwiseSlot = 5;           // ppInstallKey() slot of the pairwise key
    constexpr int32_t algorithmCcmp = 3;
    constexpr int32_t algorithmTkip = 2;
    constexpr uint32_t pbufFlagMessage4 = 0x40U;
    constexpr uint32_t pbufFlagProtect = 0x80U;   // read by ieee80211_output_pbuf()
    constexpr int32_t eapolTxCallbackId = Esp8266Pp::txCallbackEapol;
    constexpr uint32_t txControlHardwareEncrypt = 0x40U;   // word 0
    constexpr uint32_t txControlKeyMask = 0xfffU;           // word 3: key and cipher
    constexpr uint32_t txControlKeyEntryMask = 0x7fU;       // of it: the hardware entry
    constexpr uint32_t txControlStationKey0 = 0U;
    constexpr uint32_t txControlAccessPointKey0 = 0x80U;
    constexpr uint32_t apTxCallbackId = Esp8266Pp::txCallbackAccessPointCipher;
    constexpr size_t apTxSlots = 8U;
    constexpr size_t ccmpMicLength = 8U;
    constexpr size_t ccmpHeaderLength = 8U;

    constexpr size_t frameSlack = 32U;            // extra room in every management frame
    constexpr uint32_t joinTimerHoldMs = 2500U;   // the SDK's auth timer while SAE runs
    constexpr uint32_t saeSliceMs = 60U;          // computing per timer tick
    constexpr size_t altStackSize = 6144U;
    constexpr uint8_t altStackPaint = 0xa5U;
    constexpr size_t bssCacheSize = 6U;
    constexpr size_t maxElement = 48U;             // longest RSN element or RSNXE joined
    constexpr size_t maxSaeFrame = 320U;

    uint8_t* vif() { return *reinterpret_cast<uint8_t**>(g_ic + 0x10); }
    void* vifTimer(uint8_t* v) { return v + 4; }
    const uint8_t* vifBssid(const uint8_t* v) { return *reinterpret_cast<const uint8_t* const*>(v + 0x90); }

    uint8_t* rxFrame(void* m) {
      return *reinterpret_cast<uint8_t**>(*reinterpret_cast<uint8_t* const*>(static_cast<uint8_t*>(m) + 4) + 4);
    }

    // The receive length sits in one of two places, chosen by bits 14-15 of the first word.
    size_t rxLength(void* m) {
      const uint32_t* rx = *reinterpret_cast<uint32_t* const*>(static_cast<uint8_t*>(m) + 0x10);
      return (((rx[0] >> 14) & 3U) == 0U) ? ((rx[0] >> 16) & 0xfffU) : (rx[1] >> 8);
    }

    // What the MAC says of a received frame, 0 for one without a fault. A protected frame whose MIC
    // is wrong is handed up too, its body left over from an earlier frame.
    uint8_t rxStatus(void* m) { return static_cast<uint8_t>((*reinterpret_cast<uint32_t* const*>(static_cast<uint8_t*>(m) + 0x10))[2]); }

    void setRxLength(void* m, size_t length) {
      uint32_t* rx = *reinterpret_cast<uint32_t**>(static_cast<uint8_t*>(m) + 0x10);
      if(((rx[0] >> 14) & 3U) == 0U) {
        rx[0] = (rx[0] & ~(0xfffU << 16)) | ((static_cast<uint32_t>(length) & 0xfffU) << 16);
      } else {
        rx[1] = (rx[1] & 0xffU) | (static_cast<uint32_t>(length) << 8);
      }
    }

    // --- State ----------------------------------------------------------------------------

    struct Config {
      uint8_t ssid[32];
      size_t ssidLength;
      uint8_t password[64];
      size_t passwordLength;
      uint8_t digest[32];                         // of SSID and password, keys the caches
    };

    struct Bss {
      bool valid{};
      uint8_t bssid[6]{};
      Policy::Decision decision{};
      uint8_t apElements[Supplicant::digestLength]{};   // of its RSN element and RSNXE as advertised
      bool wmm{};                                 // advertises WMM
    };

    // One association, from the association request to its end.
    struct Link {
      bool pending{};                             // association request sent
      bool active{};                              // associated: the handshake runs
      bool completed{};
      uint8_t bssid[6]{};
      uint8_t own[6]{};
      Policy::Decision decision{};
      uint8_t apElements[Supplicant::digestLength]{};
      DataFilter data{};
    };

    // The association request an access point asked to repeat later.
    struct AssocRetry {
      os_timer_t timer;
      uint8_t subtype{};
      uint8_t count{};                            // in this join
    };
    AssocRetry assocRetry = {};

    enum class SaeStage : uint8_t {
      Idle,
      Hunting,
      HashToElement,
      Committing,
      Running,
    };

    struct SaeRun {
      SaeStage stage;
      uint8_t bssid[6];
      bool h2e;
      Sae::HuntAndPeck* hunt;
      SaeAuth* auth;
      uint8_t pwe[Sae::pointLength];
      uint8_t body[SaeAuth::maxBodyLength];
      size_t bodyLength;
      bool bodyReady;                             // a frame body waits to be sent
      bool sending;                               // ppTxPkt() substitutes `body`
      uint32_t startedMs;
    };

    // The elements the station sends in its association request; message 2 repeats them.
    struct OwnElements {
      uint8_t rsn[maxElement];
      size_t rsnLength;
      uint8_t rsnx[8];
      size_t rsnxLength;
    };

    // A secret derived from the configured password, kept for the next attempt: the PSK, the
    // H2E PT, or the hunting-and-pecking PWE (which also depends on the BSSID).
    enum class Derived : uint8_t {
      None,
      Psk,
      Pt,
      Pwe,
    };

    struct DerivedCache {
      Derived kind;
      uint8_t digest[32];                         // Config::digest it was derived for
      uint8_t bssid[6];
      uint8_t value[Sae::pointLength];
    };

    Settings settings;
    TransitionDisableHandler transitionHandler = nullptr;
    bool transitionOff = false;
#ifdef ESP8266_WPA_DEBUG
    bool debugNoH2e = false;
#endif
    uint8_t transitionSsid[32];
    size_t transitionSsidLength = 0U;
    Status counters;

    Bss bssCache[bssCacheSize];
    size_t bssNext = 0U;
    Link link;
    SaeRun* sae = nullptr;                        // while an SAE exchange runs
    os_timer_t saeTimer;
    os_timer_t pmfTimer;
    bool pmfTimerArmed = false;

    uint8_t* altStack = nullptr;

    DerivedCache derived;

    // The PMK of the last accepted SAE exchange, until the association it was made for.
    uint8_t saePmk[32];
    uint8_t saePmkBssid[6];
    bool saePmkValid = false;

    bool derivedFor(Derived kind, const Config& config) {
      return (derived.kind == kind) && Crypto::constantTimeEqual(derived.digest, config.digest, sizeof(derived.digest));
    }

    void storeDerived(Derived kind, const Config& config) {
      derived.kind = kind;
      memcpy(derived.digest, config.digest, sizeof(derived.digest));
    }

    // --- The SAE stack --------------------------------------------------------------------

    bool acquireAltStack() {
      if(altStack == nullptr) {
        altStack = static_cast<uint8_t*>(malloc(altStackSize));
        if(altStack == nullptr) { return false; }
        memset(altStack, altStackPaint, altStackSize);
      }
      return true;
    }

    void releaseAltStack() {
      if(altStack == nullptr) { return; }
      size_t untouched = 0U;
      while((untouched < altStackSize) && (altStack[untouched] == altStackPaint)) { untouched++; }
      const uint16_t used = static_cast<uint16_t>(altStackSize - untouched);
      if(used > counters.altStackPeak) { counters.altStackPeak = used; }
      free(altStack);
      altStack = nullptr;
    }

    void onAltStack(void (*fn)(void*), void* arg) {
      uint8_t* const top = reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(altStack + altStackSize) & ~static_cast<uintptr_t>(15U));
#ifdef ESP8266_WPA_DEBUG
      const uint32_t startedUs = system_get_time();
#endif
      esp8266WpaRunOnStack(fn, arg, top);
      SECURITY_LOG("sae step %" PRIu32 " us\n", system_get_time() - startedUs);
    }

    // --- Configuration --------------------------------------------------------------------

    void readConfig(Config& out, bool withDigest = true) {
      struct station_config conf;
      memset(&conf, 0, sizeof(conf));
      (void)wifi_station_get_config(&conf);
      out.ssidLength = strnlen(reinterpret_cast<const char*>(conf.ssid), sizeof(conf.ssid));
      memcpy(out.ssid, conf.ssid, out.ssidLength);
      out.passwordLength = strnlen(reinterpret_cast<const char*>(conf.password), sizeof(conf.password));
      memcpy(out.password, conf.password, out.passwordLength);
      Crypto::secureZero(&conf, sizeof(conf));
      if(!withDigest) { return; }
      const uint8_t lengths[2] = { static_cast<uint8_t>(out.ssidLength), static_cast<uint8_t>(out.passwordLength) };
      const Crypto::Chunk chunks[3] = { { lengths, sizeof(lengths) }, { out.ssid, out.ssidLength }, { out.password, out.passwordLength } };
      const uint8_t label[] = "esp8266Wpa cache";
      Crypto::hmacSha256(label, sizeof(label), chunks, 3U, out.digest);
    }

    void wipeConfig(Config& config) { Crypto::secureZero(&config, sizeof(config)); }

    bool sameSsid(const uint8_t* ssid, size_t length, const uint8_t* other, size_t otherLength) {
      return (length == otherLength) && (memcmp(ssid, other, length) == 0);
    }

    int32_t hexValue(uint8_t c) {
      if((c >= '0') && (c <= '9')) { return c - '0'; }
      if((c >= 'a') && (c <= 'f')) { return c - 'a' + 10; }
      if((c >= 'A') && (c <= 'F')) { return c - 'A' + 10; }
      return -1;
    }

    // Whether the password is a PSK rather than a passphrase (see pskFor()).
    bool isHexPsk(const Config& config) {
      if(config.passwordLength != 64U) { return false; }
      return std::all_of(std::begin(config.password), std::end(config.password), [](uint8_t digit) -> bool { return hexValue(digit) >= 0; });
    }

    Policy::Settings policyFor(const Config& config) {
      if(!sameSsid(config.ssid, config.ssidLength, transitionSsid, transitionSsidLength)) {
        memcpy(transitionSsid, config.ssid, config.ssidLength);
        transitionSsidLength = config.ssidLength;
        transitionOff = false;
      }
      Policy::Settings policy;
      policy.mode = settings.mode;
      policy.pmf = settings.pmf;
      policy.allowTkipGroup = settings.allowTkipGroup;
      policy.transitionDisabled = transitionOff;
      policy.havePassword = config.passwordLength > 0U;
      policy.pskOnly = isHexPsk(config);
      return policy;
    }

    // --- BSS cache ------------------------------------------------------------------------

    Bss* findBss(const uint8_t* bssid) {
      for(Bss& entry : bssCache) {
        // cppcheck-suppress useStlAlgorithm
        if(entry.valid && (memcmp(entry.bssid, bssid, 6) == 0)) { return &entry; }
      }
      return nullptr;
    }

    Bss* storeBss(const uint8_t* bssid) {
      Bss* entry = findBss(bssid);
      if(entry == nullptr) {
        entry = &bssCache[bssNext];
        bssNext = (bssNext + 1U) % bssCacheSize;
        *entry = Bss{};
        memcpy(entry->bssid, bssid, 6);
        entry->valid = true;
      }
      return entry;
    }

    // Makes an RSN element the SDK can join: every pairwise suite CCMP and every AKM PSK. The
    // policy has already chosen; the SDK only has to take its WPA2-PSK path.
    void rewriteRsnForSdk(uint8_t* element) {
      const size_t length = element[1];
      uint8_t* const body = element + 2;
      size_t pos = 2U + 4U;                       // version, group cipher
      if(pos + 2U > length) { return; }
      const size_t pairwiseCount = le16(body + pos);
      pos += 2U;
      for(size_t i = 0U; (i < pairwiseCount) && (pos + 4U <= length); i++, pos += 4U) {
        body[pos] = 0x00U;
        body[pos + 1U] = 0x0fU;
        body[pos + 2U] = 0xacU;
        body[pos + 3U] = Ie::cipherCcmp;
      }
      if(pos + 2U > length) { return; }
      const size_t akmCount = le16(body + pos);
      pos += 2U;
      for(size_t i = 0U; (i < akmCount) && (pos + 4U <= length); i++, pos += 4U) {
        body[pos] = 0x00U;
        body[pos + 1U] = 0x0fU;
        body[pos + 2U] = 0xacU;
        body[pos + 3U] = Ie::akmPsk;
      }
    }

    // Hides a WPA (vendor 00-50-F2:1) element so the SDK cannot fall back to WPA1.
    void hideWpaElement(uint8_t* elements, size_t length) {
      size_t pos = 0U;
      while(pos + 2U <= length) {
        const size_t elementLength = elements[pos + 1U];
        if(pos + 2U + elementLength > length) { return; }
        uint8_t* const body = elements + pos + 2U;
        if((elements[pos] == Ie::elementVendor) && (elementLength >= 4U) && (body[0] == 0x00U) && (body[1] == 0x50U) && (body[2] == 0xf2U) && (body[3] == 0x01U)) {
          body[3] = 0xffU;
        }
        pos += 2U + elementLength;
      }
    }

    // Beacons and probe responses of the configured SSID: the policy decides, the original
    // elements are kept for the handshake, and the frame is shaped for the SDK.
    bool acceptBeacon(uint8_t* frame, size_t length) {
      if(length < headerLength + beaconFixedLength) { return true; }
      uint8_t* const elements = frame + headerLength + beaconFixedLength;
      const size_t elementsLength = length - headerLength - beaconFixedLength;
      const uint8_t* const ssid = Ie::findElement(elements, elementsLength, 0U);
      if(ssid == nullptr) { return true; }
      Config config;
      readConfig(config, false);
      const bool ours = (config.ssidLength > 0U) && sameSsid(ssid + 2, ssid[1], config.ssid, config.ssidLength);
      if(!ours) {
        wipeConfig(config);
        return true;
      }
      const Policy::Settings policy = policyFor(config);
      wipeConfig(config);
      uint8_t* const rsn = const_cast<uint8_t*>(Ie::findElement(elements, elementsLength, Ie::elementRsn));
      const uint8_t* const rsnx = Ie::findElement(elements, elementsLength, Ie::elementRsnx);
      const size_t rsnLength = (rsn != nullptr) ? (2U + rsn[1]) : 0U;
      const size_t rsnxLength = (rsnx != nullptr) ? (2U + rsnx[1]) : 0U;
      const bool privacy = (le16(frame + headerLength + 10U) & capabilityPrivacy) != 0U;
      Policy::Decision decision = Policy::decide(policy, rsn, rsnLength, rsnx, rsnxLength, privacy);
      if((rsnLength > maxElement) || (rsnxLength > maxElement)) { decision.verdict = Policy::Verdict::Reject; }
#ifdef ESP8266_WPA_DEBUG
      if(debugNoH2e) { decision.h2e = false; }
#endif
      if(decision.verdict == Policy::Verdict::Reject) {
        counters.rejectedBss++;
        return false;
      }
      Bss* const entry = storeBss(frame + 16);
      entry->decision = decision;
      entry->wmm = Ie::hasWmm(elements, elementsLength);
      if(rsn != nullptr) { Supplicant::apElementsDigest(rsn, rsnLength, rsnx, rsnxLength, entry->apElements); }
      if((decision.verdict == Policy::Verdict::Rsn) && (rsn != nullptr)) {
        rewriteRsnForSdk(rsn);
        hideWpaElement(elements, elementsLength);
      }
      return true;
    }

    // --- Association lifetime -------------------------------------------------------------

    Supplicant* supplicant();
    Pmf* pmf();

    void pmfTick(void* /*context*/) {
      pmf()->poll(millis());
    }

    void stopPmfTimer() {
      if(pmfTimerArmed) {
        os_timer_disarm(&pmfTimer);
        pmfTimerArmed = false;
      }
    }

    void endLink() {
      supplicant()->reset();
      pmf()->reset();
      stopPmfTimer();
      Crypto::secureZero(&link, sizeof(link));
      counters.akm = 0U;
      counters.pmf = false;
      counters.h2e = false;
      counters.completed = false;
    }

    void deauthenticate(uint16_t reason) {
      counters.lastDeauthReason = reason;
      if(vif() == nullptr) { return; }
      // Straight to the SDK: the wrap passes a deauthentication through, and a call to the wrapped
      // name from this file, which defines the wrap, is linked to a wrong address.
      (void)net80211_send_mgmt(vif(), subtypeDeauth, reason);
      (void)ieee80211_sta_new_state(g_ic, 2, static_cast<int32_t>((static_cast<uint32_t>(reason) << 8) | subtypeDeauth));
    }

    // --- Supplicant callbacks -------------------------------------------------------------

    bool sendEapol(void* /*context*/, const uint8_t* frame, size_t length, bool installAfter, bool protect) {
      constexpr size_t ethernetHeader = 14U;
      constexpr uint16_t pbufLength = 0x100U;
      if(length + ethernetHeader > pbufLength) { return false; }
      uint8_t* const p = static_cast<uint8_t*>(sdkPbufAlloc(3, pbufLength, 0));
      if(p == nullptr) { return false; }
      uint8_t* const payload = *reinterpret_cast<uint8_t**>(p + 4);
      memcpy(payload, link.bssid, 6);
      memcpy(payload + 6, link.own, 6);
      payload[12] = 0x88U;
      payload[13] = 0x8eU;
      memcpy(payload + ethernetHeader, frame, length);
      *reinterpret_cast<uint16_t*>(p + 10) = static_cast<uint16_t>(length + ethernetHeader);
      if(installAfter) { p[13] = static_cast<uint8_t>(p[13] | pbufFlagMessage4); }
      if(protect) { p[13] = static_cast<uint8_t>(p[13] | pbufFlagProtect); }
      ieee80211_output_pbuf(*reinterpret_cast<void**>(vif()), p);
      return true;
    }

    // The interfaces' crypto configuration registers.
    volatile uint32_t* const cryptoConfStation = reinterpret_cast<volatile uint32_t*>(0x3ff20800U);
    volatile uint32_t* const cryptoConfAccessPoint = reinterpret_cast<volatile uint32_t*>(0x3ff20804U);
    constexpr uint32_t cryptoConfEncrypt = 0x1U;            // encrypts what the interface sends

    bool installPairwise(void* /*context*/, const uint8_t tk[16]) {
      const uint8_t sequence[8] = { 0U };
      const int32_t installed = ppInstallKey(algorithmCcmp, link.bssid, 0, 1, sequence, sizeof(sequence), tk, 16, pairwiseSlot);
      SECURITY_LOG("pairwise key -> %d\n", installed);
      if(installed < 0) { return false; }   // a key entry on success, as the SDK checks it
      link.data.pairwiseInstalled();
      if(link.decision.pmf) {
        if(pmf()->isActive()) {
          pmf()->rekeyPairwise(tk);
        } else {
          pmf()->begin(link.own, link.bssid, tk);
          os_timer_setfn(&pmfTimer, pmfTick, nullptr);
          os_timer_arm(&pmfTimer, 100, true);
          pmfTimerArmed = true;
        }
      }
      return true;
    }

    uint64_t sequence48(const uint8_t* p) {
      uint64_t value = 0U;
      for(size_t i = 0U; i < 6U; i++) { value |= static_cast<uint64_t>(p[i]) << (8U * i); }
      return value;
    }

    bool installGroup(void* /*context*/, uint8_t cipher, uint8_t keyId, bool tx, const uint8_t* key, size_t keyLength, const uint8_t rsc[6]) {
      if(keyId > 3U) { return false; }
      // cppcheck-suppress knownConditionTrueFalse ; constant with ESP8266_WPA_NO_LEGACY
      const int32_t algorithm = Ie::isTkip(cipher) ? algorithmTkip : algorithmCcmp;
      const int32_t installed = ppInstallKey(algorithm, link.bssid, keyId, tx ? 1 : 0, rsc, 6, key, static_cast<int32_t>(keyLength), keyId);
      SECURITY_LOG("group key %u tx %d rsc %02x%02x -> %d\n", keyId, tx, rsc[1], rsc[0], installed);
      if(installed < 0) { return false; }   // a key entry on success, as the SDK checks it
      link.data.groupInstalled(keyId, sequence48(rsc), Ie::isTkip(cipher));
      return true;
    }

    bool installIntegrityGroup(void* /*context*/, uint16_t keyId, const uint8_t ipn[6], const uint8_t igtk[16]) {
      return pmf()->setIgtk(keyId, ipn, igtk);
    }

    void handshakeCompleted(void* /*context*/) {
      if(link.completed) { return; }              // a later rekey
      link.completed = true;
      counters.completed = true;
      eagle_auth_done();
    }

    void handshakeFailed(void* /*context*/, uint16_t reason) { deauthenticate(reason); }

    void transitionDisable(void* /*context*/, uint8_t bitmap) {
      if((bitmap & Ie::transitionDisableWpa3Personal) != 0U) { transitionOff = true; }
      if(transitionHandler != nullptr) { transitionHandler(bitmap); }
    }

    Supplicant::Callbacks supplicantCallbacks() {
      Supplicant::Callbacks callbacks;
      callbacks.send = sendEapol;
      callbacks.installPairwise = installPairwise;
      callbacks.installGroup = installGroup;
      callbacks.installIntegrityGroup = installIntegrityGroup;
      callbacks.completed = handshakeCompleted;
      callbacks.deauthenticate = handshakeFailed;
      callbacks.transitionDisable = transitionDisable;
      callbacks.random = randomBytes;
      return callbacks;
    }

    Supplicant* supplicant() {
      static Supplicant instance(supplicantCallbacks());
      return &instance;
    }

    // --- PMF callbacks --------------------------------------------------------------------

    // The SDK has no way to send an arbitrary action frame: wifi_send_pkt_freedom() refuses
    // one on a station link. A disassociation frame from ieee80211_send_mgmt() is asked for
    // instead, and ppTxPkt() turns it into the action frame before it leaves. Not a
    // deauthentication frame: asking for one clears a flag of the BSS node, after which the
    // SDK sends no more data frames.
    uint8_t actionBody[16];
    size_t actionLength = 0U;
    bool actionPending = false;

    // Away from the home channel the SDK holds a frame back and hands it to ppTxPkt() on its return,
    // when nothing says any more what it should become.
    bool sentAtOnce() { return chm_check_same_channel() != 0; }

    bool sendAction(void* /*context*/, const uint8_t* body, size_t length) {
      if((length > sizeof(actionBody)) || (vif() == nullptr) || !sentAtOnce()) { return false; }
      memcpy(actionBody, body, length);
      actionLength = length;
      actionPending = true;
      const int32_t sent = net80211_send_mgmt(vif(), subtypeDisassoc, 1U);
      actionPending = false;
      SECURITY_LOG("action out %u -> %d\n", length, sent);
      return sent == 0;
    }

    void pmfDisconnect(void* /*context*/, uint16_t reason) { deauthenticate(reason); }

    Pmf* pmf() {
      static Pmf instance([]() -> Pmf::Callbacks {
        Pmf::Callbacks callbacks;
        callbacks.sendAction = sendAction;
        callbacks.disconnect = pmfDisconnect;
        callbacks.random = randomBytes;
        return callbacks;
      }());
      return &instance;
    }

    // --- PMK for PSK ----------------------------------------------------------------------

    // A 64-digit hexadecimal password is the PSK itself (IEEE 802.11-2020 J.4.1).
    bool pskFor(const Config& config, uint8_t out[32]) {
      if(derivedFor(Derived::Psk, config)) {
        memcpy(out, derived.value, 32U);
        return true;
      }
      if(config.passwordLength == 64U) {
        for(size_t i = 0U; i < 32U; i++) {
          const int32_t high = hexValue(config.password[2U * i]);
          const int32_t low = hexValue(config.password[2U * i + 1U]);
          if((high < 0) || (low < 0)) {
            Crypto::secureZero(out, 32U);
            return false;
          }
          out[i] = static_cast<uint8_t>((static_cast<uint32_t>(high) << 4U) | static_cast<uint32_t>(low));
        }
      } else if((config.passwordLength >= 8U) && (config.passwordLength <= 63U)) {
        Crypto::pbkdf2Sha1(config.password, config.passwordLength, config.ssid, config.ssidLength, out);
      } else {
        return false;
      }
      memcpy(derived.value, out, 32U);
      storeDerived(Derived::Psk, config);
      return true;
    }

    // --- SAE ------------------------------------------------------------------------------

    bool saeSend(void* /*context*/, const uint8_t* body, size_t length) {
      if((sae == nullptr) || (length > sizeof(sae->body))) { return false; }
      memcpy(sae->body, body, length);
      sae->bodyLength = length;
      sae->bodyReady = true;
      return true;
    }

    // The SDK's connection timer would end the attempt after a second; SAE takes longer.
    void holdJoinTimer(uint32_t ms) {
      void* const timer = vifTimer(vif());
      ets_timer_disarm(static_cast<ETSTimer*>(timer));
      ets_timer_arm_new(static_cast<ETSTimer*>(timer), static_cast<int32_t>(ms), 0, 1);
    }

    bool saeSending() { return (sae != nullptr) && sae->sending; }

    bool saeTargetCurrent() {
      const uint8_t* const v = vif();
      return (sae != nullptr) && (v != nullptr) && (vifBssid(v) != nullptr) && (memcmp(vifBssid(v), sae->bssid, 6) == 0);
    }

    void saeFree() {
      os_timer_disarm(&saeTimer);
      releaseAltStack();
      if(sae == nullptr) { return; }
      if(sae->hunt != nullptr) {
        sae->hunt->clear();
        delete sae->hunt;
      }
      delete sae->auth;
      Crypto::secureZero(sae, sizeof(*sae));
      delete sae;
      sae = nullptr;
    }

    // Ends a failed exchange through the SDK's own auth timeout, which retries or gives up.
    void saeAbandon() {
      if((sae != nullptr) && (sae->auth != nullptr)) { counters.lastSaeStatus = sae->auth->failureStatus(); }
      const bool current = saeTargetCurrent();
      saeFree();
      if(current) { holdJoinTimer(1U); }
    }

    void saeTransmit() {
      if(!sae->bodyReady || !saeTargetCurrent()) { return; }
      sae->bodyReady = false;
      if(sentAtOnce()) {                           // otherwise the retransmission brings it
        sae->sending = true;
        (void)net80211_send_mgmt(vif(), subtypeAuth, 1U);
        sae->sending = false;
      }
      holdJoinTimer(joinTimerHoldMs);
    }

    struct HuntSlice {
      bool done;
      bool ok;
    };

    void huntSlice(void* arg) {
      HuntSlice* const slice = static_cast<HuntSlice*>(arg);
      const uint32_t start = millis();
      while(!slice->done && ((millis() - start) < saeSliceMs)) { slice->done = sae->hunt->step(); }
      if(slice->done) { slice->ok = sae->hunt->finish(sae->pwe); }
    }

    struct HuntBegin {
      const uint8_t* own;
      const Config* config;
      bool ok;
    };

    void huntBegin(void* arg) {
      HuntBegin* const begin = static_cast<HuntBegin*>(arg);
      begin->ok = sae->hunt->begin(begin->own, sae->bssid, begin->config->password, begin->config->passwordLength, randomBytes);
    }

    struct H2eWork {
      const Config* config;
      const uint8_t* own;
      bool ok;
    };

    void h2eDerive(void* arg) {
      H2eWork* const work = static_cast<H2eWork*>(arg);
      work->ok = true;
      if(!derivedFor(Derived::Pt, *work->config)) {
        derived.kind = Derived::None;
        work->ok = Sae::derivePt(work->config->ssid, work->config->ssidLength, work->config->password, work->config->passwordLength, nullptr, 0U, derived.value);
        if(work->ok) { storeDerived(Derived::Pt, *work->config); }
      }
      if(work->ok) { work->ok = Sae::derivePweFromPt(derived.value, work->own, sae->bssid, sae->pwe); }
    }

    struct AuthCall {
      enum class Kind : uint8_t {
        Start,
        Receive,
        Timeout,
      } kind;
      const uint8_t* body;
      size_t length;
      SaeAuth::Outcome outcome;
    };

    void authCall(void* arg) {
      AuthCall* const call = static_cast<AuthCall*>(arg);
      switch(call->kind) {
        case AuthCall::Kind::Start:
          call->outcome = sae->auth->start(sae->pwe, sae->h2e);
          break;
        case AuthCall::Kind::Receive:
          call->outcome = sae->auth->receive(call->body, call->length);
          break;
        case AuthCall::Kind::Timeout:
          call->outcome = sae->auth->timeout();
          break;
      }
    }

    void saeArm(uint32_t ms) {
      os_timer_disarm(&saeTimer);
      os_timer_arm(&saeTimer, ms, false);
    }

    void saeTick(void* /*context*/) {
      if(!saeTargetCurrent()) {
        saeFree();
        return;
      }
      holdJoinTimer(joinTimerHoldMs);
      switch(sae->stage) {
        case SaeStage::Hunting: {
          HuntSlice slice = { false, false };
          onAltStack(huntSlice, &slice);
          if(!slice.done) {
            saeArm(1U);
            return;
          }
          if(!slice.ok) {
            saeAbandon();
            return;
          }
          sae->hunt->clear();
          delete sae->hunt;
          sae->hunt = nullptr;
          Config config;
          readConfig(config);
          memcpy(derived.value, sae->pwe, Sae::pointLength);
          memcpy(derived.bssid, sae->bssid, 6);
          storeDerived(Derived::Pwe, config);
          wipeConfig(config);
          sae->stage = SaeStage::Committing;
          saeArm(1U);
          return;
        }
        case SaeStage::HashToElement: {
          Config config;
          readConfig(config);
          uint8_t own[6];
          wifi_get_macaddr(STATION_IF, own);
          H2eWork work = { &config, own, false };
          onAltStack(h2eDerive, &work);
          wipeConfig(config);
          if(!work.ok) {
            saeAbandon();
            return;
          }
          sae->stage = SaeStage::Committing;
          saeArm(1U);
          return;
        }
        case SaeStage::Committing: {
          AuthCall call = { AuthCall::Kind::Start, nullptr, 0U, SaeAuth::Outcome::Ignored };
          onAltStack(authCall, &call);
          if(call.outcome != SaeAuth::Outcome::Sent) {
            saeAbandon();
            return;
          }
          sae->stage = SaeStage::Running;
          saeTransmit();
          saeArm(SaeAuth::retransmitMs);
          return;
        }
        case SaeStage::Running: {
          AuthCall call = { AuthCall::Kind::Timeout, nullptr, 0U, SaeAuth::Outcome::Ignored };
          onAltStack(authCall, &call);
          if(call.outcome == SaeAuth::Outcome::Sent) {
            saeTransmit();
            saeArm(SaeAuth::retransmitMs);
          } else if(call.outcome == SaeAuth::Outcome::Failed) {
            saeAbandon();
          }
          return;
        }
        case SaeStage::Idle:
          return;
      }
    }

    // Auth frame 1 to a BSS that the policy sends through SAE: derive the PWE (or take it
    // from the cache) in slices, then commit.
    bool saeStart(const Bss& bss) {
      saeFree();
      sae = new(std::nothrow) SaeRun();
      if(sae == nullptr) { return false; }
      memcpy(sae->bssid, bss.bssid, 6);
      sae->h2e = bss.decision.h2e;
      sae->startedMs = millis();
      os_timer_setfn(&saeTimer, saeTick, nullptr);
      if(!acquireAltStack()) { return false; }
      SaeAuth::Callbacks callbacks;
      callbacks.send = saeSend;
      callbacks.random = randomBytes;
      sae->auth = new(std::nothrow) SaeAuth(callbacks);
      if(sae->auth == nullptr) { return false; }
      Config config;
      readConfig(config);
      bool ok = config.passwordLength > 0U;
      if(ok && sae->h2e) {
        sae->stage = SaeStage::HashToElement;
      } else if(ok && derivedFor(Derived::Pwe, config) && (memcmp(derived.bssid, sae->bssid, 6) == 0)) {
        memcpy(sae->pwe, derived.value, sizeof(sae->pwe));
        sae->stage = SaeStage::Committing;
      } else if(ok) {
        sae->hunt = new(std::nothrow) Sae::HuntAndPeck();
        ok = sae->hunt != nullptr;
        if(ok) {
          uint8_t own[6];
          wifi_get_macaddr(STATION_IF, own);
          HuntBegin begin = { own, &config, false };
          onAltStack(huntBegin, &begin);
          ok = begin.ok;
        }
        sae->stage = SaeStage::Hunting;
      }
      wipeConfig(config);
      if(!ok) { return false; }
      saeArm(1U);
      return true;
    }

    enum class Delivery : uint8_t {
      Pass,
      Drop,
    };

    // An SAE Authentication frame from the target AP. Acceptance hands the SDK an open-system
    // success in this very frame, which moves it on to association.
    Delivery saeReceive(uint8_t* frame, size_t length) {
      uint8_t* const body = frame + headerLength;
      const size_t bodyLength = length - headerLength;
      if(bodyLength > maxSaeFrame) { return Delivery::Drop; }
      AuthCall call = { AuthCall::Kind::Receive, body, bodyLength, SaeAuth::Outcome::Ignored };
      onAltStack(authCall, &call);
      switch(call.outcome) {
        case SaeAuth::Outcome::Sent:
          saeTransmit();
          saeArm(SaeAuth::retransmitMs);
          return Delivery::Drop;
        case SaeAuth::Outcome::Accepted:
          memcpy(saePmk, sae->auth->pmk(), sizeof(saePmk));
          memcpy(saePmkBssid, sae->bssid, 6);
          saePmkValid = true;
          counters.saeMs = millis() - sae->startedMs;
          saeFree();
          putLe16(body, algorithmOpen);
          putLe16(body + 2, 2U);
          putLe16(body + 4, 0U);
          return Delivery::Pass;
        case SaeAuth::Outcome::Failed: {
          const uint16_t failure = sae->auth->failureStatus();
          counters.lastSaeStatus = failure;
          saeFree();
          putLe16(body, algorithmOpen);
          putLe16(body + 2, 2U);
          putLe16(body + 4, (failure == 0U) ? statusUnspecified : failure);
          return Delivery::Pass;
        }
        case SaeAuth::Outcome::Ignored:
          break;
      }
      return Delivery::Drop;
    }

    // Authentication frames: SAE ones belong to the exchange in progress or to nobody, and
    // while SAE runs nothing else may move the SDK on to association.
    Delivery authReceive(uint8_t* frame, size_t length) {
      if(length < headerLength + 6U) { return Delivery::Drop; }
      const bool isSae = le16(frame + headerLength) == SaeAuth::algorithmSae;
      if((sae == nullptr) || (sae->stage == SaeStage::Idle)) { return isSae ? Delivery::Drop : Delivery::Pass; }
      if(isSae && (sae->stage == SaeStage::Running) && (memcmp(frame + 10, sae->bssid, 6) == 0)) { return saeReceive(frame, length); }
      return Delivery::Drop;
    }

    // --- Association request --------------------------------------------------------------

    // The station's elements follow from the decision alone, so the association request and
    // message 2 build the same bytes. @return false when they cannot be built.
    bool buildOwnElements(const Policy::Decision& decision, OwnElements& out) {
      Ie::RsnSelection selection;
      selection.groupCipher = decision.groupCipher;
      selection.pairwiseCipher = Ie::cipherCcmp;
      selection.akm = decision.akm;
      selection.capabilities = decision.ownCapabilities;
      out.rsnLength = Ie::buildRsn(selection, out.rsn, sizeof(out.rsn));
      out.rsnxLength = decision.h2e ? Ie::buildRsnxH2e(out.rsnx, sizeof(out.rsnx)) : 0U;
      return out.rsnLength > 0U;
    }

    // The SDK announces HT but never WMM, and an AP gives HT only to a WMM station (IEEE
    // 802.11-2020 11.2.2 via hostapd's copy_sta_ht_capab), so a WMM AP is answered with a WMM
    // Information element; without room for it the request goes out as it is.
    size_t addWmm(const Bss& bss, uint8_t* frame, size_t length, size_t capacity, size_t elementsStart) {
      if(!bss.wmm || (length > capacity) || Ie::hasWmm(frame + elementsStart, length - elementsStart)) { return length; }
      return length + Ie::buildWmmInfo(frame + length, capacity - length);
    }

    // Replaces the SDK's RSN element with the one the policy chose and adds the RSNXE and WMM.
    // @return The new frame length, or 0 when the frame must not go out.
    size_t rewriteAssocRequest(uint8_t* frame, size_t length, size_t capacity) {
      const size_t fixed = (frame[0] == subtypeReassocRequest) ? 10U : 4U;
      if(length < headerLength + fixed) { return length; }
      const Bss* const bss = findBss(frame + 4);
      const uint8_t* const elements = frame + headerLength + fixed;
      const size_t elementsLength = length - headerLength - fixed;
      const uint8_t* const found = Ie::findElement(elements, elementsLength, Ie::elementRsn);
      uint8_t* const sdkRsn = (found != nullptr) ? frame + (found - frame) : nullptr;
      if((bss == nullptr) || (bss->decision.verdict != Policy::Verdict::Rsn)) {
        // Joining a BSS the policy has not cleared for RSN is refused (fail closed).
        return (sdkRsn == nullptr) && (bss != nullptr) ? addWmm(*bss, frame, length, capacity, headerLength + fixed) : 0U;
      }
      if(sdkRsn == nullptr) { return 0U; }
      OwnElements own;
      if(!buildOwnElements(bss->decision, own)) { return 0U; }
      const size_t oldLength = 2U + sdkRsn[1];
      const size_t newLength = length - oldLength + own.rsnLength + own.rsnxLength;
      if(newLength > capacity) { return 0U; }
      uint8_t* const tail = sdkRsn + oldLength;
      const size_t tailLength = static_cast<size_t>((frame + length) - tail);
      memmove(sdkRsn + own.rsnLength, tail, tailLength);
      memcpy(sdkRsn, own.rsn, own.rsnLength);
      if(own.rsnxLength > 0U) { memcpy(frame + newLength - own.rsnxLength, own.rsnx, own.rsnxLength); }
      link.pending = true;
      memcpy(link.bssid, bss->bssid, 6);
      wifi_get_macaddr(STATION_IF, link.own);
      link.decision = bss->decision;
      memcpy(link.apElements, bss->apElements, sizeof(link.apElements));
      return addWmm(*bss, frame, newLength, capacity, headerLength + fixed);
    }

    // A successful association response: the 4-way handshake can start.
    void beginHandshake() {
      Supplicant::Association association;
      bool pmkReady = false;
      if(link.decision.akm == Ie::akmSae) {
        pmkReady = saePmkValid && (memcmp(saePmkBssid, link.bssid, 6) == 0);
        if(pmkReady) { memcpy(association.pmk, saePmk, sizeof(association.pmk)); }
        Crypto::secureZero(saePmk, sizeof(saePmk));
        saePmkValid = false;
      } else {
        Config config;
        readConfig(config);
        pmkReady = pskFor(config, association.pmk);
        wipeConfig(config);
      }
      OwnElements own;
      if(!pmkReady || !buildOwnElements(link.decision, own)) {
        Crypto::secureZero(association.pmk, sizeof(association.pmk));
        return;
      }
      memcpy(association.ownAddress, link.own, 6);
      memcpy(association.apAddress, link.bssid, 6);
      association.akm = link.decision.akm;
      association.groupCipher = link.decision.groupCipher;
      association.pmf = link.decision.pmf;
      association.ownRsn = own.rsn;
      association.ownRsnLength = own.rsnLength;
      association.ownRsnx = (own.rsnxLength > 0U) ? own.rsnx : nullptr;
      association.ownRsnxLength = own.rsnxLength;
      memcpy(association.apElements, link.apElements, sizeof(association.apElements));
      link.active = supplicant()->begin(association);
      SECURITY_LOG("handshake akm %u pmf %d h2e %d rsn %u rsnx %u -> %d\n", link.decision.akm, link.decision.pmf, link.decision.h2e, own.rsnLength, own.rsnxLength, link.active);
      Crypto::secureZero(association.pmk, sizeof(association.pmk));
      counters.akm = link.decision.akm;
      counters.pmf = link.decision.pmf;
      counters.h2e = link.decision.h2e;
    }

    // --- Data frames ----------------------------------------------------------------------

    // Whether a frame to send is the station's own to its access point. The soft AP can have a
    // station with the access point's address, and sends to it too.
    bool sentOnLink(const uint8_t* frame) { return (memcmp(frame + 4, link.bssid, 6) == 0) && (memcmp(frame + 10, link.own, 6) == 0); }

    // Whether the station is on no access point, nor associating with one.
    bool leftAccessPoint() {
      constexpr int32_t stateAuth = 2;
      return (vif() == nullptr) || (*reinterpret_cast<const int32_t*>(vif() + 0x44) <= stateAuth);
    }

    // Data from the AP on an RSN link. Without one the SDK judges alone on an open network, and on
    // a protected one (g_ic + 0x23c: 3) nothing passes.
    Delivery filterData(const uint8_t* frame, size_t length, uint8_t hardwareStatus) {
      constexpr uint8_t protocolWpaRsn = 3U;
      if(link.decision.verdict != Policy::Verdict::Rsn) { return (g_ic[0x23c] == protocolWpaRsn) ? Delivery::Drop : Delivery::Pass; }
      const DataFilter::Verdict verdict = link.data.receive(frame, length, link.bssid, hardwareStatus);
      if(verdict == DataFilter::Verdict::Pass) { return Delivery::Pass; }
      SECURITY_LOG("data dropped %u fc %02x%02x len %u status %u\n", static_cast<uint32_t>(verdict), frame[0], frame[1], static_cast<uint32_t>(length), hardwareStatus);
      switch(verdict) {
        case DataFilter::Verdict::Fragment: counters.droppedFragments++; break;
        case DataFilter::Verdict::Plain: counters.droppedUnprotected++; break;
        case DataFilter::Verdict::Replay: counters.droppedReplays++; break;
        default: break;
      }
      return Delivery::Drop;
    }

    // The pairwise key of the BSS as the SDK keeps it, or null.
    uint8_t* pairwiseKey() {
      uint8_t* const v = vif();
      const uint8_t* const node = (v != nullptr) ? *reinterpret_cast<const uint8_t* const*>(v + 0x90) : nullptr;
      if(node == nullptr) { return nullptr; }
      const uint8_t index = node[0xe8];
      return (index < 8U) ? *reinterpret_cast<uint8_t**>(g_ic + 0x18c + index * 4U) : nullptr;
    }

    // Protects a unicast robust management frame with the next packet number of the pairwise
    // key: data and management frames under one TK take their packet numbers from one counter,
    // so no number is used twice. @return The new length, or 0.
    size_t protectManagement(uint8_t* frame, size_t length, size_t capacity) {
      uint8_t* const key = pairwiseKey();
      if(key == nullptr) { return 0U; }
      uint32_t* const counter = reinterpret_cast<uint32_t*>(key + 0x90);
      const uint64_t pn = ((static_cast<uint64_t>(counter[1]) << 32) | counter[0]) + 1U;
      const size_t protectedLength = pmf()->protect(frame, length, capacity, pn);
      if(protectedLength != 0U) {
        counter[0] = static_cast<uint32_t>(pn);
        counter[1] = static_cast<uint32_t>(pn >> 32);
      }
      return protectedLength;
    }

    // Whether the hardware encrypts the access point's data. A frame protected in software leaves
    // untouched only through an interface whose encryption is off, and a station with PMF sends
    // such frames: so the access point's is on only while there is no station interface and none
    // left its encryption on, as a link or an ESP-NOW peer's key does. It is switched with nothing
    // queued, or a frame would leave under the other rule.
    bool accessPointEncryptsInHardware() {
      const bool wanted = (wifi_get_opmode() == SOFTAP_MODE) && ((*cryptoConfStation & cryptoConfEncrypt) == 0U);
      const bool on = (*cryptoConfAccessPoint & cryptoConfEncrypt) != 0U;
      if((wanted == on) || (ppCheckTxIdle(1) != 0)) { return on; }
      *cryptoConfAccessPoint = *cryptoConfAccessPoint ^ cryptoConfEncrypt;
      return wanted;
    }

    // Sends a frame protected in software, or one with nothing to protect, past the hardware's
    // cipher: through the access point's interface or, while that one encrypts, the station's.
    void sendWithoutHardwareKey(void* m) {
      uint32_t* const control = *reinterpret_cast<uint32_t**>(static_cast<uint8_t*>(m) + 0x24);
      control[0] &= ~txControlHardwareEncrypt;
      control[3] = (control[3] & ~txControlKeyMask) | (accessPointEncryptsInHardware() ? txControlStationKey0 : txControlAccessPointKey0);
    }

    // --- The soft access point's CCMP ---------------------------------------------------------

    const SoftApCipherHooks* softApCipher = nullptr;
    bool apTxCallbackRegistered = false;

    // A management frame of the access point's own on its way out, its body the caller's while
    // sendAccessPointManagement() runs, and the station whose open-system answer from the SDK is
    // to be dropped: its SAE confirm already went out.
    constexpr size_t maxApAuthBody = 8U + Sae::scalarLength + Sae::elementLength;
    struct ApAuth {
      const uint8_t* body;
      size_t length;
      uint8_t subtype;
      bool sending;
      uint8_t silenced[6];
      bool silencing;
    };
    ApAuth apAuth = {};

    // An access point data frame encrypted into a copy with room for the MIC: the descriptor
    // and the packet's header pointer, through which the SDK sets the retry bit before a
    // retransmission, point at the copy until the frame has left, then back at the SDK's buffer.
    struct ApTxCopy {
      void* m;
      uint8_t* copy;
      uint32_t original;
      uint32_t originalHeader;
    };
    ApTxCopy* apTxCopies = nullptr;                 // apTxSlots of them, allocated with the soft AP's hooks

    uint32_t* txDescriptor(void* m) { return *reinterpret_cast<uint32_t**>(static_cast<uint8_t*>(m) + 4); }

    uint32_t* txHeader(void* m) { return reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(m) + 0x10); }

    void releaseApTxCopy(ApTxCopy& slot) {
      txDescriptor(slot.m)[1] = slot.original;
      *txHeader(slot.m) = slot.originalHeader;
      free(slot.copy);
      slot = {};
    }

    // cppcheck-suppress constParameterCallback ; the transmit callback's type
    void apTxDone(void* m) {
      if(apTxCopies == nullptr) { return; }
      for(size_t i = 0U; i < apTxSlots; i++) {
        if(apTxCopies[i].m == m) { releaseApTxCopy(apTxCopies[i]); }
      }
    }

    void setTxLength(void* m, size_t length, size_t newLength) {
      uint32_t* const descriptor = txDescriptor(m);
      descriptor[0] = (descriptor[0] & ~(0xfffU << 12)) | (static_cast<uint32_t>(newLength) << 12);
      uint16_t* const bodyLength = reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(m) + 0x16);
      *bodyLength = static_cast<uint16_t>(*bodyLength + newLength - length);
    }

    // Encrypts an access point data frame the SDK marked for the hardware's CCMP. A frame that
    // cannot be encrypted leaves as null data, never as plaintext.
    void encryptAccessPointData(void* m) {
      uint32_t* const descriptor = txDescriptor(m);
      uint8_t* const frame = reinterpret_cast<uint8_t*>(descriptor[1]);
      const size_t length = (descriptor[0] >> 12) & 0xfffU;
      ApTxCopy* vacant = nullptr;
      for(size_t i = 0U; (apTxCopies != nullptr) && (i < apTxSlots); i++) {
        ApTxCopy& slot = apTxCopies[i];
        if(slot.m == m) {                         // its tx-done never came; the descriptor is the SDK's again
          free(slot.copy);
          slot = {};
        }
        if((slot.m == nullptr) && (vacant == nullptr)) { vacant = &slot; }
      }
      const bool current = wDevKeyStale(static_cast<const EsfBuf*>(m)) == 0U;
      uint8_t* const copy = (current && apTxCallbackRegistered && (vacant != nullptr)) ? static_cast<uint8_t*>(malloc(length + ccmpMicLength)) : nullptr;
      size_t newLength = 0U;
      if(copy != nullptr) {
        memcpy(copy, frame, length);
        newLength = softApCipher->transmit(copy, length);
      }
      if(newLength == 0U) {
        free(copy);
        SECURITY_LOG("ap tx %02x%02x %u not encrypted\n", frame[0], frame[1], static_cast<uint32_t>(length));
        frame[0] = 0x48U;
        frame[1] = static_cast<uint8_t>(frame[1] & ~static_cast<uint32_t>(flagProtected));
        setTxLength(m, length, headerLength);
      } else {
        const uint32_t header = *txHeader(m);
        *vacant = { m, copy, descriptor[1], header };
        if((header >= descriptor[1]) && (header < descriptor[1] + length)) { *txHeader(m) = reinterpret_cast<uint32_t>(copy) + (header - descriptor[1]); }
        descriptor[1] = reinterpret_cast<uint32_t>(copy);
        setTxLength(m, length, newLength);
        uint32_t* const control = *reinterpret_cast<uint32_t**>(static_cast<uint8_t*>(m) + 0x24);
        control[4] |= static_cast<uint32_t>(1U) << apTxCallbackId;
      }
      sendWithoutHardwareKey(m);
    }

    // --- Transmit -------------------------------------------------------------------------

    // The key ESP-NOW (slot 0) or a simple pair (1) has for a peer; null for none. The latter,
    // while it lasts, is given for any address.
    constexpr uint32_t peerKeySlots = 2U;
    const uint8_t* peerKey(const uint8_t* address, uint32_t slot) {
      constexpr size_t keyOffset = 0xa0U;
      const uint8_t* const block = get_iav_key(address, slot);
      return (block != nullptr) ? block + keyOffset : nullptr;
    }

    bool fromPeer(const uint8_t* frame, size_t length) {
      return Pmf::isPeerProtected(frame, length) && ((peerKey(frame + 10, 0U) != nullptr) || (peerKey(frame + 10, 1U) != nullptr));
    }

    // Which slot's key a peer's frame takes, by its element's type: of one about to be encrypted, or
    // one decrypted in place.
    constexpr size_t peerTypeOffset = headerLength + ccmpHeaderLength + 13U;
    uint32_t peerSlotOf(const uint8_t* frame) {
      constexpr uint8_t typeSimplePair = 5U;
      return (frame[peerTypeOffset] == typeSimplePair) ? 1U : 0U;
    }

    // Decrypts a frame under a slot's key, and takes it only when it carries what that key is for: a
    // simple pair's is given for any address, and opens nobody's ESP-NOW.
    bool openPeer(uint32_t slot, uint8_t* frame, size_t length) {
      uint64_t pn = 0U;
      const uint8_t* const key = peerKey(frame + 10, slot);
      return (key != nullptr) && (length > peerTypeOffset + ccmpMicLength) && Crypto::ccmpDecryptPeer(key, frame, length, &pn) && (peerSlotOf(frame) == slot);
    }

    // A peer's protected frame, decrypted in place as the hardware would leave it, whatever link
    // there is to the same address: the key id tells them apart.
    // With two keys to try, a copy brings back what the wrong one spoils.
    Delivery filterPeer(uint8_t* frame, size_t length) {
      if((peerKey(frame + 10, 0U) == nullptr) || (peerKey(frame + 10, 1U) == nullptr)) { return (openPeer(0U, frame, length) || openPeer(1U, frame, length)) ? Delivery::Pass : Delivery::Drop; }
      uint8_t* const copy = static_cast<uint8_t*>(malloc(length));
      if(copy == nullptr) { return Delivery::Drop; }
      memcpy(copy, frame, length);
      bool ok = openPeer(0U, frame, length);
      if(!ok) {
        memcpy(frame, copy, length);
        ok = openPeer(1U, frame, length);
      }
      free(copy);
      return ok ? Delivery::Pass : Delivery::Drop;
    }

    // Whether a peer's frame is to be encrypted here: the interface it leaves through does not
    // encrypt, or its key is the other one's. A key is installed for one interface and switches
    // encryption on for that one alone, and the operating mode can have changed since.
    bool peerNeedsSoftware(const void* m, const uint8_t* frame, size_t length) {
      const uint32_t* const control = *reinterpret_cast<uint32_t* const*>(static_cast<const uint8_t*>(m) + 0x24);
      constexpr uint32_t throughAccessPoint = 0x2U;
      if(((control[0] & txControlHardwareEncrypt) == 0U) || !Pmf::isPeerProtected(frame, length + ccmpMicLength)) { return false; }
      const uint32_t interface = ((control[0] & throughAccessPoint) != 0U) ? 1U : 0U;
      if(wDevKeyInterface(control[3] & txControlKeyEntryMask) != interface) { return true; }
      return (interface != 0U) ? !accessPointEncryptsInHardware() : ((*cryptoConfStation & cryptoConfEncrypt) == 0U);
    }

    // Encrypts what the hardware does not: a peer's frame, and a robust one of a link with PMF.
    // @return The new length, 0 when a frame that has to be encrypted could not be.
    size_t protectOnItsWay(const void* m, uint8_t* frame, size_t length, size_t capacity, bool& protectedHere) {
      size_t newLength = 0U;
      if(peerNeedsSoftware(m, frame, length)) {
        const uint8_t* const key = peerKey(frame + 4, peerSlotOf(frame));
        if((key != nullptr) && (length + ccmpMicLength <= capacity)) { newLength = Crypto::ccmpEncryptPeer(key, frame, length); }
      } else if(pmf()->isActive() && ((frame[1] & flagProtected) == 0U) && sentOnLink(frame) && Pmf::isRobust(frame, length)) {
        newLength = protectManagement(frame, length, capacity);
      } else {
        return length;
      }
      protectedHere = newLength > 0U;
      return newLength;
    }

    // The access point's own frame from sendAccessPointManagement(), built by the SDK as an
    // Authentication frame.
    bool accessPointSending(const uint8_t* frame, bool own) { return apAuth.sending && (frame[0] == subtypeAuth) && own; }

    // The SDK's open-system answer to the station whose SAE confirm already went out.
    bool silencedAuth(const uint8_t* frame, size_t length) {
      if(!apAuth.silencing || (frame[0] != subtypeAuth) || (memcmp(frame + 4, apAuth.silenced, 6) != 0) || (length < headerLength + 6U) ||
         (le16(frame + headerLength) != algorithmOpen)) {
        return false;
      }
      apAuth.silencing = false;
      return true;
    }

    // The access point's robust management frames leave protected or not at all.
    size_t protectAccessPointFrame(uint8_t* frame, size_t length, size_t capacity, bool& protectedHere) {
      if((softApCipher == nullptr) || (length == 0U) || ((frame[1] & flagProtected) != 0U)) { return length; }
      const size_t newLength = softApCipher->protectManagement(frame, length, capacity);
      protectedHere = (newLength != 0U) && ((frame[1] & flagProtected) != 0U);
      return newLength;
    }

    void* ownFrames[4] = { nullptr, nullptr, nullptr, nullptr };
    size_t ownFrameNext = 0U;

    bool takeOwnFrame(const void* m) {
      for(void*& slot : ownFrames) {
        // cppcheck-suppress useStlAlgorithm
        if(slot == m) {
          slot = nullptr;
          return true;
        }
      }
      return false;
    }

    // Replaces the SDK's message 4 tx callback: the keys of message 3 go in once
    // message 4 has left in plaintext.
    void eapolTxDone(void* arg) {
      uint8_t* const p = *static_cast<uint8_t**>(arg);
      if((p == nullptr) || ((p[13] & pbufFlagMessage4) == 0U)) { return; }
      p[13] = static_cast<uint8_t>(p[13] & ~pbufFlagMessage4);
      supplicant()->transmitted();
    }

    // A deauthentication, disassociation or action frame from the AP, given to Pmf while it
    // protects the link.
    Delivery linkManagement(void* m, uint8_t* frame, size_t length) {
      switch(pmf()->receive(frame, length, millis())) {
        case Pmf::Rx::Decrypted:
          setRxLength(m, length + fcsLength);
          return Delivery::Pass;
        case Pmf::Rx::Pass:
          return Delivery::Pass;
        case Pmf::Rx::Drop:
          SECURITY_LOG("mgmt %02x%02x dropped\n", frame[0], frame[1]);
          return Delivery::Drop;
        case Pmf::Rx::Consumed:
          SECURITY_LOG("mgmt %02x consumed\n", frame[0]);
          return Delivery::Drop;
      }
      return Delivery::Drop;
    }

    // An access point that still holds an association with management frame protection of ours
    // refuses the request with a comeback time, in which it finds the old one dead (IEEE
    // 802.11-2020 11.3.5). The request goes out again then, within the same join.
    void associateAgain(void* /*context*/) {
      if(!link.pending || (vif() == nullptr) || (vifBssid(vif()) == nullptr) || (memcmp(vifBssid(vif()), link.bssid, 6) != 0)) { return; }
      (void)net80211_send_mgmt(vif(), assocRetry.subtype, 0U);
    }

    // @return false when the refusal is to end the join.
    bool comeBack(const uint8_t* frame, size_t length) {
      constexpr uint32_t longestTu = 5000U;
      constexpr uint8_t most = 3U;
      const uint32_t wait = Ie::associationComeback(frame + headerLength + 6U, length - headerLength - 6U);
      if((wait == 0U) || (wait > longestTu) || (assocRetry.count >= most)) { return false; }
      assocRetry.count++;
      assocRetry.subtype = (frame[0] == subtypeReassocResponse) ? subtypeReassocRequest : subtypeAssocRequest;
      const uint32_t ms = (wait * 1024U) / 1000U + 1U;
      holdJoinTimer(ms + joinTimerHoldMs);
      os_timer_disarm(&assocRetry.timer);
      os_timer_setfn(&assocRetry.timer, associateAgain, nullptr);
      os_timer_arm(&assocRetry.timer, ms, false);
      return true;
    }

    // @param teardown Set when the frame, once delivered, ends the association.
    Delivery filterManagement(void* m, uint8_t* frame, size_t length, bool& teardown) {
      const uint8_t subtype = frame[0];
      const bool fromLink = (link.pending || link.active) && (memcmp(frame + 10, link.bssid, 6) == 0);
      const bool disconnect = (subtype == subtypeDeauth) || (subtype == subtypeDisassoc);
      if((subtype == subtypeBeacon) || (subtype == subtypeProbeResponse)) { return acceptBeacon(frame, length) ? Delivery::Pass : Delivery::Drop; }
      if(subtype == subtypeAuth) { return authReceive(frame, length); }
      if(((subtype == subtypeAssocResponse) || (subtype == subtypeReassocResponse)) && link.pending && fromLink) {
        if(length < headerLength + 6U) { return Delivery::Pass; }
        const uint16_t answer = le16(frame + headerLength + 2U);
        if(answer == 0U) {
          link.pending = false;
          beginHandshake();
        } else if((answer == ApSaQuery::statusRejectedTemporarily) && comeBack(frame, length)) {
          return Delivery::Drop;
        }
        return Delivery::Pass;
      }
      if(fromLink && (disconnect || (subtype == subtypeAction) || (subtype == subtypeActionNoAck))) {
        const Delivery delivery = linkManagement(m, frame, length);
        teardown = (delivery == Delivery::Pass) && disconnect;
        return delivery;
      }
      return Delivery::Pass;
    }

  }  // namespace

  void configure(const Settings& newSettings) { settings = newSettings; }

  bool sendAccessPointManagement(const uint8_t peer[6], uint8_t subtype, const uint8_t* body, size_t length) {
    uint8_t* const apVif = *reinterpret_cast<uint8_t**>(g_ic + 0x14);
    if((apVif == nullptr) || (length > maxApAuthBody) || (length < 4U) || (wifi_get_opmode() < SOFTAP_MODE) || !sentAtOnce()) { return false; }
    // As the SDK's own wifi_softap_deauth() addresses a station: sent as the broadcast node to
    // the address at + 72, so no node needs to exist yet. The SDK builds an Authentication
    // frame, whose subtype and body the transmit path replaces.
    void** const sender = reinterpret_cast<void**>(apVif + 144);
    void** const nodes = reinterpret_cast<void**>(apVif + 152);
    void* const saved = *sender;
    *sender = nodes[0];
    memcpy(apVif + 72, peer, 6U);
    apAuth.body = body;
    apAuth.length = length;
    apAuth.subtype = subtype;
    apAuth.sending = true;
    const int32_t sent = net80211_send_mgmt(apVif, subtypeAuth, le16(body + 2));
    apAuth.sending = false;
    apAuth.body = nullptr;
    *sender = saved;
    return sent == 0;
  }

  bool runOnSaeStack(void (*fn)(void*), void* arg) {
    const bool held = altStack != nullptr;
    if(!acquireAltStack()) { return false; }
    onAltStack(fn, arg);
    if(!held && (sae == nullptr)) { releaseAltStack(); }
    return true;
  }

  void setSoftApCipherHooks(const SoftApCipherHooks* hooks) {
    if(apTxCopies == nullptr) { apTxCopies = static_cast<ApTxCopy*>(calloc(apTxSlots, sizeof(ApTxCopy))); }
    if(!apTxCallbackRegistered) { apTxCallbackRegistered = ppRegisterTxCallback(apTxDone, apTxCallbackId) == 0; }
    softApCipher = hooks;
  }

  void installAccessPointKey(uint32_t keyIndex, const uint8_t address[6], uint32_t hardwareIndex, const uint8_t key[16]) {
    const uint32_t off = ~*cryptoConfAccessPoint & cryptoConfEncrypt;
    (void)ic_set_key(1U, static_cast<uint32_t>(algorithmCcmp), keyIndex, address, hardwareIndex, key, 16U);
    *cryptoConfAccessPoint = *cryptoConfAccessPoint & ~off;
  }

  // PBKDF2 takes a third of a second, longer than a queued frame lives: so before the first frame
  // of the attempt, not after it nor between the association response and message 1.
  void prepareJoin(const uint8_t bssid[6]) {
    const Bss* const bss = findBss(bssid);
    if((bss == nullptr) || (bss->decision.verdict != Policy::Verdict::Rsn) || (bss->decision.akm == Ie::akmSae)) { return; }
    Config config;
    readConfig(config);
    uint8_t pmk[32];
    (void)pskFor(config, pmk);
    Crypto::secureZero(pmk, sizeof(pmk));
    wipeConfig(config);
  }

  // The farewell frame ends the link as well, but only when there is a buffer to send it in.
  void stationLeft() { endLink(); }

  bool linkProtectsManagement() { return counters.completed && pmf()->isActive(); }

  void onTransitionDisable(TransitionDisableHandler handler) { transitionHandler = handler; }

  void setTransitionDisabled(bool disabled) {
    Config config;
    readConfig(config);
    (void)policyFor(config);
    wipeConfig(config);
    transitionOff = disabled;
  }

  bool transitionDisabled() { return transitionOff; }

  Status status() { return counters; }

#ifdef ESP8266_WPA_DEBUG
  void debugStartSaQuery() {
    if(!pmf()->isActive()) { return; }
    uint8_t frame[headerLength + 2U] = { subtypeDeauth, 0U };
    memcpy(frame + 4, link.own, 6);
    memcpy(frame + 10, link.bssid, 6);
    memcpy(frame + 16, link.bssid, 6);
    frame[headerLength] = 7U;
    size_t length = sizeof(frame);
    const Pmf::Rx verdict = pmf()->receive(frame, length, millis());
    SECURITY_LOG("debug deauth -> %u, query %d\n", static_cast<uint32_t>(verdict), pmf()->saQueryRunning());
  }

  void debugHuntingAndPecking(bool on) { debugNoH2e = on; }
#endif

} // namespace Esp8266Wpa

using namespace Esp8266Wpa;
using namespace Esp8266Wpa;

extern "C" {

// The SDK's own names for the filters.
uint32_t sta_input(uint8_t* vifArg, void* m, int32_t rssi, int32_t nf) {
  if(m == nullptr) { return net80211_sta_input(vifArg, m, rssi, nf); }
  uint8_t* const frame = rxFrame(m);
  const size_t received = rxLength(m);
  if(received < headerLength + fcsLength) { return net80211_sta_input(vifArg, m, rssi, nf); }
  const size_t length = received - fcsLength;
  const uint8_t type = static_cast<uint8_t>(frame[0] & typeMask);
  bool teardown = false;
  Delivery delivery = Delivery::Pass;

  if(fromPeer(frame, length)) {
    delivery = filterPeer(frame, length);
  } else if(type == typeData) {
    delivery = filterData(frame, length, rxStatus(m));
  } else if(type == typeManagement) {
    delivery = filterManagement(m, frame, length, teardown);
  }

  if(delivery == Delivery::Drop) {
    ppRecycleRxPkt(m);
    return 0U;
  }
  const uint32_t result = net80211_sta_input(vifArg, m, rssi, nf);
  // The SDK passes over one that is too short or a repeat, and then the link goes on.
  if(teardown && leftAccessPoint()) { endLink(); }
  return result;
}

int32_t ieee80211_send_mgmt(uint8_t* vifArg, int32_t subtype, uint32_t argument) {
  if((subtype == subtypeAuth) && ((argument & 0xffffU) == 1U) && !saeSending()) {
    // A new connection attempt: whatever ran before is over.
    endLink();
    os_timer_disarm(&assocRetry.timer);
    assocRetry.count = 0U;
    saeFree();
    Crypto::secureZero(saePmk, sizeof(saePmk));
    saePmkValid = false;
    const uint8_t* const bssid = vifBssid(static_cast<uint8_t*>(vifArg));
    const Bss* const bss = (bssid != nullptr) ? findBss(bssid) : nullptr;
    if((bss != nullptr) && (bss->decision.verdict == Policy::Verdict::Rsn) && (bss->decision.akm == Ie::akmSae)) {
      if(!saeStart(*bss)) {
        saeFree();
        return -1;
      }
      return 0;
    }
  }
  return net80211_send_mgmt(vifArg, subtype, argument);
}

void* ieee80211_getmgtframe(uint8_t** body, int32_t headroom, int32_t length) {
  int32_t size = length + static_cast<int32_t>(frameSlack);
  if(saeSending() && (size < static_cast<int32_t>(sae->bodyLength))) { size = static_cast<int32_t>(sae->bodyLength); }
  if(apAuth.sending && (size < static_cast<int32_t>(apAuth.length + frameSlack))) { size = static_cast<int32_t>(apAuth.length + frameSlack); }
  void* const m = net80211_getmgtframe(body, headroom, size);
  if(m != nullptr) {
    ownFrames[ownFrameNext] = m;
    ownFrameNext = (ownFrameNext + 1U) % 4U;
  }
  return m;
}

// The access point's protected frames from its stations, decrypted here; and their plaintext
// data, dropped once the station has its key.
uint32_t hostap_input(uint8_t* vifArg, void* m, int32_t rssi, int32_t nf) {
  if(m == nullptr) { return net80211_hostap_input(vifArg, m, rssi, nf); }
  uint8_t* const frame = rxFrame(m);
  const size_t received = rxLength(m);
  if(received < headerLength + fcsLength) { return net80211_hostap_input(vifArg, m, rssi, nf); }
  size_t length = received - fcsLength;
  if(fromPeer(frame, length)) {
    if(filterPeer(frame, length) == Delivery::Pass) { return net80211_hostap_input(vifArg, m, rssi, nf); }
    ppRecycleRxPkt(m);
    return 0U;
  }
  if(softApCipher == nullptr) { return net80211_hostap_input(vifArg, m, rssi, nf); }
  bool pass = true;
  bool taken = false;                            // by the SAE responder or the SA Query procedure, not refused
  const bool sae = (frame[0] == subtypeAuth) && (length >= headerLength + 2U) && (le16(frame + headerLength) == SaeAuth::algorithmSae);
  if(sae) {
    pass = (softApCipher->authenticate != nullptr) && softApCipher->authenticate(frame, length);
    taken = !pass;
    if(pass) {
      setRxLength(m, length + fcsLength);
      memcpy(apAuth.silenced, frame + 10, 6U);
      apAuth.silencing = true;
    }
  } else if((frame[1] & flagProtected) != 0U) {
    const bool management = (frame[0] & typeMask) == typeManagement;
    pass = management ? softApCipher->receive(frame, length) : ((rxStatus(m) == 0U) && softApCipher->accept(frame, length));
    if(pass && management) {
      length = ApCipher::stripManagement(frame, length);
      setRxLength(m, length + fcsLength);
    }
  } else {
    pass = softApCipher->admitsPlain(frame, length);
  }
  if(pass && ((frame[0] & typeMask) == typeManagement) && !sae) {
    pass = softApCipher->management(frame, length);
    taken = !pass;
  }
  if(!pass) {
    if(!taken) { SECURITY_LOG("ap rx %02x%02x dropped\n", frame[0], frame[1]); }
    ppRecycleRxPkt(m);
    return 0U;
  }
  return net80211_hostap_input(vifArg, m, rssi, nf);
}

int32_t ppTxPkt(void* m) {
  uint32_t* const descriptor = *reinterpret_cast<uint32_t**>(static_cast<uint8_t*>(m) + 4);
  uint8_t* const frame = reinterpret_cast<uint8_t*>(descriptor[1]);
  if((frame[0] & typeMask) != typeManagement) {
    const uint32_t* const control = *reinterpret_cast<uint32_t* const*>(static_cast<uint8_t*>(m) + 0x24);
    if((softApCipher != nullptr) && ((frame[0] & typeMask) == typeData) && ((frame[1] & (flagFromDs | flagToDs)) == flagFromDs) && ((control[0] & txControlHardwareEncrypt) != 0U) && !accessPointEncryptsInHardware()) {
      encryptAccessPointData(m);
    }
    return ppSendPkt(m);
  }
  const bool own = takeOwnFrame(m);
  const size_t length = (descriptor[0] >> 12) & 0xfffU;
  size_t newLength = 0U;
  size_t capacity = own ? (length + frameSlack) : length;
  bool protectedHere = false;
  bool teardown = false;

  if(actionPending && (frame[0] == subtypeDisassoc)) {
    if(own && pmf()->isActive() && (headerLength + actionLength + Pmf::overhead <= capacity)) {
      frame[0] = subtypeAction;
      frame[1] = 0U;
      memcpy(frame + headerLength, actionBody, actionLength);
      newLength = protectManagement(frame, headerLength + actionLength, capacity);
      protectedHere = newLength > 0U;
    }
  } else if(accessPointSending(frame, own)) {
    frame[0] = apAuth.subtype;
    memcpy(frame + headerLength, apAuth.body, apAuth.length);
    newLength = headerLength + apAuth.length;
    capacity = newLength + frameSlack;
  } else if(silencedAuth(frame, length)) {
    newLength = 0U;                              // nothing goes out
  } else if(saeSending() && (frame[0] == subtypeAuth) && own) {
    memcpy(frame + headerLength, sae->body, sae->bodyLength);
    newLength = headerLength + sae->bodyLength;
  } else if((frame[0] == subtypeAssocRequest) || (frame[0] == subtypeReassocRequest)) {
    endLink();
    newLength = rewriteAssocRequest(frame, length, capacity);
  } else {
    newLength = protectOnItsWay(m, frame, length, capacity, protectedHere);
  }
  newLength = protectAccessPointFrame(frame, newLength, capacity, protectedHere);
  if(!actionPending && ((frame[0] == subtypeDeauth) || (frame[0] == subtypeDisassoc)) && sentOnLink(frame)) { teardown = true; }

  if(newLength == 0U) {
    // Not sendable as it should be: send nothing of substance rather than the SDK's frame.
    newLength = headerLength;
    frame[0] = 0x48U;                            // null data without a body is dropped by the AP
  }
  if(newLength != length) { setTxLength(m, length, newLength); }
  if(protectedHere) { sendWithoutHardwareKey(m); }
  const int32_t result = ppSendPkt(m);
  if(teardown) { endLink(); }
  return result;
}

// --- The station half of libwpa ------------------------------------------------------------
// The SDK's libnet80211 calls these by name; defined here, they keep the linker from taking
// libwpa's station objects, whose own supplicant never ran. Each does what the SDK's did, as far
// as the rest of the SDK can see.

namespace {

  constexpr int32_t hardwareKeyEntries = 4;       // ppInstallKey() entries below this are group keys
  constexpr uint32_t dhcpCheckMs = 15000U;
  constexpr size_t keyEntrySize = 160U;
  constexpr size_t keyEntryPn = 0x90U;
  constexpr size_t keyEntryCipher = 0x98U;
  constexpr int32_t eventTaskPriority = 21;
  constexpr size_t eventSize = 44U;

  // RSN element of the association request, as g_ic + 0x14c points at it: 16-bit length first,
  // which is read as one halfword.
  alignas(2) uint8_t assocRsn[2U + maxElement];

  alignas(4) const char connectedFormat[] PROGMEM = "\nconnected with %s, channel %d\n";
  alignas(4) const char dhcpFormat[] PROGMEM = "dhcp client start...\n";
  alignas(4) const char staticIpFormat[] PROGMEM = "check your static ip!\n";

  // A reconnection the SDK runs from its fast-connect state skips the DHCP check timer and the
  // DHCP start.
  bool fastReconnect() {
    return (*reinterpret_cast<const uint32_t*>(g_ic + 0x57c) != 0U) && (*reinterpret_cast<const uint32_t*>(g_ic + 0x580) == 1U);
  }

}  // namespace

int32_t ppInstallKey(int32_t algorithm, const uint8_t* address, int32_t keyIndex, int32_t /*setTx*/, const uint8_t* sequence, int32_t sequenceLength, const uint8_t* key, int32_t keyLength, int32_t entry) {
  uint8_t* const node = *reinterpret_cast<uint8_t**>(vif() + 0x90);
  const bool group = entry < hardwareKeyEntries;
  // Group keys alternate between two hardware entries, so the old key stays usable until the
  // new one is in.
  const uint8_t toggled = (group && (node[233] != 0xffU) && (node[233] != 1U)) ? 1U : 0U;
  uint8_t** const slot = reinterpret_cast<uint8_t**>(group ? (g_ic + 0x18c + toggled * 4U) : (g_ic + 0x188 + static_cast<uint32_t>(entry) * 4U));
  // A rekey takes the entry there is, and without heap for a first one nothing is changed.
  if(*slot == nullptr) { *slot = static_cast<uint8_t*>(malloc(keyEntrySize)); }
  uint8_t* const keyEntry = *slot;
  if(keyEntry == nullptr) { return -1; }
  if(group) {
    node[233] = toggled;
    node[235 + entry] = toggled;
    wDev_remove_KeyEntry(toggled + 2);
    (void)ic_set_key(0, algorithm, keyIndex, address, toggled + 2, key, keyLength);
  } else {
    (void)ic_set_key(0, algorithm, keyIndex, address, entry + 1, key, keyLength);
  }
  memset(keyEntry, 0, keyEntrySize);
  void* cipher = nullptr;
  if(algorithm == algorithmCcmp) {
    cipher = sdkCipherCcmp;
  } else if(Ie::legacySecurity && (algorithm == algorithmTkip)) {
    cipher = sdkCipherTkip;
  } else if(Ie::legacySecurity && ((algorithm == 1) || (algorithm == 5))) {
    cipher = sdkCipherWep;
  }
  if(cipher != nullptr) { *reinterpret_cast<void**>(keyEntry + keyEntryCipher) = cipher; }
  *reinterpret_cast<uint16_t*>(keyEntry) = static_cast<uint16_t>(entry + 1);
  const size_t sequenceBytes = (sequenceLength < 8) ? static_cast<size_t>(sequenceLength) : 8U;
  memcpy(keyEntry + keyEntryPn, sequence, sequenceBytes);
  // The address of the packet number, as the SDK's returned it: non-zero on success. Pointers
  // and int are both 32 bits wide on the ESP8266.
  // cppcheck-suppress CastAddressToIntegerAtReturn
  return static_cast<int32_t>(reinterpret_cast<uintptr_t>(keyEntry + keyEntryPn));
}

void dhcp_bind_check() {
  uint8_t* const v = vif();
  const uint8_t phase = g_ic[0x180 + 190];
  if((v[210] != 5U) && ((phase == 7U) || (phase == 8U))) { v[210] = 2U; }
}

// The 4-way handshake is done: the link is authorized, the application hears of it, and DHCP
// (or the static address) takes over.
void eagle_auth_done() {
  uint8_t* const v = vif();
  uint8_t* const node = *reinterpret_cast<uint8_t**>(v + 0x90);
  if((*reinterpret_cast<uint32_t*>(node + 8) & 1U) != 0U) { return; }
  const uint8_t channel = (*reinterpret_cast<uint8_t**>(node + 120))[6];
  sdkPrintf(connectedFormat, g_ic + 0x21c, channel);
  if(!fastReconnect()) {
    ETSTimer* const timer = static_cast<ETSTimer*>(vifTimer(v));
    ets_timer_disarm(timer);
    ets_timer_setfn(timer, reinterpret_cast<ETSTimerFunc*>(dhcp_bind_check), nullptr);
    ets_timer_arm_new(timer, dhcpCheckMs, 0, 1);
  }
  v[209] = 0U;
  if(g_ic[0x280 + 53] != 1U) {
    memcpy(g_ic + 0x280 + 54, node, 6);
    wifi_station_save_bssid();
  }
  node[24] = 0U;
  *reinterpret_cast<uint32_t*>(node + 8) |= 1U;
  no_ap_found_index = 0U;
  if(event_cb != nullptr) {
    uint8_t* const event = static_cast<uint8_t*>(calloc(1U, eventSize));
    if(event != nullptr) {
      memcpy(event + 4, g_ic + 0x21c, 32);        // EVENT_STAMODE_CONNECTED: SSID, length, BSSID, channel
      event[36] = g_ic[0x218];
      memcpy(event + 37, v + 72, 6);
      event[43] = channel;
      if(ets_post(eventTaskPriority, 0, reinterpret_cast<ETSParam>(event))) { free(event); }
    }
  }
  void* const netif = *reinterpret_cast<void**>(v);
  if((static_cast<const uint8_t*>(netif)[57] & 0x08U) != 0U) { return; }   // its DHCP client already runs
  if(dhcpc_flag != 0U) {
    if(!fastReconnect()) {
      sdkPrintf(dhcpFormat);
      (void)sdkDhcpStart(netif);
    }
    return;
  }
  if(*reinterpret_cast<const uint32_t*>(info + 0x0c) == 0U) {
    sdkPrintf(staticIpFormat);
    return;
  }
  uint32_t none[3] = { 0U, 0U, 0U };
  sdkNetifSetAddr(netif, info + 0x0c, info + 0x10, info + 0x14);
  sdkNetifSetUp(netif);
  system_station_got_ip_set(&none[0], &none[1], &none[2]);
}

void wpa_attach(uint8_t* ic) {
  *reinterpret_cast<uint8_t**>(ic + 0x180) = ic + 0x17c;
  *reinterpret_cast<uint32_t*>(ic + 0x17c) = 0U;
  (void)ppRegisterTxCallback(eapolTxDone, eapolTxCallbackId);
}

// The SDK's profile only steered its own supplicant.
void wpa_config_profile(void* /*config*/) {}

// The RSN element the association request carries: the station's own, as the policy chose it
// for this BSS. ppTxPkt() still checks the request as it leaves.
void wpa_config_bss(uint8_t* /*ic*/, const uint8_t* bssid) {
  const Bss* const bss = (bssid != nullptr) ? findBss(bssid) : nullptr;
  OwnElements own;
  size_t length = 0U;
  if((bss != nullptr) && (bss->decision.verdict == Policy::Verdict::Rsn) && buildOwnElements(bss->decision, own)) {
    memcpy(assocRsn + 2, own.rsn, own.rsnLength);
    length = own.rsnLength;
  }
  putLe16(assocRsn, static_cast<uint16_t>(length));
  *reinterpret_cast<uint8_t**>(g_ic + 0x14c) = assocRsn;
}

int32_t wpa_sm_rx_eapol(const uint8_t* source, uint8_t* frame, size_t length) {
  if(link.active) {
    const Supplicant::Outcome outcome = supplicant()->receive(source, frame, length, link.data.eapolProtected());
    SECURITY_LOG("eapol in %u -> %u\n", length, static_cast<uint32_t>(outcome));
    (void)outcome;
  }
  return 0;
}

}  // extern "C"

#endif
