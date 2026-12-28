#include <cstring>
#include <vector>

#include "BDDTest.h"
#include "esp8266WpaDataFilter.hpp"

namespace {

  using Esp8266Wpa::DataFilter;
  using Verdict = DataFilter::Verdict;
  using Bytes = std::vector<uint8_t>;

  const Bytes ap = { 0x02, 0, 0, 0, 0, 0x01 };
  const Bytes own = { 0x02, 0, 0, 0, 0, 0x02 };
  const Bytes everyone = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
  const Bytes ip = { 0xaa, 0xaa, 0x03, 0, 0, 0, 0x08, 0x00, 0x45, 0x00 };
  const Bytes eapol = { 0xaa, 0xaa, 0x03, 0, 0, 0, 0x88, 0x8e, 0x02, 0x03 };
  constexpr uint8_t nonQos = 16U;

  // A data frame of the access point's, QoS unless tid is nonQos.
  Bytes plain(const Bytes& to, uint8_t tid, const Bytes& body = ip) {
    Bytes frame = { static_cast<uint8_t>((tid == nonQos) ? 0x08U : 0x88U), 0x02, 0, 0 };
    frame.insert(frame.end(), to.begin(), to.end());
    frame.insert(frame.end(), ap.begin(), ap.end());
    frame.insert(frame.end(), ap.begin(), ap.end());
    frame.insert(frame.end(), { 0x10, 0x00 });
    if(tid != nonQos) { frame.insert(frame.end(), { tid, 0x00 }); }
    frame.insert(frame.end(), body.begin(), body.end());
    return frame;
  }

  // The same as the hardware hands it up: decrypted, its CCMP header and MIC in place.
  Bytes sealed(const Bytes& to, uint8_t tid, uint8_t keyId, uint64_t pn, const Bytes& body = ip) {
    Bytes content = { static_cast<uint8_t>(pn), static_cast<uint8_t>(pn >> 8U), 0U, static_cast<uint8_t>(0x20U | (static_cast<uint32_t>(keyId) << 6U)),
                      static_cast<uint8_t>(pn >> 16U), static_cast<uint8_t>(pn >> 24U), static_cast<uint8_t>(pn >> 32U), static_cast<uint8_t>(pn >> 40U) };
    content.insert(content.end(), body.begin(), body.end());
    content.resize(content.size() + 8U);
    Bytes frame = plain(to, tid, content);
    frame[1] |= 0x40U;
    return frame;
  }

  DataFilter keyed() {
    DataFilter filter;
    filter.pairwiseInstalled();
    filter.groupInstalled(1U, 5U, false);
    return filter;
  }

  Verdict receive(DataFilter& filter, const Bytes& frame, uint8_t status = 0U) { return filter.receive(frame.data(), frame.size(), ap.data(), status); }

}  // namespace

bool test_replay() {
  IT("takes packet numbers that only grow, per traffic class and per key");
  DataFilter filter = keyed();
  IS_TRUE(receive(filter, sealed(own, 0U, 0U, 0x1000000U)) == Verdict::Pass);
  IS_TRUE(receive(filter, sealed(own, 0U, 0U, 0x1000000U)) == Verdict::Replay);
  IS_TRUE(receive(filter, sealed(own, 0U, 0U, 0xffffffU)) == Verdict::Replay);
  IS_TRUE(receive(filter, sealed(own, 5U, 0U, 1U)) == Verdict::Pass);
  IS_TRUE(receive(filter, sealed(own, nonQos, 0U, 1U)) == Verdict::Pass);
  IS_TRUE(receive(filter, sealed(own, nonQos, 0U, 1U)) == Verdict::Replay);
  IS_TRUE(receive(filter, sealed(everyone, nonQos, 1U, 5U)) == Verdict::Replay);
  IS_TRUE(receive(filter, sealed(everyone, nonQos, 1U, 6U)) == Verdict::Pass);
  filter.pairwiseInstalled();
  IS_TRUE(receive(filter, sealed(own, 0U, 0U, 1U)) == Verdict::Pass);
  END_IT
}

bool test_tkip_group_sequence() {
  IT("reads the packet number of a TKIP group frame in TKIP's order");
  DataFilter filter = keyed();
  filter.groupInstalled(2U, 0x0102U, true);
  Bytes frame = sealed(everyone, nonQos, 2U, 0U);
  frame[24] = 0x01U;                                // TSC1
  frame[25] = 0x21U;
  frame[26] = 0x02U;                                // TSC0
  IS_TRUE(receive(filter, frame) == Verdict::Replay);
  frame[26] = 0x03U;
  IS_TRUE(receive(filter, frame) == Verdict::Pass);
  END_IT
}

bool test_plain() {
  IT("takes nothing unprotected but EAPOL, before and after the keys are in");
  DataFilter filter;
  for(uint32_t i = 0U; i < 2U; i++) {
    IS_TRUE(receive(filter, plain(own, 0U)) == Verdict::Plain);
    IS_TRUE(receive(filter, plain(everyone, nonQos)) == Verdict::Plain);
    IS_TRUE(receive(filter, plain(own, 0U, eapol)) == Verdict::Pass);
    IS_FALSE(filter.eapolProtected());
    filter = keyed();
  }
  Bytes null = plain(own, 0U, {});
  null[0] = 0xc8U;
  IS_TRUE(receive(filter, null) == Verdict::Pass);
  END_IT
}

