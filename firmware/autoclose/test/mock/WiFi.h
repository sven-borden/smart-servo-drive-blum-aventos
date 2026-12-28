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
}
class WiFiClass {
 public:
  void persistent(bool) {}
  void setHostname(const char*) {}
  void setAutoReconnect(bool) {}
  void mode(int m) { if (!(m & WIFI_AP)) sim::apUp = false; }
  void begin(const char* ssid, const char*) { joined_ = ssid[0] != 0; }
  void disconnect() { joined_ = false; }
  int status() { return joined_ && sim::routerUp ? WL_CONNECTED : WL_DISCONNECTED; }
  bool softAP(const char*, const char*, int, int, int) { return sim::apUp = true; }
  bool softAPdisconnect(bool) { sim::apUp = false; return true; }
  void setTxPower(wifi_power_t) {}
  int channel() { return sim::routerChannel; }
  int RSSI() { return -58; }
  IPAddress localIP() { return {"192.168.1.50"}; }
  IPAddress softAPIP() { return {"192.168.4.1"}; }

 private:
  bool joined_ = false;
};
extern WiFiClass WiFi;
