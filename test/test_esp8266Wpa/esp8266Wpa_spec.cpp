#include <cstring>
#include <vector>

#include "BDDTest.h"
#include "esp8266WpaCrypto.hpp"
#include "esp8266WpaSae.hpp"

// Vectors: RFC 3394, RFC 4493, RFC 5869, RFC 6070; the PRF-SHA1 and PBKDF2 cases of IEEE 802.11
// as hostap's crypto_module_tests.c carries them; the SAE vector of IEEE 802.11-2020 J.10 and the
// hash-to-element case of hostap's common_module_tests.c. The CCMP and BIP management frame
// outputs, for the inputs of IEEE 802.11-2012 M.9.1 and M.9.2, were computed with the Python
// cryptography package's AES-CCM and AES-CMAC, as were the QoS and four-address data frames;
// the plain data frame is IEEE 802.11-2016 M.6.4.

namespace {

  using Esp8266Wpa::Crypto::Chunk;
  namespace Crypto = Esp8266Wpa::Crypto;
  namespace Sae = Esp8266Wpa::Sae;

  uint8_t nibble(char c) {
    return static_cast<uint8_t>((c <= '9') ? (c - '0') : ((c | 0x20) - 'a' + 10));
  }

  std::vector<uint8_t> hex(const char* text) {
    std::vector<uint8_t> out;
    for(size_t i = 0U; (text[i] != '\0') && (text[i + 1U] != '\0'); i += 2U) {
      out.push_back(static_cast<uint8_t>((nibble(text[i]) << 4) | nibble(text[i + 1U])));
    }
    return out;
  }

  bool same(const uint8_t* got, const std::vector<uint8_t>& want) {
    return memcmp(got, want.data(), want.size()) == 0;
  }

  const uint8_t* bytes(const char* text) {
    return reinterpret_cast<const uint8_t*>(text);
  }

  // A deterministic stand-in for the hardware generator: SHA-256 in counter mode.
  uint32_t randomCounter = 0U;
  void testRandom(uint8_t* out, size_t length) {
    size_t done = 0U;
    while(done < length) {
      uint8_t block[32];
      const uint8_t counter[4] = { static_cast<uint8_t>(randomCounter >> 24), static_cast<uint8_t>(randomCounter >> 16), static_cast<uint8_t>(randomCounter >> 8), static_cast<uint8_t>(randomCounter) };
      randomCounter++;
      const Chunk chunk = { counter, sizeof(counter) };
      Crypto::hmacSha256(bytes("test random"), 11U, &chunk, 1U, block);
      const size_t take = ((length - done) < sizeof(block)) ? (length - done) : sizeof(block);
      memcpy(out + done, block, take);
      done += take;
    }
  }

  // --- J.10 ------------------------------------------------------------------------------
  const char* const saePassword = "mekmitasdigoat";
  const std::vector<uint8_t> saeAddr1 = hex("4d3f2fffe387");
  const std::vector<uint8_t> saeAddr2 = hex("a5d8aa958e3c");
  const std::vector<uint8_t> saeRand = hex("992465fd3daa3c60aa6565b7f62a2a7f2e12dd12f198faf4fbed89d7ff1ace94");
  const std::vector<uint8_t> saeMask = hex("9507a90f777a044d6a0830b91ea3d5dd70bece44e1acffb86983b5e1bf9fb322");
  const std::vector<uint8_t> saeLocalCommit = hex("13002e2c0f0db52440ad146d967114ce005ce1eab0aa2c2e5c2871b774f6c2575c65d5ad9e00829707aa36ba8b859738fc961d08243505f47c035376d7ac4bc8d7b95083bf43827d0fc31ed778dd3671fd21a46d1091d64b6f9a1e1272621325dbe1");
  const std::vector<uint8_t> saePeerCommit = hex("1300591b96f3397fb945100848e7b550543b6720d88337ee93fc49fd6df7e08b5223e71b9bb048d3873f20556953a96c91536fd8ee6ca9b4a68a148b056a909be03e83ae208f60f8ef5537858074db06687032399862999b511e0a1552a5fea317c2");
  const std::vector<uint8_t> saeKck = hex("1e733f6d9bd53256287304338831b09a39406d121017073a5c30db36f36cb81a");
  const std::vector<uint8_t> saePmk = hex("4e4dfab1a2dd8ac1a91790f953faaa452ae5c6873ab75b63605ba663f8a7fe59");
  const std::vector<uint8_t> saePmkid = hex("8747a600eea3f9f22475df58ca1e5498");

  // Runs hunting-and-pecking for the J.10 inputs; returns the step count, or 0 on failure.
  uint32_t huntJ10(uint8_t pwe[Sae::pointLength]) {
    Sae::HuntAndPeck hunt;
    if(!hunt.begin(saeAddr1.data(), saeAddr2.data(), bytes(saePassword), strlen(saePassword), testRandom)) { return 0U; }
    uint32_t steps = 0U;
    bool done = false;
    while(!done) {
      done = hunt.step();
      steps++;
    }
    return hunt.finish(pwe) ? steps : 0U;
  }

  bool exchangeJ10(Sae::Exchange& exchange) {
    uint8_t pwe[Sae::pointLength];
    if(huntJ10(pwe) == 0U) { return false; }
    return exchange.makeCommitWith(pwe, saeRand.data(), saeMask.data());
  }

}  // namespace

// --- Crypto primitives ---------------------------------------------------------------------

