#pragma once
#include "LittleFS.h"
struct Preferences {
  std::string path(const char *k) { return flashDir + "/pref_" + k; }
  void begin(const char *, bool) {}
  int getInt(const char *k, int d) {
    FILE *f = fopen(path(k).c_str(), "r");
    if (f) { if (fscanf(f, "%d", &d) != 1) abort(); fclose(f); }
    return d;
  }
  void putInt(const char *k, int v) { FILE *f = fopen(path(k).c_str(), "w"); fprintf(f, "%d", v); fclose(f); }
  String getString(const char *k, const char *d) {
    FILE *f = fopen(path(k).c_str(), "r");
    if (!f) return d;
    char b[100] = "";
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    return std::string(b, n);
  }
  size_t putString(const char *k, const String &v) {
    FILE *f = fopen(path(k).c_str(), "w");
    fputs(v.c_str(), f);
    fclose(f);
    return v.length();
  }
  uint32_t getUInt(const char *k, uint32_t d) { return getInt(k, d); }
  void putUInt(const char *k, uint32_t v) { putInt(k, v); }
  bool getBool(const char *k, bool d) { return getInt(k, d); }
  void putBool(const char *k, bool v) { putInt(k, v); }
};
