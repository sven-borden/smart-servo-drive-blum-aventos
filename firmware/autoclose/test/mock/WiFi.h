#pragma once
#include "Arduino.h"
#define WIFI_OFF 0
#define WIFI_STA 1
#define WIFI_AP 2
#define WIFI_AP_STA 3
#define WL_CONNECTED 3
#define WL_DISCONNECTED 6
enum wifi_power_t { WIFI_POWER_15dBm = 60 };
struct IPAddress {
  const char* text;
  String toString() const { return text; }
};
namespace sim {
extern bool routerUp;       // the home network is in reach
extern int routerChannel;
extern bool apUp;
inline bool wifiDriver = false, countrySet = false;   // the driver runs from the first mode() on
inline int apChannel = 0, joins = 0;
}
class WiFiClass {
 public:
  void persistent(bool) {}
  void setHostname(const char*) {}
  void setAutoReconnect(bool) {}
  void mode(int m) {
    if (m != WIFI_OFF) sim::wifiDriver = true;
    if (!(m & WIFI_AP)) sim::apUp = false;
  }
  // One attempt: a network that comes back later is not joined by itself.
  void begin(const char* ssid, const char*) { sim::joins++; joined_ = ssid[0] != 0 && sim::routerUp; }
  void disconnect() { joined_ = false; }
  int status() {
    if (!sim::routerUp) joined_ = false;
    return joined_ ? WL_CONNECTED : WL_DISCONNECTED;
  }
  bool softAP(const char*, const char*, int channel, int, int) {
    if (channel > 11 && !sim::countrySet) return false;   // the driver's default country ends at 11
    sim::apChannel = channel;
    return sim::apUp = true;
  }
  bool softAPdisconnect(bool) { sim::apUp = false; return true; }
  void setTxPower(wifi_power_t) {}
  int channel() { return joined_ ? sim::routerChannel : sim::apChannel; }
  int RSSI() { return -58; }
  IPAddress localIP() { return {"192.168.1.50"}; }
  IPAddress softAPIP() { return {"192.168.4.1"}; }

 private:
  bool joined_ = false;
};
extern WiFiClass WiFi;
