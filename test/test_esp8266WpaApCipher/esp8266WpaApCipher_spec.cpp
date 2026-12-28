#include <cstring>
#include <vector>

#include "BDDTest.h"
#include "esp8266WpaApCipher.hpp"
#include "esp8266WpaCrypto.hpp"

// The QoS data vector is the one test_esp8266Wpa checks against an independent AES-CCM.

namespace {

  using Esp8266Wpa::ApCipher;
  namespace Crypto = Esp8266Wpa::Crypto;
  using Bytes = std::vector<uint8_t>;

  uint8_t nibble(char c) {
    return static_cast<uint8_t>((c <= '9') ? (c - '0') : ((c | 0x20) - 'a' + 10));
  }

  Bytes hex(const char* text) {
    Bytes out;
    for(size_t i = 0U; (text[i] != '\0') && (text[i + 1U] != '\0'); i += 2U) {
      out.push_back(static_cast<uint8_t>((nibble(text[i]) << 4) | nibble(text[i + 1U])));
    }
    return out;
  }

  const Bytes tk = hex("c97c1f67ce371185514a8a19f2bdd52f");
  const Bytes otherTk = hex("000102030405060708090a0b0c0d0e0f");
  const Bytes gtk = hex("4ea9543e09cf2b1eca66ffc58bdecbcf");
  const Bytes station = hex("020000000001");
  const Bytes ap = hex("42f520337600");
  const char* const qosPlain = "880a000002000000000142f52033760042f520337600300025312a00002000000000aaaa030000000800450000";
  const char* const qosProtected = "884a000002000000000142f52033760042f520337600300025312a000020000000005af46abc8478aeb4e3a78f8dd605561f660a81";
  const Bytes body = hex("aaaa030000000800450000");

  // A frame with its CCMP header (key ID, PN) in place and room for the MIC.
  Bytes withCcmpHeader(const Bytes& header, uint8_t keyId, uint64_t pn) {
    Bytes frame = header;
    const uint8_t ccmp[8] = { static_cast<uint8_t>(pn), static_cast<uint8_t>(pn >> 8), 0U, static_cast<uint8_t>(0x20U | (keyId << 6)),
                              static_cast<uint8_t>(pn >> 16), static_cast<uint8_t>(pn >> 24), static_cast<uint8_t>(pn >> 32), static_cast<uint8_t>(pn >> 40) };
    frame.insert(frame.end(), ccmp, ccmp + sizeof(ccmp));
    frame.insert(frame.end(), body.begin(), body.end());
    frame.resize(frame.size() + ApCipher::micLength);
    return frame;
  }

  // The AP's QoS data frame to `to` with the given TID.
  Bytes fromAp(const Bytes& to, uint8_t keyId, uint64_t pn) {
    Bytes header = { 0x88, 0x02, 0x00, 0x00 };
    header.insert(header.end(), to.begin(), to.end());
    header.insert(header.end(), ap.begin(), ap.end());
    header.insert(header.end(), ap.begin(), ap.end());
    header.insert(header.end(), { 0x30, 0x00, 0x05, 0x00 });
    return withCcmpHeader(header, keyId, pn);
  }

  size_t transmit(ApCipher& cipher, Bytes& frame) { return cipher.transmit(frame.data(), frame.size() - ApCipher::micLength); }

  // A station's frame to the AP, protected with `key`: QoS data with `tid` unless tid > 15,
  // then non-QoS data. `direction` is the ToDS/FromDS bits.
  Bytes fromStation(const Bytes& key, uint8_t tid, uint64_t pn, uint8_t direction = 0x01U, const Bytes& to = ap, const Bytes& from = station) {
    const bool qos = tid <= 15U;
    Bytes header = { static_cast<uint8_t>(qos ? 0x88U : 0x08U), direction, 0x00, 0x00 };
    header.insert(header.end(), to.begin(), to.end());
    header.insert(header.end(), from.begin(), from.end());
    header.insert(header.end(), ap.begin(), ap.end());
    header.insert(header.end(), { 0x10, 0x00 });
    if(qos) { header.insert(header.end(), { tid, 0x00 }); }
    Bytes frame = withCcmpHeader(header, 0U, pn);
    const size_t length = Crypto::ccmpEncrypt(key.data(), frame.data(), frame.size() - ApCipher::micLength);
    frame.resize(length);
    return frame;
  }

