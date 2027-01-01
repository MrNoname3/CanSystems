#pragma once
// The core's TLS client as it is, with its own certificate list read from the shim's File.
#include <string>
#include <LittleFS.h>
#include "ESP8266WiFi.h"
#include "WiFiClientSecureBearSSL.h"

using WiFiClientSecure = BearSSL::WiFiClientSecure;

class X509List final : public BearSSL::X509List {
public:
  X509List(File& file, size_t size) :
    BearSSL::X509List(textOf(file, size).c_str()) {}

private:
  static std::string textOf(File& file, size_t size) {
    std::string text(size, '\0');
    (void)file.read(reinterpret_cast<uint8_t*>(text.data()), size);
    return text;
  }
};
