#include "esp8266WpaAuthenticator.hpp"

#include <string.h>

#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaIe.hpp"

namespace Esp8266Wpa {

  namespace {

    using Crypto::secureZero;
    using Eapol::be16;
    using Eapol::headerLength;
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

    constexpr uint8_t eapolVersion = 2U;            // 802.1X-2004, hostapd's default

    constexpr uint16_t reasonUnspecified = 1U;
    constexpr uint16_t reasonHandshakeTimeout = 15U;
    constexpr uint16_t reasonGroupKeyTimeout = 16U;
    constexpr uint16_t reasonIeDiffers = 17U;       // IE in 4-way handshake differs

    bool namesPmkid(const uint8_t* pmkids, uint16_t pmkidCount, const uint8_t* pmkid) {
      for(uint16_t i = 0U; i < pmkidCount; i++) {
        if(memcmp(pmkids + static_cast<size_t>(i) * Ie::pmkidLength, pmkid, Ie::pmkidLength) == 0) { return true; }
      }
      return false;
    }

    // GTK KDE: 0xdd, length, 00-0F-AC, type 1, key ID octet, reserved octet, the key.
    constexpr size_t gtkKdeLength = 8U + Authenticator::gtkLength;
    // IGTK KDE: 0xdd, length, 00-0F-AC, type 9, key ID (2), IPN (6), the key.
    constexpr size_t igtkKdeLength = 14U + Authenticator::gtkLength;
    constexpr size_t maxPlainKeyData = ((Authenticator::maxRsnLength + Authenticator::rsnxLength + gtkKdeLength + igtkKdeLength + 1U + 7U) / 8U) * 8U;
    constexpr size_t maxKeyData = maxPlainKeyData + 8U;
    constexpr size_t maxFrameLength = headerLength + keyHeaderLength + maxKeyData;

    uint64_t be64(const uint8_t* p) {
      uint64_t value = 0U;
      for(size_t i = 0U; i < replayLength; i++) { value = (value << 8U) | p[i]; }
      return value;
    }

    void putBe64(uint8_t* p, uint64_t value) {
      for(size_t i = replayLength; i > 0U; i--) {
        p[i - 1U] = static_cast<uint8_t>(value & 0xffU);
        value >>= 8U;
      }
    }

    void elementDigest(const uint8_t* element, size_t length, uint8_t out[32]) {
      const Crypto::Chunk chunk = { element, length };
      Crypto::sha256(&chunk, 1U, out);
    }

    bool due(uint32_t nowMs, uint32_t deadline) {
      return static_cast<int32_t>(nowMs - deadline) >= 0;
    }

  }  // namespace

  Authenticator::Station::Station(const uint8_t address[addressLength], void* handle) :
    userHandle(handle) {
    memcpy(stationAddress, address, addressLength);
  }

  Authenticator::Station::~Station() {
    wipe();
  }

  void Authenticator::Station::wipe() {
    secureZero(&ptk, sizeof(ptk));
    secureZero(anonce, sizeof(anonce));
    secureZero(pmk, sizeof(pmk));
  }

  Authenticator::Authenticator(const Callbacks& callbacks) :
    callbacks(callbacks) {}

