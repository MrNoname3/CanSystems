#pragma once

#include <stddef.h>
#include <stdint.h>

/// @brief Parsing and building of the RSN element, the RSN extension element and the EAPOL-Key
/// key data (IEEE 802.11-2020 9.4.2, elements 48 and 244, and 12.7.2). Every parser checks each length
/// against the buffer before it reads, and returns pointers into the buffer it was given.

namespace Esp8266Wpa::Ie {

  /// Whether the station can use what is older than WPA2 with CCMP: open networks, WEP and TKIP.
  /// Where it is false the compiler drops the branches for them, and the linker their functions.
#ifdef ESP8266_WPA_NO_LEGACY
  constexpr bool legacySecurity = false;
#else
  constexpr bool legacySecurity = true;
#endif

  constexpr uint8_t elementRsn = 48U;
  constexpr uint8_t elementRsnx = 244U;
  constexpr uint8_t elementVendor = 221U;
  constexpr uint8_t elementTimeoutInterval = 56U;
  constexpr uint8_t intervalComeback = 3U;        ///< a Timeout Interval element's type

  // Suite types under the 00-0F-AC OUI.
  constexpr uint8_t cipherTkip = 2U;
  constexpr uint8_t cipherCcmp = 4U;
  constexpr uint8_t cipherBipCmac128 = 6U;
  constexpr uint8_t cipherGroupNotAllowed = 7U;
  constexpr uint8_t cipherUnknown = 0xffU;        ///< a suite under another OUI
  constexpr bool isTkip(uint8_t cipher) { return legacySecurity && (cipher == cipherTkip); }
  constexpr uint8_t akmPsk = 2U;
  constexpr uint8_t akmPskSha256 = 6U;
  constexpr uint8_t akmSae = 8U;

  constexpr uint16_t capabilityMfpr = 0x0040U;    ///< management frame protection required
  constexpr uint16_t capabilityMfpc = 0x0080U;    ///< management frame protection capable

  constexpr uint8_t rsnxSaeH2e = 0x20U;           ///< first octet of the RSNXE

  constexpr uint8_t transitionDisableWpa3Personal = 0x01U;

  constexpr size_t pmkidLength = 16U;

  /// @brief A parsed RSN element. Masks have bit n set for suite 00-0F-AC:n (n < 32); suites
  /// under other OUIs are left out of them.
  struct Rsn {
    uint8_t groupCipher = cipherCcmp;
    uint32_t pairwise = 0U;
    uint32_t akms = 0U;
    uint16_t capabilities = 0U;
    uint8_t groupMgmtCipher = cipherBipCmac128;
    uint16_t pmkidCount = 0U;
    const uint8_t* pmkids = nullptr;
  };

  /// @brief Bit for suite type n in an Rsn mask.
  constexpr uint32_t suiteBit(uint8_t type) {
    return (type < 32U) ? (static_cast<uint32_t>(1U) << type) : 0U;
  }

  /// @brief Finds the first element with the given id in an element list.
  /// @return The element, header included, or nullptr when it is absent or the list is
  /// malformed before it.
  const uint8_t* findElement(const uint8_t* elements, size_t length, uint8_t id);

  /// @brief The association comeback time an element list gives (element 56), in units of
  /// 1024 us, or 0.
  uint32_t associationComeback(const uint8_t* elements, size_t length);

  /// @brief Parses an RSN element, header included, that fits in `available` bytes. Fields may
  /// be cut short as 9.4.2.24.1 allows; counts that run past the element, a version other than
  /// 1, or a pairwise list without suites fail.
  bool parseRsn(const uint8_t* element, size_t available, Rsn& out);

  /// @brief Whether an RSNXE (header included) announces SAE hash-to-element.
  bool rsnxHasH2e(const uint8_t* element, size_t available);

  /// @brief What an own RSN element carries.
  struct RsnSelection {
    uint8_t groupCipher = cipherCcmp;
    uint8_t pairwiseCipher = cipherCcmp;
    uint8_t akm = akmPsk;
    uint8_t secondAkm = 0U;                       ///< another AKM after `akm`, or 0
    uint16_t capabilities = 0U;
    const uint8_t* pmkid = nullptr;               ///< one PMKID, or nullptr
  };

  /// @brief Writes an RSN element, header included.
  /// @return Its length, or 0 when it does not fit.
  size_t buildRsn(const RsnSelection& selection, uint8_t* out, size_t capacity);

  /// @brief Writes an RSNXE announcing hash-to-element. @return Its length, or 0.
  size_t buildRsnxH2e(uint8_t* out, size_t capacity);

  /// @brief Whether an element list carries a WMM element, Information or Parameter (WMM
  /// specification 2.2.1 and 2.2.2: vendor element 00-50-F2, type 2, subtype 0 or 1, version 1).
  bool hasWmm(const uint8_t* elements, size_t length);

  /// @brief Writes a station's WMM Information element without U-APSD. @return Its length, or 0.
  size_t buildWmmInfo(uint8_t* out, size_t capacity);

  /// @brief The length of the element buildWmmParameter() writes.
  constexpr size_t wmmParameterLength = 26U;

  /// @brief Writes an access point's WMM Parameter element (WMM specification 2.2.2) with
  /// parameter set count 0, no U-APSD and the specification's default EDCA parameters for the
  /// four access categories. @return Its length, or 0.
  size_t buildWmmParameter(uint8_t* out, size_t capacity);

  /// @brief The parts of EAPOL-Key key data a station uses. Element pointers include the
  /// header; KDE pointers point at the KDE data after its OUI and type.
  struct KeyData {
    const uint8_t* rsn = nullptr;
    size_t rsnLength = 0U;
    uint8_t rsnCount = 0U;
    const uint8_t* rsnx = nullptr;
    size_t rsnxLength = 0U;
    const uint8_t* gtk = nullptr;                 ///< key ID/Tx octet, reserved octet, GTK
    size_t gtkLength = 0U;
    const uint8_t* igtk = nullptr;                ///< key ID (2), IPN (6), IGTK
    size_t igtkLength = 0U;
    bool hasTransitionDisable = false;
    uint8_t transitionDisable = 0U;
  };

  /// @brief Parses decrypted key data up to its padding. @return false on an element running
  /// past the end.
  bool parseKeyData(const uint8_t* data, size_t length, KeyData& out);

} // namespace Esp8266Wpa::Ie
