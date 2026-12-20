#include "wifiSecurityEapol.hpp"

#include <string.h>

#include "wifiSecurityCrypto.hpp"
#include "wifiSecurityIe.hpp"

namespace WifiSecurity::Eapol {

  namespace {

    constexpr uint8_t versionAkmDefined = 0U;
    constexpr uint8_t versionSha1Aes = 2U;
    constexpr uint8_t versionCmacAes = 3U;

  }  // namespace

  uint8_t descriptorVersion(uint8_t akm) {
    if(akm == Ie::akmSae) { return versionAkmDefined; }
    if(akm == Ie::akmPskSha256) { return versionCmacAes; }
    return versionSha1Aes;
  }

  void derivePtk(uint8_t akm, const uint8_t pmk[pmkLength], const uint8_t addressA[addressLength], const uint8_t addressB[addressLength],
                 const uint8_t nonceA[nonceLength], const uint8_t nonceB[nonceLength], Ptk& out) {
    // Min(AA, SPA) || Max(AA, SPA) || Min(ANonce, SNonce) || Max(ANonce, SNonce)
    uint8_t data[2U * addressLength + 2U * nonceLength];
    const bool aLower = memcmp(addressA, addressB, addressLength) < 0;
    memcpy(data, aLower ? addressA : addressB, addressLength);
    memcpy(data + addressLength, aLower ? addressB : addressA, addressLength);
    const bool nonceALower = memcmp(nonceA, nonceB, nonceLength) < 0;
    memcpy(data + 2U * addressLength, nonceALower ? nonceA : nonceB, nonceLength);
    memcpy(data + 2U * addressLength + nonceLength, nonceALower ? nonceB : nonceA, nonceLength);
    uint8_t keys[sizeof(Ptk)];
    if(akm == Ie::akmPsk) {
      Crypto::prfSha1(pmk, pmkLength, "Pairwise key expansion", data, sizeof(data), keys, sizeof(keys));
    } else {
      Crypto::kdfSha256(pmk, pmkLength, "Pairwise key expansion", data, sizeof(data), keys, sizeof(keys));
    }
    memcpy(out.kck, keys, 16U);
    memcpy(out.kek, keys + 16, 16U);
    memcpy(out.tk, keys + 32, 16U);
    Crypto::secureZero(keys, sizeof(keys));
  }

  void writeMic(uint8_t akm, const uint8_t kck[16], uint8_t* frame, size_t length) {
    uint8_t* const mic = frame + headerLength + offMic;
    const Crypto::Chunk chunk = { frame, length };
    if(akm == Ie::akmPsk) {
      uint8_t full[Crypto::sha1Length];
      Crypto::hmacSha1(kck, 16U, &chunk, 1U, full);
      memcpy(mic, full, micLength);
      Crypto::secureZero(full, sizeof(full));
    } else {
      Crypto::aesCmac128(kck, &chunk, 1U, mic);
    }
  }

  // The field is zeroed for the computation and gets the received value back afterwards.
  bool micMatches(uint8_t akm, const uint8_t kck[16], uint8_t* frame, size_t length) {
    uint8_t* const field = frame + headerLength + offMic;
    uint8_t received[micLength];
    memcpy(received, field, micLength);
    memset(field, 0, micLength);
    writeMic(akm, kck, frame, length);
    const bool ok = Crypto::constantTimeEqual(received, field, micLength);
    memcpy(field, received, micLength);
    return ok;
  }

}  // namespace WifiSecurity::Eapol
