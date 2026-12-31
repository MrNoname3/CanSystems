#include "networkHandler.hpp"
#include "common.hpp"                                               /// Common definitions and functions.
#include "configHandler.hpp"
#include "bootProgress.hpp"                                        /// Records how far startup got.
#ifdef ESP32
#include <esp_mac.h>                                               /// The chip's own addresses.
#endif

namespace {
  // clang-format off
  constexpr const char PROGMEM logConnecting[] = "[NETWORK] Connecting to router...\r\n";
  constexpr const char PROGMEM logEthInit[]    = "[NETWORK] Initialising ethernet modul: %s\r\n";
  constexpr const char PROGMEM logIp[]         = "  IP: %s\r\n";
  constexpr const char PROGMEM logGw[]         = "  GW: %s\r\n";
  constexpr const char PROGMEM logSnm[]        = "  SNM: %s\r\n";
  // clang-format on
} // namespace

#ifdef ESP32
volatile bool NetworkHandler::ethConnected = false;
#endif

// cppcheck-suppress uninitMemberVar ; it takes the member function getMacAddress() for a variable
NetworkHandler::NetworkHandler(Interface interface, uint8_t ethernetShieldCsPin) {
  setNetworkInterface(interface, ethernetShieldCsPin);
}

void NetworkHandler::setNetworkInterface(Interface interface, uint8_t ethernetShieldCsPin) {
  if(interface == Interface::UNKNOWN) { return; }
#ifdef ESP8266
  if((interface == Interface::ENC28J60) && (ethernetShieldCsPin != invalidPin)) {
    ethernetEnc28j60.emplace(ethernetShieldCsPin);
  }
#endif
  networkInterface = interface;
}

void NetworkHandler::buildHostname() {
  const char* envName = Build::getPioEnv();
  static constexpr uint8_t prefixLen = sizeof(hostnamePrefix) - 1U;
  if(strncmp(envName, hostnamePrefix, prefixLen) == 0) {
    envName += prefixLen;
  }
  snprintf(hostnameBuffer, sizeof(hostnameBuffer), "%s_%02x%02x%02x", envName, mac[3], mac[4], mac[5]);
}

