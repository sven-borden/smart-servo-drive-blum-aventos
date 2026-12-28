#pragma once
struct NetworkClient {};
struct NetworkClientSecure : NetworkClient {
  void setCACert(const char*) {}
  void setHandshakeTimeout(unsigned long) {}
};
