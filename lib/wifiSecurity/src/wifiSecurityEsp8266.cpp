#ifdef ARDUINO_ARCH_ESP8266

// Every offset, register bit and function signature below was taken from this one SDK build;
// under another one they could point at something else without any error, so another SDK has
// to be checked against them first.
#ifndef NONOSDK22x_190703
#error "wifiSecurity reads the internals of NONOSDK22x_190703 and is not verified with this SDK"
#endif

#include "wifiSecurityEsp8266.hpp"

#include <Arduino.h>
#include <stdlib.h>
#include <string.h>

#include <new>

#include <bearssl/bearssl.h>

#include "wifiSecurityCrypto.hpp"
#include "wifiSecurityIe.hpp"
#include "wifiSecurityPmf.hpp"
#include "wifiSecuritySae.hpp"
#include "wifiSecuritySaeAuth.hpp"
#include "wifiSecuritySupplicant.hpp"

extern "C" {
#include <osapi.h>
#include <user_interface.h>

// The closed stack's own functions. Layouts used below (NONOSDK22x_190703):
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
//  - a pbuf: + 4 payload, + 10 length, + 13 flags (0x40 marks message 4 for the tx callback).
extern uint8_t g_ic[];
// The linker's --wrap fixes these names, so they cannot be anything else.
// NOLINTBEGIN(bugprone-reserved-identifier)
uint32_t __real_sta_input(void* vif, void* m, int rssi, int nf);
int __real_ieee80211_send_mgmt(void* vif, int subtype, uint32_t argument);
void* __real_ieee80211_getmgtframe(uint8_t** body, int headroom, int length);
int __real_ppTxPkt(void* m);
void __real_wpa_register(int unused, void* send, void* assocIe, void* installKey, void* getKey, void* deauthenticate, void* negotiationComplete);
int __real_ppRegisterTxCallback(void* callback, int id);
// NOLINTEND(bugprone-reserved-identifier)
void ppRecycleRxPkt(void* m);
int ppInstallKey(int algorithm, const uint8_t* address, int keyIndex, int setTx, const uint8_t* sequence, int sequenceLength, const uint8_t* key, int keyLength, int slot);
void wpa_sm_set_state(int state);
// The SDK-facing pbuf allocator of the lwIP glue (lwIP 1.4 layer and type numbering); lwIP 2's
// cc.h renames the plain name to its own allocator by a macro, so it is bound by its symbol.
void* sdkPbufAlloc(int layer, uint16_t length, int type) asm("pbuf_alloc");
int ieee80211_output_pbuf(void* netif, void* p);

// Runs fn(arg) with the stack pointer at `top` (Xtensa call0 ABI).
void wifiSecurityRunOnStack(void (*fn)(void*), void* arg, void* top);
}

// a12 keeps the caller's stack pointer across the call; it is callee-saved, so fn preserves it.
asm(R"(
    .section .irom0.text.wifiSecurityRunOnStack,"ax",@progbits
    .align 4
    .global wifiSecurityRunOnStack
    .type wifiSecurityRunOnStack,@function
wifiSecurityRunOnStack:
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
    .size wifiSecurityRunOnStack, .-wifiSecurityRunOnStack
)");

#ifdef WIFISECURITY_DEBUG
#define SECURITY_LOG(...) ets_printf("wifisec: " __VA_ARGS__)
#else
#define SECURITY_LOG(...) ((void)0)
#endif

namespace WifiSecurity::Esp8266 {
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
    constexpr uint8_t flagMoreFragments = 0x04U;
    constexpr uint8_t flagProtected = 0x40U;
    constexpr uint8_t flagOrder = 0x80U;
    constexpr size_t headerLength = 24U;
    constexpr size_t fcsLength = 4U;
    constexpr size_t beaconFixedLength = 12U;
    constexpr uint16_t capabilityPrivacy = 0x0010U;
    constexpr uint16_t statusUnspecified = 1U;
    constexpr uint16_t algorithmOpen = 0U;

    constexpr uint8_t stateFourWay = 7U;          // wpa_sm_set_state()
    constexpr uint8_t stateCompleted = 9U;
    constexpr int pairwiseSlot = 5;               // ppInstallKey() slot of the pairwise key
    constexpr int algorithmCcmp = 3;
    constexpr int algorithmTkip = 2;
    constexpr uint32_t pbufFlagMessage4 = 0x40U;
    constexpr int eapolTxCallbackId = 3;
    constexpr uint32_t txControlHardwareEncrypt = 0x40U;   // word 0
    constexpr uint32_t txControlKeyMask = 0xfffU;           // word 3: key and cipher
    constexpr uint32_t txControlNoKey = 0x80U;

