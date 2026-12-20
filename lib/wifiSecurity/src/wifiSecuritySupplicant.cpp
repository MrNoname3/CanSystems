#include "wifiSecuritySupplicant.hpp"

#include <string.h>

#include "wifiSecurityCrypto.hpp"
#include "wifiSecurityIe.hpp"

namespace WifiSecurity {

  namespace {

    using Crypto::Chunk;
    using Crypto::secureZero;

    // 802.1X header, then the EAPOL-Key frame of 12.7.2 with a 16-octet MIC.
    constexpr size_t eapolHeaderLength = 4U;
    constexpr uint8_t eapolVersion = 1U;            // hostap's default, accepted by every AP
    constexpr uint8_t eapolTypeKey = 3U;
    constexpr uint8_t descriptorRsn = 2U;
    constexpr size_t offInfo = 1U;
    constexpr size_t offKeyLength = 3U;
    constexpr size_t offReplay = 5U;
    constexpr size_t offNonce = 13U;
    constexpr size_t offRsc = 61U;
    constexpr size_t offMic = 77U;
    constexpr size_t offDataLength = 93U;
    constexpr size_t keyHeaderLength = 95U;
    constexpr size_t micLength = 16U;
    constexpr size_t nonceLength = 32U;
    constexpr size_t replayLength = 8U;

    constexpr uint32_t infoVersionMask = 0x0007U;
    constexpr uint32_t infoPairwise = 0x0008U;
    constexpr uint32_t infoIndexMask = 0x0030U;
    constexpr uint32_t infoInstall = 0x0040U;
    constexpr uint32_t infoAck = 0x0080U;
    constexpr uint32_t infoMic = 0x0100U;
    constexpr uint32_t infoSecure = 0x0200U;
    constexpr uint32_t infoError = 0x0400U;
    constexpr uint32_t infoRequest = 0x0800U;
    constexpr uint32_t infoEncrypted = 0x1000U;
    constexpr uint32_t infoSmk = 0x2000U;

    constexpr uint16_t versionAkmDefined = 0U;
    constexpr uint16_t versionSha1Aes = 2U;
    constexpr uint16_t versionCmacAes = 3U;

    constexpr uint16_t reasonUnspecified = 1U;
    constexpr uint16_t reasonIeDiffers = 17U;      // IE in 4-way handshake differs
    constexpr uint16_t reasonInvalidGroupCipher = 18U;

    constexpr size_t tkLength = 16U;
    constexpr size_t igtkKdeLength = 2U + 6U + 16U;

    uint16_t be16(const uint8_t* p) {
      return static_cast<uint16_t>((static_cast<uint32_t>(p[0]) << 8U) | p[1]);
    }

    void putBe16(uint8_t* p, uint16_t value) {
      p[0] = static_cast<uint8_t>(value >> 8);
      p[1] = static_cast<uint8_t>(value & 0xffU);
    }

    bool sameElement(const uint8_t* a, size_t aLength, const uint8_t* b, size_t bLength) {
      return (aLength == bLength) && ((aLength == 0U) || (memcmp(a, b, aLength) == 0));
    }

  }  // namespace

  Supplicant::Supplicant(const Callbacks& callbacks) :
    callbacks(callbacks) {}

  bool Supplicant::begin(const Association& params) {
    reset();
    const bool akmOk = (params.akm == Ie::akmPsk) || (params.akm == Ie::akmPskSha256) || (params.akm == Ie::akmSae);
    const bool groupOk = (params.groupCipher == Ie::cipherCcmp) || (params.groupCipher == Ie::cipherTkip);
    if(!akmOk || !groupOk || (params.ownRsn == nullptr) || (params.apRsn == nullptr) ||
       (params.ownRsnLength > maxElementLength) || (params.apRsnLength > maxElementLength) ||
       (params.ownRsnxLength > maxElementLength) || (params.apRsnxLength > maxElementLength) ||
       (callbacks.send == nullptr) || (callbacks.random == nullptr) || (callbacks.installPairwise == nullptr) || (callbacks.installGroup == nullptr)) {
      return false;
    }
    association = params;
    memcpy(ownRsn, params.ownRsn, params.ownRsnLength);
    association.ownRsn = ownRsn;
    memcpy(apRsn, params.apRsn, params.apRsnLength);
    association.apRsn = apRsn;
    if(params.ownRsnx != nullptr) {
      memcpy(ownRsnx, params.ownRsnx, params.ownRsnxLength);
      association.ownRsnx = ownRsnx;
    } else {
      association.ownRsnxLength = 0U;
    }
    if(params.apRsnx != nullptr) {
      memcpy(apRsnx, params.apRsnx, params.apRsnxLength);
      association.apRsnx = apRsnx;
    } else {
      association.apRsnxLength = 0U;
    }
    state = State::Handshake;
    return true;
  }

