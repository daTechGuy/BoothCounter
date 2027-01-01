#pragma once
#include "Arduino.h"
#define WIFI_AP 2
struct IPAddress { String toString() { return "192.168.4.1"; } };
struct FakeWiFi {
  void mode(int) {}
  void softAP(const char *, const char *) {}
  IPAddress softAPIP() { return {}; }
};
extern FakeWiFi WiFi;
