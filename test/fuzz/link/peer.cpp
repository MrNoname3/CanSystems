#include "peer.h"

#include <openssl/bio.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <cstdio>
#include <cstdlib>

namespace {
  using Link::Identity;

  uint64_t randomState = 1U;
  int randomBytes(unsigned char* out, int count) {
    for(int i = 0; i < count; i++) {
      randomState ^= randomState << 13U;
      randomState ^= randomState >> 7U;
      randomState ^= randomState << 17U;
      out[i] = static_cast<unsigned char>(randomState >> 32U);
    }
    return 1;
  }
  int randomReady() { return 1; }

  void need(bool kept, const char* what) {
    if(kept) { return; }
    fprintf(stderr, "harness: %s\n", what);
    ERR_print_errors_fp(stderr);
    abort();
  }

  struct Issued {
    X509* certificate = nullptr;
    EVP_PKEY* key = nullptr;
  };
  constexpr size_t identities = static_cast<size_t>(Identity::Count);
  Issued authority, leaves[identities];
  std::string anchorText;
  SSL_CTX* contexts[identities];

  Issued issue(const char* name, const Issued* by, const char* curve, int64_t from, int64_t to, bool mayIssue) {
    static int32_t serial = 1;
    Issued made;
    made.key = EVP_EC_gen(curve);
    made.certificate = X509_new();
    X509* const c = made.certificate;
    X509_set_version(c, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(c), serial++);
    ASN1_TIME_set(X509_getm_notBefore(c), from);
    ASN1_TIME_set(X509_getm_notAfter(c), to);
    X509_set_pubkey(c, made.key);
    X509_NAME* const subject = X509_get_subject_name(c);
    X509_NAME_add_entry_by_txt(subject, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(name), -1, -1, 0);
    X509_set_issuer_name(c, (by == nullptr) ? subject : X509_get_subject_name(by->certificate));
    X509V3_CTX context;
    X509V3_set_ctx(&context, (by == nullptr) ? c : by->certificate, c, nullptr, nullptr, 0);
    const std::string names = std::string("DNS:") + name;
    const std::pair<int, const char*> extensions[] = { { NID_basic_constraints, mayIssue ? "critical,CA:TRUE" : "critical,CA:FALSE" },
                                                       { NID_subject_alt_name, names.c_str() } };
    for(const std::pair<int, const char*>& one : extensions) {
      X509_EXTENSION* const e = X509V3_EXT_conf_nid(nullptr, &context, one.first, one.second);
      X509_add_ext(c, e, -1);
      X509_EXTENSION_free(e);
    }
    need(X509_sign(c, (by == nullptr) ? made.key : by->key, EVP_sha256()) != 0, "a certificate");
    return made;
  }

  class TlsPeer final : public Link::Peer {
  public:
    explicit TlsPeer(const Link::PeerSetup& setup) :
      setup(setup) {
      ssl = SSL_new(contexts[static_cast<size_t>(setup.identity)]);
      in = BIO_new(BIO_s_mem());
      toWire = BIO_new(BIO_s_mem());
      BIO_set_mem_eof_return(in, -1);
      SSL_set_bio(ssl, in, toWire);
      const int version = setup.tls13 ? TLS1_3_VERSION : TLS1_2_VERSION;
      SSL_set_max_proto_version(ssl, version);
      static const char* const suites13[] = { "TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256:TLS_AES_256_GCM_SHA384",
                                              "TLS_AES_128_GCM_SHA256:TLS_AES_256_GCM_SHA384", "TLS_AES_256_GCM_SHA384" };
      // The weaker ones are there to be taken, if the device ever offered one.
      static const char* const suites12[] = { "ECDHE-ECDSA-CHACHA20-POLY1305:ALL:@SECLEVEL=0", "ECDHE-ECDSA-AES128-GCM-SHA256:ALL:@SECLEVEL=0",
                                              "ECDHE-ECDSA-AES256-GCM-SHA384:ALL:@SECLEVEL=0" };
      static const char* const groups[] = { "P-256:P-384", "P-384", "P-521", "X25519:P-256" };
      need(SSL_set_ciphersuites(ssl, suites13[setup.suite % 3U]) == 1, "the TLS 1.3 suites");
      need(SSL_set_cipher_list(ssl, suites12[setup.suite % 3U]) == 1, "the TLS 1.2 suites");
      need(SSL_set1_groups_list(ssl, groups[setup.group % 4U]) == 1, "the curves");
      SSL_set_options(ssl, SSL_OP_CIPHER_SERVER_PREFERENCE);
      if(setup.fragment != 0U) { SSL_set_max_send_fragment(ssl, 512 + setup.fragment % 15000U); }
      SSL_set_accept_state(ssl);
    }
    ~TlsPeer() override { SSL_free(ssl); }
    TlsPeer(const TlsPeer&) = delete;
    TlsPeer& operator=(const TlsPeer&) = delete;
    TlsPeer(TlsPeer&&) = delete;
    TlsPeer& operator=(TlsPeer&&) = delete;