  bool Authenticator::begin(const uint8_t address[addressLength], const Config& settings, const uint8_t* pskPmk) {
    end();
    if((callbacks.send == nullptr) || (callbacks.installPairwise == nullptr) || (callbacks.installGroup == nullptr) ||
       (callbacks.authorize == nullptr) || (callbacks.deauthenticate == nullptr) || (callbacks.random == nullptr)) {
      return false;
    }
    const bool pmfOn = settings.pmf != Pmf::Disabled;
    // SAE needs PMF (WPA3 2.2), and only transition mode may leave it optional.
    if((!settings.psk && !settings.sae) || (settings.psk && (pskPmk == nullptr)) || (settings.sae && !pmfOn) || (settings.sae && !settings.psk && (settings.pmf != Pmf::Required)) ||
       (settings.sae && (callbacks.saePmk == nullptr)) || (pmfOn && (callbacks.installIntegrityGroup == nullptr))) {
      return false;
    }
    config = settings;
    Ie::RsnSelection selection;
    selection.groupCipher = Ie::cipherCcmp;
    selection.pairwiseCipher = Ie::cipherCcmp;
    selection.akm = settings.psk ? Ie::akmPsk : Ie::akmSae;
    selection.secondAkm = (settings.psk && settings.sae) ? Ie::akmSae : 0U;
    selection.capabilities = static_cast<uint16_t>((pmfOn ? Ie::capabilityMfpc : 0U) | ((settings.pmf == Pmf::Required) ? Ie::capabilityMfpr : 0U));
    ownRsnLength = Ie::buildRsn(selection, ownElements, maxRsnLength);
    ownRsnxLength = settings.sae ? Ie::buildRsnxH2e(ownElements + ownRsnLength, rsnxLength) : 0U;
    if((ownRsnLength == 0U) || (settings.sae && (ownRsnxLength == 0U))) { return false; }
    memcpy(ownAddress, address, addressLength);
    if(settings.psk) { memcpy(pmk, pskPmk, pmkLength); }
    gtkId = groupKeyId;
    igtkId = integrityGroupKeyId;
    callbacks.random(gtk, gtkLength);
    bool installed = callbacks.installGroup(callbacks.context, groupKeyId, gtk);
    if(installed && pmfOn) {
      callbacks.random(igtk, gtkLength);
      installed = callbacks.installIntegrityGroup(callbacks.context, integrityGroupKeyId, igtk);
    }
    if(!installed) {
      end();
      return false;
    }
    serving = true;
    return true;
  }

  void Authenticator::end() {
    secureZero(pmk, sizeof(pmk));
    secureZero(gtk, sizeof(gtk));
    secureZero(igtk, sizeof(igtk));
    secureZero(nextGtk, sizeof(nextGtk));
    secureZero(nextIgtk, sizeof(nextIgtk));
    rekeying = false;
    while(stations != nullptr) { unlink(*stations); }
    serving = false;
  }

  bool Authenticator::admit(Station& station, const uint8_t* element, size_t length) const {
    if(!serving || (station.state != Station::State::Idle)) { return false; }
    if((element == nullptr) || (length < 2U) || (element[0] != Ie::elementRsn)) { return false; }
    const size_t elementLength = 2U + element[1];
    if(elementLength > length) { return false; }
    Ie::Rsn rsn;
    if(!Ie::parseRsn(element, elementLength, rsn)) { return false; }
    // An association request names exactly one pairwise suite and one AKM.
    const bool psk = config.psk && (rsn.akms == Ie::suiteBit(Ie::akmPsk));
    const bool sae = config.sae && (rsn.akms == Ie::suiteBit(Ie::akmSae));
    if((rsn.groupCipher != Ie::cipherCcmp) || (rsn.pairwise != Ie::suiteBit(Ie::cipherCcmp)) || (!psk && !sae)) { return false; }
    // Protection: what one side requires the other must support (12.6.3), and SAE has it always.
    const bool capable = (rsn.capabilities & Ie::capabilityMfpc) != 0U;
    const bool required = (rsn.capabilities & Ie::capabilityMfpr) != 0U;
    const bool pmfOn = config.pmf != Pmf::Disabled;
    if((required && !pmfOn) || ((config.pmf == Pmf::Required) && !capable) || (sae && !capable)) { return false; }
    const bool pmf = pmfOn && capable;
    if(pmf && (rsn.groupMgmtCipher != Ie::cipherBipCmac128)) { return false; }
    const uint8_t* key = pmk;
    if(sae && !saeKey(station, rsn.pmkids, rsn.pmkidCount, &key)) { return false; }
    memcpy(station.pmk, key, pmkLength);
    station.stationAkm = sae ? Ie::akmSae : Ie::akmPsk;
    station.pmf = pmf;
    elementDigest(element, elementLength, station.elementDigest);
    station.state = Station::State::Admitted;
    return true;
  }

  // The PMK of the station's accepted SAE exchange; a PMKID the station names must be its.
  bool Authenticator::saeKey(const Station& station, const uint8_t* pmkids, uint16_t pmkidCount, const uint8_t** key) const {
    const uint8_t* pmkid = nullptr;
    if(!callbacks.saePmk(callbacks.context, station, key, &pmkid)) { return false; }
    return (pmkidCount == 0U) || namesPmkid(pmkids, pmkidCount, pmkid);
  }