NetworkHandler::NetworkErrorType NetworkHandler::connect(void (*resetWdt)()) {
  ErrorState<NetworkError, NetworkErrorType> networkErrState;
  BootProgress::set(BootStage::NetworkStart);
  Logger::get()->printf_P(PSTR("[NETWORK] Network interface: "));
  NetworkErrorType interfaceResult = 0U;
  switch(networkInterface) {
    case Interface::WIFI: interfaceResult = connectWifi(resetWdt); break;
#ifdef ESP8266
    case Interface::ENC28J60: interfaceResult = connectEnc28j60(resetWdt); break;
#elif defined ESP32
    case Interface::LAN8720: interfaceResult = connectLan8720(resetWdt); break;
#endif
    default: {
      Logger::get()->printf_P(PSTR("[INVALID]\r\n"));
      networkErrState.setError(NetworkError::INVALID_INTERFACE);
      return networkErrState.getRawErrorState();
    }
  }
  if(interfaceResult != 0U) { return interfaceResult; }
  Logger::get()->printf_P(PSTR("  MAC: %02x:%02x:%02x:%02x:%02x:%02x\r\n"), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  const bool macValid = (memcmp(mac, "\0\0\0\0\0\0", sizeof(mac)) != 0);
  if(!macValid) {
    Logger::get()->printf_P(PSTR("[NETWORK] MAC address invalid!\r\n"));
    networkErrState.setError(NetworkError::MAC_ADDRESS_INVALID);
    return networkErrState.getRawErrorState();
  }

  interfaceStatus = WL_CONNECTED;
  return networkErrState.getRawErrorState();
}

NetworkHandler::NetworkErrorType NetworkHandler::connectWifi(void (*resetWdt)()) {
  ErrorState<NetworkError, NetworkErrorType> networkErrState;
  Logger::get()->printf_P(PSTR("[Wi-Fi]\r\n"));
  WiFi.disconnect(true);                           // Wipe cached BSSID/FT state from SDK flash before each connect attempt.
#ifdef ESP8266
  WiFi.macAddress(mac);
#elif defined ESP32
  (void)esp_read_mac(mac, ESP_MAC_WIFI_STA);        // From the chip: the interface has it only some time after its start.
#endif
  buildHostname();
  WiFi.persistent(false);                           // Credentials stay in LittleFS only. Before mode(), where the ESP32 reads it.
  const bool wifiInit = WiFi.mode(WIFI_STA);
  Logger::get()->printf_P(PSTR("[NETWORK] Initialising Wi-Fi: %s\r\n"), Str::getStateStr(wifiInit));
  if(!wifiInit) {
    networkErrState.setError(NetworkError::WIFI_INIT_FAILED);
    return networkErrState.getRawErrorState();
  }
  WiFi.setAutoReconnect(true);
  char ssid[ConfigHandler::getMaxWifiSsidSize()] = { '\0' };
  char password[ConfigHandler::getMaxWifiPasswordSize()] = { '\0' };
  const uint8_t wifiConfigResult = ConfigHandler::getWifiConfig(ssid, password);
  const bool wifiConfigOk = (wifiConfigResult == 0U);
  Logger::get()->printf_P(PSTR("[NETWORK] Wifi config: %s\r\n"), Str::getStateStr(wifiConfigOk));
  if(!wifiConfigOk) {
    Logger::get()->printf_P(Str::getErrCodeFmt(), wifiConfigResult);
    networkErrState.setError(NetworkError::WIFI_CONFIG_ERROR);
    return networkErrState.getRawErrorState();
  }
  Logger::get()->printf_P(PSTR("  SSID: %s\r\n"), ssid);
#ifdef ESP8266
  WiFi.hostname(hostnameBuffer);
#elif defined ESP32
  WiFi.setHostname(hostnameBuffer);
  WiFi.setMinSecurity(WIFI_AUTH_WPA2_PSK);          // Neither WEP nor WPA (version 1).
#endif
  WiFi.begin(ssid, password);
  Logger::get()->printf_P(logConnecting);
  BootProgress::set(BootStage::AddressWait);
  const uint32_t wifiConnectStartMs = millis();
  while(WiFi.status() != WL_CONNECTED) {
    if(Time::hasElapsed(millis(), wifiConnectStartMs, connectTimeoutMs)) {
      networkErrState.setError(NetworkError::WIFI_CONNECT_TIMEOUT);
      return networkErrState.getRawErrorState();
    }
    if(resetWdt != nullptr) { resetWdt(); }
    yield();
  }
  Logger::get()->printf_P(logIp, WiFi.localIP().toString().c_str());
  Logger::get()->printf_P(logGw, WiFi.gatewayIP().toString().c_str());
  Logger::get()->printf_P(logSnm, WiFi.subnetMask().toString().c_str());
#ifdef ESP8266
  logWifiSecurity();
#endif
  return networkErrState.getRawErrorState();
}

#ifdef ESP8266
NetworkHandler::NetworkErrorType NetworkHandler::connectEnc28j60(void (*resetWdt)()) {
  ErrorState<NetworkError, NetworkErrorType> networkErrState;
  Logger::get()->printf_P(PSTR("[ENC28J60]\r\n"));
  WiFi.macAddress(mac);
  buildHostname();
  if(!ethernetEnc28j60.has_value()) {
    networkErrState.setError(NetworkError::ENC28J60_NO_DRIVER);
    return networkErrState.getRawErrorState();
  }
  WiFi.mode(WIFI_OFF);
  ethernetEnc28j60.value().setDefault();         // default route set through this interface
  const bool ethInit = ethernetEnc28j60.value().begin(mac);
  Logger::get()->printf_P(logEthInit, Str::getStateStr(ethInit));
  if(!ethInit) {
    networkErrState.setError(NetworkError::ENC28J60_INIT_FAILED);
    return networkErrState.getRawErrorState();
  }
  // Set hostname directly on all lwIP netifs without calling dhcp_renew():
  // begin() creates the ENC28J60 netif but leaves hostname null; calling
  // hostname() here would trigger dhcp_renew() on the freshly-started DHCP
  // state machine (INIT state) and corrupt it, causing a WDT reset.
  for(netif* intf = netif_list; intf != nullptr; intf = intf->next) {
    intf->hostname = hostnameBuffer;
  }
  Logger::get()->printf_P(logConnecting);
  BootProgress::set(BootStage::AddressWait);
  const uint32_t enc28ConnectStartMs = millis();
  while(!ethernetEnc28j60.value().connected()) {
    if(Time::hasElapsed(millis(), enc28ConnectStartMs, connectTimeoutMs)) {
      networkErrState.setError(NetworkError::ENC28J60_CONNECT_TIMEOUT);
      return networkErrState.getRawErrorState();
    }
    if(resetWdt != nullptr) { resetWdt(); }
    yield();
  }
  Logger::get()->printf_P(logIp, ethernetEnc28j60.value().localIP().toString().c_str());
  Logger::get()->printf_P(logGw, ethernetEnc28j60.value().gatewayIP().toString().c_str());
  Logger::get()->printf_P(logSnm, ethernetEnc28j60.value().subnetMask().toString().c_str());
  return networkErrState.getRawErrorState();
}
#endif

#ifdef ESP32
NetworkHandler::NetworkErrorType NetworkHandler::connectLan8720(void (*resetWdt)()) {
  ErrorState<NetworkError, NetworkErrorType> networkErrState;
  Logger::get()->printf_P(PSTR("[LAN8720]\r\n"));
  WiFi.mode(WIFI_OFF);
  WiFi.onEvent(NetworkHandler::WiFiEvent);
  const bool ethInit = ETH.begin(ethPhyType, ethPhyAddress, ethPhyMdcPin, ethPhyMdioPin, ethPhyPower, ethClockMode);
  Logger::get()->printf_P(logEthInit, Str::getStateStr(ethInit));
  if(!ethInit) {
    networkErrState.setError(NetworkError::LAN8720_INIT_FAILED);
    return networkErrState.getRawErrorState();
  }
  ETH.macAddress(mac);
  buildHostname();
  ETH.setHostname(hostnameBuffer);  // before while loop: set before DHCP REQUEST is sent
  Logger::get()->printf_P(logConnecting);
  BootProgress::set(BootStage::AddressWait);
  const uint32_t lan8720ConnectStartMs = millis();
  while(!ethConnected) {
    if(Time::hasElapsed(millis(), lan8720ConnectStartMs, connectTimeoutMs)) {
      networkErrState.setError(NetworkError::LAN8720_CONNECT_TIMEOUT);
      return networkErrState.getRawErrorState();
    }
    if(resetWdt != nullptr) { resetWdt(); }
    yield();
  }
  Logger::get()->printf_P(logIp, ETH.localIP().toString().c_str());
  Logger::get()->printf_P(logGw, ETH.gatewayIP().toString().c_str());
  Logger::get()->printf_P(logSnm, ETH.subnetMask().toString().c_str());
  return networkErrState.getRawErrorState();
}
#endif

bool NetworkHandler::isNetworkAvailable() {
  yield();                                             // Keeps the network stack alive and processes pending events.
  wl_status_t actualInterfaceStatus = WL_DISCONNECTED;
  switch(networkInterface) {
    case Interface::WIFI: {
      actualInterfaceStatus = WiFi.status();
    } break;
#ifdef ESP8266
    case Interface::ENC28J60: {
      if(!ethernetEnc28j60.has_value()) { return false; }
      actualInterfaceStatus = ethernetEnc28j60.value().status();
    } break;
#elif defined ESP32
    case Interface::LAN8720: {
      actualInterfaceStatus = ethConnected ? WL_CONNECTED : WL_DISCONNECTED;
    } break;
#endif
    default: {
      return false;
    }
  }
  if(interfaceStatus != actualInterfaceStatus) {
    Logger::get()->printf_P(PSTR("[NETWORK] Status changed: %s -> %s\r\n"), getIntStatusStr(interfaceStatus), getIntStatusStr(actualInterfaceStatus));
    interfaceStatus = actualInterfaceStatus;
  }
#ifdef ESP8266
  if(networkInterface == Interface::WIFI) { logWifiSecurity(); }
#endif
  return (interfaceStatus == WL_CONNECTED);
}

#ifdef ESP8266
void NetworkHandler::logWifiSecurity() {
  const Esp8266Wpa::Status wpa = Esp8266Wpa::status();
  // The keys come from this AKM, and the access point has proved that it has the same ones.
  const uint8_t security = wpa.completed ? static_cast<uint8_t>(wpa.akm | (wpa.pmf ? 0x80U : 0U)) : 0U;
  if(security == loggedSecurity) { return; }
  loggedSecurity = security;
  if(security == 0U) { return; }
  const char* name = PSTR("unknown");
  switch(wpa.akm) {
    case Esp8266Wpa::Ie::akmPsk: name = PSTR("WPA2-PSK"); break;
    case Esp8266Wpa::Ie::akmPskSha256: name = PSTR("WPA2-PSK-SHA256"); break;
    case Esp8266Wpa::Ie::akmSae: name = PSTR("WPA3-SAE"); break;
    default: break;
  }
  Logger::get()->printf_P(PSTR("[NETWORK] Wi-Fi security: %s, PMF: %s\r\n"), name, wpa.pmf ? PSTR("on") : PSTR("off"));
}
#endif

bool NetworkHandler::getMacAddress(uint8_t (&macAddress)[macAddressSize]) {
  memcpy(macAddress, mac, sizeof(mac));
  return memcmp(macAddress, "\0\0\0\0\0\0", sizeof(macAddress)) != 0;
}

const char* NetworkHandler::getIntStatusStr(wl_status_t status) {
  switch(status) {
    case WL_NO_SHIELD: {
      return wlNoShieldStr;
    }
    case WL_IDLE_STATUS: {
      return wlIdleStatusStr;
    }
    case WL_NO_SSID_AVAIL: {
      return wlNoSsidAvailableStr;
    }
    case WL_SCAN_COMPLETED: {
      return wlScanCompletedStr;
    }
    case WL_CONNECTED: {
      return wlConnectedStr;
    }
    case WL_CONNECT_FAILED: {
      return wlConnectFailedStr;
    }
    case WL_CONNECTION_LOST: {
      return wlConnectionLostStr;
    }
#ifdef ESP8266
    case WL_WRONG_PASSWORD: {
      return wlWrongPasswordStr;
    }
#endif
    case WL_DISCONNECTED: {
      return wlDisconnectedStr;
    }
    default: {
      return wlUnknownStatusStr;
    }
  }
}

#ifdef ESP32
void NetworkHandler::WiFiEvent(WiFiEvent_t event) {
  switch(event) {
    case ARDUINO_EVENT_ETH_START: {
    } break;
    case ARDUINO_EVENT_ETH_CONNECTED: {
    } break;
    case ARDUINO_EVENT_ETH_GOT_IP: {
      ethConnected = true;
    } break;
    case ARDUINO_EVENT_ETH_DISCONNECTED: {
      ethConnected = false;
    } break;
    case ARDUINO_EVENT_ETH_STOP: {
      ethConnected = false;
    } break;
    default: {
    } break;
  }
}
#endif