    void receive(const uint8_t* data, size_t size) override {
      if(size != 0U) { BIO_write(in, data, static_cast<int>(size)); }
      if(!over) {
        uint8_t block[2048];
        for(;;) {
          const int got = SSL_read(ssl, block, sizeof(block));
          if(got <= 0) {
            const int why = SSL_get_error(ssl, got);
            over = (why != SSL_ERROR_WANT_READ) && (why != SSL_ERROR_WANT_WRITE);
            break;
          }
          plain.insert(plain.end(), block, block + got);
          while(takePacket()) {}
        }
      }
      ERR_clear_error();
      collect();
    }

    void send(const std::string& topic, const std::string& payload) override {
      std::string body;
      body += static_cast<char>(topic.size() >> 8U);
      body += static_cast<char>(topic.size());
      body += topic + payload;
      std::string packet = "\x30";
      size_t rest = body.size();
      do {
        const uint8_t digit = rest & 0x7FU;
        rest >>= 7U;
        packet += static_cast<char>((rest != 0U) ? (digit | 0x80U) : digit);
      } while(rest != 0U);
      write(packet + body);
      collect();
    }

    void updateKeys(bool both) override {
      if(!isUp() || !setup.tls13) { return; }
      SSL_key_update(ssl, both ? SSL_KEY_UPDATE_REQUESTED : SSL_KEY_UPDATE_NOT_REQUESTED);
      (void)SSL_do_handshake(ssl);
      ERR_clear_error();
      collect();
    }

    void close() override {
      if(SSL_is_init_finished(ssl) != 0) { (void)SSL_shutdown(ssl); }
      over = true;
      ERR_clear_error();
      collect();
    }

    bool isUp() const override { return !over && (SSL_is_init_finished(ssl) != 0); }
    uint16_t suite() const override {
      const SSL_CIPHER* const c = SSL_get_current_cipher(ssl);
      return (c == nullptr) ? 0U : static_cast<uint16_t>(SSL_CIPHER_get_protocol_id(c));
    }

  private:
    void write(const std::string& bytes) {
      if(!over) { (void)SSL_write(ssl, bytes.data(), static_cast<int>(bytes.size())); }
    }
    void collect() {
      uint8_t block[4096];
      int got = 0;
      while((got = BIO_read(toWire, block, sizeof(block))) > 0) { out.insert(out.end(), block, block + got); }
    }

