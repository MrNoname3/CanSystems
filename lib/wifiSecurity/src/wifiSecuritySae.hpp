#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief SAE (Simultaneous Authentication of Equals, IEEE 802.11-2020 12.4) for group 19, NIST
/// P-256: password element derivation by hunting-and-pecking and by hash-to-element, and the
/// commit/confirm exchange. Byte strings are big-endian, as on the air.

namespace WifiSecurity::Sae {

  constexpr size_t primeLength = 32U;
  constexpr size_t scalarLength = 32U;
  constexpr size_t elementLength = 64U;           // x || y
  constexpr size_t pointLength = 1U + elementLength;   // 0x04 || x || y
  constexpr size_t keyLength = 32U;
  constexpr size_t pmkidLength = 16U;
  constexpr size_t maxPasswordLength = 64U;
  constexpr uint16_t group19 = 19U;

  /// @brief Fills a buffer from a cryptographically secure generator.
  using RandomSource = void (*)(uint8_t* out, size_t length);

  /// @brief Hunting-and-pecking PWE derivation (12.4.4.2.2) in constant time: it always runs at
  /// least `minRounds` rounds, uses a stub password once the element is found, and tests each
  /// candidate for quadratic residue blinded. One round is a modular exponentiation, so the
  /// caller runs it in steps.
  class HuntAndPeck final {
  public:
    static constexpr uint8_t minRounds = 40U;
    static constexpr uint8_t maxRounds = 200U;

    HuntAndPeck() = default;
    ~HuntAndPeck() { clear(); }

    /// @brief Starts a derivation. @return false for a password that does not fit.
    bool begin(const uint8_t addr1[6], const uint8_t addr2[6], const uint8_t* pass, size_t passLength, RandomSource source);

    /// @brief Runs one round. @return true once no rounds are left.
    bool step();

    /// @brief Completes the derivation after the last step.
    /// @return false when no element was found.
    bool finish(uint8_t pwe[pointLength]);

    /// @brief Wipes every secret.
    void clear();

    HuntAndPeck(const HuntAndPeck&) = delete;
    HuntAndPeck& operator=(const HuntAndPeck&) = delete;
    HuntAndPeck(HuntAndPeck&&) = delete;
    HuntAndPeck& operator=(HuntAndPeck&&) = delete;

  private:
    uint8_t addrs[12] = { 0U };
    uint8_t password[maxPasswordLength] = { 0U };
    uint8_t stub[maxPasswordLength] = { 0U };
    size_t passwordLength = 0U;
    uint16_t qr[19] = { 0U };
    uint16_t qnr[19] = { 0U };
    uint8_t x[primeLength] = { 0U };
    uint8_t seedOdd = 0U;
    uint8_t found = 0U;                           // 0x00 or 0xff
    uint8_t counter = 0U;
    RandomSource random = nullptr;
  };

  /// @brief Hash-to-element PT (12.4.4.2.3) from the SSID, the password and an optional
  /// password identifier (nullptr when there is none).
  /// @return false if the derivation failed.
  bool derivePt(const uint8_t* ssid, size_t ssidLength, const uint8_t* password, size_t passwordLength, const uint8_t* identifier, size_t identifierLength, uint8_t pt[pointLength]);

  /// @brief Hash-to-element PWE from PT and the two MAC addresses.
  bool derivePweFromPt(const uint8_t pt[pointLength], const uint8_t addr1[6], const uint8_t addr2[6], uint8_t pwe[pointLength]);

  /// @brief Finds the Rejected Groups element among the elements after a commit's own fields.
  /// @return false for a malformed element list, or for a list that names group 19: that is the
  /// group in use, so the list could only be a downgrade (hostap).
  bool findRejectedGroups(const uint8_t* elements, const uint8_t* end, const uint8_t** salt, size_t* saltLength);

  /// @brief The cryptographic state of one SAE exchange.
  class Exchange final {
  public:
    Exchange() = default;
    ~Exchange() { clear(); }

    /// @brief Picks rand and mask and builds the own commit.
    bool makeCommit(const uint8_t element[pointLength], RandomSource random);

    /// @brief Builds the own commit from given rand and mask, each in [2, r-1].
    bool makeCommitWith(const uint8_t element[pointLength], const uint8_t randBytes[scalarLength], const uint8_t maskBytes[scalarLength]);

    /// @brief Takes the peer's commit and derives KCK, PMK and PMKID. Fails on a scalar outside
    /// (1, r), an element off the curve, or a reflection of the own commit.
    /// @param salt The keyseed salt: the rejected-groups list for hash-to-element when one was
    /// exchanged, else nullptr for the all-zero salt.
    bool processPeerCommit(const uint8_t scalar[scalarLength], const uint8_t element[elementLength], const uint8_t* salt, size_t saltLength);

    /// @brief processPeerCommit() in two calls of about equal cost. The first checks the scalar
    /// and the reflection and writes (rand * peer-scalar) * PWE to partial; the second fails on
    /// an element off the curve and derives the keys.
    bool startPeerCommit(const uint8_t scalar[scalarLength], const uint8_t element[elementLength], uint8_t partial[pointLength]);
    bool finishPeerCommit(const uint8_t partial[pointLength], const uint8_t* salt, size_t saltLength);

    /// @brief The own confirm for a send-confirm value.
    void makeConfirm(uint16_t sendConfirm, uint8_t confirm[keyLength]) const;

    /// @brief Checks the peer's confirm in constant time; false until processPeerCommit() has
    /// derived the keys.
    bool checkConfirm(uint16_t peerSendConfirm, const uint8_t confirm[keyLength]) const;

    [[nodiscard]] const uint8_t* ownScalar() const { return ownScalarBytes; }
    [[nodiscard]] const uint8_t* ownElement() const { return ownElementBytes; }
    [[nodiscard]] const uint8_t* pmk() const { return pmkBytes; }
    [[nodiscard]] const uint8_t* pmkid() const { return pmkidBytes; }
    [[nodiscard]] const uint8_t* kck() const { return kckBytes; }

    /// @brief Wipes every secret.
    void clear();

    Exchange(const Exchange&) = delete;
    Exchange& operator=(const Exchange&) = delete;
    Exchange(Exchange&&) = delete;
    Exchange& operator=(Exchange&&) = delete;

  private:
    void confirmHmac(uint16_t sendConfirm, const uint8_t* scalar1, const uint8_t* element1, const uint8_t* scalar2, const uint8_t* element2, uint8_t out[keyLength]) const;

    uint8_t pwe[pointLength] = { 0U };
    uint8_t rand[scalarLength] = { 0U };
    uint8_t ownScalarBytes[scalarLength] = { 0U };
    uint8_t ownElementBytes[elementLength] = { 0U };
    uint8_t peerScalar[scalarLength] = { 0U };
    uint8_t peerElement[elementLength] = { 0U };
    uint8_t kckBytes[keyLength] = { 0U };
    uint8_t pmkBytes[keyLength] = { 0U };
    uint8_t pmkidBytes[pmkidLength] = { 0U };
    bool keyed = false;
  };

} // namespace WifiSecurity::Sae