  void Supplicant::reset() {
    secureZero(&association, sizeof(association));
    secureZero(&tptk, sizeof(tptk));
    secureZero(&ptk, sizeof(ptk));
    secureZero(gtk, sizeof(gtk));
    secureZero(igtk, sizeof(igtk));
    secureZero(pendingGtkKde, sizeof(pendingGtkKde));
    secureZero(pendingIgtkKde, sizeof(pendingIgtkKde));
    secureZero(snonce, sizeof(snonce));
    secureZero(frameBuffer, sizeof(frameBuffer));
    memset(replayCounter, 0, sizeof(replayCounter));
    memset(anonce, 0, sizeof(anonce));
    state = State::Idle;
    replayCounterSet = false;
    renewSnonce = true;
    tptkSet = false;
    ptkSet = false;
    ptkInstalled = false;
    gtkLength = 0U;
    igtkSet = false;
    pendingGtkKdeLength = 0U;
    pendingIgtk = false;
    pendingTransitionDisable = false;
  }

  uint8_t Supplicant::descriptorVersion() const {
    if(association.akm == Ie::akmSae) { return versionAkmDefined; }
    if(association.akm == Ie::akmPskSha256) { return versionCmacAes; }
    return versionSha1Aes;
  }

  void Supplicant::derivePtk(const uint8_t nonce[32], Ptk& out) const {
    // Min(AA, SPA) || Max(AA, SPA) || Min(ANonce, SNonce) || Max(ANonce, SNonce)
    uint8_t data[2U * addressLength + 2U * nonceLength];
    const bool ownLower = memcmp(association.ownAddress, association.apAddress, addressLength) < 0;
    memcpy(data, ownLower ? association.ownAddress : association.apAddress, addressLength);
    memcpy(data + addressLength, ownLower ? association.apAddress : association.ownAddress, addressLength);
    const bool snonceLower = memcmp(snonce, nonce, nonceLength) < 0;
    memcpy(data + 12, snonceLower ? snonce : nonce, nonceLength);
    memcpy(data + 12 + nonceLength, snonceLower ? nonce : snonce, nonceLength);
    uint8_t keys[sizeof(Ptk)];
    if(association.akm == Ie::akmPsk) {
      Crypto::prfSha1(association.pmk, pmkLength, "Pairwise key expansion", data, sizeof(data), keys, sizeof(keys));
    } else {
      Crypto::kdfSha256(association.pmk, pmkLength, "Pairwise key expansion", data, sizeof(data), keys, sizeof(keys));
    }
    memcpy(out.kck, keys, 16U);
    memcpy(out.kek, keys + 16, 16U);
    memcpy(out.tk, keys + 32, 16U);
    secureZero(keys, sizeof(keys));
  }

  // The MIC field must hold zeros when this runs.
  void Supplicant::writeMic(const uint8_t kck[16], uint8_t* frame, size_t length) const {
    uint8_t* const mic = frame + eapolHeaderLength + offMic;
    const Chunk chunk = { frame, length };
    if(association.akm == Ie::akmPsk) {
      uint8_t full[Crypto::sha1Length];
      Crypto::hmacSha1(kck, 16U, &chunk, 1U, full);
      memcpy(mic, full, micLength);
      secureZero(full, sizeof(full));
    } else {
      Crypto::aesCmac128(kck, &chunk, 1U, mic);
    }
  }

  // Checks the MIC in place: the field is zeroed for the computation and keeps the computed value.
  bool Supplicant::micMatches(const uint8_t kck[16], uint8_t* frame, size_t length) const {
    uint8_t* const field = frame + eapolHeaderLength + offMic;
    uint8_t received[micLength];
    memcpy(received, field, micLength);
    memset(field, 0, micLength);
    writeMic(kck, frame, length);
    const bool ok = Crypto::constantTimeEqual(received, field, micLength);
    memcpy(field, received, micLength);
    return ok;
  }