  bool receive(ApCipher& cipher, Bytes frame) { return cipher.receive(frame.data(), frame.size()); }

  bool accept(ApCipher& cipher, const Bytes& frame) { return cipher.accept(frame.data(), frame.size()); }

  // A management frame of `subtype` from `from` to `to`, BSSID the AP, with `body`.
  Bytes management(uint8_t subtype, const Bytes& to, const Bytes& from, const Bytes& content) {
    Bytes frame = { static_cast<uint8_t>(subtype << 4), 0x00, 0x00, 0x00 };
    frame.insert(frame.end(), to.begin(), to.end());
    frame.insert(frame.end(), from.begin(), from.end());
    frame.insert(frame.end(), ap.begin(), ap.end());
    frame.insert(frame.end(), { 0x20, 0x00 });
    frame.insert(frame.end(), content.begin(), content.end());
    return frame;
  }

  const Bytes deauthReason = hex("0700");
  const Bytes saQueryRequest = hex("08001234");
  const Bytes publicAction = hex("0400");

}  // namespace

bool test_transmit_unicast() {
  IT("encrypts a unicast frame with the addressee's key, as the reference vector says");
  ApCipher cipher;
  IS_TRUE(cipher.setPairwise(station.data(), tk.data()));
  Bytes frame = hex(qosPlain);
  const Bytes expected = hex(qosProtected);
  frame.resize(expected.size());
  IS_EQUAL(cipher.transmit(frame.data(), expected.size() - ApCipher::micLength), expected.size());
  IS_EQUAL(memcmp(frame.data(), expected.data(), expected.size()), 0);
  Bytes stranger = fromAp(hex("020000000009"), 0U, 1U);
  IS_EQUAL(transmit(cipher, stranger), 0U);
  Bytes groupKeyId = fromAp(station, 1U, 0x40U);
  IS_EQUAL(transmit(cipher, groupKeyId), 0U);
  END_IT
}

bool test_transmit_refuses_stale_pn() {
  IT("sends under one key only with a packet number above the last one sent");
  ApCipher cipher;
  IS_TRUE(cipher.setPairwise(station.data(), tk.data()));
  Bytes first = fromAp(station, 0U, 7U);
  IS_NOT_EQUAL(transmit(cipher, first), 0U);
  Bytes same = fromAp(station, 0U, 7U);
  IS_EQUAL(transmit(cipher, same), 0U);
  IS_EQUAL(same[1] & 0x40U, 0U);                    // left as it was
  Bytes lower = fromAp(station, 0U, 6U);
  IS_EQUAL(transmit(cipher, lower), 0U);
  Bytes higher = fromAp(station, 0U, 8U);
  IS_NOT_EQUAL(transmit(cipher, higher), 0U);
  IS_TRUE(cipher.setPairwise(station.data(), otherTk.data()));
  Bytes rekeyed = fromAp(station, 0U, 1U);
  IS_NOT_EQUAL(transmit(cipher, rekeyed), 0U);
  END_IT
}

bool test_transmit_group() {
  IT("encrypts a group frame with the group key under its key ID only");
  ApCipher cipher;
  const Bytes broadcast = hex("ffffffffffff");
  Bytes early = fromAp(broadcast, 1U, 1U);
  IS_EQUAL(transmit(cipher, early), 0U);
  IS_FALSE(cipher.setGroup(0U, gtk.data()));
  IS_FALSE(cipher.setGroup(4U, gtk.data()));
  IS_TRUE(cipher.setGroup(1U, gtk.data()));
  Bytes frame = fromAp(broadcast, 1U, 3U);
  Bytes reference = frame;
  IS_EQUAL(transmit(cipher, frame), frame.size());
  IS_EQUAL(Crypto::ccmpEncrypt(gtk.data(), reference.data(), reference.size() - ApCipher::micLength), reference.size());
  IS_EQUAL(memcmp(frame.data(), reference.data(), frame.size()), 0);
  Bytes wrongId = fromAp(broadcast, 2U, 4U);
  IS_EQUAL(transmit(cipher, wrongId), 0U);
  Bytes stale = fromAp(broadcast, 1U, 3U);
  IS_EQUAL(transmit(cipher, stale), 0U);
  IS_TRUE(cipher.setGroup(2U, otherTk.data()));
  Bytes rekeyed = fromAp(broadcast, 2U, 1U);
  IS_NOT_EQUAL(transmit(cipher, rekeyed), 0U);
  END_IT
}