bool test_prf_sha1_vectors() {
  IT("PRF-SHA1 matches the three IEEE 802.11 cases");
  uint8_t out[64];
  const std::vector<uint8_t> key0 = hex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b");
  Crypto::prfSha1(key0.data(), key0.size(), "prefix", bytes("Hi There"), 8U, out, sizeof(out));
  IS_TRUE(same(out, hex("bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606e17d8da35402ffee75df78c3d31e0f889f012120c0862beb67753e7439ae242edb8373698356cf5a")));
  Crypto::prfSha1(bytes("Jefe"), 4U, "prefix", bytes("what do ya want for nothing?"), 28U, out, sizeof(out));
  IS_TRUE(same(out, hex("51f4de5b33f249adf81aeb713a3c20f4fe631446fabdfa58244759ae58ef9009a99abf4eac2ca5fa87e692c440eb40023e7babb206d61de7b92f41529092b8fc")));
  const std::vector<uint8_t> key2(20U, 0xaaU);
  const std::vector<uint8_t> data2(50U, 0xddU);
  Crypto::prfSha1(key2.data(), key2.size(), "prefix", data2.data(), data2.size(), out, sizeof(out));
  IS_TRUE(same(out, hex("e1ac546ec4cb636f9976487be5c86be17a0252ca5d8d8df12cfb0473525249ce9dd8d177ead710bc9b590547239107aef7b4abd43d87f0a68f1cbd9e2b6f7607")));
  END_IT
}

bool test_pbkdf2_passphrase_vectors() {
  IT("PBKDF2-SHA1 derives the IEEE 802.11 passphrase PSKs");
  uint8_t psk[32];
  Crypto::pbkdf2Sha1(bytes("password"), 8U, bytes("IEEE"), 4U, psk);
  IS_TRUE(same(psk, hex("f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e")));
  Crypto::pbkdf2Sha1(bytes("ThisIsAPassword"), 15U, bytes("ThisIsASSID"), 11U, psk);
  IS_TRUE(same(psk, hex("0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af")));
  Crypto::pbkdf2Sha1(bytes("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"), 32U, bytes("ZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZZ"), 32U, psk);
  IS_TRUE(same(psk, hex("becb93866bb8c3832cb777c2f559807c8c59afcb6eae734885001300a981cc62")));
  END_IT
}

bool test_pbkdf2_rfc6070_prefixes() {
  IT("PBKDF2-SHA1 output starts with the RFC 6070 4096-iteration keys");
  uint8_t dk[32];
  Crypto::pbkdf2Sha1(bytes("password"), 8U, bytes("salt"), 4U, dk);
  IS_TRUE(same(dk, hex("4b007901b765489abead49d926f721d065a429c1")));
  Crypto::pbkdf2Sha1(bytes("passwordPASSWORDpassword"), 24U, bytes("saltSALTsaltSALTsaltSALTsaltSALTsalt"), 36U, dk);
  IS_TRUE(same(dk, hex("3d2eec4fe41c849b80c8d83662c0e44a8b291a964cf2f07038")));
  END_IT
}

bool test_hkdf_rfc5869_case1() {
  IT("HKDF-SHA256 extract and expand match RFC 5869 case 1");
  const std::vector<uint8_t> ikm(22U, 0x0bU);
  const std::vector<uint8_t> salt = hex("000102030405060708090a0b0c");
  const Chunk chunk = { ikm.data(), ikm.size() };
  uint8_t prk[32];
  Crypto::hkdfExtractSha256(salt.data(), salt.size(), &chunk, 1U, prk);
  IS_TRUE(same(prk, hex("077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5")));
  uint8_t okm[42];
  Crypto::hkdfExpandSha256(prk, "\xf0\xf1\xf2\xf3\xf4\xf5\xf6\xf7\xf8\xf9", okm, sizeof(okm));
  IS_TRUE(same(okm, hex("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865")));
  END_IT
}

bool test_aes_cmac_rfc4493() {
  IT("AES-CMAC matches RFC 4493 for 0, 16, 40 and 64 bytes, whole or in pieces");
  const std::vector<uint8_t> key = hex("2b7e151628aed2a6abf7158809cf4f3c");
  const std::vector<uint8_t> msg = hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
  const char* const expected[4] = { "bb1d6929e95937287fa37d129b756746", "070a16b46b4d4144f79bdd9dd04a287c", "dfa66747de9ae63030ca32611497c827", "51f0bebf7e3b9d92fc49741779363cfe" };
  const size_t lengths[4] = { 0U, 16U, 40U, 64U };
  uint8_t mac[16];
  for(size_t i = 0U; i < 4U; i++) {
    const Chunk whole = { msg.data(), lengths[i] };
    Crypto::aesCmac128(key.data(), &whole, 1U, mac);
    IS_TRUE(same(mac, hex(expected[i])));
    const size_t cut = lengths[i] / 3U;
    const Chunk pieces[3] = { { msg.data(), cut }, { msg.data() + cut, 0U }, { msg.data() + cut, lengths[i] - cut } };
    Crypto::aesCmac128(key.data(), pieces, 3U, mac);
    IS_TRUE(same(mac, hex(expected[i])));
  }
  END_IT
}

