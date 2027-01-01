#include "esp8266WpaSupplicant.hpp"

#include <string.h>

#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaEapol.hpp"
#include "esp8266WpaIe.hpp"

namespace Esp8266Wpa {

  namespace {

    using Crypto::Chunk;
    using Crypto::secureZero;

    using Eapol::be16;
    using Eapol::headerLength;
    using Eapol::infoAck;
    using Eapol::infoEncrypted;
    using Eapol::infoError;
    using Eapol::infoIndexMask;
    using Eapol::infoInstall;
    using Eapol::infoMic;
    using Eapol::infoPairwise;
    using Eapol::infoRequest;
    using Eapol::infoSecure;
    using Eapol::infoSmk;
    using Eapol::infoVersionMask;
    using Eapol::keyHeaderLength;
    using Eapol::nonceLength;
    using Eapol::offDataLength;
    using Eapol::offInfo;
    using Eapol::offKeyLength;
    using Eapol::offNonce;
    using Eapol::offReplay;
    using Eapol::offRsc;
    using Eapol::putBe16;
    using Eapol::replayLength;
    using Eapol::tkLength;

    constexpr uint8_t eapolVersion = 1U;            // hostap's default, accepted by every AP

    constexpr uint16_t reasonUnspecified = 1U;
    constexpr uint16_t reasonIeDiffers = 17U;      // IE in 4-way handshake differs
    constexpr uint16_t reasonInvalidGroupCipher = 18U;

    constexpr size_t igtkKdeLength = 2U + 6U + 16U;

    // The longest frame sent: message 2 with the station's own elements as key data.
    constexpr size_t maxFrameLength = headerLength + keyHeaderLength + Supplicant::maxOwnElementsLength;

  }  // namespace

  Supplicant::Supplicant(const Callbacks& callbacks) :
    callbacks(callbacks) {}

  bool Supplicant::begin(const Association& params) {
    reset();
    const bool akmOk = (params.akm == Ie::akmPsk) || (params.akm == Ie::akmPskSha256) || (params.akm == Ie::akmSae);
    const bool groupOk = (params.groupCipher == Ie::cipherCcmp) || Ie::isTkip(params.groupCipher);
    const size_t ownRsnxLength = (params.ownRsnx != nullptr) ? params.ownRsnxLength : 0U;
    if(!akmOk || !groupOk || (params.ownRsn == nullptr) || (params.ownRsnLength + ownRsnxLength > maxOwnElementsLength) ||
       (callbacks.send == nullptr) || (callbacks.random == nullptr) || (callbacks.installPairwise == nullptr) || (callbacks.installGroup == nullptr)) {
      return false;
    }
    association = params;
    memcpy(ownElements, params.ownRsn, params.ownRsnLength);
    if(ownRsnxLength > 0U) { memcpy(ownElements + params.ownRsnLength, params.ownRsnx, ownRsnxLength); }
    ownElementsLength = params.ownRsnLength + ownRsnxLength;
    association.ownRsn = nullptr;                 // the caller's buffers need not outlive begin()
    association.ownRsnx = nullptr;
    state = State::Handshake;
    return true;
  }

  void Supplicant::apElementsDigest(const uint8_t* rsn, size_t rsnLength, const uint8_t* rsnx, size_t rsnxLength, uint8_t out[digestLength]) {
    // Each element carries its own length octet, so the concatenation cannot be split two ways.
    const Chunk chunks[2] = { { rsn, rsnLength }, { rsnx, (rsnx != nullptr) ? rsnxLength : 0U } };
    Crypto::sha256(chunks, 2U, out);
  }

  void Supplicant::reset() {
    secureZero(&association, sizeof(association));
    secureZero(&tptk, sizeof(tptk));
    secureZero(&ptk, sizeof(ptk));
    secureZero(&gtks, sizeof(gtks));
    secureZero(&igtks, sizeof(igtks));
    secureZero(pendingGtkKde, sizeof(pendingGtkKde));
    secureZero(pendingIgtkKde, sizeof(pendingIgtkKde));
    secureZero(snonce, sizeof(snonce));
    memset(ownElements, 0, sizeof(ownElements));
    ownElementsLength = 0U;
    memset(replayCounter, 0, sizeof(replayCounter));
    memset(anonce, 0, sizeof(anonce));
    state = State::Idle;
    replayCounterSet = false;
    renewSnonce = true;
    tptkSet = false;
    ptkSet = false;
    ptkInstalled = false;
    pendingGtkKdeLength = 0U;
    pendingIgtk = false;
    pendingTransitionDisable = false;
  }

  uint8_t Supplicant::descriptorVersion() const {
    return Eapol::descriptorVersion(association.akm);
  }

