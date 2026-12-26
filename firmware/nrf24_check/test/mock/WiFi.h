#pragma once
#include "Arduino.h"
#define WIFI_OFF 0
#define WIFI_AP 2
enum wifi_power_t { WIFI_POWER_8_5dBm = 34 };
struct IPAddress {
  String toString() const { return "192.168.4.1"; }
};
namespace sim {
extern int wifiStarts, wifiStops;
extern bool wifiUp;
}
class WiFiClass {
 public:
  void mode(int m) { if (m == WIFI_OFF) sim::wifiUp = false; }
  bool softAP(const char*, const char*, int ch, int, int) {
    channel_ = ch;
    sim::wifiUp = true;
    sim::wifiStarts++;
    return true;
  }
  bool softAPdisconnect(bool) { sim::wifiStops++; sim::wifiUp = false; return true; }
  void setTxPower(wifi_power_t) {}
  int channel() { return channel_; }
  IPAddress softAPIP() { return IPAddress(); }
  int softAPgetStationNum() { return sim::wifiUp ? 1 : 0; }

 private:
  int channel_ = 0;
};
extern WiFiClass WiFi;