bool test_key_wrap_rfc3394() {
  IT("AES key wrap and unwrap match RFC 3394 4.1, and unwrap refuses a tampered blob");
  const std::vector<uint8_t> kek = hex("000102030405060708090a0b0c0d0e0f");
  const std::vector<uint8_t> plain = hex("00112233445566778899aabbccddeeff");
  const std::vector<uint8_t> cipher = hex("1fa68b0a8112b447aef34bd8fb5a7b829d3e862371d2cfe5");
  uint8_t wrapped[24];
  IS_TRUE(Crypto::aesKeyWrap(kek.data(), plain.data(), plain.size(), wrapped));
  IS_TRUE(same(wrapped, cipher));
  uint8_t unwrapped[16];
  IS_TRUE(Crypto::aesKeyUnwrap(kek.data(), cipher.data(), cipher.size(), unwrapped));
  IS_TRUE(same(unwrapped, plain));
  std::vector<uint8_t> tampered = cipher;
  tampered[20] ^= 0x01U;
  IS_FALSE(Crypto::aesKeyUnwrap(kek.data(), tampered.data(), tampered.size(), unwrapped));
  const uint8_t zero[16] = { 0U };
  IS_EQUAL(memcmp(unwrapped, zero, sizeof(zero)), 0);
  IS_FALSE(Crypto::aesKeyUnwrap(kek.data(), cipher.data(), 20U, unwrapped));
  END_IT
}

bool test_ccmp_management_roundtrip() {
  IT("CCMP protects a unicast deauthentication as computed independently, and takes it back");
  const std::vector<uint8_t> tk = hex("66ed21042f9f26d7115706e40414cf2e");
  const std::vector<uint8_t> plain = hex("c000000002000000010002000000000002000000000060000200");
  const std::vector<uint8_t> protectedFrame = hex("c0400000020000000100020000000000020000000000600001000020000000001d07cafd0409bb8bafef");
  uint8_t frame[64];
  memcpy(frame, plain.data(), plain.size());
  const size_t length = Crypto::ccmpProtectManagement(tk.data(), 1U, 0U, frame, plain.size());
  IS_EQUAL(length, protectedFrame.size());
  IS_TRUE(same(frame, protectedFrame));
  uint64_t pn = 0U;
  IS_EQUAL(Crypto::ccmpUnprotectManagement(tk.data(), frame, length, &pn), plain.size());
  IS_EQUAL(pn, 1U);
  IS_TRUE(same(frame, plain));
  END_IT
}

bool test_ccmp_management_rejects_tampering() {
  IT("CCMP refuses a frame with a changed body, address, PN, MIC or fragment number");
  const std::vector<uint8_t> tk = hex("66ed21042f9f26d7115706e40414cf2e");
  const std::vector<uint8_t> protectedFrame = hex("c0400000020000000100020000000000020000000000600001000020000000001d07cafd0409bb8bafef");
  const size_t positions[5] = { 32U, 10U, 24U, protectedFrame.size() - 1U, 22U };   // 22: fragment number
  // cppcheck-suppress useStlAlgorithm ; each position is its own assertion
  for(const size_t position : positions) {
    std::vector<uint8_t> frame = protectedFrame;
    frame[position] ^= 0x01U;
    uint64_t pn = 0U;
    IS_EQUAL(Crypto::ccmpUnprotectManagement(tk.data(), frame.data(), frame.size(), &pn), 0U);
  }
  std::vector<uint8_t> unprotectedBit = protectedFrame;
  unprotectedBit[1] = 0x00U;
  uint64_t pn = 0U;
  IS_EQUAL(Crypto::ccmpUnprotectManagement(tk.data(), unprotectedBit.data(), unprotectedBit.size(), &pn), 0U);
  END_IT
}

bool test_ccmp_ignores_retry_bit() {
  IT("CCMP still accepts a protected frame that was retransmitted with the Retry bit set");
  const std::vector<uint8_t> tk = hex("66ed21042f9f26d7115706e40414cf2e");
  std::vector<uint8_t> frame = hex("c0400000020000000100020000000000020000000000600001000020000000001d07cafd0409bb8bafef");
  frame[1] |= 0x08U;
  uint64_t pn = 0U;
  IS_NOT_EQUAL(Crypto::ccmpUnprotectManagement(tk.data(), frame.data(), frame.size(), &pn), 0U);
  END_IT
}

bool test_ccmp_peer_action_frame() {
  IT("protects an ESP-NOW peer's action frame with a data frame's AAD and nonce, as computed independently, and takes it back in place");
  const std::vector<uint8_t> tk = hex("000102030405060708090a0b0c0d0e0f");
  const std::vector<uint8_t> header = hex("d04000000200000000010200000000020200000000011040010000e000000000");
  const std::vector<uint8_t> body = hex("7f18fe3401020304dd0718fe340401aabb");
  const std::vector<uint8_t> sealed = hex("b024d0e3a52a7faa3363994b92294fdf63552ccac8b50cfad5");
  std::vector<uint8_t> frame = header;
  frame.insert(frame.end(), body.begin(), body.end());
  const size_t plainLength = frame.size();
  frame.resize(plainLength + 8U);
  std::vector<uint8_t> expected = header;
  expected.insert(expected.end(), sealed.begin(), sealed.end());
  IS_EQUAL(Crypto::ccmpEncryptPeer(tk.data(), frame.data(), plainLength), expected.size());
  IS_TRUE(frame == expected);
  uint64_t pn = 0U;
  std::vector<uint8_t> asManagement = expected;
  IS_EQUAL(Crypto::ccmpUnprotectManagement(tk.data(), asManagement.data(), asManagement.size(), &pn), 0U);
  IS_TRUE(Crypto::ccmpDecryptPeer(tk.data(), frame.data(), frame.size(), &pn));
  IS_EQUAL(pn, 1U);
  IS_TRUE(std::equal(body.begin(), body.end(), frame.begin() + 32));
  IS_EQUAL(frame[1], 0x40U);
  expected[40] ^= 1U;
  IS_FALSE(Crypto::ccmpDecryptPeer(tk.data(), expected.data(), expected.size(), &pn));
  END_IT
}

