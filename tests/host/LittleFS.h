#pragma once
#include "Arduino.h"
#define FILE_READ "rb"
#define FILE_WRITE "wb"
#define FILE_APPEND "ab"
extern std::string flashDir; // stands in for the board's flash

class File {
  FILE *f = nullptr;

 public:
  File() {}
  explicit File(FILE *p) : f(p) {}
  explicit operator bool() const { return f != nullptr; }
  size_t size() { fflush(f); struct stat st; fstat(fileno(f), &st); return st.st_size; }
  int available() { return (int)(size() - ftell(f)); }
  bool seek(size_t p) { return fseek(f, p, SEEK_SET) == 0; }
  int read() { return fgetc(f); }
  size_t read(uint8_t *b, size_t n) { return fread(b, 1, n, f); }
  size_t write(const uint8_t *b, size_t n) { return fwrite(b, 1, n, f); }
  void print(const String &s) { fwrite(s.s.data(), 1, s.s.size(), f); }
  String readStringUntil(char end) {
    String r;
    int c;
    while ((c = fgetc(f)) != EOF && c != end) r += (char)c;
    return r;
  }
  void close() { if (f) fclose(f); f = nullptr; }
};

struct FakeFS {
  bool begin(bool) { return true; }
  File open(const char *p, const char *mode, bool = false) { return File(fopen((flashDir + p).c_str(), mode)); }
  bool remove(const char *p) { return ::remove((flashDir + p).c_str()) == 0; }
  size_t usedBytes() { return 0; }
  size_t totalBytes() { return 900 * 1024; }
};
extern FakeFS LittleFS;

// the firmware checks files as /littlefs/<name>; look in the stand-in folder instead
inline int fakeStat(const char *p, struct stat *st) { return ::stat((flashDir + (p + strlen("/littlefs"))).c_str(), st); }
#define stat(p, st) fakeStat(p, st)