    constexpr size_t frameSlack = 32U;            // extra room in every management frame
    constexpr uint32_t blobTimerHoldMs = 2500U;   // the SDK's auth timer while SAE runs
    constexpr uint32_t saeSliceMs = 60U;          // computing per timer tick
    constexpr size_t altStackSize = 6144U;
    constexpr uint8_t altStackPaint = 0xa5U;
    constexpr size_t bssCacheSize = 6U;
    constexpr size_t maxElement = 48U;             // longest RSN element or RSNXE joined
    constexpr size_t maxSaeFrame = 320U;

    using DeauthenticateFn = void (*)(uint32_t reason);
    using CompleteFn = void (*)();

    uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (static_cast<uint32_t>(p[1]) << 8U)); }
    void putLe16(uint8_t* p, uint16_t v) {
      p[0] = static_cast<uint8_t>(v & 0xffU);
      p[1] = static_cast<uint8_t>(v >> 8);
    }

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
      bool pairwiseInstalled{};
      uint64_t unicastPn[17]{};                   // per TID, and [16] for non-QoS frames
      uint64_t groupPn[4]{};
      bool groupInstalled[4]{};
      bool eapolProtected{};                      // of the EAPOL frame being delivered
    };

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

    DeauthenticateFn blobDeauthenticate = nullptr;
    CompleteFn blobComplete = nullptr;

    uint8_t* altStack = nullptr;

    DerivedCache derived;

    // The PMK of the last accepted SAE exchange, until the association it was made for.
    uint8_t saePmk[32];
    uint8_t saePmkBssid[6];
    bool saePmkValid = false;

    // --- Randomness: HMAC-DRBG over the hardware generator -------------------------------

    void hardwareEntropy(uint8_t* out, size_t length) {
      for(size_t i = 0U; i < length; i += 4U) {
        const uint32_t word = RANDOM_REG32;
        const size_t n = ((length - i) < 4U) ? (length - i) : 4U;
        memcpy(out + i, &word, n);
        delayMicroseconds(1);
      }
    }

    // Every request gets a generator seeded afresh, so no generator state outlives it.
    void randomBytes(uint8_t* out, size_t length) {
      uint8_t seed[64];
      hardwareEntropy(seed, sizeof(seed));
      br_hmac_drbg_context drbg;
      br_hmac_drbg_init(&drbg, &br_sha256_vtable, seed, sizeof(seed));
      br_hmac_drbg_generate(&drbg, out, length);
      Crypto::secureZero(&drbg, sizeof(drbg));
      Crypto::secureZero(seed, sizeof(seed));
    }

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
      wifiSecurityRunOnStack(fn, arg, top);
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
      const uint8_t label[] = "wifiSecurity cache";
      Crypto::hmacSha256(label, sizeof(label), chunks, 3U, out.digest);
    }

    void wipeConfig(Config& config) { Crypto::secureZero(&config, sizeof(config)); }

    bool sameSsid(const uint8_t* ssid, size_t length, const uint8_t* other, size_t otherLength) {
      return (length == otherLength) && (memcmp(ssid, other, length) == 0);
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
      if(decision.verdict == Policy::Verdict::Reject) {
        counters.rejectedBss++;
        return false;
      }
      Bss* const entry = storeBss(frame + 16);
      entry->decision = decision;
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
      if(blobDeauthenticate != nullptr) { blobDeauthenticate(reason); }
    }

    // --- Supplicant callbacks -------------------------------------------------------------

    bool sendEapol(void* /*context*/, const uint8_t* frame, size_t length, bool installAfter) {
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
      if(!link.completed) { wpa_sm_set_state(stateFourWay); }
      ieee80211_output_pbuf(*reinterpret_cast<void**>(vif()), p);
      return true;
    }

    // The station's crypto configuration register. The SDK sets the bit below with every key it
    // installs; it makes the hardware take protected management frames itself, and those it
    // cannot decrypt are dropped before sta_input() sees them. With PMF they are left to
    // Pmf, as Espressif's own PMF stack does (wDev_Crypto_Conf() in the ESP8266 RTOS SDK).
    volatile uint32_t* const cryptoConfStation = reinterpret_cast<volatile uint32_t*>(0x3ff20800U);
    constexpr uint32_t cryptoConfManagementByHardware = 0x20000U;

    void managementCryptoToSoftware() {
      if(link.decision.pmf) { *cryptoConfStation = *cryptoConfStation & ~cryptoConfManagementByHardware; }
    }

    bool installPairwise(void* /*context*/, const uint8_t tk[16]) {
      const uint8_t sequence[8] = { 0U };
      const int installed = ppInstallKey(algorithmCcmp, link.bssid, 0, 1, sequence, sizeof(sequence), tk, 16, pairwiseSlot);
      SECURITY_LOG("pairwise key -> %d\n", installed);
      if(installed < 0) { return false; }   // a key entry on success, as the SDK checks it
      managementCryptoToSoftware();
      memset(link.unicastPn, 0, sizeof(link.unicastPn));
      link.pairwiseInstalled = true;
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
      const int algorithm = (cipher == Ie::cipherTkip) ? algorithmTkip : algorithmCcmp;
      const int installed = ppInstallKey(algorithm, link.bssid, keyId, tx ? 1 : 0, rsc, 6, key, static_cast<int>(keyLength), keyId);
      SECURITY_LOG("group key %u tx %d rsc %02x%02x -> %d\n", keyId, tx, rsc[1], rsc[0], installed);
      if(installed < 0) { return false; }   // a key entry on success, as the SDK checks it
      managementCryptoToSoftware();
      link.groupPn[keyId] = sequence48(rsc);
      link.groupInstalled[keyId] = true;
      return true;
    }

    bool installIntegrityGroup(void* /*context*/, uint16_t keyId, const uint8_t ipn[6], const uint8_t igtk[16]) {
      return pmf()->setIgtk(keyId, ipn, igtk);
    }

    void handshakeCompleted(void* /*context*/) {
      if(link.completed) { return; }              // a later rekey
      link.completed = true;
      counters.completed = true;
      wpa_sm_set_state(stateCompleted);
      if(blobComplete != nullptr) { blobComplete(); }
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

    bool sendAction(void* /*context*/, const uint8_t* body, size_t length) {
      if((length > sizeof(actionBody)) || (vif() == nullptr)) { return false; }
      memcpy(actionBody, body, length);
      actionLength = length;
      actionPending = true;
      const int sent = __real_ieee80211_send_mgmt(vif(), subtypeDisassoc, 1U);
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

    int hexValue(uint8_t c) {
      if((c >= '0') && (c <= '9')) { return c - '0'; }
      if((c >= 'a') && (c <= 'f')) { return c - 'a' + 10; }
      if((c >= 'A') && (c <= 'F')) { return c - 'A' + 10; }
      return -1;
    }

    // A 64-digit hexadecimal password is the PSK itself (IEEE 802.11-2020 J.4.1).
    bool pskFor(const Config& config, uint8_t out[32]) {
      if(derivedFor(Derived::Psk, config)) {
        memcpy(out, derived.value, 32U);
        return true;
      }
      if(config.passwordLength == 64U) {
        for(size_t i = 0U; i < 32U; i++) {
          const int high = hexValue(config.password[2U * i]);
          const int low = hexValue(config.password[2U * i + 1U]);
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
    void holdBlobTimer(uint32_t ms) {
      void* const timer = vifTimer(vif());
      ets_timer_disarm(static_cast<ETSTimer*>(timer));
      ets_timer_arm_new(static_cast<ETSTimer*>(timer), static_cast<int>(ms), 0, 1);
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
      if(current) { holdBlobTimer(1U); }
    }

    void saeTransmit() {
      if(!sae->bodyReady || !saeTargetCurrent()) { return; }
      sae->bodyReady = false;
      sae->sending = true;
      (void)__real_ieee80211_send_mgmt(vif(), subtypeAuth, 1U);
      sae->sending = false;
      holdBlobTimer(blobTimerHoldMs);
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
      holdBlobTimer(blobTimerHoldMs);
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

    // Replaces the SDK's RSN element with the one the policy chose and adds the RSNXE.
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
        return (sdkRsn == nullptr) && (bss != nullptr) ? length : 0U;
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
      return newLength;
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

    bool isEapol(const uint8_t* llc, size_t length) {
      static const uint8_t header[8] = { 0xaaU, 0xaaU, 0x03U, 0x00U, 0x00U, 0x00U, 0x88U, 0x8eU };
      return (length >= sizeof(header)) && (memcmp(llc, header, sizeof(header)) == 0);
    }

    // The packet number of a received frame's CCMP header, or of its TKIP IV: TSC1, WEP seed,
    // TSC0, key ID, TSC2-TSC5.
    uint64_t receivedPn(const uint8_t* iv, bool tkip) {
      uint64_t pn = tkip ? (static_cast<uint64_t>(iv[2]) | (static_cast<uint64_t>(iv[0]) << 8U)) : (static_cast<uint64_t>(iv[0]) | (static_cast<uint64_t>(iv[1]) << 8U));
      for(size_t i = 0U; i < 4U; i++) { pn |= static_cast<uint64_t>(iv[4U + i]) << (16U + 8U * i); }
      return pn;
    }

    // The last packet number taken under a key, per TID for the pairwise key (16 for non-QoS
    // frames), or null while that key is not installed.
    uint64_t* replayCounter(bool group, uint8_t keyId, size_t tid) {
      if(group) { return link.groupInstalled[keyId] ? &link.groupPn[keyId] : nullptr; }
      return link.pairwiseInstalled ? &link.unicastPn[tid] : nullptr;
    }

    // Data from the AP on an RSN link: no fragments, no A-MSDUs, nothing in plaintext but
    // EAPOL, and packet numbers that only grow per key and TID (IEEE 802.11-2020 12.5.3.4.4).
    // The hardware has decrypted the frame already and left the CCMP header in place.
    Delivery filterData(uint8_t* frame, size_t length) {
      link.eapolProtected = false;
      if((link.decision.verdict != Policy::Verdict::Rsn) || ((frame[1] & (flagFromDs | flagToDs)) != flagFromDs) || (memcmp(frame + 10, link.bssid, 6) != 0)) { return Delivery::Pass; }
      const bool qos = (frame[0] & 0x80U) != 0U;
      if((frame[0] & 0x40U) != 0U) { return Delivery::Pass; }   // no data: null frames
      size_t header = headerLength + (qos ? 2U : 0U);
      if(qos && ((frame[1] & flagOrder) != 0U)) { header += 4U; }
      if(length < header) { return Delivery::Drop; }
      if(((frame[1] & flagMoreFragments) != 0U) || ((le16(frame + 22) & 0x000fU) != 0U)) {
        counters.droppedFragments++;
        return Delivery::Drop;
      }
      if(qos && ((frame[headerLength] & 0x80U) != 0U)) {
        counters.droppedFragments++;
        return Delivery::Drop;
      }
      if((frame[1] & flagProtected) == 0U) {
        if(isEapol(frame + header, length - header)) { return Delivery::Pass; }
        SECURITY_LOG("plaintext data dropped fc %02x%02x len %u\n", frame[0], frame[1], length);
        counters.droppedUnprotected++;
        return Delivery::Drop;
      }
      if(length < header + 8U) { return Delivery::Drop; }
      const uint8_t* const iv = frame + header;
      const uint8_t keyId = static_cast<uint8_t>(iv[3] >> 6);
      const bool group = (frame[4] & 0x01U) != 0U;
      const uint64_t pn = receivedPn(iv, group && (link.decision.groupCipher == Ie::cipherTkip));
      uint64_t* const counter = replayCounter(group, keyId, qos ? (frame[headerLength] & 0x0fU) : 16U);
      if(counter == nullptr) {
        SECURITY_LOG("frame without key %u group %d\n", keyId, group);
        return Delivery::Drop;
      }
      if(pn <= *counter) {
        SECURITY_LOG("replay key %u group %d pn %u <= %u\n", keyId, group, static_cast<unsigned>(pn), static_cast<unsigned>(*counter));
        counters.droppedReplays++;
        return Delivery::Drop;
      }
      *counter = pn;
      link.eapolProtected = isEapol(frame + header + 8U, length - header - 8U);
      return Delivery::Pass;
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

    // A frame protected in software goes out without a hardware key: given one (the control
    // words default to key 0), the hardware alters the frame and the AP drops it. Key 0x80 is
    // the one Espressif's PMF stack sets for these frames.
    void sendWithoutHardwareKey(void* m) {
      uint32_t* const control = *reinterpret_cast<uint32_t**>(static_cast<uint8_t*>(m) + 0x24);
      control[0] &= ~txControlHardwareEncrypt;
      control[3] = (control[3] & ~txControlKeyMask) | txControlNoKey;
    }

    // --- Transmit -------------------------------------------------------------------------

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
      if(!pmf()->isActive()) { return Delivery::Pass; }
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

    // @param teardown Set when the frame, once delivered, ends the association.
    Delivery filterManagement(void* m, uint8_t* frame, size_t length, bool& teardown) {
      const uint8_t subtype = frame[0];
      const bool fromLink = (link.pending || link.active) && (memcmp(frame + 10, link.bssid, 6) == 0);
      const bool disconnect = (subtype == subtypeDeauth) || (subtype == subtypeDisassoc);
      if((subtype == subtypeBeacon) || (subtype == subtypeProbeResponse)) { return acceptBeacon(frame, length) ? Delivery::Pass : Delivery::Drop; }
      if(subtype == subtypeAuth) { return authReceive(frame, length); }
      if(((subtype == subtypeAssocResponse) || (subtype == subtypeReassocResponse)) && link.pending && fromLink) {
        if((length >= headerLength + 6U) && (le16(frame + headerLength + 2U) == 0U)) {
          link.pending = false;
          beginHandshake();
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

#ifdef WIFISECURITY_DEBUG
  void debugStartSaQuery() {
    if(!pmf()->isActive()) { return; }
    uint8_t frame[headerLength + 2U] = { subtypeDeauth, 0U };
    memcpy(frame + 4, link.own, 6);
    memcpy(frame + 10, link.bssid, 6);
    memcpy(frame + 16, link.bssid, 6);
    frame[headerLength] = 7U;
    size_t length = sizeof(frame);
    const Pmf::Rx verdict = pmf()->receive(frame, length, millis());
    SECURITY_LOG("debug deauth -> %u, query %d\n", static_cast<unsigned>(verdict), pmf()->saQueryRunning());
  }
#endif

} // namespace WifiSecurity::Esp8266

using namespace WifiSecurity;
using namespace WifiSecurity::Esp8266;

extern "C" {

// The --wrap entry points: the linker fixes their names.
// NOLINTBEGIN(bugprone-reserved-identifier)
uint32_t __wrap_sta_input(void* vifArg, void* m, int rssi, int nf) {
  if(m == nullptr) { return __real_sta_input(vifArg, m, rssi, nf); }
  uint8_t* const frame = rxFrame(m);
  const size_t received = rxLength(m);
  if(received < headerLength + fcsLength) { return __real_sta_input(vifArg, m, rssi, nf); }
  const size_t length = received - fcsLength;
  const uint8_t type = static_cast<uint8_t>(frame[0] & typeMask);
  bool teardown = false;
  Delivery delivery = Delivery::Pass;

  if(type == typeData) {
    delivery = filterData(frame, length);
  } else if(type == typeManagement) {
    delivery = filterManagement(m, frame, length, teardown);
  }

  if(delivery == Delivery::Drop) {
    ppRecycleRxPkt(m);
    return 0U;
  }
  const uint32_t result = __real_sta_input(vifArg, m, rssi, nf);
  if(teardown) { endLink(); }
  return result;
}

int __wrap_ieee80211_send_mgmt(void* vifArg, int subtype, uint32_t argument) {
  if((subtype == subtypeAuth) && ((argument & 0xffffU) == 1U) && !saeSending()) {
    // A new connection attempt: whatever ran before is over.
    endLink();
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
    if((bss != nullptr) && (bss->decision.verdict == Policy::Verdict::Rsn)) {
      // PBKDF2 takes a third of a second: here, before the SDK's timers run, not between the
      // association response and message 1.
      Config config;
      readConfig(config);
      uint8_t pmk[32];
      (void)pskFor(config, pmk);
      Crypto::secureZero(pmk, sizeof(pmk));
      wipeConfig(config);
    }
  }
  return __real_ieee80211_send_mgmt(vifArg, subtype, argument);
}

void* __wrap_ieee80211_getmgtframe(uint8_t** body, int headroom, int length) {
  int size = length + static_cast<int>(frameSlack);
  if(saeSending() && (size < static_cast<int>(sae->bodyLength))) { size = static_cast<int>(sae->bodyLength); }
  void* const m = __real_ieee80211_getmgtframe(body, headroom, size);
  if(m != nullptr) {
    ownFrames[ownFrameNext] = m;
    ownFrameNext = (ownFrameNext + 1U) % 4U;
  }
  return m;
}

int __wrap_ppTxPkt(void* m) {
  uint32_t* const descriptor = *reinterpret_cast<uint32_t**>(static_cast<uint8_t*>(m) + 4);
  uint8_t* const frame = reinterpret_cast<uint8_t*>(descriptor[1]);
  if((frame[0] & typeMask) != typeManagement) { return __real_ppTxPkt(m); }
  const bool own = takeOwnFrame(m);
  const size_t length = (descriptor[0] >> 12) & 0xfffU;
  size_t newLength = length;
  const size_t capacity = own ? (length + frameSlack) : length;
  bool protectedHere = false;
  bool teardown = false;

  if(actionPending && (frame[0] == subtypeDisassoc)) {
    newLength = 0U;
    if(own && pmf()->isActive() && (headerLength + actionLength + Pmf::overhead <= capacity)) {
      frame[0] = subtypeAction;
      frame[1] = 0U;
      memcpy(frame + headerLength, actionBody, actionLength);
      newLength = protectManagement(frame, headerLength + actionLength, capacity);
      protectedHere = newLength > 0U;
    }
  } else if(saeSending() && (frame[0] == subtypeAuth) && own) {
    memcpy(frame + headerLength, sae->body, sae->bodyLength);
    newLength = headerLength + sae->bodyLength;
  } else if((frame[0] == subtypeAssocRequest) || (frame[0] == subtypeReassocRequest)) {
    endLink();
    newLength = rewriteAssocRequest(frame, length, capacity);
  } else if(pmf()->isActive() && ((frame[1] & flagProtected) == 0U) && (memcmp(frame + 4, link.bssid, 6) == 0) && Pmf::isRobust(frame, length)) {
    newLength = protectManagement(frame, length, capacity);
    protectedHere = newLength > 0U;
  }
  if(!actionPending && ((frame[0] == subtypeDeauth) || (frame[0] == subtypeDisassoc)) && (memcmp(frame + 4, link.bssid, 6) == 0)) { teardown = true; }

  if(newLength == 0U) {
    // Not sendable as it should be: send nothing of substance rather than the SDK's frame.
    newLength = headerLength;
    frame[0] = 0x48U;                            // null data without a body is dropped by the AP
  }
  if(newLength != length) {
    descriptor[0] = (descriptor[0] & ~(0xfffU << 12)) | (static_cast<uint32_t>(newLength) << 12);
    uint16_t* const bodyLength = reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(m) + 0x16);
    *bodyLength = static_cast<uint16_t>(*bodyLength + newLength - length);
  }
  if(protectedHere) { sendWithoutHardwareKey(m); }
  const int result = __real_ppTxPkt(m);
  if(teardown) { endLink(); }
  return result;
}

int __wrap_wpa_sm_rx_eapol(const uint8_t* source, uint8_t* frame, size_t length) {
  // The SDK's own supplicant never sees a frame (CVE-2020-12638 and its kin).
  if(link.active) {
    const Supplicant::Outcome outcome = supplicant()->receive(source, frame, length, link.eapolProtected);
    SECURITY_LOG("eapol in %u -> %u\n", length, static_cast<unsigned>(outcome));
    (void)outcome;
  }
  return 0;
}

void __wrap_wpa_register(int unused, void* send, void* assocIe, void* installKey, void* getKey, void* deauth, void* complete) {
  blobDeauthenticate = reinterpret_cast<DeauthenticateFn>(deauth);
  blobComplete = reinterpret_cast<CompleteFn>(complete);
  __real_wpa_register(unused, send, assocIe, installKey, getKey, deauth, complete);
}

int __wrap_ppRegisterTxCallback(void* callback, int id) {
  if(id == eapolTxCallbackId) { return __real_ppRegisterTxCallback(reinterpret_cast<void*>(eapolTxDone), id); }
  return __real_ppRegisterTxCallback(callback, id);
}
// NOLINTEND(bugprone-reserved-identifier)

}  // extern "C"

#endif