  bool Authenticator::needsFreshSae(const uint8_t* element, size_t length, const uint8_t* exchangePmkid) const {
    if(!serving || !config.sae || (element == nullptr) || (length < 2U) || (element[0] != Ie::elementRsn)) { return false; }
    const size_t elementLength = 2U + element[1];
    Ie::Rsn rsn;
    if((elementLength > length) || !Ie::parseRsn(element, elementLength, rsn) || (rsn.akms != Ie::suiteBit(Ie::akmSae))) { return false; }
    if(exchangePmkid == nullptr) { return true; }
    return (rsn.pmkidCount != 0U) && !namesPmkid(rsn.pmkids, rsn.pmkidCount, exchangePmkid);
  }

  bool Authenticator::start(Station& station, uint32_t nowMs) {
    if(!serving || (station.state != Station::State::Admitted)) { return false; }
    callbacks.random(station.anonce, sizeof(station.anonce));
    station.state = Station::State::Message1;
    station.attempts = 0U;
    station.window = station.replay + 1U;
    station.deadline = nowMs + retryMs;
    link(station);
    (void)sendMessage1(station);
    return true;
  }

  bool Authenticator::sendKey(Station& station, uint16_t info, uint16_t keyLength, const uint8_t* nonce, const uint8_t* rsc, const uint8_t* keyData, size_t keyDataLength, bool withMic) const {
    const size_t length = headerLength + keyHeaderLength + keyDataLength;
    uint8_t frame[maxFrameLength] = { 0U };
    if(length > sizeof(frame)) { return false; }
    frame[0] = eapolVersion;
    frame[1] = Eapol::typeKey;
    putBe16(frame + 2, static_cast<uint16_t>(keyHeaderLength + keyDataLength));
    uint8_t* const key = frame + headerLength;
    key[0] = Eapol::descriptorRsn;
    putBe16(key + offInfo, info);
    putBe16(key + offKeyLength, keyLength);
    station.replay++;
    putBe64(key + offReplay, station.replay);
    if(nonce != nullptr) { memcpy(key + offNonce, nonce, nonceLength); }
    if(rsc != nullptr) { memcpy(key + offRsc, rsc, 6U); }
    putBe16(key + offDataLength, static_cast<uint16_t>(keyDataLength));
    if(keyDataLength > 0U) { memcpy(key + keyHeaderLength, keyData, keyDataLength); }
    if(withMic) { Eapol::writeMic(station.stationAkm, station.ptk.kck, frame, length); }
    station.attempts++;
    const bool sent = callbacks.send(callbacks.context, station, frame, length);
    secureZero(frame, length);
    return sent;
  }

  bool Authenticator::sendMessage1(Station& station) {
    const uint16_t info = static_cast<uint16_t>(Eapol::descriptorVersion(station.stationAkm) | Eapol::infoPairwise | Eapol::infoAck);
    return sendKey(station, info, static_cast<uint16_t>(Eapol::tkLength), station.anonce, nullptr, nullptr, 0U, false);
  }

  // The GTK KDE and, for a station with PMF, the IGTK KDE: of the keys in use, or with `next`
  // of the ones a running rekey hands out, whose sequence counters start at zero.
  size_t Authenticator::groupKdes(const Station& station, bool next, uint8_t* out) const {
    uint8_t* const kde = out;
    kde[0] = Ie::elementVendor;
    kde[1] = static_cast<uint8_t>(gtkKdeLength - 2U);
    kde[2] = 0x00U;
    kde[3] = 0x0fU;
    kde[4] = 0xacU;
    kde[5] = 1U;
    kde[6] = next ? static_cast<uint8_t>(3U - gtkId) : gtkId;   // Tx bit clear: the station only receives with it
    kde[7] = 0U;
    memcpy(kde + 8, next ? nextGtk : gtk, gtkLength);
    if(!station.pmf) { return gtkKdeLength; }
    uint8_t* const integrity = out + gtkKdeLength;
    const uint16_t id = next ? static_cast<uint16_t>(9U - igtkId) : igtkId;
    integrity[0] = Ie::elementVendor;
    integrity[1] = static_cast<uint8_t>(igtkKdeLength - 2U);
    integrity[2] = 0x00U;
    integrity[3] = 0x0fU;
    integrity[4] = 0xacU;
    integrity[5] = 9U;
    integrity[6] = static_cast<uint8_t>(id & 0xffU);
    integrity[7] = static_cast<uint8_t>(id >> 8);
    memset(integrity + 8, 0, 6U);
    if(!next && (callbacks.integrityGroupSequence != nullptr)) { callbacks.integrityGroupSequence(callbacks.context, integrity + 8); }
    memcpy(integrity + 14, next ? nextIgtk : igtk, gtkLength);
    return gtkKdeLength + igtkKdeLength;
  }

