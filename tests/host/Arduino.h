// Just enough of the ESP32 Arduino API to run src/main.cpp on a PC (see test_counter.cpp).
#pragma once
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>
using std::max;
using std::min;

#define PROGMEM
#define OUTPUT 1
#define HIGH 1
#define LOW 0

extern uint32_t fakeMillis;
inline uint32_t millis() { return fakeMillis; }
inline void delay(uint32_t ms) { fakeMillis += ms; }
inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
inline void neopixelWrite(int, int, int, int) {}

typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) (void)(m)
#define portEXIT_CRITICAL(m) (void)(m)

class String {
 public:
  std::string s;
  String() {}
  String(const char *c) : s(c) {}
  String(const std::string &c) : s(c) {}
  template <class T, class = std::enable_if_t<std::is_integral<T>::value>>
  explicit String(T v) : s(std::to_string(v)) {}
  explicit String(float v, int digits = 2) {
    char b[40];
    snprintf(b, sizeof b, "%.*f", digits, v);
    s = b;
  }
  const char *c_str() const { return s.c_str(); }
  size_t length() const { return s.size(); }
  char operator[](size_t i) const { return s[i]; }
  int indexOf(char c) const { auto p = s.find(c); return p == std::string::npos ? -1 : (int)p; }
  String substring(size_t a) const { return s.substr(a); }
  String substring(size_t a, size_t b) const { return s.substr(a, b - a); }
  long toInt() const { return atol(s.c_str()); }
  void trim() {
    while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
    while (!s.empty() && isspace((unsigned char)s.front())) s.erase(0, 1);
  }
  String &operator+=(const String &o) { s += o.s; return *this; }
  String &operator+=(char c) { s += c; return *this; }
  bool operator==(const String &o) const { return s == o.s; }
  bool operator!=(const String &o) const { return s != o.s; }
};
inline String operator+(const String &a, const String &b) { return a.s + b.s; }

struct FakeSerial {
  void begin(int) {}
  std::string input;
  int available() { return (int)input.size(); }
  int read() { int c = input[0]; input.erase(0, 1); return c; }
  void write(int) {}
  void println(const char *) {}
  void printf(const char *, ...) {}
};
extern FakeSerial Serial;

struct FakeEsp { uint32_t getFreeHeap() { return 100000; } };
extern FakeEsp ESP;
