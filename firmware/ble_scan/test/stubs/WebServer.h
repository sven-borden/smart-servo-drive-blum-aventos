#pragma once
#include <Arduino.h>
// Stand-in for WebServer (signatures as in esp32 core 3.3.13) plus request() to drive the handlers in tests.
enum HTTPMethod { HTTP_GET, HTTP_POST };
#define CONTENT_LENGTH_UNKNOWN ((size_t) - 1)
class WebServer {
public:
  struct Route { std::string path; HTTPMethod method; std::function<void()> fn; };
  std::vector<Route> routes; std::map<std::string, std::string> args;
  bool running = false; int code = 0, handled = 0; std::string type, body;
  WebServer(int) {}
  void on(const char *uri, HTTPMethod m, std::function<void()> fn) { routes.push_back({uri, m, fn}); }
  void begin() { running = true; }
  void stop() { running = false; }
  void handleClient() { handled++; }
  String arg(const char *name) const { auto it = args.find(name); return String(it == args.end() ? "" : it->second.c_str()); }
  bool hasArg(const char *name) const { return args.count(name) > 0; }
  void send(int c, const char *t, const char *content) { code = c; type = t ? t : ""; body = content; }
  void setContentLength(size_t) {}
  void sendContent(const String &content) { body += content.c_str(); }
  void sendContent(const char *content, size_t n) { body.append(content, n); }
  template<typename T> size_t streamFile(T &file, const char *contentType, int c = 200) {
    code = c; type = contentType; body.clear(); uint8_t b[64];
    while (file.available() > 0) { size_t n = file.read(b, sizeof(b)); body.append((const char *)b, n); }
    return body.size();
  }
  bool request(HTTPMethod m, const char *path, std::map<std::string, std::string> a = {}) {
    args = a; code = 0; type.clear(); body.clear();
    for (auto &r : routes) if (r.path == path && r.method == m) { r.fn(); return true; }
    return false;
  }
};