bool ccmpEncryptsTo(const char* tkHex, const char* plainHex, const char* protectedHex) {
  const std::vector<uint8_t> tk = hex(tkHex);
  const std::vector<uint8_t> plain = hex(plainHex);
  const std::vector<uint8_t> protectedFrame = hex(protectedHex);
  std::vector<uint8_t> frame = plain;
  frame.resize(plain.size() + 8U);
  return (Crypto::ccmpEncrypt(tk.data(), frame.data(), plain.size()) == protectedFrame.size()) && same(frame.data(), protectedFrame);
}

const char* const dataTk = "c97c1f67ce371185514a8a19f2bdd52f";
const char* const qosPlain = "880a000002000000000142f52033760042f520337600300025312a00002000000000aaaa030000000800450000";
const char* const qosProtected = "884a000002000000000142f52033760042f520337600300025312a000020000000005af46abc8478aeb4e3a78f8dd605561f660a81";

bool test_ccmp_data_vectors() {
  IT("CCMP encrypts a data, a QoS data and a four-address data frame as the reference does");
  IS_TRUE(ccmpEncryptsTo(dataTk, "0848c32c0fd2e128a57c5030f1844408abaea5b8fcba80330ce70020769703b5f8ba1a55d02f85ae967bb62fb6cda8eb7e78a050",
                         "0848c32c0fd2e128a57c5030f1844408abaea5b8fcba80330ce70020769703b5f3d0a2fe9a3dbf2342a643e43246e80c3c04d0197845ce0b16f97623"));
  IS_TRUE(ccmpEncryptsTo(dataTk, qosPlain, qosProtected));
  IS_TRUE(ccmpEncryptsTo(dataTk, "0803000002000000000102000000000202000000000340000200000000040302006001000000aaaa0300000008060001",
                         "0843000002000000000102000000000202000000000340000200000000040302006001000000cc84b86e25d05d9e52d1c85e87a6003a8275"));
  END_IT
}

bool test_ccmp_data_decrypt() {
  IT("CCMP decrypts a QoS data frame in place, refuses a changed TID, address or body, and ignores the masked fields");
  const std::vector<uint8_t> tk = hex(dataTk);
  std::vector<uint8_t> frame = hex(qosProtected);
  uint64_t pn = 0U;
  IS_TRUE(Crypto::ccmpDecrypt(tk.data(), frame.data(), frame.size(), &pn));
  IS_EQUAL(pn, 0x2aU);
  IS_TRUE(same(frame.data() + 34, hex("aaaa030000000800450000")));
  const size_t positions[3] = { 24U, 16U, 40U };   // 24: the TID
  // cppcheck-suppress useStlAlgorithm ; each position is its own assertion
  for(const size_t position : positions) {
    std::vector<uint8_t> changed = hex(qosProtected);
    changed[position] ^= 0x01U;
    IS_FALSE(Crypto::ccmpDecrypt(tk.data(), changed.data(), changed.size(), &pn));
  }
  std::vector<uint8_t> masked = hex(qosProtected);
  masked[25] ^= 0xffU;                              // TXOP octet, outside the AAD
  masked[24] ^= 0x20U;                              // ack policy
  masked[0] ^= 0x10U;                               // QoS data + CF-Ack: subtype bits outside the AAD
  IS_TRUE(Crypto::ccmpDecrypt(tk.data(), masked.data(), masked.size(), &pn));
  END_IT
}

bool test_bip_verifies_broadcast_deauth() {
  IT("BIP accepts the independently computed MME and refuses changed frames");
  const std::vector<uint8_t> igtk = hex("4ea9543e09cf2b1eca66ffc58bdecbcf");
  const std::vector<uint8_t> frame = hex("c0000000ffffffffffff020000000000020000000000090002004c10040004000000000048dfbfa7b8278872");
  uint16_t keyId = 0U;
  uint64_t ipn = 0U;
  IS_TRUE(Crypto::bipVerify(igtk.data(), frame.data(), frame.size(), &keyId, &ipn));
  IS_EQUAL(keyId, 4U);
  IS_EQUAL(ipn, 4U);
  const size_t positions[4] = { 24U, 16U, 30U, frame.size() - 1U };
  for(const size_t position : positions) {
    std::vector<uint8_t> changed = frame;
    changed[position] ^= 0x01U;
    IS_FALSE(Crypto::bipVerify(igtk.data(), changed.data(), changed.size(), &keyId, &ipn));
  }
  END_IT
}

bool test_bip_protect() {
  IT("BIP writes the independently computed MME onto a broadcast deauthentication");
  const std::vector<uint8_t> igtk = hex("4ea9543e09cf2b1eca66ffc58bdecbcf");
  const std::vector<uint8_t> expected = hex("c0000000ffffffffffff020000000000020000000000090002004c10040004000000000048dfbfa7b8278872");
  std::vector<uint8_t> frame(expected.begin(), expected.end() - 18);
  const size_t plainLength = frame.size();
  frame.resize(expected.size(), 0xffU);            // whatever the buffer held
  IS_EQUAL(Crypto::bipProtect(igtk.data(), 4U, 4U, frame.data(), plainLength), expected.size());
  IS_TRUE(frame == expected);
  std::vector<uint8_t> retried(expected.begin(), expected.end() - 18);
  retried[1] = 0x38U;                               // retry, power management, more data: outside the MIC
  retried.resize(expected.size(), 0xffU);
  IS_EQUAL(Crypto::bipProtect(igtk.data(), 4U, 4U, retried.data(), plainLength), expected.size());
  IS_EQUAL(memcmp(retried.data() + 2, expected.data() + 2, expected.size() - 2U), 0);
  END_IT
}