bool test_receive_decrypts() {
  IT("decrypts a station's data frame in place, header, CCMP header and MIC kept");
  ApCipher cipher;
  IS_TRUE(cipher.setPairwise(station.data(), tk.data()));
  Bytes frame = fromStation(tk, 3U, 1U);
  const size_t length = frame.size();
  IS_TRUE(cipher.receive(frame.data(), frame.size()));
  IS_EQUAL(frame.size(), length);
  IS_EQUAL(memcmp(frame.data() + 34, body.data(), body.size()), 0);
  IS_TRUE(receive(cipher, fromStation(tk, 16U, 1U)));   // non-QoS data
  END_IT
}

bool test_receive_replay() {
  IT("drops a replayed or older frame per traffic class, and a forgery does not move the counter");
  ApCipher cipher;
  IS_TRUE(cipher.setPairwise(station.data(), tk.data()));
  IS_TRUE(receive(cipher, fromStation(tk, 0U, 10U)));
  IS_FALSE(receive(cipher, fromStation(tk, 0U, 10U)));
  IS_FALSE(receive(cipher, fromStation(tk, 0U, 9U)));
  IS_TRUE(receive(cipher, fromStation(tk, 5U, 2U)));    // another TID counts on its own
  IS_TRUE(receive(cipher, fromStation(tk, 16U, 3U)));   // and non-QoS data too
  Bytes forged = fromStation(tk, 0U, 1000U);
  forged[40] ^= 0x01U;
  IS_FALSE(receive(cipher, forged));
  IS_TRUE(receive(cipher, fromStation(tk, 0U, 11U)));
  END_IT
}

bool test_receive_drops() {
  IT("drops frames from unknown stations, with the wrong key, direction or addressee");
  ApCipher cipher;
  IS_FALSE(receive(cipher, fromStation(tk, 0U, 1U)));
  IS_TRUE(cipher.setPairwise(station.data(), tk.data()));
  IS_FALSE(receive(cipher, fromStation(otherTk, 0U, 1U)));
  IS_FALSE(receive(cipher, fromStation(tk, 0U, 2U, 0x02U)));                       // FromDS
  IS_FALSE(receive(cipher, fromStation(tk, 0U, 3U, 0x01U, hex("ffffffffffff"))));   // group addressed
  IS_FALSE(receive(cipher, fromStation(tk, 0U, 4U, 0x01U, ap, hex("020000000009"))));
  Bytes plain = fromStation(tk, 0U, 5U);
  plain[1] = 0x01U;                                 // Protected bit cleared
  IS_FALSE(receive(cipher, plain));
  Bytes keyOne = fromStation(tk, 0U, 6U);
  keyOne[29] |= 0x40U;                              // key ID 1 in the CCMP header
  IS_FALSE(receive(cipher, keyOne));
  IS_TRUE(receive(cipher, fromStation(tk, 0U, 7U)));
  END_IT
}

