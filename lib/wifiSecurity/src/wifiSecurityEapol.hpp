#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief The EAPOL-Key frame of IEEE 802.11-2020 12.7.2 with a 16-octet MIC, and what both
/// ends of the 4-way handshake compute over it: the PTK and the MIC. Offsets in a key frame
/// count from the descriptor type, after the 802.1X header.
namespace WifiSecurity::Eapol {

  constexpr size_t headerLength = 4U;               ///< 802.1X: version, type, body length
  constexpr uint8_t typeKey = 3U;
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
  constexpr size_t addressLength = 6U;
  constexpr size_t pmkLength = 32U;
  constexpr size_t tkLength = 16U;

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

  inline uint16_t be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint32_t>(p[0]) << 8U) | p[1]);
  }

  inline void putBe16(uint8_t* p, uint16_t value) {
    p[0] = static_cast<uint8_t>(value >> 8);
    p[1] = static_cast<uint8_t>(value & 0xffU);
  }

  struct Ptk {
    uint8_t kck[16];
    uint8_t kek[16];
    uint8_t tk[16];
  };

  /// @brief The key descriptor version an AKM (00-0F-AC:2, 6 or 8) uses: 2, 3 or 0.
  uint8_t descriptorVersion(uint8_t akm);

  /// @brief The PTK of the pairwise key hierarchy: the PRF over HMAC-SHA1 for PSK, the SHA-256 KDF otherwise,
  /// keyed with the PMK over both addresses and both nonces, each pair in ascending order.
  void derivePtk(uint8_t akm, const uint8_t pmk[pmkLength], const uint8_t addressA[addressLength], const uint8_t addressB[addressLength],
                 const uint8_t nonceA[nonceLength], const uint8_t nonceB[nonceLength], Ptk& out);

  /// @brief Writes the MIC of a whole EAPOL frame (802.1X header onwards) into its MIC field,
  /// which must hold zeros.
  void writeMic(uint8_t akm, const uint8_t kck[16], uint8_t* frame, size_t length);

  /// @brief Checks the MIC of a whole EAPOL frame in time independent of the key; the frame
  /// is left as it was.
  bool micMatches(uint8_t akm, const uint8_t kck[16], uint8_t* frame, size_t length);

} // namespace WifiSecurity::Eapol