// --- SAE -------------------------------------------------------------------------------------

bool test_sae_hunt_and_peck_j10() {
  IT("SAE hunting-and-pecking and commit reproduce the J.10 commit");
  Sae::Exchange exchange;
  IS_TRUE(exchangeJ10(exchange));
  IS_TRUE(same(exchange.ownScalar(), std::vector<uint8_t>(saeLocalCommit.begin() + 2, saeLocalCommit.begin() + 34)));
  IS_TRUE(same(exchange.ownElement(), std::vector<uint8_t>(saeLocalCommit.begin() + 34, saeLocalCommit.end())));
  END_IT
}

bool test_sae_hunt_runs_forty_rounds() {
  IT("SAE hunting-and-pecking runs 40 rounds even though J.10 finds its element earlier");
  uint8_t pwe[Sae::pointLength];
  IS_EQUAL(huntJ10(pwe), 40U);
  END_IT
}

bool test_sae_hunt_independent_of_blinding() {
  IT("SAE hunting-and-pecking gives the same element whatever the blinding values");
  uint8_t first[Sae::pointLength];
  uint8_t second[Sae::pointLength];
  randomCounter = 0U;
  IS_NOT_EQUAL(huntJ10(first), 0U);
  randomCounter = 1000U;
  IS_NOT_EQUAL(huntJ10(second), 0U);
  IS_EQUAL(memcmp(first, second, sizeof(first)), 0);
  END_IT
}

bool test_sae_keys_j10() {
  IT("SAE derives the J.10 KCK, PMK and PMKID from the peer commit");
  Sae::Exchange exchange;
  IS_TRUE(exchangeJ10(exchange));
  IS_TRUE(exchange.processPeerCommit(saePeerCommit.data() + 2, saePeerCommit.data() + 34, nullptr, 0U));
  IS_TRUE(same(exchange.kck(), saeKck));
  IS_TRUE(same(exchange.pmk(), saePmk));
  IS_TRUE(same(exchange.pmkid(), saePmkid));
  END_IT
}

bool test_sae_keys_in_two_halves() {
  IT("SAE derives the same J.10 keys from the peer commit in two halves, and none from the second alone");
  Sae::Exchange exchange;
  IS_TRUE(exchangeJ10(exchange));
  uint8_t partial[Sae::pointLength];
  IS_TRUE(exchange.startPeerCommit(saePeerCommit.data() + 2, saePeerCommit.data() + 34, partial));
  IS_TRUE(exchange.finishPeerCommit(partial, nullptr, 0U));
  IS_TRUE(same(exchange.kck(), saeKck));
  IS_TRUE(same(exchange.pmk(), saePmk));
  IS_TRUE(same(exchange.pmkid(), saePmkid));
  Sae::Exchange fresh;
  IS_TRUE(exchangeJ10(fresh));
  IS_FALSE(fresh.finishPeerCommit(partial, nullptr, 0U));
  END_IT
}

bool test_sae_confirm_needs_keys() {
  IT("SAE refuses every confirm before the keys are derived and after they are wiped");
  const uint8_t zeros[Sae::elementLength] = { 0U };
  const uint8_t sendConfirm[2] = { 0x01, 0x00 };
  const Crypto::Chunk chunks[5] = { { sendConfirm, 2U }, { zeros, Sae::scalarLength }, { zeros, Sae::elementLength }, { zeros, Sae::scalarLength }, { zeros, Sae::elementLength } };
  uint8_t forged[Sae::keyLength];
  Crypto::hmacSha256(zeros, Sae::keyLength, chunks, 5U, forged);
  Sae::Exchange exchange;
  IS_FALSE(exchange.checkConfirm(1U, forged));
  IS_TRUE(exchangeJ10(exchange));
  IS_TRUE(exchange.processPeerCommit(saePeerCommit.data() + 2, saePeerCommit.data() + 34, nullptr, 0U));
  exchange.clear();
  IS_FALSE(exchange.checkConfirm(1U, forged));
  END_IT
}

bool test_sae_confirm_roundtrip() {
  IT("SAE confirms verify across both sides and fail on any change");
  Sae::Exchange local;
  Sae::Exchange peer;
  uint8_t pwe[Sae::pointLength];
  IS_NOT_EQUAL(huntJ10(pwe), 0U);
  IS_TRUE(local.makeCommit(pwe, testRandom));
  IS_TRUE(peer.makeCommit(pwe, testRandom));
  IS_TRUE(local.processPeerCommit(peer.ownScalar(), peer.ownElement(), nullptr, 0U));
  IS_TRUE(peer.processPeerCommit(local.ownScalar(), local.ownElement(), nullptr, 0U));
  IS_EQUAL(memcmp(local.pmk(), peer.pmk(), Sae::keyLength), 0);
  uint8_t confirm[Sae::keyLength];
  peer.makeConfirm(1U, confirm);
  IS_TRUE(local.checkConfirm(1U, confirm));
  IS_FALSE(local.checkConfirm(2U, confirm));
  confirm[7] ^= 0x01U;
  IS_FALSE(local.checkConfirm(1U, confirm));
  END_IT
}

