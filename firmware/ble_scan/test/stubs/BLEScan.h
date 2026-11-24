#pragma once
// Stand-in for BLEScan (signatures as in esp32 core 3.3.13); records what the sketch configured.
#include "BLEAdvertisedDevice.h"
class BLEScanResults {};
class BLEScan {
public:
  BLEAdvertisedDeviceCallbacks *cb = nullptr; bool dup = false, parse = true, active = true, scanning = false; int starts = 0; uint16_t itvl = 0, win = 0;
  void setActiveScan(bool a) { active = a; }
  void setAdvertisedDeviceCallbacks(BLEAdvertisedDeviceCallbacks *p, bool wantDuplicates = false, bool shouldParse = true) { cb = p; dup = wantDuplicates; parse = shouldParse; }
  void setInterval(uint16_t ms) { itvl = ms; }
  void setWindow(uint16_t ms) { win = ms; }
  bool start(uint32_t, void (*)(BLEScanResults), bool = false) { scanning = true; starts++; return true; }
  BLEScanResults *start(uint32_t, bool = false) { return nullptr; }
  bool stop() { scanning = false; return true; }
  bool isScanning() { return scanning; }
};