  bool Supplicant::sendKey(const uint8_t* request, uint16_t keyInfo, const uint8_t* nonce, const uint8_t* keyData, size_t keyDataLength, const uint8_t kck[16], bool installAfter) {
    const size_t length = eapolHeaderLength + keyHeaderLength + keyDataLength;
    if(length > sizeof(frameBuffer)) { return false; }
    uint8_t* const frame = frameBuffer;
    memset(frame, 0, length);
    frame[0] = eapolVersion;
    frame[1] = eapolTypeKey;
    putBe16(frame + 2, static_cast<uint16_t>(keyHeaderLength + keyDataLength));
    uint8_t* const key = frame + eapolHeaderLength;
    key[0] = descriptorRsn;
    putBe16(key + offInfo, keyInfo);
    // Message 2 repeats the key length of message 1; messages 4 and 2 of 2 carry zero (hostap).
    if(nonce != nullptr) {
      memcpy(key + offKeyLength, request + offKeyLength, 2U);
      memcpy(key + offNonce, nonce, nonceLength);
    }
    memcpy(key + offReplay, request + offReplay, replayLength);
    putBe16(key + offDataLength, static_cast<uint16_t>(keyDataLength));
    if(keyDataLength > 0U) { memcpy(key + keyHeaderLength, keyData, keyDataLength); }
    writeMic(kck, frame, length);
    return callbacks.send(callbacks.context, frame, length, installAfter);
  }

  bool Supplicant::verifyMic(uint8_t* frame, size_t frameLength) {
    // The temporary PTK of the latest message 1 is tried first; it becomes the PTK once a
    // frame proves it, and a new SNonce is drawn for any later message 1 (hostap).
    bool ok = false;
    if(tptkSet && micMatches(tptk.kck, frame, frameLength)) {
      ok = true;
      memcpy(&ptk, &tptk, sizeof(ptk));
      secureZero(&tptk, sizeof(tptk));
      tptkSet = false;
      ptkSet = true;
      ptkInstalled = false;
      renewSnonce = true;
    }
    if(!ok && ptkSet && micMatches(ptk.kck, frame, frameLength)) { ok = true; }
    if(!ok) { return false; }
    memcpy(replayCounter, frame + eapolHeaderLength + offReplay, replayLength);
    replayCounterSet = true;
    return true;
  }

  bool Supplicant::decryptKeyData(uint16_t info, uint8_t* keyData, size_t& keyDataLength) const {
    if((info & infoMic) == 0U) { return false; }   // only decrypted after the MIC verified
    if((keyDataLength < 24U) || ((keyDataLength % 8U) != 0U) || (keyDataLength > maxKeyDataLength)) { return false; }
    if(!Crypto::aesKeyUnwrap(ptk.kek, keyData, keyDataLength, keyData)) { return false; }
    keyDataLength -= 8U;
    return true;
  }

  Supplicant::Outcome Supplicant::receive(const uint8_t source[addressLength], uint8_t* frame, size_t length, bool wasProtected) {
    if(state == State::Idle) { return Outcome::Ignored; }
    if(memcmp(source, association.apAddress, addressLength) != 0) { return Outcome::Ignored; }
    if((length < eapolHeaderLength + keyHeaderLength) || (frame[1] != eapolTypeKey)) { return Outcome::Ignored; }
    const size_t bodyLength = be16(frame + 2);
    if((bodyLength < keyHeaderLength) || (bodyLength > length - eapolHeaderLength)) { return Outcome::Ignored; }
    const size_t frameLength = eapolHeaderLength + bodyLength;   // trailing padding is not covered by the MIC
    uint8_t* const key = frame + eapolHeaderLength;
    if(key[0] != descriptorRsn) { return Outcome::Ignored; }
    size_t keyDataLength = be16(key + offDataLength);
    if(keyDataLength > bodyLength - keyHeaderLength) { return Outcome::Ignored; }
    if(replayCounterSet && (memcmp(key + offReplay, replayCounter, replayLength) <= 0)) { return Outcome::Ignored; }

    const uint16_t info = be16(key + offInfo);
    if(((info & (infoSmk | infoRequest | infoError)) != 0U) || ((info & infoAck) == 0U)) { return Outcome::Ignored; }
    if((info & infoVersionMask) != descriptorVersion()) { return Outcome::Ignored; }

    if(((info & infoMic) != 0U) && !verifyMic(frame, frameLength)) { return Outcome::Ignored; }

    uint8_t* const keyData = key + keyHeaderLength;
    if(((info & infoEncrypted) != 0U) && !decryptKeyData(info, keyData, keyDataLength)) { return Outcome::Ignored; }

    if((info & infoPairwise) != 0U) {
      if((info & infoIndexMask) != 0U) { return Outcome::Ignored; }
      if((info & (infoMic | infoEncrypted)) != 0U) {
        return processMessage3(key, keyData, keyDataLength);
      }
      return processMessage1(key, wasProtected);
    }
    if((info & infoMic) != 0U) {
      return processGroup1(key, keyData, keyDataLength);
    }
    return Outcome::Ignored;
  }

