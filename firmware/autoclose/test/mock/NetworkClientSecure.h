#pragma once
#include "Arduino.h"
struct NetworkClient {
  std::string* to = nullptr;   // where a page's client keeps what it is sent
  size_t write(const uint8_t* b, size_t n) {
    if (to) to->append((const char*)b, n);
    return n;
  }
};
struct NetworkClientSecure : NetworkClient {
  void setCACert(const char*) {}
  void setHandshakeTimeout(unsigned long) {}
};