bool test_ht_control() {
  IT("refuses a QoS frame whose Order bit moves the end of its header");
  DataFilter filter = keyed();
  Bytes frame = sealed(own, 0U, 0U, 9U);
  IS_TRUE(receive(filter, frame) == Verdict::Pass);
  frame[1] |= 0x80U;                                // the replay an outsider can make: this bit is not under the MIC
  IS_TRUE(receive(filter, frame) == Verdict::Malformed);
  // Judged with an HT Control field this is EAPOL, delivered without one it is not.
  Bytes body = { 0xaa, 0xaa, 0x03, 0 };
  body.insert(body.end(), eapol.begin(), eapol.end());
  Bytes shifted = plain(own, 0U, body);
  shifted[1] |= 0x80U;
  IS_TRUE(receive(filter, shifted) == Verdict::Malformed);
  END_IT
}

bool test_keys() {
  IT("takes a unicast frame under the pairwise key alone, and a group frame under a group key that is in");
  DataFilter filter;
  IS_TRUE(receive(filter, sealed(own, 0U, 0U, 1U)) == Verdict::NoKey);
  IS_TRUE(receive(filter, sealed(everyone, nonQos, 1U, 9U)) == Verdict::NoKey);
  filter = keyed();
  IS_TRUE(receive(filter, sealed(own, 0U, 1U, 99U)) == Verdict::NoKey);
  IS_TRUE(receive(filter, sealed(own, 0U, 0U, 1U)) == Verdict::Pass);   // the refused one left no trace
  IS_TRUE(receive(filter, sealed(everyone, nonQos, 0U, 9U)) == Verdict::NoKey);
  IS_TRUE(receive(filter, sealed(everyone, nonQos, 2U, 9U)) == Verdict::NoKey);
  filter.groupInstalled(4U, 0U, false);             // no such key ID: a frame carries two bits of it
  for(const uint8_t keyId : { 0U, 2U, 3U }) { IS_TRUE(receive(filter, sealed(everyone, nonQos, keyId, 9U)) == Verdict::NoKey); }
  IS_TRUE(receive(filter, sealed(everyone, nonQos, 1U, 9U)) == Verdict::Pass);
  END_IT
}

bool test_undecrypted() {
  IT("refuses a protected frame the hardware could not verify, without taking its packet number");
  DataFilter filter = keyed();
  IS_TRUE(receive(filter, sealed(own, 0U, 0U, 0xffffffffffffULL), 1U) == Verdict::Undecrypted);
  IS_TRUE(receive(filter, sealed(own, 0U, 0U, 1U)) == Verdict::Pass);
  END_IT
}

bool test_foreign() {
  IT("takes data only from the access point to its stations");
  DataFilter filter = keyed();
  Bytes frame = plain(own, 0U, eapol);
  frame[15] ^= 1U;
  IS_TRUE(receive(filter, frame) == Verdict::Foreign);
  for(const uint8_t direction : { 0U, 1U, 3U }) {
    frame = sealed(own, 0U, 0U, 7U);
    frame[1] = static_cast<uint8_t>((frame[1] & 0xfcU) | direction);
    IS_TRUE(receive(filter, frame) == Verdict::Foreign);
  }
  END_IT
}

bool test_fragments() {
  IT("refuses fragments and A-MSDUs, EAPOL ones too");
  DataFilter filter = keyed();
  for(const Bytes& whole : { sealed(own, 0U, 0U, 7U), plain(own, 0U, eapol) }) {
    Bytes frame = whole;
    frame[1] |= 0x04U;
    IS_TRUE(receive(filter, frame) == Verdict::Fragment);
    frame = whole;
    frame[22] |= 0x01U;
    IS_TRUE(receive(filter, frame) == Verdict::Fragment);
    frame = whole;
    frame[24] |= 0x80U;
    IS_TRUE(receive(filter, frame) == Verdict::Fragment);
  }
  END_IT
}

bool test_short_frames() {
  IT("refuses a frame cut anywhere before its body, and one without an extended IV");
  DataFilter filter = keyed();
  const Bytes frame = sealed(own, 0U, 0U, 7U);
  for(size_t length = 0U; length < 34U; length++) {
    const Bytes cut(frame.begin(), frame.begin() + static_cast<ptrdiff_t>(length));
    IS_TRUE(receive(filter, cut) == Verdict::Malformed);
  }
  Bytes wep = frame;
  wep[29] &= 0xdfU;
  IS_TRUE(receive(filter, wep) == Verdict::Malformed);
  END_IT
}

bool test_protected_eapol() {
  IT("tells an EAPOL frame that came protected from one in plaintext");
  DataFilter filter = keyed();
  IS_TRUE(receive(filter, sealed(own, 0U, 0U, 7U, eapol)) == Verdict::Pass);
  IS_TRUE(filter.eapolProtected());
  IS_TRUE(receive(filter, plain(own, 0U, eapol)) == Verdict::Pass);
  IS_FALSE(filter.eapolProtected());
  IS_TRUE(receive(filter, sealed(own, 0U, 0U, 8U, eapol)) == Verdict::Pass);
  IS_TRUE(receive(filter, sealed(own, 0U, 0U, 9U)) == Verdict::Pass);
  IS_FALSE(filter.eapolProtected());
  END_IT
}

int main() {
  SUITE("DataFilter");
  test_replay();
  test_tkip_group_sequence();
  test_plain();
  test_ht_control();
  test_keys();
  test_undecrypted();
  test_foreign();
  test_fragments();
  test_short_frames();
  test_protected_eapol();
  FINISH
}
