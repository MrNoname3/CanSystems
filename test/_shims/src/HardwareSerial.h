#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string>
#include "Print.h"

class HardwareSerial : public Print {
public:
  size_t write(uint8_t /*byte*/) override { return 0U; }
  template<typename... Args>
  int printf_P(const char* fmt, Args... args) {
    if(printed == nullptr) { return 0; }
    char line[1024] = { '\0' };
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-security"
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
    const int length = snprintf(line, sizeof(line), fmt, args...);
#pragma GCC diagnostic pop
    *printed += line;
    return length;
  }
  // Generic no-op print/println accepting any Arduino overload (string, value, value+base).
  template<typename... Args>
  size_t print(Args... /*args*/) { return 0U; }
  template<typename... Args>
  size_t println(Args... /*args*/) { return 0U; }

  static inline std::string* printed = nullptr;      // Collects what printf_P() prints, when a test sets it.
};

inline HardwareSerial Serial;