  // Pads the key data with 0xdd and zeros to a multiple of 8, wraps it with the KEK and sends it.
  bool Authenticator::sendWrapped(Station& station, uint16_t info, uint16_t keyLength, const uint8_t* nonce, const uint8_t* rsc, uint8_t* plain, size_t length) {
    if((length % 8U) != 0U) {
      plain[length] = Ie::elementVendor;
      length = ((length / 8U) + 1U) * 8U;
    }
    uint8_t wrapped[maxKeyData];
    const bool ok = Crypto::aesKeyWrap(station.ptk.kek, plain, length, wrapped);
    secureZero(plain, maxPlainKeyData);
    if(!ok) { return false; }
    const bool sent = sendKey(station, info, keyLength, nonce, rsc, wrapped, length + 8U, true);
    secureZero(wrapped, sizeof(wrapped));
    return sent;
  }

  bool Authenticator::sendMessage3(Station& station) {
    // Key data: the own RSN element and RSNXE as beacons carry them, then the group key KDEs.
    uint8_t plain[maxPlainKeyData] = { 0U };
    size_t length = beaconElementsLength();
    memcpy(plain, ownElements, length);
    length += groupKdes(station, false, plain + length);
    uint8_t rsc[6] = { 0U };
    if(callbacks.groupSequence != nullptr) { callbacks.groupSequence(callbacks.context, rsc); }
    const uint16_t info = static_cast<uint16_t>(Eapol::descriptorVersion(station.stationAkm) | Eapol::infoPairwise | Eapol::infoInstall | Eapol::infoAck | Eapol::infoMic |
                                                Eapol::infoSecure | Eapol::infoEncrypted);
    return sendWrapped(station, info, static_cast<uint16_t>(Eapol::tkLength), station.anonce, rsc, plain, length);
  }

  // Group message 1 (12.7.7): EAPOL-Key(1,1,1,0,G,0,Key RSC,0,MIC,GTK[N],IGTK[M]), key length
  // zero; the new key's sequence counter starts at zero.
  bool Authenticator::sendGroupMessage1(Station& station) {
    uint8_t plain[maxPlainKeyData] = { 0U };
    const size_t length = groupKdes(station, true, plain);
    const uint16_t info = static_cast<uint16_t>(Eapol::descriptorVersion(station.stationAkm) | Eapol::infoAck | Eapol::infoMic | Eapol::infoSecure | Eapol::infoEncrypted);
    return sendWrapped(station, info, 0U, nullptr, nullptr, plain, length);
  }

