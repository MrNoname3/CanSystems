// The station's choice of network as the ESP8266 images have it, with ESP8266_WPA_NO_LEGACY. The
// sources are compiled into this file under another namespace, beside the library's own build.

#include <vector>

#include "BDDTest.h"

#define ESP8266_WPA_NO_LEGACY
#define Esp8266Wpa Esp8266WpaNoLegacy
#include "esp8266WpaIe.cpp"           // NOLINT(bugprone-suspicious-include)
#include "esp8266WpaPolicy.cpp"       // NOLINT(bugprone-suspicious-include)

namespace {

  namespace Ie = Esp8266Wpa::Ie;
  namespace Policy = Esp8266Wpa::Policy;
  using Bytes = std::vector<uint8_t>;

  // An RSN element with one pairwise suite and one AKM, for an AP that can do PMF.
  Bytes rsn(uint8_t group, uint8_t pairwise, uint8_t akm) {
    return { 48U, 20U, 1U, 0U, 0x00, 0x0f, 0xac, group, 1U, 0U, 0x00, 0x0f, 0xac, pairwise, 1U, 0U, 0x00, 0x0f, 0xac, akm, static_cast<uint8_t>(Ie::capabilityMfpc), 0U };
  }

  Policy::Verdict verdict(const Policy::Settings& s, const Bytes& r, bool privacy) {
    return Policy::decide(s, r.empty() ? nullptr : r.data(), r.size(), nullptr, 0U, privacy).verdict;
  }

} // namespace

bool test_no_open_network() {
  IT("joins neither an open network nor WEP or WPA1, with a password or without");
  Policy::Settings s;
  for(const bool havePassword : { true, false }) {
    s.havePassword = havePassword;
    IS_TRUE(verdict(s, Bytes(), false) == Policy::Verdict::Reject);
    IS_TRUE(verdict(s, Bytes(), true) == Policy::Verdict::Reject);
  }
  END_IT
}

bool test_no_tkip() {
  IT("refuses TKIP as pairwise and as group cipher, whatever the settings say");
  Policy::Settings s;
  s.allowTkipGroup = true;
  IS_TRUE(verdict(s, rsn(Ie::cipherTkip, Ie::cipherCcmp, Ie::akmPsk), true) == Policy::Verdict::Reject);
  IS_TRUE(verdict(s, rsn(Ie::cipherTkip, Ie::cipherTkip, Ie::akmPsk), true) == Policy::Verdict::Reject);
  END_IT
}

bool test_wpa2_and_wpa3() {
  IT("joins WPA2 and WPA3");
  const Policy::Settings s;
  IS_TRUE(verdict(s, rsn(Ie::cipherCcmp, Ie::cipherCcmp, Ie::akmPsk), true) == Policy::Verdict::Rsn);
  IS_TRUE(verdict(s, rsn(Ie::cipherCcmp, Ie::cipherCcmp, Ie::akmSae), true) == Policy::Verdict::Rsn);
  END_IT
}

int main() {
  SUITE("WifiNoLegacy");
  test_no_open_network();
  test_no_tkip();
  test_wpa2_and_wpa3();
  FINISH
}
