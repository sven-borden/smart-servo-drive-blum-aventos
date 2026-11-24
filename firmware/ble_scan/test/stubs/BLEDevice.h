#pragma once
// Stand-in for BLEDevice (signatures as in esp32 core 3.3.13).
#include "BLEScan.h"
class BLEDevice {
public:
  static bool init(String deviceName = "") { (void)deviceName; return true; }
  static BLEScan *getScan() { static BLEScan s; return &s; }
};
