#pragma once
#include <mbedtls/ssl.h>                                            /// mbedTLS connection, certificate and verify flags.
#include <stdint.h>                                                 /// Standard fixed-width integer types.
#include <time.h>                                                   /// time(), gmtime_r().

/// @brief TLS client that also refuses a certificate outside its validity period.
/// @details The prebuilt mbedTLS of the ESP32 core is compiled without a calendar
/// (MBEDTLS_HAVE_TIME_DATE), so its own verification passes an expired certificate. The dates are
/// checked here from its verify hook, before the handshake ends and anything is sent.
/// The system clock must be set before connect(): at its reset value no certificate is valid yet.
/// @tparam Base The NetworkClientSecure of the ESP32 core; a parameter so that a host test can stand in.
template<typename Base>
class DateCheckingTlsClient final : public Base {
public:
  /// @brief Connects and completes the handshake.
  /// @param host Server name, also checked against the certificate.
  /// @param port Server port.
  /// @return 1 when the connection is up; otherwise, 0.
  int connect(const char* host, uint16_t port) override {
    // The hook can only be placed between the setup and the handshake, which a plain start separates.
    Base::setPlainStart();
    const int32_t opened = Base::connect(host, port);
    Base::_stillinPlainStart = false;
    if(opened == 0) { return 0; }
    mbedtls_ssl_set_verify(&Base::sslclient->ssl_ctx, &checkDates, &Base::sslclient->ca_cert);
    const int32_t result = ssl_starttls_handshake(Base::sslclient.get());
    Base::sslclient->last_error = result;
    if(result < 0) {
      Base::stop();
      return 0;
    }
    return 1;
  }

private:
  /// @brief mbedTLS verify hook, called for each certificate of the chain.
  /// @param anchors The trust store, as a list. Its members are trusted as they are, whatever their dates.
  // cppcheck-suppress constParameterCallback ; mbedTLS's type of callback
  static int checkDates(void* anchors, mbedtls_x509_crt* certificate, int /*depth*/, uint32_t* flags) {
    for(const mbedtls_x509_crt* anchor = static_cast<const mbedtls_x509_crt*>(anchors); anchor != nullptr; anchor = anchor->next) {
      if(anchor == certificate) { return 0; }
    }
    const time_t now = time(nullptr);
    struct tm utc{};
    (void)gmtime_r(&now, &utc);
    const int64_t today = sortable(utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec);
    if(today < sortable(certificate->valid_from)) { *flags |= MBEDTLS_X509_BADCERT_FUTURE; }
    if(today > sortable(certificate->valid_to)) { *flags |= MBEDTLS_X509_BADCERT_EXPIRED; }
    return 0;
  }

  /// @brief A date as the number YYYYMMDDhhmmss, which orders as the dates do.
  static int64_t sortable(int64_t year, int64_t month, int64_t day, int64_t hour, int64_t minute, int64_t second) {
    const int64_t date = (year * 10000) + (month * 100) + day;
    return (date * 1000000) + (hour * 10000) + (minute * 100) + second;
  }

  static int64_t sortable(const mbedtls_x509_time& t) { return sortable(t.year, t.mon, t.day, t.hour, t.min, t.sec); }
};