  Authenticator::Outcome Authenticator::receive(Station& station, uint8_t* frame, size_t length, uint32_t nowMs) {
    if((station.state != Station::State::Message1) && (station.state != Station::State::Message3) && (station.state != Station::State::GroupMessage1)) { return Outcome::Ignored; }
    if((length < headerLength + keyHeaderLength) || (frame[1] != Eapol::typeKey)) { return Outcome::Ignored; }
    const size_t bodyLength = be16(frame + 2);
    if((bodyLength < keyHeaderLength) || (bodyLength > length - headerLength)) { return Outcome::Ignored; }
    const size_t frameLength = headerLength + bodyLength;  // trailing padding is not covered by the MIC
    const uint8_t* const key = frame + headerLength;
    if(key[0] != Eapol::descriptorRsn) { return Outcome::Ignored; }
    if(be16(key + offDataLength) > bodyLength - keyHeaderLength) { return Outcome::Ignored; }

    const uint16_t info = be16(key + offInfo);
    constexpr uint32_t forbidden = Eapol::infoAck | Eapol::infoInstall | Eapol::infoRequest | Eapol::infoError | Eapol::infoSmk | Eapol::infoIndexMask;
    if(((info & Eapol::infoVersionMask) != Eapol::descriptorVersion(station.stationAkm)) || ((info & forbidden) != 0U)) { return Outcome::Ignored; }
    const bool group = station.state == Station::State::GroupMessage1;
    if((((info & Eapol::infoPairwise) == 0U) != group) || ((info & Eapol::infoMic) == 0U)) { return Outcome::Ignored; }
    // Only an answer to a frame of the message in flight counts.
    const uint64_t counter = be64(key + offReplay);
    if((counter < station.window) || (counter > station.replay)) { return Outcome::Ignored; }
    if(group) {
      if((info & Eapol::infoSecure) == 0U) { return Outcome::Ignored; }
      return processGroupMessage2(station, frame, frameLength);
    }

    if(station.state == Station::State::Message1) {
      if((info & Eapol::infoSecure) != 0U) { return Outcome::Ignored; }
      return processMessage2(station, frame, frameLength, nowMs);
    }
    if((info & Eapol::infoSecure) == 0U) { return Outcome::Ignored; }
    return processMessage4(station, frame, frameLength, nowMs);
  }

  Authenticator::Outcome Authenticator::processMessage2(Station& station, uint8_t* frame, size_t frameLength, uint32_t nowMs) {
    const uint8_t* const key = frame + headerLength;
    Eapol::Ptk ptk;
    Eapol::derivePtk(station.stationAkm, station.pmk, ownAddress, station.stationAddress, station.anonce, key + offNonce, ptk);
    const bool micOk = Eapol::micMatches(station.stationAkm, ptk.kck, frame, frameLength);
    if(!micOk) {
      // A wrong password looks the same: the station gets no answer and times out.
      secureZero(&ptk, sizeof(ptk));
      return Outcome::Ignored;
    }
    // Downgrade protection: the element must be the one the association request carried.
    Ie::KeyData kd;
    const size_t keyDataLength = be16(key + offDataLength);
    uint8_t digest[32] = { 0U };
    const bool parsed = Ie::parseKeyData(key + keyHeaderLength, keyDataLength, kd) && (kd.rsn != nullptr);
    if(parsed) { elementDigest(kd.rsn, kd.rsnLength, digest); }
    if(!parsed || (kd.rsnCount != 1U) || !Crypto::constantTimeEqual(digest, station.elementDigest, sizeof(digest))) {
      secureZero(&ptk, sizeof(ptk));
      return fail(station, reasonIeDiffers);
    }
    memcpy(&station.ptk, &ptk, sizeof(ptk));
    secureZero(&ptk, sizeof(ptk));
    station.state = Station::State::Message3;
    station.attempts = 0U;
    station.window = station.replay + 1U;
    station.deadline = nowMs + retryMs;
    if(!sendMessage3(station)) { return fail(station, reasonUnspecified); }
    return Outcome::Answered;
  }

  Authenticator::Outcome Authenticator::processMessage4(Station& station, uint8_t* frame, size_t frameLength, uint32_t nowMs) {
    if(!Eapol::micMatches(station.stationAkm, station.ptk.kck, frame, frameLength)) { return Outcome::Ignored; }
    // The key goes in once; nothing after this message reaches the station's state again.
    if(!callbacks.installPairwise(callbacks.context, station, station.ptk.tk)) { return fail(station, reasonUnspecified); }
    secureZero(station.ptk.tk, sizeof(station.ptk.tk));
    secureZero(station.anonce, sizeof(station.anonce));
    secureZero(station.pmk, sizeof(station.pmk));
    station.state = Station::State::Completed;
    callbacks.authorize(callbacks.context, station);
    // Message 3 carried the key in use; a running rekey hands this station the next one too.
    if(rekeying) { startGroupHandshake(station, nowMs); }
    return Outcome::Authorized;
  }

  Authenticator::Outcome Authenticator::processGroupMessage2(Station& station, uint8_t* frame, size_t frameLength) {
    if(!Eapol::micMatches(station.stationAkm, station.ptk.kck, frame, frameLength)) { return Outcome::Ignored; }
    station.state = Station::State::Completed;
    finishRekey();
    return Outcome::Rekeyed;
  }