  Supplicant::Outcome Supplicant::processMessage1(const uint8_t* key, bool wasProtected) {
    // Once the PTK is in use under PMF, a plaintext message 1 could only be forged (hostap).
    if(!wasProtected && ptkInstalled && association.pmf) { return Outcome::Ignored; }
    if(renewSnonce) {
      callbacks.random(snonce, sizeof(snonce));
      renewSnonce = false;
    }
    memcpy(anonce, key + offNonce, nonceLength);
    derivePtk(anonce, tptk);
    tptkSet = true;
    if(state != State::Completed) { state = State::Handshake; }

    uint8_t keyData[2U * maxElementLength];
    memcpy(keyData, association.ownRsn, association.ownRsnLength);
    size_t keyDataLength = association.ownRsnLength;
    if(association.ownRsnxLength > 0U) {
      memcpy(keyData + keyDataLength, association.ownRsnx, association.ownRsnxLength);
      keyDataLength += association.ownRsnxLength;
    }
    const uint16_t info = static_cast<uint16_t>(descriptorVersion() | infoPairwise | infoMic);
    if(!sendKey(key, info, snonce, keyData, keyDataLength, tptk.kck, false)) { return Outcome::Ignored; }
    return Outcome::Answered;
  }

  Supplicant::Outcome Supplicant::processMessage3(const uint8_t* key, const uint8_t* keyData, size_t keyDataLength) {
    const uint16_t info = be16(key + offInfo);
    if(((info & infoMic) == 0U) || ((info & infoEncrypted) == 0U) || ((info & infoInstall) == 0U)) { return fail(reasonUnspecified); }
    if(memcmp(anonce, key + offNonce, nonceLength) != 0) { return fail(reasonUnspecified); }
    if(be16(key + offKeyLength) != tkLength) { return fail(reasonUnspecified); }

    Ie::KeyData kd;
    if(!Ie::parseKeyData(keyData, keyDataLength, kd)) { return fail(reasonUnspecified); }
    // Downgrade protection: the RSN element and RSNXE must be exactly what the AP advertised.
    if((kd.rsn == nullptr) || !sameElement(kd.rsn, kd.rsnLength, association.apRsn, association.apRsnLength)) { return fail(reasonIeDiffers); }
    if(!sameElement(kd.rsnx, kd.rsnxLength, association.apRsnx, association.apRsnxLength)) { return fail(reasonIeDiffers); }
    const size_t gtkKeyLength = (association.groupCipher == Ie::cipherTkip) ? 32U : 16U;
    if((kd.gtk == nullptr) || (kd.gtkLength != 2U + gtkKeyLength)) { return fail(reasonInvalidGroupCipher); }
    if(association.pmf && ((kd.igtk == nullptr) || (kd.igtkLength != igtkKdeLength))) { return fail(reasonUnspecified); }

    // A retransmitted message 3 after the keys went in only gets a new message 4.
    const bool installAfter = !ptkInstalled;
    if(installAfter) {
      memcpy(pendingGtkKde, kd.gtk, kd.gtkLength);
      pendingGtkKdeLength = kd.gtkLength;
      memcpy(pendingRsc, key + offRsc, sizeof(pendingRsc));
      pendingIgtk = association.pmf;
      if(pendingIgtk) { memcpy(pendingIgtkKde, kd.igtk, igtkKdeLength); }
      pendingTransitionDisable = kd.hasTransitionDisable;
      pendingTransitionBitmap = kd.transitionDisable;
      state = State::InstallPending;
    }
    const uint16_t reply = static_cast<uint16_t>((info & infoSecure) | descriptorVersion() | infoPairwise | infoMic);
    if(!sendKey(key, reply, nullptr, nullptr, 0U, ptk.kck, installAfter)) { return fail(reasonUnspecified); }
    return Outcome::Answered;
  }

  void Supplicant::transmitted() {
    if(state == State::InstallPending) { installPending(); }
  }

  void Supplicant::installPending() {
    if(!ptkInstalled) {
      if(!callbacks.installPairwise(callbacks.context, ptk.tk)) {
        (void)fail(reasonUnspecified);
        return;
      }
      ptkInstalled = true;
      secureZero(ptk.tk, sizeof(ptk.tk));
    }
    const bool gtkOk = installGtk(pendingGtkKde, pendingGtkKdeLength, pendingRsc);
    const bool igtkOk = !pendingIgtk || installIgtk(pendingIgtkKde, igtkKdeLength);
    secureZero(pendingGtkKde, sizeof(pendingGtkKde));
    secureZero(pendingIgtkKde, sizeof(pendingIgtkKde));
    pendingGtkKdeLength = 0U;
    pendingIgtk = false;
    if(!gtkOk || !igtkOk) {
      (void)fail(reasonUnspecified);
      return;
    }
    state = State::Completed;
    if(callbacks.completed != nullptr) { callbacks.completed(callbacks.context); }
    if(pendingTransitionDisable && (callbacks.transitionDisable != nullptr)) {
      callbacks.transitionDisable(callbacks.context, pendingTransitionBitmap);
    }
    pendingTransitionDisable = false;
  }