bool test_accept_hardware_decrypted() {
  IT("checks a frame the hardware decrypted as receive() does, but its MIC");
  ApCipher cipher;
  IS_TRUE(cipher.setPairwise(station.data(), tk.data(), true));
  const Bytes first = fromStation(tk, 0U, 10U);
  IS_TRUE(accept(cipher, first));
  IS_FALSE(accept(cipher, first));                            // replayed
  IS_FALSE(accept(cipher, fromStation(tk, 0U, 9U)));
  IS_FALSE(receive(cipher, first));                           // both share the counters
  IS_TRUE(receive(cipher, fromStation(tk, 0U, 11U)));
  IS_FALSE(accept(cipher, fromStation(tk, 0U, 11U)));
  IS_TRUE(accept(cipher, fromStation(tk, 5U, 2U)));           // another TID counts on its own
  Bytes decrypted = fromStation(tk, 0U, 12U);
  decrypted[34] ^= 0xffU;
  IS_TRUE(accept(cipher, decrypted));                         // the body is no business of accept()
  IS_FALSE(accept(cipher, fromStation(tk, 0U, 13U, 0x02U)));  // FromDS
  IS_FALSE(accept(cipher, fromStation(tk, 0U, 13U, 0x01U, hex("ffffffffffff"))));
  IS_FALSE(accept(cipher, fromStation(tk, 0U, 13U, 0x01U, ap, hex("020000000009"))));
  Bytes managementFrame = management(12U, ap, station, deauthReason);
  managementFrame.resize(managementFrame.size() + ApCipher::overhead);
  const size_t length = Crypto::ccmpProtectManagement(tk.data(), 14U, 0U, managementFrame.data(), managementFrame.size() - ApCipher::overhead);
  IS_EQUAL(length, managementFrame.size());
  IS_FALSE(accept(cipher, managementFrame));                  // left to receive()
  IS_TRUE(receive(cipher, managementFrame));
  END_IT
}

bool test_admits_plain() {
  IT("refuses plaintext data from a station with a key, and passes its null data and other stations");
  ApCipher cipher;
  Bytes frame = fromStation(tk, 0U, 1U);
  frame[1] = 0x01U;                                 // as sent in the clear
  IS_TRUE(cipher.admitsPlain(frame.data(), frame.size()));
  IS_TRUE(cipher.setPairwise(station.data(), tk.data()));
  IS_FALSE(cipher.admitsPlain(frame.data(), frame.size()));
  Bytes nullData = frame;
  nullData[0] = 0xc8U;                              // QoS null
  IS_TRUE(cipher.admitsPlain(nullData.data(), 26U));
  Bytes management = frame;
  management[0] = 0xd0U;                            // action
  IS_TRUE(cipher.admitsPlain(management.data(), management.size()));
  Bytes other = frame;
  other[15] = 0x09U;                                // another station's address
  IS_TRUE(cipher.admitsPlain(other.data(), other.size()));
  END_IT
}

bool test_remove_and_rekey() {
  IT("forgets a removed station, and a new key restarts its counters");
  ApCipher cipher;
  IS_TRUE(cipher.setPairwise(station.data(), tk.data()));
  IS_TRUE(receive(cipher, fromStation(tk, 0U, 50U)));
  IS_TRUE(cipher.setPairwise(station.data(), otherTk.data()));
  IS_TRUE(receive(cipher, fromStation(otherTk, 0U, 1U)));
  IS_FALSE(receive(cipher, fromStation(tk, 0U, 51U)));
  cipher.removeStation(station.data());
  IS_FALSE(cipher.hasStation(station.data()));
  IS_FALSE(receive(cipher, fromStation(otherTk, 0U, 2U)));
  Bytes frame = fromAp(station, 0U, 1U);
  IS_EQUAL(transmit(cipher, frame), 0U);
  END_IT
}

bool test_table_limit() {
  IT("keeps up to the SDK's limit of stations, a rekey taking no second slot");
  ApCipher cipher;
  Bytes address = station;
  for(size_t i = 0U; i < ApCipher::maxStations; i++) {
    address[5] = static_cast<uint8_t>(i);
    IS_TRUE(cipher.setPairwise(address.data(), tk.data()));
  }
  IS_TRUE(cipher.setPairwise(address.data(), otherTk.data()));
  address[5] = 0x80U;
  IS_FALSE(cipher.setPairwise(address.data(), tk.data()));
  cipher.clear();
  IS_TRUE(cipher.setPairwise(address.data(), tk.data()));
  END_IT
}