  bool Authenticator::rekeyGroup(uint32_t nowMs) {
    if(!serving || rekeying) { return false; }
    callbacks.random(nextGtk, gtkLength);
    if(config.pmf != Pmf::Disabled) { callbacks.random(nextIgtk, gtkLength); }
    rekeying = true;
    for(Station* station = stations; station != nullptr; station = station->next) {
      if(station->state == Station::State::Completed) { startGroupHandshake(*station, nowMs); }
    }
    finishRekey();
    return true;
  }

  void Authenticator::startGroupHandshake(Station& station, uint32_t nowMs) {
    station.state = Station::State::GroupMessage1;
    station.attempts = 0U;
    station.window = station.replay + 1U;
    station.deadline = nowMs + retryMs;
    (void)sendGroupMessage1(station);
  }

  // Once no station is left to confirm, transmission moves to the new keys. Should one not go in,
  // the old ones stay, which every station still holds. One that has been sent message 3 has the
  // old keys too, and its message 4 starts its own group handshake.
  void Authenticator::finishRekey() {
    if(!rekeying) { return; }
    for(const Station* station = stations; station != nullptr; station = station->next) {
      if((station->state == Station::State::GroupMessage1) || (station->state == Station::State::Message3)) { return; }
    }
    rekeying = false;
    const uint8_t newGtkId = static_cast<uint8_t>(3U - gtkId);
    const uint16_t newIgtkId = static_cast<uint16_t>(9U - igtkId);
    if(callbacks.installGroup(callbacks.context, newGtkId, nextGtk)) {
      memcpy(gtk, nextGtk, gtkLength);
      gtkId = newGtkId;
    }
    if((config.pmf != Pmf::Disabled) && callbacks.installIntegrityGroup(callbacks.context, newIgtkId, nextIgtk)) {
      memcpy(igtk, nextIgtk, gtkLength);
      igtkId = newIgtkId;
    }
    secureZero(nextGtk, sizeof(nextGtk));
    secureZero(nextIgtk, sizeof(nextIgtk));
  }

  bool Authenticator::tick(uint32_t nowMs) {
    bool waiting = false;
    Station* station = stations;
    while(station != nullptr) {
      Station* const next = station->next;
      if(isWaiting(*station) && due(nowMs, station->deadline)) { retry(*station, nowMs); }
      waiting = waiting || isWaiting(*station);
      station = next;
    }
    finishRekey();
    return waiting;
  }

  bool Authenticator::isWaiting(const Station& station) {
    return (station.state == Station::State::Message1) || (station.state == Station::State::Message3) || (station.state == Station::State::GroupMessage1);
  }

  // Sends the message in flight again, or gives up on the station past its last attempt.
  void Authenticator::retry(Station& station, uint32_t nowMs) {
    const bool group = station.state == Station::State::GroupMessage1;
    if(station.attempts >= maxAttempts) {
      (void)fail(station, group ? reasonGroupKeyTimeout : reasonHandshakeTimeout);
      return;
    }
    station.deadline = nowMs + retryMs;
    if(station.state == Station::State::Message1) {
      (void)sendMessage1(station);
      return;
    }
    const bool sent = group ? sendGroupMessage1(station) : sendMessage3(station);
    if(!sent) { (void)fail(station, reasonUnspecified); }
  }

  void Authenticator::remove(Station& station) {
    unlink(station);
    station.wipe();
    station.state = Station::State::Idle;
    finishRekey();
  }

  void Authenticator::link(Station& station) {
    for(const Station* s = stations; s != nullptr; s = s->next) {
      if(s == &station) { return; }
    }
    station.next = stations;
    stations = &station;
  }

  void Authenticator::unlink(Station& station) {
    Station** cursor = &stations;
    while(*cursor != nullptr) {
      if(*cursor == &station) {
        *cursor = station.next;
        break;
      }
      cursor = &(*cursor)->next;
    }
    station.next = nullptr;
  }

  Authenticator::Outcome Authenticator::fail(Station& station, uint16_t reason) {
    unlink(station);
    station.wipe();
    station.state = Station::State::Failed;
    callbacks.deauthenticate(callbacks.context, station, reason);
    return Outcome::Failed;
  }

}  // namespace Esp8266Wpa