bool test_sae_rejects_bad_peer_scalar() {
  IT("SAE refuses a peer scalar of 0, 1, r or above r");
  Sae::Exchange exchange;
  IS_TRUE(exchangeJ10(exchange));
  const char* const scalars[4] = {
    "0000000000000000000000000000000000000000000000000000000000000000",
    "0000000000000000000000000000000000000000000000000000000000000001",
    "ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551",
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
  };
  for(const char* const scalar : scalars) {
    IS_FALSE(exchange.processPeerCommit(hex(scalar).data(), saePeerCommit.data() + 34, nullptr, 0U));
  }
  END_IT
}

bool test_sae_rejects_bad_peer_element() {
  IT("SAE refuses a peer element off the curve or with a coordinate of p");
  Sae::Exchange exchange;
  IS_TRUE(exchangeJ10(exchange));
  std::vector<uint8_t> element(saePeerCommit.begin() + 34, saePeerCommit.end());
  element[63] ^= 0x01U;
  IS_FALSE(exchange.processPeerCommit(saePeerCommit.data() + 2, element.data(), nullptr, 0U));
  std::vector<uint8_t> outOfField = hex("ffffffff00000001000000000000000000000000ffffffffffffffffffffffff");
  outOfField.insert(outOfField.end(), saePeerCommit.begin() + 66, saePeerCommit.end());
  IS_FALSE(exchange.processPeerCommit(saePeerCommit.data() + 2, outOfField.data(), nullptr, 0U));
  const std::vector<uint8_t> zero(64U, 0U);
  IS_FALSE(exchange.processPeerCommit(saePeerCommit.data() + 2, zero.data(), nullptr, 0U));
  END_IT
}

bool test_sae_rejects_reflection() {
  IT("SAE refuses its own commit sent back as the peer's");
  Sae::Exchange exchange;
  IS_TRUE(exchangeJ10(exchange));
  uint8_t scalar[Sae::scalarLength];
  uint8_t element[Sae::elementLength];
  memcpy(scalar, exchange.ownScalar(), sizeof(scalar));
  memcpy(element, exchange.ownElement(), sizeof(element));
  IS_FALSE(exchange.processPeerCommit(scalar, element, nullptr, 0U));
  END_IT
}

bool test_sae_rejects_small_rand() {
  IT("SAE refuses a rand or mask below 2");
  uint8_t pwe[Sae::pointLength];
  IS_NOT_EQUAL(huntJ10(pwe), 0U);
  Sae::Exchange exchange;
  const std::vector<uint8_t> one = hex("0000000000000000000000000000000000000000000000000000000000000001");
  IS_FALSE(exchange.makeCommitWith(pwe, one.data(), saeMask.data()));
  IS_FALSE(exchange.makeCommitWith(pwe, saeRand.data(), one.data()));
  END_IT
}

bool test_sae_hash_to_element_pwe() {
  IT("SAE hash-to-element derives hostap's PT and PWE for group 19");
  uint8_t pt[Sae::pointLength];
  IS_TRUE(Sae::derivePt(bytes("byteme"), 6U, bytes(saePassword), strlen(saePassword), bytes("psk4internet"), 12U, pt));
  uint8_t pwe[Sae::pointLength];
  IS_TRUE(Sae::derivePweFromPt(pt, hex("00095b66ec1e").data(), hex("000b6bd90246").data(), pwe));
  IS_TRUE(same(pwe + 1, hex("c93049b9e64000f848201649e999f2b5c22dea69b5632c9df4d633b8aa1f6c1e")));
  IS_TRUE(same(pwe + 33, hex("73634e94b53d82e7383a8d258199d9dc1a5ee8269d060382ccbf33e614ff59a0")));
  uint8_t swapped[Sae::pointLength];
  IS_TRUE(Sae::derivePweFromPt(pt, hex("000b6bd90246").data(), hex("00095b66ec1e").data(), swapped));
  IS_EQUAL(memcmp(pwe, swapped, sizeof(pwe)), 0);
  END_IT
}

bool test_sae_rejected_groups_salt_changes_keys() {
  IT("SAE keyseed salt from a rejected-groups list changes the keys");
  Sae::Exchange plain;
  Sae::Exchange salted;
  IS_TRUE(exchangeJ10(plain));
  IS_TRUE(exchangeJ10(salted));
  IS_TRUE(plain.processPeerCommit(saePeerCommit.data() + 2, saePeerCommit.data() + 34, nullptr, 0U));
  const uint8_t rejected[2] = { 20U, 0U };
  IS_TRUE(salted.processPeerCommit(saePeerCommit.data() + 2, saePeerCommit.data() + 34, rejected, sizeof(rejected)));
  IS_NOT_EQUAL(memcmp(plain.pmk(), salted.pmk(), Sae::keyLength), 0);
  IS_EQUAL(memcmp(plain.pmkid(), salted.pmkid(), Sae::pmkidLength), 0);
  END_IT
}