  // GTK KDE: key ID in bits 0-1 and Tx in bit 2 of the first octet, a reserved octet, the key.
  bool Supplicant::installGtk(const uint8_t* kde, size_t length, const uint8_t* rsc) {
    const size_t keyLength = (association.groupCipher == Ie::cipherTkip) ? 32U : 16U;
    if(length != 2U + keyLength) { return false; }
    const uint8_t keyId = static_cast<uint8_t>(kde[0] & 0x03U);
    if(keyId == 0U) { return false; }               // key ID 0 belongs to the pairwise key
    const uint8_t* const newKey = kde + 2;
    // Never reinstall the key in use: that would reset its replay counter (KRACK).
    if((gtkLength == keyLength) && (memcmp(gtk, newKey, keyLength) == 0)) { return true; }
    uint8_t key[32];
    memcpy(key, newKey, keyLength);
    if(association.groupCipher == Ie::cipherTkip) {
      // The station receives with the AP's Tx MIC key: swap the two Michael keys (hostap).
      memcpy(key + 16, newKey + 24, 8U);
      memcpy(key + 24, newKey + 16, 8U);
    }
    // The Tx bit only matters to group-key-only networks; with a pairwise key in use, a GTK
    // installed for transmit would take over unicast (hostap's gtk_tx_bit_workaround).
    const bool ok = callbacks.installGroup(callbacks.context, association.groupCipher, keyId, false, key, keyLength, rsc);
    secureZero(key, sizeof(key));
    if(!ok) { return false; }
    memcpy(gtk, newKey, keyLength);
    gtkLength = keyLength;
    return true;
  }

  // IGTK KDE: key ID (2 octets, 4 or 5), IPN (6 octets), the key.
  bool Supplicant::installIgtk(const uint8_t* kde, size_t length) {
    if(length != igtkKdeLength) { return false; }
    uint16_t keyId = static_cast<uint16_t>(kde[0] | (static_cast<uint32_t>(kde[1]) << 8U));
    // Some APs set spurious high bits (hostap keeps the low octet when it is 4 or 5).
    if((keyId > 4095U) && (((keyId & 0xffU) == 4U) || ((keyId & 0xffU) == 5U))) { keyId = static_cast<uint16_t>(keyId & 0xffU); }
    if((keyId != 4U) && (keyId != 5U)) { return false; }
    const uint8_t* const newKey = kde + 8;
    if(igtkSet && (memcmp(igtk, newKey, sizeof(igtk)) == 0)) { return true; }
    if((callbacks.installIntegrityGroup == nullptr) || !callbacks.installIntegrityGroup(callbacks.context, keyId, kde + 2, newKey)) { return false; }
    memcpy(igtk, newKey, sizeof(igtk));
    igtkSet = true;
    return true;
  }

  Supplicant::Outcome Supplicant::processGroup1(const uint8_t* key, const uint8_t* keyData, size_t keyDataLength) {
    const uint16_t info = be16(key + offInfo);
    if((state != State::Completed) || ((info & infoEncrypted) == 0U) || ((info & infoSecure) == 0U)) { return Outcome::Ignored; }
    Ie::KeyData kd;
    if(!Ie::parseKeyData(keyData, keyDataLength, kd) || ((kd.gtk == nullptr) && (kd.igtk == nullptr))) { return Outcome::Ignored; }
    if((kd.gtk != nullptr) && !installGtk(kd.gtk, kd.gtkLength, key + offRsc)) { return fail(reasonUnspecified); }
    if((kd.igtk != nullptr) && (!association.pmf || !installIgtk(kd.igtk, kd.igtkLength))) { return fail(reasonUnspecified); }

    const uint16_t reply = static_cast<uint16_t>((info & infoIndexMask) | descriptorVersion() | infoSecure | infoMic);
    if(!sendKey(key, reply, nullptr, nullptr, 0U, ptk.kck, false)) { return Outcome::Ignored; }
    return Outcome::Answered;
  }

  Supplicant::Outcome Supplicant::fail(uint16_t reason) {
    if(callbacks.deauthenticate != nullptr) { callbacks.deauthenticate(callbacks.context, reason); }
    reset();
    return Outcome::Failed;
  }

}  // namespace WifiSecurity
