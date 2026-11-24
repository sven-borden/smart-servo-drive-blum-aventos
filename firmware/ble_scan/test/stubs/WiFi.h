#pragma once
#include <Arduino.h>
enum wifi_mode_t { WIFI_OFF, WIFI_AP };
struct IPAddress { String toString() const { return String("192.168.4.1"); } };
struct FakeWiFi {
  bool apOn = false; int channel = 0, maxConn = 0; std::string ssid, pass; bool failAP = false;
  bool mode(wifi_mode_t) { return true; }
  bool softAP(const char *s, const char *p, int ch, int, int mc) { if (failAP) return false; apOn = true; ssid = s; pass = p; channel = ch; maxConn = mc; return true; }
  bool softAPdisconnect(bool = false) { apOn = false; return true; }
  IPAddress softAPIP() { return IPAddress(); }
};
extern FakeWiFi WiFi;
