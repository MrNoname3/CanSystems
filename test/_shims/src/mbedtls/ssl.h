#pragma once
#include <stdint.h>

// The few mbedTLS names DateCheckingTlsClient uses. A connection only remembers its verify hook.

#define MBEDTLS_X509_BADCERT_EXPIRED 0x01
#define MBEDTLS_X509_BADCERT_FUTURE 0x0200

struct mbedtls_x509_time {
  int year, mon, day;
  int hour, min, sec;
};

struct mbedtls_x509_crt {
  mbedtls_x509_time valid_from;
  mbedtls_x509_time valid_to;
  mbedtls_x509_crt* next;
};

struct mbedtls_ssl_context {
  int (*verify)(void*, mbedtls_x509_crt*, int, uint32_t*);
  void* verifyArgument;
};

inline void mbedtls_ssl_set_verify(mbedtls_ssl_context* ssl, int (*verify)(void*, mbedtls_x509_crt*, int, uint32_t*), void* argument) {
  ssl->verify = verify;
  ssl->verifyArgument = argument;
}
