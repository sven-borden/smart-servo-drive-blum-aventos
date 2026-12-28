// The website, as the board meets it: sim::site answers each request.
#pragma once
#include "Arduino.h"
#include "NetworkClientSecure.h"
namespace sim {
struct Reply { int code; std::string body; };
extern std::function<Reply(const std::string& url, const std::string& auth, const std::string& body)> site;
}
class HTTPClient {
 public:
  void setConnectTimeout(int) {}
  void setTimeout(int) {}
  bool begin(NetworkClient&, String url) { url_ = url.c_str(); return true; }
  void addHeader(const String& k, const String& v) { if (k == "Authorization") auth_ = v.c_str(); }
  int POST(String body) {
    reply_ = sim::site ? sim::site(url_, auth_, body.c_str()) : sim::Reply{-1, ""};
    return reply_.code;
  }
  int getSize() { return (int)reply_.body.size(); }
  String getString() { return String(reply_.body); }
  void end() {}

 private:
  std::string url_, auth_;
  sim::Reply reply_{0, ""};
};