bool test_protect_management_unicast() {
  IT("protects a unicast management frame only for a station with management frame protection, under a fresh PN");
  ApCipher cipher;
  IS_TRUE(cipher.setPairwise(station.data(), tk.data()));
  IS_FALSE(cipher.protectsManagement(station.data()));
  Bytes frame = management(0x0cU, station, ap, deauthReason);
  const size_t plainLength = frame.size();
  frame.resize(plainLength + ApCipher::overhead);
  IS_EQUAL(cipher.protectManagement(frame.data(), plainLength, frame.size(), 5U), 0U);
  IS_TRUE(cipher.setPairwise(station.data(), tk.data(), true));
  IS_TRUE(cipher.protectsManagement(station.data()));
  IS_EQUAL(cipher.protectManagement(frame.data(), plainLength, frame.size() - 1U, 5U), 0U);
  IS_EQUAL(cipher.protectManagement(frame.data(), plainLength, frame.size(), 5U), frame.size());
  uint64_t pn = 0U;
  Bytes check = frame;
  IS_EQUAL(Crypto::ccmpUnprotectManagement(tk.data(), check.data(), check.size(), &pn), plainLength);
  IS_EQUAL(pn, 5U);
  IS_EQUAL(memcmp(check.data() + 24, deauthReason.data(), deauthReason.size()), 0);
  Bytes again = management(0x0cU, station, ap, deauthReason);
  again.resize(plainLength + ApCipher::overhead);
  IS_EQUAL(cipher.protectManagement(again.data(), plainLength, again.size(), 5U), 0U);
  IS_EQUAL(cipher.protectManagement(again.data(), plainLength, again.size(), 6U), again.size());
  Bytes stranger = management(0x0cU, hex("020000000009"), ap, deauthReason);
  stranger.resize(plainLength + ApCipher::overhead);
  IS_EQUAL(cipher.protectManagement(stranger.data(), plainLength, stranger.size(), 7U), 0U);
  END_IT
}

bool test_protect_management_group() {
  IT("signs a group-addressed management frame with BIP under the IGTK, its IPN counting up");
  ApCipher cipher;
  const Bytes broadcast = hex("ffffffffffff");
  Bytes frame = management(0x0cU, broadcast, ap, deauthReason);
  const size_t plainLength = frame.size();
  frame.resize(plainLength + ApCipher::mmeLength);
  IS_EQUAL(cipher.protectManagement(frame.data(), plainLength, frame.size(), 1U), 0U);
  IS_FALSE(cipher.setIntegrityGroup(1U, gtk.data()));
  IS_TRUE(cipher.setIntegrityGroup(5U, gtk.data()));
  IS_EQUAL(cipher.protectManagement(frame.data(), plainLength, frame.size() - 1U, 1U), 0U);
  IS_EQUAL(cipher.protectManagement(frame.data(), plainLength, frame.size(), 1U), frame.size());
  uint16_t keyId = 0U;
  uint64_t ipn = 0U;
  IS_TRUE(Crypto::bipVerify(gtk.data(), frame.data(), frame.size(), &keyId, &ipn));
  IS_EQUAL(keyId, 5U);
  IS_EQUAL(ipn, 1U);
  Bytes second = management(0x0cU, broadcast, ap, deauthReason);
  second.resize(plainLength + ApCipher::mmeLength);
  IS_EQUAL(cipher.protectManagement(second.data(), plainLength, second.size(), 1U), second.size());
  IS_TRUE(Crypto::bipVerify(gtk.data(), second.data(), second.size(), &keyId, &ipn));
  IS_EQUAL(ipn, 2U);
  uint8_t sequence[6] = { 0U };
  cipher.integritySequence(sequence);
  IS_EQUAL(sequence[0], 2U);
  IS_TRUE(cipher.setIntegrityGroup(4U, otherTk.data()));
  cipher.integritySequence(sequence);
  IS_EQUAL(sequence[0], 0U);
  cipher.clear();
  IS_EQUAL(cipher.protectManagement(second.data(), plainLength, second.size(), 1U), 0U);
  END_IT
}

bool test_receive_management() {
  IT("decrypts a protected management frame only from a station with management frame protection, and strips it");
  ApCipher cipher;
  Bytes frame = management(0x0dU, ap, station, saQueryRequest);
  const size_t plainLength = frame.size();
  frame.resize(plainLength + ApCipher::overhead);
  IS_EQUAL(Crypto::ccmpProtectManagement(tk.data(), 9U, 0U, frame.data(), plainLength), frame.size());
  IS_TRUE(cipher.setPairwise(station.data(), tk.data()));
  IS_FALSE(receive(cipher, frame));
  IS_TRUE(cipher.setPairwise(station.data(), tk.data(), true));
  Bytes copy = frame;
  IS_TRUE(cipher.receive(copy.data(), copy.size()));
  IS_EQUAL(ApCipher::stripManagement(copy.data(), copy.size()), plainLength);
  IS_EQUAL(copy[1] & 0x40U, 0U);
  IS_EQUAL(memcmp(copy.data() + 24, saQueryRequest.data(), saQueryRequest.size()), 0);
  IS_FALSE(receive(cipher, frame));                 // replayed
  IS_TRUE(receive(cipher, fromStation(tk, 0U, 1U))); // data counts apart from management
  END_IT
}

