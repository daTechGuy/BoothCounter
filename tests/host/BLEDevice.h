#pragma once
#include "Arduino.h"
typedef uint8_t esp_bd_addr_t[6];
struct BLEAddress { esp_bd_addr_t a; esp_bd_addr_t *getNative() { return &a; } };
struct BLEUUID { uint16_t u; BLEUUID(uint16_t v) : u(v) {} bool equals(const BLEUUID &o) const { return u == o.u; } };
struct BLEAdvertisedDevice {
  uint64_t addr = 0;
  int rssi = -50;
  std::string mfr;
  BLEAddress getAddress() {
    BLEAddress r;
    for (int i = 0; i < 6; i++) r.a[i] = addr >> (8 * (5 - i));
    return r;
  }
  int getRSSI() { return rssi; }
  bool haveAppearance() { return false; }
  uint16_t getAppearance() { return 0; }
  bool haveManufacturerData() { return !mfr.empty(); }
  std::string getManufacturerData() { return mfr; }
  bool haveServiceUUID() { return false; }
  int getServiceUUIDCount() { return 0; }
  BLEUUID getServiceUUID(int) { return BLEUUID(0); }
};
struct BLEAdvertisedDeviceCallbacks { virtual void onResult(BLEAdvertisedDevice) = 0; };
struct BLEScanResults {};
struct BLEScan {
  BLEAdvertisedDeviceCallbacks *cb = nullptr;
  void setAdvertisedDeviceCallbacks(BLEAdvertisedDeviceCallbacks *c, bool) { cb = c; }
  void setActiveScan(bool) {}
  void setInterval(int) {}
  void setWindow(int) {}
  void clearResults() {}
  bool start(uint32_t, void (*)(BLEScanResults), bool) { return true; }
  void stop() {}
};
struct BLEDevice {
  static void init(const char *) {}
  static BLEScan *getScan() { static BLEScan s; return &s; }
};
