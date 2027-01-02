#pragma once
#include "WiFiClient.h"

struct WifiShim {
  int hostByName(const char* name, IPAddress& address);
};
extern WifiShim WiFi;
