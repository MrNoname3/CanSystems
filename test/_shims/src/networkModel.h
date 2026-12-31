#pragma once
// Native-test stand-in for the network interfaces of the two cores: what each is told to do goes
// into one list, in order, and the test says what comes of it. ESP8266WiFi.h, ENC28J60lwIP.h,
// WiFi.h and ETH.h are what the real network handler reaches it through.
#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

// The values are the cores' own; they share the names.
enum wl_status_t : uint8_t {
  WL_IDLE_STATUS = 0U,
  WL_NO_SSID_AVAIL = 1U,
  WL_SCAN_COMPLETED = 2U,
  WL_CONNECTED = 3U,
  WL_CONNECT_FAILED = 4U,
  WL_CONNECTION_LOST = 5U,
#ifdef ESP8266
  WL_WRONG_PASSWORD = 6U,
  WL_DISCONNECTED = 7U,
#else
  WL_DISCONNECTED = 6U,
#endif
  WL_NO_SHIELD = 255U,
};

enum WiFiMode_t : uint8_t {
  WIFI_OFF = 0U,
  WIFI_STA = 1U,
};

namespace NetworkModel {
  inline std::vector<std::string> calls;                            // What the interfaces were told, in order.
  inline bool starts = true;                                        // Whether the interface can be started.
  inline wl_status_t status = WL_CONNECTED;                         // What it says of itself once it is.
  inline uint8_t mac[6] = { 0x02U, 0x11U, 0x22U, 0xAAU, 0xBBU, 0x0CU };

  inline void reset() {
    static constexpr uint8_t address[6] = { 0x02U, 0x11U, 0x22U, 0xAAU, 0xBBU, 0x0CU };
    calls.clear();
    starts = true;
    status = WL_CONNECTED;
    memcpy(mac, address, sizeof(mac));
  }

  class Address final {
  public:
    explicit Address(const char* text) :
      text(text) {}
    [[nodiscard]] std::string toString() const { return text; }

  private:
    const char* text;
  };

  /// @brief What every interface can be asked once it is up.
  class Interface {
  public:
    [[nodiscard]] static Address localIP() { return Address("192.0.2.7"); }
    [[nodiscard]] static Address gatewayIP() { return Address("192.0.2.1"); }
    [[nodiscard]] static Address subnetMask() { return Address("198.51.100.0"); }  // Any text the test can tell from the others.
    static uint8_t* macAddress(uint8_t* out) {
      memcpy(out, mac, sizeof(mac));
      return out;
    }
  };

  /// @brief The Wi-Fi station, with what the cores have in common.
  class Station : public Interface {
  public:
    static bool disconnect(bool off) {
      calls.emplace_back(off ? "disconnect, off" : "disconnect");
      return true;
    }
    static void persistent(bool on) { calls.emplace_back(on ? "persistent" : "not persistent"); }
    static bool mode(WiFiMode_t mode) {
      calls.emplace_back((mode == WIFI_STA) ? "station" : "Wi-Fi off");
      return starts;
    }
    static void setAutoReconnect(bool on) { calls.emplace_back(on ? "reconnects" : "does not reconnect"); }
    static void begin(const char* ssid, const char* password) { calls.emplace_back(std::string("join ") + ssid + " " + password); }
    [[nodiscard]] static wl_status_t status() { return NetworkModel::status; }
  };
}  // namespace NetworkModel