  void Supplicant::derivePtk(const uint8_t nonce[32], Ptk& out) const {
    Eapol::derivePtk(association.akm, association.pmk, association.ownAddress, association.apAddress, snonce, nonce, out);
  }

  bool Supplicant::sendKey(const uint8_t* request, uint16_t keyInfo, const uint8_t* nonce, const uint8_t* keyData, size_t keyDataLength, const uint8_t kck[16], bool installAfter, bool protect) const {
    const size_t length = headerLength + keyHeaderLength + keyDataLength;
    uint8_t frame[maxFrameLength] = { 0U };
    if(length > sizeof(frame)) { return false; }
    frame[0] = eapolVersion;
    frame[1] = Eapol::typeKey;
    putBe16(frame + 2, static_cast<uint16_t>(keyHeaderLength + keyDataLength));
    uint8_t* const key = frame + headerLength;
    key[0] = Eapol::descriptorRsn;
    putBe16(key + offInfo, keyInfo);
    // Message 2 repeats the key length of message 1; messages 4 and 2 of 2 carry zero (hostap).
    if(nonce != nullptr) {
      memcpy(key + offKeyLength, request + offKeyLength, 2U);
      memcpy(key + offNonce, nonce, nonceLength);
    }
    memcpy(key + offReplay, request + offReplay, replayLength);
    putBe16(key + offDataLength, static_cast<uint16_t>(keyDataLength));
    if(keyDataLength > 0U) { memcpy(key + keyHeaderLength, keyData, keyDataLength); }
    Eapol::writeMic(association.akm, kck, frame, length);
    const bool sent = callbacks.send(callbacks.context, frame, length, installAfter, protect);
    secureZero(frame, length);
    return sent;
  }

  bool Supplicant::verifyMic(uint8_t* frame, size_t frameLength) {
    // The temporary PTK of the latest message 1 is tried first; it becomes the PTK once a
    // frame proves it, and a new SNonce is drawn for any later message 1 (hostap).
    bool ok = false;
    if(tptkSet && Eapol::micMatches(association.akm, tptk.kck, frame, frameLength)) {
      ok = true;
      memcpy(&ptk, &tptk, sizeof(ptk));
      secureZero(&tptk, sizeof(tptk));
      tptkSet = false;
      ptkSet = true;
      ptkInstalled = false;
      renewSnonce = true;
    }
    if(!ok && ptkSet && Eapol::micMatches(association.akm, ptk.kck, frame, frameLength)) { ok = true; }
    if(!ok) { return false; }
    memcpy(replayCounter, frame + headerLength + offReplay, replayLength);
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
    if((length < headerLength + keyHeaderLength) || (frame[1] != Eapol::typeKey)) { return Outcome::Ignored; }
    const size_t bodyLength = be16(frame + 2);
    if((bodyLength < keyHeaderLength) || (bodyLength > length - headerLength)) { return Outcome::Ignored; }
    const size_t frameLength = headerLength + bodyLength;   // trailing padding is not covered by the MIC
    uint8_t* const key = frame + headerLength;
    if(key[0] != Eapol::descriptorRsn) { return Outcome::Ignored; }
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
        return processMessage3(key, keyData, keyDataLength, wasProtected);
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
    // Message 4 is on its way out, and the keys go in behind it: anybody could have sent this one.
    if(state == State::InstallPending) { return Outcome::Ignored; }
    if(renewSnonce) {
      callbacks.random(snonce, sizeof(snonce));
      renewSnonce = false;
    }
    memcpy(anonce, key + offNonce, nonceLength);
    derivePtk(anonce, tptk);
    tptkSet = true;
    if(state != State::Completed) { state = State::Handshake; }

    const uint16_t info = static_cast<uint16_t>(descriptorVersion() | infoPairwise | infoMic);
    // The answer goes as the request came: in the clear while the AP has no key yet, a repeated
    // message 3 included, and under the old key in a rekey, where the AP drops a plaintext one.
    if(!sendKey(key, info, snonce, ownElements, ownElementsLength, tptk.kck, false, wasProtected)) { return Outcome::Ignored; }
    return Outcome::Answered;
  }

