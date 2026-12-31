#pragma once
// Native-test shim for the ESP8266 core's Wi-Fi station; see networkModel.h.
#include "networkModel.h"

class ESP8266WiFiClass final : public NetworkModel::Station {
public:
  static void hostname(const char* name) { NetworkModel::calls.emplace_back(std::string("hostname ") + name); }
};

inline ESP8266WiFiClass WiFi;
