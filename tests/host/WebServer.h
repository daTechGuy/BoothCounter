#pragma once
#include "Arduino.h"
#define HTTP_POST 1
#define CONTENT_LENGTH_UNKNOWN 0
struct WebServer {
  std::map<std::string, std::function<void()>> routes;
  std::map<std::string, std::string> args;
  std::string body;
  WebServer(int) {}
  void on(const char *p, std::function<void()> f) { routes[p] = f; }
  void on(const char *p, int, std::function<void()> f) { routes[p] = f; }
  void onNotFound(std::function<void()>) {}
  void begin() {}
  void handleClient() {}
  bool hasArg(const char *k) { return args.count(k); }
  String arg(const char *k) { return args[k]; }
  void sendHeader(const char *, const String &, bool = false) {}
  void setContentLength(size_t) {}
  void send(int, const char *, const String &b) { body += b.s; }
  void send_P(int, const char *, const char *b) { body += b; }
  void sendContent(const String &b) { body += b.s; }
  std::string request(const char *p, std::map<std::string, std::string> a = {}) {
    args = a;
    body.clear();
    routes.at(p)();
    return body;
  }
};