    bool takePacket() {
      size_t length = 0U;
      size_t header = 1U;
      for(uint32_t shift = 0U;; shift += 7U) {
        if(header >= plain.size()) { return false; }
        if(shift > 21U) {
          malformed = true;
          plain.clear();
          return false;
        }
        const uint8_t digit = plain[header++];
        length |= static_cast<size_t>(digit & 0x7FU) << shift;
        if((digit & 0x80U) == 0U) { break; }
      }
      if(plain.size() < header + length) { return false; }
      const std::string packet(plain.begin(), plain.begin() + static_cast<std::ptrdiff_t>(header + length));
      plain.erase(plain.begin(), plain.begin() + static_cast<std::ptrdiff_t>(header + length));
      const uint8_t type = static_cast<uint8_t>(packet[0]) & 0xF0U;
      if(packets.empty() != (type == 0x10U)) { malformed = true; }                                  // CONNECT first, and once
      packets.push_back(packet);
      switch(type) {
        case 0x10U: write(std::string("\x20\x02\x00", 3U) + static_cast<char>(setup.connAck)); break;
        case 0x80U:
          write(std::string("\x90\x03", 2U) + packet[header] + packet[header + 1U] + '\x01');
          subscribed = true;
          break;
        case 0xC0U: write(std::string("\xD0\x00", 2U)); break;
        case 0x30U:
        case 0xE0U: break;
        default: malformed = true; break;
      }
      return true;
    }

    Link::PeerSetup setup;
    SSL* ssl = nullptr;
    BIO* in = nullptr;
    BIO* toWire = nullptr;
    bool over = false;
    std::vector<uint8_t> plain;
  };
}  // namespace

namespace Link {

  void makeCertificates(int64_t now) {
    static RAND_METHOD method = { nullptr, randomBytes, nullptr, nullptr, randomBytes, randomReady };
    need(RAND_set_rand_method(&method) == 1, "the random numbers");
    constexpr int64_t year = 365LL * 86400LL;
    const char* const name = "broker.test";
    const int64_t from = now - year, to = now + year;
    authority = issue("the authority", nullptr, "P-256", from, to, true);
    static const Issued stranger = issue("the authority", nullptr, "P-256", from, to, true);
    static const Issued plainLeaf = issue("someone.test", &authority, "P-256", from, to, false);
    for(size_t i = 0U; i < identities; i++) {
      const Issued* by = &authority;
      const char* leafName = name;
      const char* curve = "P-256";
      int64_t begins = from, ends = to;
      X509* between = nullptr;
      switch(static_cast<Identity>(i)) {
        case Identity::BrokerP384: curve = "P-384"; break;
        case Identity::OtherCa: by = &stranger; break;
        case Identity::OtherName: leafName = "someone.test"; break;
        case Identity::Expired: ends = now - 86400; break;
        case Identity::Early: begins = now + 30 * 86400; break;
        case Identity::SelfSigned: by = nullptr; break;
        case Identity::IssuedByLeaf:
          by = &plainLeaf;
          between = plainLeaf.certificate;
          break;
        default: break;
      }
      leaves[i] = issue(leafName, by, curve, begins, ends, false);
      SSL_CTX* const c = SSL_CTX_new(TLS_server_method());
      SSL_CTX_set_security_level(c, 0);
      SSL_CTX_set_session_cache_mode(c, SSL_SESS_CACHE_OFF);
      need((SSL_CTX_use_certificate(c, leaves[i].certificate) == 1) && (SSL_CTX_use_PrivateKey(c, leaves[i].key) == 1), "a server's key");
      if(between != nullptr) { SSL_CTX_add1_chain_cert(c, between); }
      contexts[i] = c;
    }
    BIO* const text = BIO_new(BIO_s_mem());
    PEM_write_bio_X509(text, authority.certificate);
    char* data = nullptr;
    const long length = BIO_get_mem_data(text, &data);
    anchorText.assign(data, static_cast<size_t>(length));
    BIO_free(text);
  }

  const std::string& trustAnchor() { return anchorText; }
  void seedPeer(uint32_t seed) { randomState = (static_cast<uint64_t>(seed) << 16U) | 1U; }
  std::unique_ptr<Peer> makePeer(const PeerSetup& setup) { return std::make_unique<TlsPeer>(setup); }

}  // namespace Link