bool test_admits_plain_management() {
  IT("refuses an unprotected robust management frame from a station with management frame protection");
  ApCipher cipher;
  const Bytes deauth = management(0x0cU, ap, station, deauthReason);
  const Bytes query = management(0x0dU, ap, station, saQueryRequest);
  const Bytes publicFrame = management(0x0dU, ap, station, publicAction);
  IS_TRUE(cipher.setPairwise(station.data(), tk.data()));
  IS_TRUE(cipher.admitsPlain(deauth.data(), deauth.size()));
  IS_TRUE(cipher.admitsPlain(query.data(), query.size()));
  IS_TRUE(cipher.setPairwise(station.data(), tk.data(), true));
  IS_FALSE(cipher.admitsPlain(deauth.data(), deauth.size()));
  IS_FALSE(cipher.admitsPlain(query.data(), query.size()));
  IS_TRUE(cipher.admitsPlain(publicFrame.data(), publicFrame.size()));
  const Bytes assoc = management(0x00U, ap, station, hex("31040a00"));
  IS_TRUE(cipher.admitsPlain(assoc.data(), assoc.size()));
  END_IT
}

bool test_ht_control() {
  IT("refuses a frame replayed with the Order bit set, which the MIC does not cover");
  ApCipher cipher;
  IS_TRUE(cipher.setPairwise(station.data(), tk.data()));
  Bytes frame = fromStation(tk, 3U, 9U);
  IS_TRUE(accept(cipher, frame));
  frame[1] |= 0x80U;
  IS_FALSE(accept(cipher, frame));
  END_IT
}

bool test_cut_frames() {
  IT("neither reads past nor takes a frame that is cut short, of a station or of the access point");
  ApCipher cipher;
  IS_TRUE(cipher.setPairwise(station.data(), tk.data(), true));
  IS_FALSE(cipher.hasStation(ap.data()));
  IS_TRUE(cipher.hasStation(station.data()));
  const Bytes action = management(13U, ap, station, { 8U, 0U, 1U, 2U });
  Bytes sealed = action;
  sealed.resize(action.size() + ApCipher::overhead);
  IS_EQUAL(Crypto::ccmpProtectManagement(tk.data(), 5U, 0U, sealed.data(), action.size()), sealed.size());
  for(const Bytes& whole : { fromStation(tk, 0U, 5U), fromStation(tk, 16U, 5U), sealed }) {
    for(size_t length = 0U; length < whole.size(); length++) {
      const Bytes cut(whole.begin(), whole.begin() + static_cast<Bytes::difference_type>(length));
      IS_FALSE(receive(cipher, cut));
      const size_t header = (whole.size() == fromStation(tk, 0U, 5U).size()) ? 26U : 24U;
      if(length < header + ApCipher::overhead) { IS_FALSE(accept(cipher, cut)); }
      IS_TRUE((length >= 24U) || cipher.admitsPlain(cut.data(), cut.size()));
    }
  }
  const Bytes ours = fromAp(station, 0U, 5U);
  for(size_t length = 0U; length < 26U + 8U; length++) {
    Bytes cut(ours.begin(), ours.begin() + static_cast<Bytes::difference_type>(length));
    IS_EQUAL(cipher.transmit(cut.data(), cut.size()), 0U);
  }
  for(size_t length = 0U; length < 24U + ApCipher::overhead; length++) {
    Bytes cut(sealed.begin(), sealed.begin() + static_cast<Bytes::difference_type>(length));
    IS_EQUAL(ApCipher::stripManagement(cut.data(), cut.size()), length);
  }
  END_IT
}

