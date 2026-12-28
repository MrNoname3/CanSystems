#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief Cryptographic building blocks of the WPA2/WPA3 station: the IEEE 802.11 key derivation
/// functions, the EAPOL-Key MICs, AES key wrap, CCMP for data and management frames and BIP. All of it runs
/// on BearSSL's constant-time AES (`aes_ct`) and its SHA/HMAC code.

namespace Esp8266Wpa::Crypto {

  /// @brief One piece of a message that is hashed as a concatenation.
  struct Chunk {
    const uint8_t* data;
    size_t length;
  };

  constexpr size_t sha1Length = 20U;
  constexpr size_t sha256Length = 32U;
  constexpr size_t aesBlock = 16U;
  constexpr size_t ccmpHeaderLength = 8U;
  constexpr size_t ccmpMicLength = 8U;
  constexpr size_t mmeLength = 18U;               // MME element: ID, length, key ID, IPN, MIC

  /// @brief SHA-256 over the concatenated chunks.
  void sha256(const Chunk* chunks, size_t count, uint8_t out[sha256Length]);

  /// @brief HMAC-SHA256 over the concatenated chunks.
  void hmacSha256(const uint8_t* key, size_t keyLength, const Chunk* chunks, size_t count, uint8_t out[sha256Length]);

  /// @brief HMAC-SHA1 over the concatenated chunks.
  void hmacSha1(const uint8_t* key, size_t keyLength, const Chunk* chunks, size_t count, uint8_t out[sha1Length]);

  /// @brief The IEEE 802.11 KDF over HMAC-SHA256 (KDF-Hash-Length, 12.7.1.6.2).
  void kdfSha256(const uint8_t* key, size_t keyLength, const char* label, const uint8_t* data, size_t dataLength, uint8_t* out, size_t outLength);

  /// @brief The IEEE 802.11 PRF over HMAC-SHA1 (the PRF of IEEE 802.11-2020 12.7.1).
  void prfSha1(const uint8_t* key, size_t keyLength, const char* label, const uint8_t* data, size_t dataLength, uint8_t* out, size_t outLength);

  /// @brief PBKDF2-HMAC-SHA1 with 4096 iterations and a 32-byte output: the WPA passphrase hash.
  void pbkdf2Sha1(const uint8_t* passphrase, size_t passphraseLength, const uint8_t* ssid, size_t ssidLength, uint8_t out[32]);

  /// @brief HKDF-Extract with SHA-256 (RFC 5869): HMAC(salt, IKM), IKM given in chunks.
  void hkdfExtractSha256(const uint8_t* salt, size_t saltLength, const Chunk* ikm, size_t count, uint8_t prk[sha256Length]);

  /// @brief HKDF-Expand with SHA-256 (RFC 5869), the info being a text label.
  void hkdfExpandSha256(const uint8_t prk[sha256Length], const char* info, uint8_t* out, size_t outLength);

  /// @brief AES-128-CMAC (RFC 4493).
  void aesCmac128(const uint8_t key[16], const Chunk* chunks, size_t count, uint8_t mac[16]);

  /// @brief AES key wrap (RFC 3394) with a 128-bit KEK. The plaintext is a multiple of 8 bytes,
  /// at least 16; the output is 8 bytes longer.
  /// @return false on a bad length.
  bool aesKeyWrap(const uint8_t kek[16], const uint8_t* plain, size_t plainLength, uint8_t* out);

  /// @brief AES key unwrap (RFC 3394) with a 128-bit KEK. The output is 8 bytes shorter.
  /// @return false on a bad length or a failed integrity check (and then the output is zeroed).
  bool aesKeyUnwrap(const uint8_t kek[16], const uint8_t* cipher, size_t cipherLength, uint8_t* out);

  /// @brief CCMP-encrypts a management frame in place (IEEE 802.11-2020 12.5.3). The 24-byte
  /// header stays where it is; the body moves up by the 8-byte CCMP header and an 8-byte MIC is
  /// appended, so the buffer needs 16 bytes beyond `frameLength`. Sets the Protected bit.
  /// @return The new frame length.
  size_t ccmpProtectManagement(const uint8_t tk[16], uint64_t pn, uint8_t keyId, uint8_t* frame, size_t frameLength);

  /// @brief Verifies and decrypts a CCMP-protected management frame in place: on success the body
  /// moves down over the CCMP header, the MIC is dropped and the Protected bit is cleared.
  /// @param pn Receives the frame's packet number.
  /// @return The new frame length, or 0 when the frame is malformed or its MIC fails.
  size_t ccmpUnprotectManagement(const uint8_t tk[16], uint8_t* frame, size_t frameLength, uint64_t* pn);

  /// @brief The MAC header's length: 24 bytes, a data frame's fourth address, QoS control and
  /// HT control included.
  size_t macHeaderLength(const uint8_t* frame);

  /// @brief CCMP-encrypts in place a data or management frame that carries its 8-byte CCMP
  /// header after the MAC header already: the PN is taken from there. Sets the Protected bit and
  /// appends the 8-byte MIC, so the buffer needs 8 bytes beyond `frameLength`.
  /// @return The new frame length, or 0 for a frame too short or without the ExtIV bit.
  size_t ccmpEncrypt(const uint8_t tk[16], uint8_t* frame, size_t frameLength);

  /// @brief ccmpEncrypt() and ccmpDecrypt() for an ESP-NOW peer's action frame, as the ESP8266's
  /// hardware does it: with a data frame's AAD and nonce, not a management frame's.
  size_t ccmpEncryptPeer(const uint8_t tk[16], uint8_t* frame, size_t frameLength);
  bool ccmpDecryptPeer(const uint8_t tk[16], uint8_t* frame, size_t frameLength, uint64_t* pn);

  /// @brief Verifies and decrypts in place a CCMP-protected data or management frame; the MAC
  /// header, the CCMP header and the MIC stay where they are.
  /// @param pn Receives the frame's packet number.
  /// @return false when the frame is malformed or its MIC fails (the body is then garbage).
  bool ccmpDecrypt(const uint8_t tk[16], uint8_t* frame, size_t frameLength, uint64_t* pn);

  /// @brief Checks the BIP-CMAC-128 MME that ends a group-addressed management frame (12.5.4).
  /// @param keyId Receives the MME's key ID; @param ipn its IGTK packet number.
  /// @return true when the MME is present, well formed and its MIC matches.
  bool bipVerify(const uint8_t igtk[16], const uint8_t* frame, size_t frameLength, uint16_t* keyId, uint64_t* ipn);

  /// @brief Appends a BIP-CMAC-128 MME to a group-addressed management frame; the buffer needs
  /// 18 bytes beyond `frameLength`. @return The new length.
  size_t bipProtect(const uint8_t igtk[16], uint16_t keyId, uint64_t ipn, uint8_t* frame, size_t frameLength);

  /// @brief Equality of two buffers in time independent of their contents.
  bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t length);

  /// @brief Overwrites secrets in a way the compiler does not drop.
  void secureZero(void* data, size_t length);

} // namespace Esp8266Wpa::Crypto