bool test_key_wrap_lengths() {
  IT("wraps and unwraps only whole 64-bit blocks, two of them or more");
  const std::vector<uint8_t> kek = hex("000102030405060708090a0b0c0d0e0f");
  for(size_t length = 0U; length <= 48U; length++) {
    std::vector<uint8_t> plain(length, 0x5aU);
    std::vector<uint8_t> wrapped(length + 8U, 0U);
    IS_EQUAL(Crypto::aesKeyWrap(kek.data(), plain.data(), length, wrapped.data()), (length >= 16U) && ((length % 8U) == 0U));
  }
  // One block, for which RFC 3394 has no wrap, under a value that would pass the check.
  std::vector<uint8_t> shortest(16U, 0xa6U);
  for(size_t length = 0U; length <= 16U; length++) { IS_FALSE(Crypto::aesKeyUnwrap(kek.data(), shortest.data(), length, shortest.data())); }
  std::vector<uint8_t> plain(24U, 0x5aU);
  std::vector<uint8_t> wrapped(40U, 0U);
  IS_TRUE(Crypto::aesKeyWrap(kek.data(), plain.data(), plain.size(), wrapped.data()));
  for(size_t extra = 1U; extra < 8U; extra++) {
    std::vector<uint8_t> out(40U, 0U);
    IS_FALSE(Crypto::aesKeyUnwrap(kek.data(), wrapped.data(), 32U + extra, out.data()));
  }
  END_IT
}

bool test_cut_protected_frames() {
  IT("refuses a CCMP or BIP frame of any shorter length without reading past it");
  const std::vector<uint8_t> tk = hex(dataTk);
  const std::vector<uint8_t> whole = hex(qosProtected);
  for(size_t length = 0U; length < whole.size(); length++) {
    std::vector<uint8_t> cut(whole.begin(), whole.begin() + static_cast<std::vector<uint8_t>::difference_type>(length));
    uint64_t pn = 0U;
    IS_FALSE(Crypto::ccmpDecrypt(tk.data(), cut.data(), length, &pn));
    IS_EQUAL(Crypto::ccmpUnprotectManagement(tk.data(), cut.data(), length, &pn), 0U);
    if(length < 26U + 8U) { IS_EQUAL(Crypto::ccmpEncrypt(tk.data(), cut.data(), length), 0U); }
    if(length < 24U) { IS_EQUAL(Crypto::ccmpProtectManagement(tk.data(), 1U, 0U, cut.data(), length), 0U); }
  }
  std::vector<uint8_t> noExtIv = whole;
  noExtIv[26U + 3U] = 0U;
  uint64_t pn = 0U;
  IS_FALSE(Crypto::ccmpDecrypt(tk.data(), noExtIv.data(), noExtIv.size(), &pn));
  IS_EQUAL(Crypto::ccmpEncrypt(tk.data(), noExtIv.data(), noExtIv.size() - 8U), 0U);
  const std::vector<uint8_t> igtk = hex("4ea9543e09cf2b1eca66ffc58bdecbcf");
  const std::vector<uint8_t> signedFrame = hex("c0000000ffffffffffff020000000000020000000000090002004c10040004000000000048dfbfa7b8278872");
  uint16_t keyId = 0U;
  for(size_t length = 0U; length < signedFrame.size(); length++) {
    const std::vector<uint8_t> cut(signedFrame.begin(), signedFrame.begin() + static_cast<std::vector<uint8_t>::difference_type>(length));
    IS_FALSE(Crypto::bipVerify(igtk.data(), cut.data(), length, &keyId, &pn));
  }
  END_IT
}

bool test_bip_needs_the_element() {
  IT("BIP refuses a correctly signed frame whose last element is not a whole MME");
  const std::vector<uint8_t> igtk = hex("4ea9543e09cf2b1eca66ffc58bdecbcf");
  // cppcheck-suppress useStlAlgorithm
  for(const size_t at : { size_t{ 26U }, size_t{ 27U } }) {   // the element's ID and length
    std::vector<uint8_t> frame = hex("c0000000ffffffffffff020000000000020000000000090002004c1004000400000000000000000000000000");
    frame[at] ^= 0x01U;
    std::vector<uint8_t> aad(frame.begin(), frame.begin() + 2);
    aad.insert(aad.end(), frame.begin() + 4, frame.begin() + 22);
    const Crypto::Chunk chunks[2] = { { aad.data(), aad.size() }, { frame.data() + 24, frame.size() - 24U } };
    uint8_t mac[16];
    Crypto::aesCmac128(igtk.data(), chunks, 2U, mac);
    memcpy(frame.data() + frame.size() - 8U, mac, 8U);
    uint16_t keyId = 0U;
    uint64_t ipn = 0U;
    IS_FALSE(Crypto::bipVerify(igtk.data(), frame.data(), frame.size(), &keyId, &ipn));
  }
  END_IT
}

bool test_ccmp_ht_control() {
  IT("CCMP leaves the HT Control field and the Order bit of a QoS frame out of what it authenticates");
  const std::vector<uint8_t> tk = hex(dataTk);
  std::vector<uint8_t> frame = hex(qosPlain);
  const std::vector<uint8_t> expected = hex(qosProtected);
  frame[1] |= 0x80U;
  frame.insert(frame.begin() + 26, { 1U, 2U, 3U, 4U });
  const size_t length = frame.size();
  frame.resize(length + 8U);
  IS_EQUAL(Crypto::ccmpEncrypt(tk.data(), frame.data(), length), frame.size());
  IS_EQUAL(memcmp(frame.data() + 30, expected.data() + 26, expected.size() - 26U), 0);
  uint64_t pn = 0U;
  IS_TRUE(Crypto::ccmpDecrypt(tk.data(), frame.data(), frame.size(), &pn));
  std::vector<uint8_t> toDsManagement = hex("c0000000020000000100020000000000020000000000600002000000000000000000000000000000");
  toDsManagement[1] = 0x03U;                         // only a data frame has a fourth address
  IS_EQUAL(Crypto::macHeaderLength(toDsManagement.data()), 24U);
  END_IT
}