bool test_header_conditions() {
  IT("takes no frame without its Protected or ExtIV bit, of another type or for a group");
  ApCipher cipher;
  IS_TRUE(cipher.setPairwise(station.data(), tk.data(), true));
  IS_TRUE(cipher.setGroup(1U, gtk.data()));
  Bytes f = fromStation(tk, 0U, 5U);
  f[1] = static_cast<uint8_t>(f[1] & 0xbfU);
  IS_FALSE(receive(cipher, f));
  IS_FALSE(accept(cipher, f));
  f = fromStation(tk, 0U, 5U);
  f[26U + 3U] = 0U;                                  // ExtIV
  IS_FALSE(accept(cipher, f));
  f = fromStation(tk, 16U, 5U);
  f[0] = 0xb4U;                                      // a control frame
  IS_FALSE(accept(cipher, f));
  IS_TRUE(cipher.admitsPlain(f.data(), f.size()));
  f = fromAp(station, 0U, 5U);
  f[26U + 3U] = 0U;
  IS_EQUAL(transmit(cipher, f), 0U);
  END_IT
}

bool test_first_packet_number_may_be_zero() {
  IT("takes and sends packet number zero as the first under a key, and only then");
  ApCipher cipher;
  IS_TRUE(cipher.setPairwise(station.data(), tk.data(), true));
  IS_TRUE(cipher.setGroup(1U, gtk.data()));
  IS_TRUE(receive(cipher, fromStation(tk, 0U, 0U)));
  IS_FALSE(receive(cipher, fromStation(tk, 0U, 0U)));
  Bytes unicast = fromAp(station, 0U, 0U);
  Bytes again = unicast;
  IS_NOT_EQUAL(transmit(cipher, unicast), 0U);
  IS_EQUAL(transmit(cipher, again), 0U);
  Bytes group = fromAp(hex("ffffffffffff"), 1U, 0U);
  again = group;
  IS_NOT_EQUAL(transmit(cipher, group), 0U);
  IS_EQUAL(transmit(cipher, again), 0U);
  const Bytes deauth = management(12U, station, ap, { 3U, 0U });
  ApCipher other;
  IS_TRUE(other.setPairwise(station.data(), tk.data(), true));
  Bytes sealed = deauth;
  sealed.resize(deauth.size() + ApCipher::overhead);
  again = sealed;
  IS_EQUAL(other.protectManagement(sealed.data(), deauth.size(), sealed.size(), 0U), sealed.size());
  IS_EQUAL(other.protectManagement(again.data(), deauth.size(), again.size(), 0U), 0U);
  END_IT
}

bool test_nothing_sent_without_a_key() {
  IT("sends no group frame before it has a group key, and protects no data, cut or oversized frame as management");
  ApCipher cipher;
  Bytes group = fromAp(hex("ffffffffffff"), 0U, 5U);
  IS_EQUAL(transmit(cipher, group), 0U);
  IS_TRUE(cipher.setPairwise(station.data(), tk.data(), true));
  Bytes deauth = management(12U, station, ap, { 3U, 0U });
  const size_t length = deauth.size();
  deauth.resize(length + ApCipher::overhead);
  IS_EQUAL(cipher.protectManagement(deauth.data(), 23U, deauth.size(), 5U), 0U);
  IS_EQUAL(cipher.protectManagement(deauth.data(), length, deauth.size() - 1U, 5U), 0U);
  Bytes data = deauth;
  data[0] = 0x08U;
  IS_EQUAL(cipher.protectManagement(data.data(), length, data.size(), 5U), 0U);
  IS_FALSE(cipher.protectsManagement(ap.data()));
  IS_EQUAL(cipher.protectManagement(deauth.data(), length, deauth.size(), 5U), deauth.size());
  END_IT
}

int main() {
  SUITE("ApCipher");
  test_transmit_unicast();
  test_transmit_refuses_stale_pn();
  test_transmit_group();
  test_receive_decrypts();
  test_receive_replay();
  test_receive_drops();
  test_accept_hardware_decrypted();
  test_admits_plain();
  test_remove_and_rekey();
  test_table_limit();
  test_protect_management_unicast();
  test_protect_management_group();
  test_receive_management();
  test_admits_plain_management();
  test_ht_control();
  test_cut_frames();
  test_header_conditions();
  test_first_packet_number_may_be_zero();
  test_nothing_sent_without_a_key();
  FINISH
}
