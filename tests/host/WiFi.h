#pragma once
#include "Arduino.h"
#define WIFI_AP 2
struct IPAddress { String toString() { return "192.168.4.1"; } };
struct FakeWiFi {
  void mode(int) {}
  std::string pass;
  bool softAP(const char *, const char *p) { pass = p; return true; }
  bool softAPdisconnect(bool) { return true; }
  IPAddress softAPIP() { return {}; }
};
extern FakeWiFi WiFi;