  Supplicant::Outcome Supplicant::processMessage3(const uint8_t* key, const uint8_t* keyData, size_t keyDataLength, bool wasProtected) {
    const uint16_t info = be16(key + offInfo);
    if(((info & infoMic) == 0U) || ((info & infoEncrypted) == 0U) || ((info & infoInstall) == 0U)) { return fail(reasonUnspecified); }
    if(memcmp(anonce, key + offNonce, nonceLength) != 0) { return fail(reasonUnspecified); }
    if(be16(key + offKeyLength) != tkLength) { return fail(reasonUnspecified); }

    Ie::KeyData kd;
    if(!Ie::parseKeyData(keyData, keyDataLength, kd)) { return fail(reasonUnspecified); }
    // Downgrade protection: the RSN element and RSNXE must be exactly what the AP advertised.
    if(kd.rsn == nullptr) { return fail(reasonIeDiffers); }
    uint8_t digest[digestLength];
    apElementsDigest(kd.rsn, kd.rsnLength, kd.rsnx, kd.rsnxLength, digest);
    if(!Crypto::constantTimeEqual(digest, association.apElements, digestLength)) { return fail(reasonIeDiffers); }
    // cppcheck-suppress knownConditionTrueFalse ; constant with ESP8266_WPA_NO_LEGACY
    const size_t gtkKeyLength = Ie::isTkip(association.groupCipher) ? 32U : 16U;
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
      // It counts only on a connection made with the algorithm it leaves on (WPA3 9.3.2).
      pendingTransitionDisable = kd.hasTransitionDisable && (association.akm == Ie::akmSae);
      pendingTransitionBitmap = kd.transitionDisable;
      state = State::InstallPending;
    }
    const uint16_t reply = static_cast<uint16_t>((info & infoSecure) | descriptorVersion() | infoPairwise | infoMic);
    if(!sendKey(key, reply, nullptr, nullptr, 0U, ptk.kck, installAfter, wasProtected)) { return fail(reasonUnspecified); }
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
    // cppcheck-suppress knownConditionTrueFalse ; constant with ESP8266_WPA_NO_LEGACY
    const size_t keyLength = Ie::isTkip(association.groupCipher) ? 32U : 16U;
    if(length != 2U + keyLength) { return false; }
    const uint8_t keyId = static_cast<uint8_t>(kde[0] & 0x03U);
    if(keyId == 0U) { return false; }               // key ID 0 belongs to the pairwise key
    const uint8_t* const newKey = kde + 2;
    // Never reinstall a key in use, an older one included: that would reset its replay counter (KRACK).
    if(gtks.contains(newKey)) { return true; }
    uint8_t key[32];
    memcpy(key, newKey, keyLength);
    // cppcheck-suppress knownConditionTrueFalse ; constant with ESP8266_WPA_NO_LEGACY
    if(Ie::isTkip(association.groupCipher)) {
      // The station receives with the AP's Tx MIC key: swap the two Michael keys (hostap).
      memcpy(key + 16, newKey + 24, 8U);
      memcpy(key + 24, newKey + 16, 8U);
    }
    // The Tx bit only matters to group-key-only networks; with a pairwise key in use, a GTK
    // installed for transmit would take over unicast (hostap's gtk_tx_bit_workaround).
    const bool ok = callbacks.installGroup(callbacks.context, association.groupCipher, keyId, false, key, keyLength, rsc);
    secureZero(key, sizeof(key));
    if(!ok) { return false; }
    gtks.hold(keyId - 1U, newKey);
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
    if(igtks.contains(newKey)) { return true; }
    if((callbacks.installIntegrityGroup == nullptr) || !callbacks.installIntegrityGroup(callbacks.context, keyId, kde + 2, newKey)) { return false; }
    igtks.hold(keyId - 4U, newKey);
    return true;
  }

  Supplicant::Outcome Supplicant::processGroup1(const uint8_t* key, const uint8_t* keyData, size_t keyDataLength) {
    const uint16_t info = be16(key + offInfo);
    if((state != State::Completed) || ((info & infoEncrypted) == 0U) || ((info & infoSecure) == 0U)) { return Outcome::Ignored; }
    Ie::KeyData kd;
    if(!Ie::parseKeyData(keyData, keyDataLength, kd) || ((kd.gtk == nullptr) && (kd.igtk == nullptr))) { return Outcome::Ignored; }
    if((kd.gtk != nullptr) && !installGtk(kd.gtk, kd.gtkLength, key + offRsc)) { return fail(reasonUnspecified); }
    if(association.pmf && (kd.igtk != nullptr) && !installIgtk(kd.igtk, kd.igtkLength)) { return fail(reasonUnspecified); }

    const uint16_t reply = static_cast<uint16_t>((info & infoIndexMask) | descriptorVersion() | infoSecure | infoMic);
    if(!sendKey(key, reply, nullptr, nullptr, 0U, ptk.kck, false, true)) { return Outcome::Ignored; }
    return Outcome::Answered;
  }

  Supplicant::Outcome Supplicant::fail(uint16_t reason) {
    if(callbacks.deauthenticate != nullptr) { callbacks.deauthenticate(callbacks.context, reason); }
    reset();
    return Outcome::Failed;
  }

}  // namespace Esp8266Wpa
