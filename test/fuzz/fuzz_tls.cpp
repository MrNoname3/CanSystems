// libFuzzer target over the TLS client the devices connect with: BearSSL's, set up as the core's WiFiClientSecure does. The
// input directs a server that does all of the cryptography right, may send any message, altered in any way, and lacks one
// thing only: the key of a certificate the client should accept. A client that ends up connected to it has been fooled. In a
// second half of the inputs the genuine server has connected first, and nothing but its application data may come out.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>
#include <bearssl.h>
#define CHECK(x)                                                       \
  do {                                                                 \
    if(!(x)) {                                                         \
      fprintf(stderr, "INVARIANT %s:%d %s\n", __FILE__, __LINE__, #x); \
      abort();                                                         \
    }                                                                  \
  } while(0)
using Bytes = std::vector<uint8_t>;
namespace {
  constexpr const char* serverName = "broker.test";
  constexpr uint32_t today = 740164U;               // days since year 0: in 2026, inside the certificates' time

  void put(Bytes& to, const Bytes& what) { to.insert(to.end(), what.begin(), what.end()); }
  Bytes join(std::initializer_list<Bytes> parts) {
    Bytes all;
    for(const Bytes& part : parts) { put(all, part); }
    return all;
  }
  Bytes be(uint32_t value, uint8_t size) {
    Bytes b;
    for(uint8_t i = size; i > 0U; i--) { b.push_back(static_cast<uint8_t>(value >> (8U * (i - 1U)))); }
    return b;
  }
  Bytes text(const std::string& s) { return Bytes(s.begin(), s.end()); }
  uint32_t beAt(const uint8_t* p, uint8_t size) {
    uint32_t value = 0U;
    for(uint8_t i = 0U; i < size; i++) { value = (value << 8U) | p[i]; }
    return value;
  }
  Bytes sized(uint8_t lengthSize, const Bytes& content) { return join({ be(static_cast<uint32_t>(content.size()), lengthSize), content }); }

  // ---- the curves ----

  // On this machine's fastest arithmetic, and what has been worked out once is remembered: the inputs share nearly all of
  // their keys and signatures, and what is searched is the protocol above.
  std::map<Bytes, Bytes> known;
  template<class Work>
  Bytes once(const Bytes& question, Work work) {
    const std::map<Bytes, Bytes>::const_iterator found = known.find(question);
    if(found != known.end()) { return found->second; }
    if(known.size() > 20000U) { known.clear(); }
    return known[question] = work();
  }
  uint32_t multiply(uint8_t* g, size_t gSize, const uint8_t* x, size_t xSize, int curve) {
    const Bytes answer = once(join({ { 1U }, be(static_cast<uint32_t>(curve), 1U), sized(1U, Bytes(g, g + gSize)), Bytes(x, x + xSize) }), [&]() -> Bytes {
      Bytes r(g, g + gSize);
      r.push_back(static_cast<uint8_t>(br_ec_all_m31.mul(r.data(), gSize, x, xSize, curve)));
      return r;
    });
    memcpy(g, answer.data(), gSize);
    return answer.back();
  }
  size_t multiplyGenerator(uint8_t* r, const uint8_t* x, size_t xSize, int curve) {
    const Bytes answer = once(join({ { 2U }, be(static_cast<uint32_t>(curve), 1U), Bytes(x, x + xSize) }), [&]() -> Bytes {
      Bytes point(133U);
      point.resize(br_ec_all_m31.mulgen(point.data(), x, xSize, curve));
      return point;
    });
    memcpy(r, answer.data(), answer.size());
    return answer.size();
  }
  const br_ec_impl curves = { br_ec_nist_m15.supported_curves, br_ec_all_m31.generator, br_ec_all_m31.order, br_ec_all_m31.xoff,
                              &multiply, &multiplyGenerator, br_ec_all_m31.muladd };
  uint32_t verify(const br_ec_impl* impl, const void* hash, size_t hashSize, const br_ec_public_key* key, const void* signature, size_t size) {
    const uint8_t* const h = static_cast<const uint8_t*>(hash);
    const uint8_t* const s = static_cast<const uint8_t*>(signature);
    return once(join({ { 3U }, be(static_cast<uint32_t>(key->curve), 1U), sized(1U, Bytes(h, h + hashSize)), sized(1U, Bytes(key->q, key->q + key->qlen)), Bytes(s, s + size) }), [&]() -> Bytes {
      return { static_cast<uint8_t>(br_ecdsa_i31_vrfy_asn1(impl, hash, hashSize, key, signature, size)) };
    })[0];
  }

  // ---- keys and certificates, made at the start: nothing secret is kept anywhere ----

  Bytes sha256(const Bytes& data) {
    Bytes out(32U);
    br_sha256_context h;
    br_sha256_init(&h);
    br_sha256_update(&h, data.data(), data.size());
    br_sha256_out(&h, out.data());
    return out;
  }
  struct Key {
    uint8_t x[32];
    Bytes point;
    explicit Key(uint8_t seed) :
      point(65U) {
      memset(x, seed, sizeof(x));
      const br_ec_private_key sk = { BR_EC_secp256r1, x, sizeof(x) };
      br_ec_public_key pk;
      br_ec_compute_pub(&curves, &pk, point.data(), &sk);
    }
    Bytes sign(const Bytes& data) const {
      const Bytes hash = sha256(data);
      return once(join({ { 4U }, Bytes(x, x + sizeof(x)), hash }), [&]() -> Bytes {
        Bytes out(80U);
        br_ec_private_key sk = { BR_EC_secp256r1, const_cast<uint8_t*>(x), sizeof(x) };
        out.resize(br_ecdsa_i31_sign_asn1(&curves, &br_sha256_vtable, hash.data(), &sk, out.data()));
        return out;
      });
    }
  };
  Bytes der(uint8_t tag, const Bytes& content) {
    const uint32_t n = static_cast<uint32_t>(content.size());
    return join({ { tag }, (n < 128U) ? be(n, 1U) : (n < 256U) ? join({ { 0x81U }, be(n, 1U) })
                                                               : join({ { 0x82U }, be(n, 2U) }),
                  content });
  }
  Bytes name(const std::string& cn) {
    return der(0x30U, der(0x31U, der(0x30U, join({ { 0x06U, 0x03U, 0x55U, 0x04U, 0x03U }, der(0x0CU, text(cn)) }))));
  }
  struct Time {
    const char* from = "260101000000Z";
    const char* to = "360101000000Z";
  };
  Bytes certificate(const std::string& subject, const Key& key, const std::string& issuer, const Key& signer, bool isCa, Time time = Time()) {
    const Bytes ecdsaSha256 = { 0x30U, 0x0AU, 0x06U, 0x08U, 0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x04U, 0x03U, 0x02U };
    const Bytes p256Key = { 0x30U, 0x13U, 0x06U, 0x07U, 0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x02U, 0x01U,
                            0x06U, 0x08U, 0x2AU, 0x86U, 0x48U, 0xCEU, 0x3DU, 0x03U, 0x01U, 0x07U };
    const Bytes constraints = der(0x30U, join({ { 0x06U, 0x03U, 0x55U, 0x1DU, 0x13U, 0x01U, 0x01U, 0xFFU }, der(0x04U, der(0x30U, isCa ? Bytes{ 0x01U, 0x01U, 0xFFU } : Bytes{})) }));
    const Bytes names = der(0x30U, join({ { 0x06U, 0x03U, 0x55U, 0x1DU, 0x11U }, der(0x04U, der(0x30U, der(0x82U, text(subject)))) }));
    const Bytes body = der(0x30U, join({ { 0xA0U, 0x03U, 0x02U, 0x01U, 0x02U }, { 0x02U, 0x01U, 0x01U }, ecdsaSha256, name(issuer), der(0x30U, join({ der(0x17U, text(time.from)), der(0x17U, text(time.to)) })), name(subject), der(0x30U, join({ p256Key, der(0x03U, join({ { 0x00U }, key.point })) })), der(0xA3U, der(0x30U, isCa ? constraints : join({ constraints, names }))) }));
    return der(0x30U, join({ body, ecdsaSha256, der(0x03U, join({ { 0x00U }, signer.sign(body) })) }));
  }

  const Key rootKey(1U), interKey(2U), genuineKey(3U), ownKey(4U);
  struct Chain {
    std::vector<Bytes> certs;
    const Key* key;                                 // the one its first certificate names, or the impostor's
  };
  std::vector<Chain> chains;                        // the genuine one first, which the impostor can send but not sign for
  void makeChains() {
    const Bytes inter = certificate("inter", interKey, "root", rootKey, true);
    const Bytes genuine = certificate(serverName, genuineKey, "inter", interKey, false);
    const Bytes other = certificate("other.test", ownKey, "inter", interKey, false);
    chains = { { { genuine, inter }, &ownKey },
               { { other, inter }, &ownKey },
               { { certificate(serverName, ownKey, "other.test", ownKey, false), other, inter }, &ownKey },       // a leaf in the CA's place
               { { certificate(serverName, ownKey, serverName, ownKey, false) }, &ownKey },
               { { certificate(serverName, ownKey, "root", ownKey, false) }, &ownKey },                           // the root's name, not its key
               { { certificate(serverName, ownKey, "inter", ownKey, false), inter }, &ownKey },
               { { certificate(serverName, ownKey, "inter", interKey, false, { "250101000000Z", "260201000000Z" }), inter }, &ownKey },
               { { certificate(serverName, ownKey, "inter", interKey, false, { "350101000000Z", "360101000000Z" }), inter }, &ownKey },
               { { certificate("x." + std::string(serverName), ownKey, "inter", interKey, false), inter }, &ownKey },
               { { genuine }, &ownKey },
               { {}, &ownKey } };
  }

  // ---- the server ----

  constexpr uint16_t suites13[] = { 0x1303U, 0x1301U, 0x1302U };
  constexpr uint16_t chacha12 = 0xCCA9U;
  enum Record : uint8_t {
    ChangeCipher = 20U,
    Alert = 21U,
    Handshake = 22U,
    Data = 23U
  };
  /// One direction's protection. Plain data, as everything here is that a connection remembers.
  struct Direction {
    bool on;
    uint8_t secret[48], key[32], iv[12];
    uint8_t keyLength;                              // 0: ChaCha20
    uint64_t sequence;
  };
  struct Store {
    uint8_t bytes[1U << 15U];
    size_t size;
    void add(const uint8_t* data, size_t n) {
      n = (n < (sizeof(bytes) - size)) ? n : (sizeof(bytes) - size);
      if(n == 0U) { return; }
      memcpy(bytes + size, data, n);
      size += n;
    }
    void drop(size_t n) {
      memmove(bytes, bytes + n, size - n);
      size -= n;
    }
  };
  // cppcheck-suppress-begin uninitMemberVarNoCtor ; start() clears it all
  struct Connection {
    br_ssl_client_context client;
    br_x509_minimal_context x509;
    uint8_t in[16384U + 325U], out[512U + 85U];
    Store transcript, wire, messages, received, sent;
    Direction toClient, toServer;
    uint16_t suite, group;
    bool is12, keys12, garbled;
    uint8_t clientRandom[32], serverRandom[32], share[133], shareLength;
    uint8_t secret[48], appClient[48], appServer[48], master12[48];
  } c;
  // cppcheck-suppress-end uninitMemberVarNoCtor

  const br_hash_class* hashOf() { return (!c.is12 && (c.suite == 0x1302U)) ? &br_sha384_vtable : &br_sha256_vtable; }
  size_t hashSize() { return (hashOf() == &br_sha384_vtable) ? 48U : 32U; }
  Bytes hash(const uint8_t* data, size_t n) {
    Bytes out(hashSize());
    br_hash_compat_context h;
    hashOf()->init(&h.vtable);
    h.vtable->update(&h.vtable, data, n);
    h.vtable->out(&h.vtable, out.data());
    return out;
  }
  Bytes transcriptHash() { return hash(c.transcript.bytes, c.transcript.size); }
  Bytes hmac(const Bytes& key, const Bytes& data) {
    Bytes out(hashSize());
    br_hmac_key_context k;
    br_hmac_context h;
    br_hmac_key_init(&k, hashOf(), key.data(), key.size());
    br_hmac_init(&h, &k, 0U);
    br_hmac_update(&h, data.data(), data.size());
    (void)br_hmac_out(&h, out.data());
    return out;
  }
  // Written out here rather than taken from the library, whose mistakes would otherwise cancel out.
  Bytes expand(const Bytes& secret, const char* label, const Bytes& context, size_t n) {
    Bytes out = hmac(secret, join({ be(static_cast<uint32_t>(n), 2U), sized(1U, text(std::string("tls13 ") + label)), sized(1U, context), { 0x01U } }));
    out.resize(n);
    return out;
  }
  Bytes secretOf(const uint8_t* s) { return Bytes(s, s + hashSize()); }
  void keep(uint8_t* to, const Bytes& what) { memcpy(to, what.data(), what.size()); }
  void setKeys(Direction& d, const Bytes& secret) {
    d = Direction{};
    d.on = true;
    d.keyLength = (c.suite == 0x1303U) ? 0U : (c.suite == 0x1301U) ? 16U
                                                                   : 32U;
    keep(d.secret, secret);
    keep(d.key, expand(secret, "key", {}, (d.keyLength == 0U) ? 32U : d.keyLength));
    keep(d.iv, expand(secret, "iv", {}, 12U));
  }
  void protect(Direction& d, const Bytes& header, uint8_t* data, size_t n, uint8_t* tag, bool encrypt) {
    uint8_t nonce[12];
    memcpy(nonce, d.iv, sizeof(nonce));
    for(uint8_t i = 0U; i < 8U; i++) { nonce[11U - i] ^= static_cast<uint8_t>(d.sequence >> (8U * i)); }
    d.sequence++;
    if(d.keyLength == 0U) {
      br_poly1305_ctmul_run(d.key, nonce, data, n, header.data(), header.size(), tag, &br_chacha20_ct_run, encrypt ? 1 : 0);
      return;
    }
    br_aes_ct64_ctr_keys aes;
    br_gcm_context gcm;
    br_aes_ct64_ctr_init(&aes, d.key, d.keyLength);
    br_gcm_init(&gcm, &aes.vtable, &br_ghash_ctmul64);
    br_gcm_reset(&gcm, nonce, sizeof(nonce));
    br_gcm_aad_inject(&gcm, header.data(), header.size());
    br_gcm_flip(&gcm);
    br_gcm_run(&gcm, encrypt ? 1 : 0, data, n);
    br_gcm_get_tag(&gcm, tag);
  }
  Bytes header12(const Direction& d, uint8_t type, size_t n) {
    return join({ be(static_cast<uint32_t>(d.sequence >> 32U), 4U), be(static_cast<uint32_t>(d.sequence), 4U), { type, 3U, 3U }, be(static_cast<uint32_t>(n), 2U) });
  }

  uint32_t state() { return br_ssl_engine_current_state(&c.client.eng); }
  bool closed() { return (state() & BR_SSL_CLOSED) != 0U; }
  bool connected() { return !closed() && ((state() & BR_SSL_SENDAPP) != 0U); }

  // A whole handshake message of the client's. One the server cannot follow only ends its reading: after an altered message the
  // two may well disagree.
  void clientMessage(const Bytes& m) {
    if(m[0] == 1U) {
      size_t p = 38U;
      CHECK(m.size() > 44U);
      memcpy(c.clientRandom, &m[6], sizeof(c.clientRandom));
      p += 1U + m[p];
      p += 2U + beAt(&m[p], 2U);
      p += 1U + m[p];
      CHECK((p + 2U + beAt(&m[p], 2U)) == m.size());
      for(p += 2U; p < m.size();) {
        const uint32_t type = beAt(&m[p], 2U);
        const uint32_t n = beAt(&m[p + 2U], 2U);
        p += 4U;
        CHECK((p + n) <= m.size());
        if(type == 51U) {
          c.group = static_cast<uint16_t>(beAt(&m[p + 2U], 2U));
          c.shareLength = static_cast<uint8_t>(beAt(&m[p + 4U], 2U));
          CHECK((c.shareLength + 6U) == n);
          memcpy(c.share, &m[p + 6U], c.shareLength);
        }
        p += n;
      }
    }
    if(m[0] == 24U) {
      setKeys(c.toServer, expand(secretOf(c.toServer.secret), "traffic upd", {}, hashSize()));
      return;
    }
    c.transcript.add(m.data(), m.size());
    if((m[0] == 20U) && !c.is12) { setKeys(c.toServer, secretOf(c.appClient)); }
  }
  void clientRecords() {
    while((c.wire.size >= 5U) && !c.garbled) {
      const size_t n = beAt(c.wire.bytes + 3U, 2U);
      if((c.wire.size < (5U + n)) || (c.is12 && !c.keys12 && c.toServer.on)) { return; }
      uint8_t type = c.wire.bytes[0];
      uint8_t* const data = c.wire.bytes + 5U;
      size_t size = n;
      if(c.toServer.on && ((type != ChangeCipher) || c.is12)) {
        if(size < 16U) {
          c.garbled = true;
          return;
        }
        size -= 16U;
        uint8_t tag[16];
        const Bytes header = c.is12 ? header12(c.toServer, type, size) : Bytes(c.wire.bytes, c.wire.bytes + 5U);
        protect(c.toServer, header, data, size, tag, false);
        c.garbled = (memcmp(tag, data + size, sizeof(tag)) != 0);
        if(!c.is12 && !c.garbled) {
          while((size > 0U) && (data[size - 1U] == 0U)) { size--; }
          CHECK(size > 0U);
          size--;
          type = data[size];
        }
        if(c.garbled) { return; }
      }
      if(type == Handshake) { c.messages.add(data, size); }
      c.wire.drop(5U + n);
      if((type == ChangeCipher) && c.is12) { c.toServer.on = true; }
      while((c.messages.size >= 4U) && (c.messages.size >= (4U + beAt(c.messages.bytes + 1U, 3U)))) {
        const Bytes m(c.messages.bytes, c.messages.bytes + 4U + beAt(c.messages.bytes + 1U, 3U));
        c.messages.drop(m.size());
        clientMessage(m);
      }
    }
  }
  void pump() {
    while(true) {
      size_t n = 0U;
      if((state() & BR_SSL_SENDREC) != 0U) {
        const uint8_t* const data = br_ssl_engine_sendrec_buf(&c.client.eng, &n);
        c.wire.add(data, n);
        br_ssl_engine_sendrec_ack(&c.client.eng, n);
        clientRecords();
      } else if((state() & BR_SSL_RECVAPP) != 0U) {
        const uint8_t* const data = br_ssl_engine_recvapp_buf(&c.client.eng, &n);
        c.received.add(data, n);
        br_ssl_engine_recvapp_ack(&c.client.eng, n);
      } else {
        return;
      }
    }
  }
  void feed(const Bytes& data) {
    size_t at = 0U;
    pump();
    while((at < data.size()) && ((state() & BR_SSL_RECVREC) != 0U)) {
      size_t n = 0U;
      uint8_t* const room = br_ssl_engine_recvrec_buf(&c.client.eng, &n);
      n = (n < (data.size() - at)) ? n : (data.size() - at);
      memcpy(room, &data[at], n);
      br_ssl_engine_recvrec_ack(&c.client.eng, n);
      at += n;
      pump();
    }
  }
  void record(uint8_t type, Bytes data, size_t padding = 0U) {
    uint8_t tag[16];
    Bytes header = { type, 3U, 3U };
    if(c.toClient.on && c.is12) {
      protect(c.toClient, header12(c.toClient, type, data.size()), data.data(), data.size(), tag, true);
      data.insert(data.end(), tag, tag + sizeof(tag));
    } else if(c.toClient.on) {
      data.push_back(type);
      data.resize(data.size() + padding);
      header[0] = Data;
      protect(c.toClient, join({ header, be(static_cast<uint32_t>(data.size() + sizeof(tag)), 2U) }), data.data(), data.size(), tag, true);
      data.insert(data.end(), tag, tag + sizeof(tag));
    } else {
      // Sent as it is.
    }
    feed(join({ header, be(static_cast<uint32_t>(data.size()), 2U), data }));
  }

  // ---- its messages ----

  Bytes message(uint8_t type, const Bytes& body) { return join({ { type }, sized(3U, body) }); }
  Bytes extension(uint16_t type, const Bytes& body) { return join({ be(type, 2U), sized(2U, body) }); }
  constexpr uint8_t shareKeyByte = 0x2AU;
  Bytes shareKey() { return Bytes((c.group == BR_EC_secp384r1) ? 48U : 32U, shareKeyByte); }
  Bytes ownShare() {
    Bytes point(133U);
    const Bytes x = shareKey();
    point.resize(curves.mulgen(point.data(), x.data(), x.size(), c.group));
    return point;
  }
  Bytes sharedSecret(const uint8_t* clientShare, size_t n) {
    Bytes point(clientShare, clientShare + n);
    const Bytes x = shareKey();
    size_t order = 0U;
    size_t size = 0U;
    (void)curves.generator(c.group, &order);
    if((order != n) || (curves.mul(point.data(), n, x.data(), x.size(), c.group) == 0U)) { return {}; }
    const size_t at = curves.xoff(c.group, &size);
    return Bytes(point.begin() + static_cast<ptrdiff_t>(at), point.begin() + static_cast<ptrdiff_t>(at + size));
  }
  Bytes helloBody(const uint8_t* random, uint16_t suite, const Bytes& extensions) {
    return join({ { 3U, 3U }, Bytes(random, random + 32U), { 0U }, be(suite, 2U), { 0U }, sized(2U, extensions) });
  }
  Bytes serverHello() {
    memset(c.serverRandom, 0x5A, sizeof(c.serverRandom));
    return message(2U, helloBody(c.serverRandom, c.suite, join({ extension(43U, { 3U, 4U }), extension(51U, join({ be(c.group, 2U), sized(2U, ownShare()) })) })));
  }
  Bytes retryRequest(uint16_t group, size_t cookie) {
    static constexpr uint8_t random[32] = { 0xCFU, 0x21U, 0xADU, 0x74U, 0xE5U, 0x9AU, 0x61U, 0x11U, 0xBEU, 0x1DU, 0x8CU, 0x02U, 0x1EU, 0x65U, 0xB8U, 0x91U,
                                            0xC2U, 0xA2U, 0x11U, 0x16U, 0x7AU, 0xBBU, 0x8CU, 0x5EU, 0x07U, 0x9EU, 0x09U, 0xE2U, 0xC8U, 0xA8U, 0x33U, 0x9CU };
    // The first hello goes into the transcript as its hash.
    const Bytes first = message(254U, transcriptHash());
    c.transcript.size = 0U;
    c.transcript.add(first.data(), first.size());
    Bytes extensions = extension(43U, { 3U, 4U });
    if(group != 0U) { put(extensions, extension(51U, be(group, 2U))); }
    if(cookie != 0U) { put(extensions, extension(44U, sized(2U, Bytes(cookie, 'c')))); }
    return message(2U, helloBody(random, c.suite, extensions));
  }
  void handshakeKeys() {
    const Bytes zero(hashSize(), 0U);
    const Bytes none = hash(nullptr, 0U);
    const Bytes shared = sharedSecret(c.share, c.shareLength);
    CHECK(!shared.empty());
    const Bytes handshake = hmac(expand(hmac(zero, zero), "derived", none, hashSize()), shared);
    keep(c.secret, hmac(expand(handshake, "derived", none, hashSize()), zero));
    const Bytes hellos = transcriptHash();
    setKeys(c.toClient, expand(handshake, "s hs traffic", hellos, hashSize()));
    setKeys(c.toServer, expand(handshake, "c hs traffic", hellos, hashSize()));
  }
  void applicationSecrets() {
    const Bytes master = secretOf(c.secret);
    keep(c.appServer, expand(master, "s ap traffic", transcriptHash(), hashSize()));
    keep(c.appClient, expand(master, "c ap traffic", transcriptHash(), hashSize()));
  }
  Bytes certificateList(const Chain& chain) {
    Bytes list;
    for(const Bytes& cert : chain.certs) { put(list, c.is12 ? sized(3U, cert) : join({ sized(3U, cert), { 0U, 0U } })); }
    return message(11U, c.is12 ? sized(3U, list) : join({ { 0U }, sized(3U, list) }));
  }
  Bytes certificateVerify(const Key& key, const char* who) {
    const Bytes what = join({ Bytes(64U, ' '), text(std::string("TLS 1.3, ") + who + " CertificateVerify"), { 0U }, transcriptHash() });
    return message(15U, join({ { 4U, 3U }, sized(2U, key.sign(what)) }));
  }
  Bytes finished() { return message(20U, hmac(expand(secretOf(c.toClient.secret), "finished", {}, hashSize()), transcriptHash())); }

  Bytes prf(const uint8_t* secret, size_t secretSize, const char* label, const Bytes& seed, size_t n) {
    Bytes out(n);
    const br_tls_prf_seed_chunk chunk = { seed.data(), seed.size() };
    br_tls12_sha256_prf(out.data(), n, secret, secretSize, label, 1U, &chunk);
    return out;
  }
  Bytes serverHello12(uint16_t suite, bool withMark, uint8_t mark) {
    memset(c.serverRandom, 0x5A, sizeof(c.serverRandom));
    if(withMark) {                                  // what a server that knows a later version puts there
      memcpy(c.serverRandom + 24U, "DOWNGRD", 7U);
      c.serverRandom[31] = mark;
    }
    c.is12 = true;
    c.suite = chacha12;
    c.group = BR_EC_secp256r1;
    return message(2U, helloBody(c.serverRandom, suite, extension(0xFF01U, { 0U })));
  }
  Bytes keyExchange12(const Key& key) {
    const Bytes params = join({ { 3U }, be(c.group, 2U), sized(1U, ownShare()) });
    const Bytes what = join({ Bytes(c.clientRandom, c.clientRandom + 32U), Bytes(c.serverRandom, c.serverRandom + 32U), params });
    return message(12U, join({ params, { 4U, 3U }, sized(2U, key.sign(what)) }));
  }
  void setKeys12() {
    Bytes exchange;
    for(size_t p = 0U; (p + 4U) <= c.transcript.size; p += 4U + beAt(c.transcript.bytes + p + 1U, 3U)) {
      const size_t n = beAt(c.transcript.bytes + p + 1U, 3U);
      if((p + 4U + n) > c.transcript.size) { break; }
      if(c.transcript.bytes[p] == 16U) { exchange.assign(c.transcript.bytes + p + 4U, c.transcript.bytes + p + 4U + n); }
    }
    if((exchange.size() < 2U) || (exchange[0] != (exchange.size() - 1U))) { return; }
    const Bytes shared = sharedSecret(&exchange[1], exchange.size() - 1U);
    if(shared.empty()) { return; }
    const Bytes ours(c.serverRandom, c.serverRandom + 32U);
    const Bytes theirs(c.clientRandom, c.clientRandom + 32U);
    keep(c.master12, prf(shared.data(), shared.size(), "master secret", join({ theirs, ours }), 48U));
    const Bytes block = prf(c.master12, 48U, "key expansion", join({ ours, theirs }), 88U);
    const bool clientChanged = c.toServer.on;
    c.toServer = Direction{};
    c.toClient = Direction{};
    c.toServer.on = clientChanged;
    memcpy(c.toServer.key, &block[0], 32U);
    memcpy(c.toClient.key, &block[32], 32U);
    memcpy(c.toServer.iv, &block[64], 12U);
    memcpy(c.toClient.iv, &block[76], 12U);
    c.keys12 = true;
    clientRecords();
  }
  Bytes finished12() { return message(20U, prf(c.master12, 48U, "server finished", transcriptHash(), 12U)); }

  // ---- the client ----

  br_x509_trust_anchor anchor;
  Bytes anchorName;
  Bytes anchorPoint;
  void start(uint8_t mode) {
    static constexpr uint16_t offered[] = { 0x1303U, 0x1301U, 0x1302U, 0xCCA9U, 0xCCA8U, 0xC02BU, 0xC02FU, 0xC02CU, 0xC030U };
    memset(&c, 0, sizeof(c));
    const bool only13 = (mode & 1U) != 0U;
    if(only13) {
      br_ssl_client_init_full_tls13(&c.client, &c.x509, &anchor, 1U);
    } else {
      br_ssl_client_init_full_any_version(&c.client, &c.x509, &anchor, 1U);
    }
    br_ssl_engine_context* const e = &c.client.eng;
    br_ssl_engine_set_ec(e, &curves);
    br_ssl_engine_set_ecdsa(e, &verify);
    br_ssl_engine_set_aes_ctr(e, &br_aes_ct_ctr_vtable);
    br_ssl_engine_set_ghash(e, &br_ghash_ctmul32);
    br_ssl_engine_set_chacha20(e, &br_chacha20_ct_run);
    br_ssl_engine_set_poly1305(e, &br_poly1305_ctmul32_run);
    br_ssl_engine_set_suites(e, offered, only13 ? 3U : (sizeof(offered) / sizeof(offered[0])));
    br_x509_minimal_set_ecdsa(&c.x509, &curves, &verify);
    br_x509_minimal_set_time(&c.x509, today, 0U);
    br_ssl_engine_set_buffers_bidi(e, c.in, ((mode & 2U) != 0U) ? 512U + 325U : sizeof(c.in), c.out, sizeof(c.out));
    e->rng_os_rand_done = 1;                        // the same numbers in every run
    br_ssl_engine_inject_entropy(e, "a fixed seed", 12U);
    c.suite = suites13[(mode >> 2U) % 3U];
    CHECK((only13 ? br_ssl_client_reset_tls13(&c.client, serverName) : br_ssl_client_reset_any_version(&c.client, serverName)) != 0);
    pump();
    CHECK(c.transcript.size > 0U);
  }
  // One thing wrong with a handshake: a byte of its messages counted through, or a whole message left out. The server knows of
  // it, or it was done to the message on its way.
  struct Fault {
    size_t at = SIZE_MAX, omitted = SIZE_MAX;
    uint8_t change = 0U;
    bool onTheWay = false;
  } fault;
  size_t bytesSent, messagesSent;
  void sendWhole(Bytes m) {
    const Bytes meant = m;
    if((fault.at >= bytesSent) && ((fault.at - bytesSent) < m.size())) { m[fault.at - bytesSent] ^= fault.change; }
    bytesSent += m.size();
    const bool omitted = (messagesSent++ == fault.omitted);
    const Bytes& noted = fault.onTheWay ? meant : m;
    if(!omitted || fault.onTheWay) { c.transcript.add(noted.data(), noted.size()); }
    if(!omitted) { record(Handshake, m); }
  }
  // A handshake with nothing wrong in it but, perhaps, the chain.
  bool handshake13(const Chain& chain, bool retry) {
    if(retry) { sendWhole(retryRequest(BR_EC_secp384r1, 20U)); }
    sendWhole(serverHello());
    if(closed()) { return false; }
    handshakeKeys();
    sendWhole(message(8U, { 0U, 0U }));
    sendWhole(certificateList(chain));
    sendWhole(certificateVerify(*chain.key, "server"));
    sendWhole(finished());
    applicationSecrets();
    setKeys(c.toClient, secretOf(c.appServer));
    return connected();
  }
  bool handshake12(const Chain& chain) {
    sendWhole(serverHello12(chacha12, false, 0U));
    sendWhole(certificateList(chain));
    sendWhole(keyExchange12(*chain.key));
    sendWhole(message(14U, {}));
    if(closed()) { return false; }
    setKeys12();
    record(ChangeCipher, { 1U });
    c.toClient.on = true;
    sendWhole(finished12());
    return connected();
  }

  bool connects(const Chain& chain, bool is12, const Fault& wrong) {
    start(0U);
    fault = wrong;
    bytesSent = 0U;
    messagesSent = 0U;
    const bool result = is12 ? handshake12(chain) : handshake13(chain, false);
    fault = Fault{};
    return result;
  }
  // Every single such fault: by a server whose certificate is the genuine one's and whose key is not, or on the genuine one's way.
  void tryFaults(const Chain& chain, bool is12, bool onTheWay) {
    CHECK(connects(chain, is12, {}) == onTheWay);
    const size_t messages = messagesSent;
    const size_t bytes = bytesSent;
    for(size_t i = 0U; i < messages; i++) { CHECK(!connects(chain, is12, { SIZE_MAX, i, 0U, onTheWay })); }
    for(size_t at = 0U; at < bytes; at++) {
      for(const uint8_t change : { 0x01U, 0x02U, 0x80U, 0xFFU }) { CHECK(!connects(chain, is12, { at, SIZE_MAX, change, onTheWay })); }
    }
  }

  // ---- the input ----

  const uint8_t* input;
  size_t inputLeft;
  Bytes pending;                                    // messages kept back to share a record with the next one
  uint8_t u8() {
    if(inputLeft == 0U) { return 0U; }
    inputLeft--;
    return *input++;
  }
  uint16_t u16() {
    const uint16_t high = u8();
    return static_cast<uint16_t>((high << 8U) | u8());
  }
  Bytes take(size_t n) {
    Bytes b(n);
    std::generate(b.begin(), b.end(), u8);
    return b;
  }
  // Its choices are read whether or not they are used, so that turning an alteration on leaves the rest of the input in place.
  void alter(Bytes& m) {
    uint8_t how = u8();
    do {
      const size_t at = u16() % (m.size() + 1U);
      const uint8_t what = u8();
      const uint8_t value = u8();
      if(how < 128U) { return; }
      const bool inside = at < m.size();
      const Bytes::iterator place = m.begin() + static_cast<ptrdiff_t>(at);
      switch(what % 6U) {
        case 0:
          if(inside) { m[at] ^= static_cast<uint8_t>(1U << (value & 7U)); }
          break;
        case 1:
          if(inside) { m[at] = value; }
          break;
        case 2: m.resize(at); break;
        case 3: {
          const Bytes more = take(value & 63U);
          m.insert(place, more.begin(), more.end());
        } break;
        case 4: m.erase(place, place + static_cast<ptrdiff_t>((value < (m.size() - at)) ? value : (m.size() - at))); break;
        default: m.insert(m.end(), at * 4U, value); break;
      }
      if((m.size() >= 4U) && ((how & 4U) == 0U)) {  // mostly the length says what is there
        const Bytes n = be(static_cast<uint32_t>(m.size() - 4U), 3U);
        memcpy(&m[1], n.data(), n.size());
      }
      how = ((how & 3U) == 3U) ? u8() : 0U;         // now and then another one
    } while(how >= 128U);
  }
  void sendAltered(Bytes m) {
    alter(m);
    c.transcript.add(m.data(), m.size());
    put(pending, m);
    const uint8_t how = u8();
    if(((how & 15U) == 1U) && (pending.size() < 16000U)) { return; }
    const size_t step = ((how & 15U) == 2U) ? 32U + u8() : ((how & 15U) == 3U) ? 64U + u16()
                                                                               : 16000U;
    const size_t padding = ((how & 16U) != 0U) ? u16() % 300U : 0U;
    const Bytes all = pending;
    pending.clear();
    for(size_t at = 0U; (at < all.size()) && !closed(); at += step) {
      const size_t n = (step < (all.size() - at)) ? step : (all.size() - at);
      record(Handshake, Bytes(all.begin() + static_cast<ptrdiff_t>(at), all.begin() + static_cast<ptrdiff_t>(at + n)), padding);
    }
  }
  const Chain& anyChain() { return chains[u8() % chains.size()]; }

  void unprotected(uint8_t type, const Bytes& data) {
    const bool on = c.toClient.on;
    c.toClient.on = false;
    record(type, data);
    c.toClient.on = on;
  }
  // What a server may do at any time.
  void anything() {
    switch(u8() % 6U) {
      case 0: record(static_cast<uint8_t>(ChangeCipher + (u8() % 5U)), take(u8()), u8() & 7U); break;
      case 1: unprotected(static_cast<uint8_t>(ChangeCipher + (u8() % 4U)), take(u8())); break;
      case 2: feed(take(u16() % 1000U)); break;
      case 3: unprotected(ChangeCipher, { 1U }); break;
      case 4: sendAltered(message(u8(), take(u8()))); break;
      default: sendAltered(message(4U, join({ { 0U, 0U, 1U, 0U, 1U, 2U, 3U, 4U, 1U, 'n' }, sized(2U, text("ticket")), { 0U, 0U } }))); break;
    }
  }
  void impostor(bool& hasKeys) {
    switch(u8() % 14U) {
      case 0:
        sendAltered(serverHello());
        if(!hasKeys && !closed() && !c.is12) {
          handshakeKeys();
          hasKeys = true;
        }
        break;
      case 1: {
        static constexpr uint16_t groups[] = { 0U, BR_EC_secp256r1, BR_EC_secp384r1, BR_EC_secp521r1 };
        const uint8_t how = u8();
        sendAltered(retryRequest(groups[how & 3U], ((how & 4U) != 0U) ? u16() % 600U : 0U));
      } break;
      case 2: sendAltered(message(8U, { 0U, 0U })); break;
      case 3: sendAltered(message(13U, { 0U, 0U, 10U, 0U, 13U, 0U, 6U, 0U, 4U, 4U, 3U, 8U, 4U })); break;
      case 4: sendAltered(certificateList(anyChain())); break;
      case 5: {
        const Chain& chain = anyChain();
        sendAltered(certificateVerify(*chain.key, ((u8() & 1U) != 0U) ? "client" : "server"));
      } break;
      case 6:
        if(hasKeys) {
          Bytes last = finished();
          sendAltered(last);
          applicationSecrets();
          if((u8() & 1U) == 0U) { setKeys(c.toClient, secretOf(c.appServer)); }
        }
        break;
      case 7: {
        static constexpr uint16_t suites[] = { chacha12, chacha12, 0xCCA8U, 0xC02BU, 0xC02CU, 0xC02FU, 0xC013U, 0x009CU };
        const uint8_t how = u8();
        sendAltered(serverHello12(suites[how & 7U], (how & 8U) != 0U, (how >> 4U) & 1U));
      } break;
      case 8: sendAltered(keyExchange12(*anyChain().key)); break;
      case 9: sendAltered(message(14U, {})); break;
      case 10:
        if(c.is12) { setKeys12(); }
        break;
      case 11:
        if(c.keys12) {
          unprotected(ChangeCipher, { 1U });
          c.toClient.on = true;
          sendAltered(finished12());
        }
        break;
      case 12: record(Data, text("data"), u8()); break;
      default: anything(); break;
    }
    CHECK(!connected());
    CHECK(c.received.size == 0U);
  }
  void genuine() {
    switch(u8() % 5U) {
      case 0: {
        const Bytes data = take(u8());
        if(!closed()) { c.sent.add(data.data(), data.size()); }
        record(Data, data, u16() % 200U);
      } break;
      case 1: {
        const uint8_t wantsAnswer = u8();
        const Direction before = c.toClient;
        record(Handshake, message(24U, { wantsAnswer }));
        if(!c.is12) { setKeys(c.toClient, expand(secretOf(before.secret), "traffic upd", {}, hashSize())); }
      } break;
      case 2: br_ssl_engine_flush(&c.client.eng, 1); break;
      case 3: {
        size_t n = 0U;
        uint8_t* const room = ((state() & BR_SSL_SENDAPP) != 0U) ? br_ssl_engine_sendapp_buf(&c.client.eng, &n) : nullptr;
        const size_t wanted = u8();
        n = (n < wanted) ? n : wanted;
        if((room != nullptr) && (n != 0U)) {
          memset(room, 'x', n);
          br_ssl_engine_sendapp_ack(&c.client.eng, n);
          br_ssl_engine_flush(&c.client.eng, 0);
        }
        pump();
      } break;
      default: {
        // Application data among these would be the server's own as well, so it is left out.
        const uint8_t which = u8();
        if((which & 1U) != 0U) {
          feed(take(u16() % 1000U));
        } else {
          record(((which & 2U) != 0U) ? Handshake : Alert, take(u8()));
        }
      } break;
    }
    CHECK(c.received.size <= c.sent.size);
    CHECK((c.received.size == 0U) || (memcmp(c.received.bytes, c.sent.bytes, c.received.size) == 0));
  }

  // Where an input begins: the client has said its hello, or is connected to the genuine server.
  constexpr uint8_t startCount = 32U;
  Connection* starts[startCount];
}  // namespace

extern "C" int LLVMFuzzerInitialize(int* argc, char*** argv) {
  (void)argc;
  (void)argv;
  makeChains();
  anchorName = name("root");
  anchorPoint = rootKey.point;
  anchor.dn = { anchorName.data(), anchorName.size() };
  anchor.flags = BR_X509_TA_CA;
  anchor.pkey.key_type = BR_KEYTYPE_EC;
  anchor.pkey.key.ec = { BR_EC_secp256r1, anchorPoint.data(), anchorPoint.size() };
  const Chain real = { chains[0].certs, &genuineKey };
  for(uint8_t i = 0U; i < startCount; i++) {
    const uint8_t mode = i & 15U;
    start(mode);
    if(i >= 16U) {
      // Every kind of connection comes about when nothing is wrong, or the checks below would show nothing.
      const bool old = ((mode & 1U) == 0U) && ((mode & 12U) == 12U);
      CHECK(old ? handshake12(real) : handshake13(real, (mode & 12U) == 4U));
    }
    starts[i] = new Connection(c);
  }
  // And a chain that is wrong is enough to be refused, whatever else is right.
  for(const Chain& chain : chains) {
    start(0U);
    CHECK(!handshake13(chain, false));
    start(0U);
    CHECK(!handshake12(chain));
  }
  for(const bool is12 : { false, true }) {
    if(getenv("FAULTS") == nullptr) { break; }        // takes a while: one job is enough
    tryFaults(chains[0], is12, false);
    tryFaults(real, is12, true);
  }
  return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  input = data;
  inputLeft = size;
  pending.clear();
  const uint8_t which = u8() % startCount;
  memcpy(static_cast<void*>(&c), starts[which], sizeof(c));
  bool hasKeys = false;
  for(uint8_t i = 0U; (i < 40U) && (inputLeft > 0U) && !closed(); i++) {
    if(which < 16U) {
      impostor(hasKeys);
    } else {
      genuine();
    }
  }
  br_ssl_engine_close(&c.client.eng);
  pump();
  return 0;
}