bool test_sae_hunt_boundaries() {
  IT("SAE hunting-and-pecking refuses an empty or oversized password, and gives no element before its 40 rounds");
  uint8_t pwe[Sae::pointLength];
  const std::vector<uint8_t> longest(Sae::maxPasswordLength + 1U, 0x61U);
  Sae::HuntAndPeck hunt;
  IS_FALSE(hunt.begin(saeAddr1.data(), saeAddr2.data(), longest.data(), 0U, testRandom));
  IS_FALSE(hunt.begin(saeAddr1.data(), saeAddr2.data(), longest.data(), longest.size(), testRandom));
  IS_FALSE(hunt.begin(saeAddr1.data(), saeAddr2.data(), longest.data(), 8U, nullptr));
  IS_TRUE(hunt.step());                              // not begun: nothing to do, and no element
  IS_FALSE(hunt.finish(pwe));
  IS_TRUE(hunt.begin(saeAddr1.data(), saeAddr2.data(), longest.data(), Sae::maxPasswordLength, testRandom));
  for(uint8_t i = 1U; i < Sae::HuntAndPeck::minRounds; i++) { IS_FALSE(hunt.step()); }
  IS_FALSE(hunt.finish(pwe));
  IS_TRUE(hunt.begin(saeAddr1.data(), saeAddr2.data(), longest.data(), Sae::maxPasswordLength, testRandom));
  while(!hunt.step()) {}
  IS_TRUE(hunt.step());                              // over: a further step changes nothing
  IS_TRUE(hunt.finish(pwe));
  IS_FALSE(hunt.finish(pwe));                        // the secrets are gone
  END_IT
}

bool test_sae_refuses_points_off_the_curve() {
  IT("SAE makes nothing from a password element off the curve, nor from an empty SSID or password");
  uint8_t pt[Sae::pointLength];
  uint8_t pwe[Sae::pointLength];
  IS_FALSE(Sae::derivePt(bytes("byteme"), 0U, bytes(saePassword), strlen(saePassword), nullptr, 0U, pt));
  IS_FALSE(Sae::derivePt(bytes("byteme"), 6U, bytes(saePassword), 0U, nullptr, 0U, pt));
  IS_TRUE(Sae::derivePt(bytes("byteme"), 6U, bytes(saePassword), strlen(saePassword), nullptr, 0U, pt));
  pt[40] ^= 0x01U;
  IS_FALSE(Sae::derivePweFromPt(pt, saeAddr1.data(), saeAddr2.data(), pwe));
  IS_NOT_EQUAL(huntJ10(pwe), 0U);
  Sae::Exchange exchange;
  IS_FALSE(exchange.makeCommit(pwe, nullptr));
  pwe[40] ^= 0x01U;
  IS_FALSE(exchange.makeCommitWith(pwe, saeRand.data(), saeMask.data()));
  END_IT
}

bool test_sae_refuses_a_small_own_scalar() {
  IT("SAE refuses a rand and mask whose sum is 0 or 1 modulo the group's order");
  uint8_t pwe[Sae::pointLength];
  IS_NOT_EQUAL(huntJ10(pwe), 0U);
  const std::vector<uint8_t> two = hex("0000000000000000000000000000000000000000000000000000000000000002");
  Sae::Exchange exchange;
  IS_FALSE(exchange.makeCommitWith(pwe, two.data(), hex("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc63254f").data()));
  IS_FALSE(exchange.makeCommitWith(pwe, two.data(), hex("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632550").data()));
  IS_TRUE(exchange.makeCommitWith(pwe, two.data(), two.data()));
  END_IT
}

int main() {
  SUITE("Esp8266Wpa");
  test_prf_sha1_vectors();
  test_pbkdf2_passphrase_vectors();
  test_pbkdf2_rfc6070_prefixes();
  test_hkdf_rfc5869_case1();
  test_aes_cmac_rfc4493();
  test_key_wrap_rfc3394();
  test_ccmp_management_roundtrip();
  test_ccmp_management_rejects_tampering();
  test_ccmp_ignores_retry_bit();
  test_ccmp_peer_action_frame();
  test_ccmp_data_vectors();
  test_ccmp_data_decrypt();
  test_bip_verifies_broadcast_deauth();
  test_bip_protect();
  test_sae_hunt_and_peck_j10();
  test_sae_hunt_runs_forty_rounds();
  test_sae_hunt_independent_of_blinding();
  test_sae_keys_j10();
  test_sae_confirm_roundtrip();
  test_sae_keys_in_two_halves();
  test_sae_confirm_needs_keys();
  test_sae_rejects_bad_peer_scalar();
  test_sae_rejects_bad_peer_element();
  test_sae_rejects_reflection();
  test_sae_rejects_small_rand();
  test_sae_hash_to_element_pwe();
  test_sae_rejected_groups_salt_changes_keys();
  test_key_wrap_lengths();
  test_cut_protected_frames();
  test_bip_needs_the_element();
  test_ccmp_ht_control();
  test_sae_hunt_boundaries();
  test_sae_refuses_points_off_the_curve();
  test_sae_refuses_a_small_own_scalar();
  FINISH
}
