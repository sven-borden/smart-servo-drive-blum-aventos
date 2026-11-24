#pragma once
#include <Arduino.h>
// Signatures copied from arduino-esp32 3.3.13 libraries/BLE/src.
class BLEAddress {
  std::string a;
public:
  BLEAddress(const std::string &s = "") : a(s) {}
  String toString() const { return String(a.c_str()); }
};
class BLEAdvertisedDevice {
public:
  std::string addr; uint8_t addrType = 0, advType = 0; int rssi = 0; std::vector<uint8_t> payload; bool nullPayload = false;
  BLEAddress getAddress() { return BLEAddress(addr); }
  int getRSSI() { return rssi; }
  uint8_t *getPayload() { return nullPayload ? nullptr : payload.data(); }
  size_t getPayloadLength() { return payload.size(); }
  uint8_t getAddressType() { return addrType; }
  uint8_t getAdvType() { return advType; }
};
class BLEAdvertisedDeviceCallbacks {
public:
  virtual ~BLEAdvertisedDeviceCallbacks() {}
  virtual void onResult(BLEAdvertisedDevice advertisedDevice) = 0;
};
