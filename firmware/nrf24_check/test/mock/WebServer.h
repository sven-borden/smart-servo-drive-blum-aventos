#pragma once
#include "Arduino.h"
#include "LittleFS.h"
#define CONTENT_LENGTH_UNKNOWN ((size_t)-1)
enum HTTPMethod { HTTP_GET, HTTP_POST };
class WebServer {
 public:
  explicit WebServer(int) {}
  void on(const char* path, HTTPMethod, std::function<void()> f) { routes_[path] = f; }
  void begin() {}
  void stop() {}
  void handleClient() {}
  void send(int code, const char*, const String& body) { code_ = code; body_ = body.c_str(); }
  void send(int code, const char* type, const char* body) { send(code, type, String(body)); }
  void sendHeader(const String&, const String&) {}
  size_t streamFile(File& f, const char*) {
    code_ = 200;
    body_.clear();
    uint8_t b[256];
    int n;
    while ((n = f.read(b, sizeof b)) > 0) body_.append((const char*)b, n);
    return body_.size();
  }
  void setContentLength(size_t) {}
  void sendContent(const String& s) { body_ += s.c_str(); }
  String arg(const char* n) { return args_.count(n) ? String(args_[n]) : String(); }
  bool hasArg(const char* n) { return args_.count(n) > 0; }
  // For the simulation: one request, answered synchronously.
  std::string request(const std::string& path, const std::map<std::string, std::string>& args = {}) {
    args_ = args;
    code_ = 404;
    body_.clear();
    if (routes_.count(path)) routes_[path]();
    return body_;
  }
  int code() const { return code_; }

 private:
  std::map<std::string, std::function<void()>> routes_;
  std::map<std::string, std::string> args_;
  std::string body_;
  int code_ = 0;
};
