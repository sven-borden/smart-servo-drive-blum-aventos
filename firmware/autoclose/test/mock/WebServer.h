#pragma once
#include "Arduino.h"
#include "LittleFS.h"
enum HTTPMethod { HTTP_GET, HTTP_POST };
class WebServer {
 public:
  explicit WebServer(int) {}
  void on(const char* path, HTTPMethod m, std::function<void()> f) { routes_[{m, path}] = f; }
  void collectHeaders(const char* names[], size_t n) { for (size_t i = 0; i < n; i++) kept_.push_back(names[i]); }
  void begin() {}
  void handleClient() {}
  void send(int code, const char*, const String& body) { code_ = code; body_ = body.c_str(); }
  size_t streamFile(File& f, const char*) {
    code_ = 200;
    body_.clear();
    uint8_t b[256];
    int n;
    while ((n = f.read(b, sizeof b)) > 0) body_.append((const char*)b, (size_t)n);
    return body_.size();
  }
  String arg(const char* n) { return args_.count(n) ? String(args_[n]) : String(); }
  bool hasArg(const char* n) { return args_.count(n) > 0; }
  String header(const char* n) {
    bool kept = std::find(kept_.begin(), kept_.end(), n) != kept_.end();
    return kept && headers_.count(n) ? String(headers_[n]) : String();
  }
  // For the simulation: one request, answered at once.
  std::string request(HTTPMethod m, const std::string& path, const std::map<std::string, std::string>& args = {},
                      const std::map<std::string, std::string>& headers = {{"X-Flaps", "1"}}) {
    args_ = args;
    headers_ = headers;
    code_ = 404;
    body_.clear();
    if (routes_.count({m, path})) routes_[{m, path}]();
    return body_;
  }
  int code() const { return code_; }

 private:
  std::map<std::pair<HTTPMethod, std::string>, std::function<void()>> routes_;
  std::map<std::string, std::string> args_, headers_;
  std::vector<std::string> kept_;
  std::string body_;
  int code_ = 0;
};
