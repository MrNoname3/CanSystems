#include "esp8266WpaPolicy.hpp"

namespace Esp8266Wpa::Policy {

  namespace {

    // SAE comes first, then PSK-SHA256, then PSK (WPA3 2.4: a transition station picks SAE).
    // SAE and PSK with SHA-256 are only joined with PMF, as WPA3 asks of SAE; a TKIP group
    // key is never combined with them. @return The AKM suite type, or 0 for none.
    uint8_t chooseAkm(uint32_t akms, bool pmfUsable, bool wpa2Allowed, bool saeUsable) {
      if(((akms & Ie::suiteBit(Ie::akmSae)) != 0U) && pmfUsable && saeUsable) { return Ie::akmSae; }
      if(!wpa2Allowed) { return 0U; }
      if(((akms & Ie::suiteBit(Ie::akmPskSha256)) != 0U) && pmfUsable) { return Ie::akmPskSha256; }
      if((akms & Ie::suiteBit(Ie::akmPsk)) != 0U) { return Ie::akmPsk; }
      return 0U;
    }

    // The RSN capabilities the station sends with PMF in use: MFPR too when either side
    // requires it, or when only WPA3 is wanted.
    uint16_t ownPmfCapabilities(const Settings& settings, bool apMfpr) {
      const bool required = apMfpr || (settings.pmf == Pmf::Required) || (settings.mode == Mode::Wpa3Only);
      return required ? static_cast<uint16_t>(Ie::capabilityMfpc | Ie::capabilityMfpr) : Ie::capabilityMfpc;
    }

    // WEP and WPA (version 1) offer no protection worth the name; an open network is joined
    // only when no password is configured.
    Decision decideWithoutRsn(const Settings& settings, bool privacy) {
      Decision decision;
      if(Ie::legacySecurity && !privacy && !settings.havePassword && (settings.mode == Mode::Auto) && (settings.pmf == Pmf::Optional)) {
        decision.verdict = Verdict::Open;
      }
      return decision;
    }

    // CCMP for unicast, and CCMP for group traffic unless TKIP is allowed there.
    bool ciphersUsable(const Ie::Rsn& ap, const Settings& settings) {
      if((ap.pairwise & Ie::suiteBit(Ie::cipherCcmp)) == 0U) { return false; }
      // cppcheck-suppress knownConditionTrueFalse ; constant with ESP8266_WPA_NO_LEGACY
      return (ap.groupCipher == Ie::cipherCcmp) || (Ie::isTkip(ap.groupCipher) && settings.allowTkipGroup);
    }

  }  // namespace

  Decision decide(const Settings& settings, const uint8_t* rsn, size_t rsnLength, const uint8_t* rsnx, size_t rsnxLength, bool privacy) {
    if(rsn == nullptr) { return decideWithoutRsn(settings, privacy); }
    Decision decision;
    Ie::Rsn ap;
    if(!Ie::parseRsn(rsn, rsnLength, ap) || !settings.havePassword || !ciphersUsable(ap, settings)) { return decision; }
    const bool tkipGroup = Ie::isTkip(ap.groupCipher);

    const bool apMfpc = (ap.capabilities & Ie::capabilityMfpc) != 0U;
    const bool apMfpr = (ap.capabilities & Ie::capabilityMfpr) != 0U;
    if(apMfpr && !apMfpc) { return decision; }    // an invalid combination (9.4.2.24.4)
    // Management frame protection needs BIP-CMAC-128, the only group management cipher here.
    const bool pmfPossible = apMfpc && (ap.groupMgmtCipher == Ie::cipherBipCmac128);
    if(apMfpr && !pmfPossible) { return decision; }
    if((settings.pmf == Pmf::Required) && !pmfPossible) { return decision; }

    const bool wpa2Allowed = (settings.mode == Mode::Auto) && !settings.transitionDisabled;
    decision.akm = chooseAkm(ap.akms, pmfPossible && !tkipGroup, wpa2Allowed, !settings.pskOnly);
    if(decision.akm == 0U) { return decision; }
    if(decision.akm == Ie::akmSae) { decision.h2e = Ie::rsnxHasH2e(rsnx, (rsnx != nullptr) ? rsnxLength : 0U); }
    decision.verdict = Verdict::Rsn;
    decision.groupCipher = ap.groupCipher;
    // PMF is not combined with a TKIP group key either, so such an AP must not require it.
    // cppcheck-suppress knownConditionTrueFalse ; constant with ESP8266_WPA_NO_LEGACY
    decision.pmf = pmfPossible && !tkipGroup;
    if(!decision.pmf && (apMfpr || (settings.pmf == Pmf::Required))) {
      decision.verdict = Verdict::Reject;
      return decision;
    }
    if(decision.pmf) { decision.ownCapabilities = ownPmfCapabilities(settings, apMfpr); }
    return decision;
  }

} // namespace Esp8266Wpa::Policy
