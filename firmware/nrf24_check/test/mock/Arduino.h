// Minimal stand-ins for the Arduino core, enough to build nrf24_check.ino on a
// computer and run it against a simulated radio (test/sim.cpp). Time is
// virtual: it only moves when the sketch waits or talks to a device.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace sim {
extern uint64_t nowUs;
extern std::string serialOut;          // everything the sketch wrote to Serial
extern std::deque<char> serialIn;      // what the "user" typed
extern uint8_t pinLevel[64];
void onPinWrite(uint8_t pin, uint8_t level);   // lets the radio model see CE
}  // namespace sim

inline uint32_t micros() { return (uint32_t)sim::nowUs; }
inline uint32_t millis() { return (uint32_t)(sim::nowUs / 1000); }
inline void delay(uint32_t ms) { sim::nowUs += (uint64_t)ms * 1000; }
inline void delayMicroseconds(uint32_t us) { sim::nowUs += us; }

#define HIGH 1
#define LOW 0
#define OUTPUT 1
#define INPUT_PULLUP 2
#define PROGMEM
static const uint8_t BOOT_PIN = 9;
inline void pinMode(uint8_t, uint8_t) {}
inline void digitalWrite(uint8_t pin, uint8_t level) {
  sim::pinLevel[pin & 63] = level;
  sim::onPinWrite(pin, level);
}
namespace sim {
extern bool bootDown;   // the BOOT button is held
inline uint64_t tapFromUs = 0, tapToUs = 0;   // or pressed at a given moment, whatever the sketch is doing then
}
inline int digitalRead(uint8_t pin) {
  if (pin != BOOT_PIN) return sim::pinLevel[pin & 63];
  return sim::bootDown || (sim::nowUs >= sim::tapFromUs && sim::nowUs < sim::tapToUs) ? LOW : HIGH;
}

class String {
 public:
  String() {}
  String(const char* s) : s_(s ? s : "") {}
  String(const std::string& s) : s_(s) {}
  String(char c) : s_(1, c) {}
  String(int v) : s_(std::to_string(v)) {}
  String(unsigned v) : s_(std::to_string(v)) {}
  String(long v) : s_(std::to_string(v)) {}
  String(unsigned long v) : s_(std::to_string(v)) {}
  size_t length() const { return s_.size(); }
  const char* c_str() const { return s_.c_str(); }
  char operator[](size_t i) const { return i < s_.size() ? s_[i] : 0; }
  void reserve(size_t n) { s_.reserve(n); }
  void trim() {
    size_t a = s_.find_first_not_of(" \t\r\n");
    size_t b = s_.find_last_not_of(" \t\r\n");
    s_ = a == std::string::npos ? "" : s_.substr(a, b - a + 1);
  }
  void toLowerCase() {
    for (auto& c : s_) c = (char)tolower((unsigned char)c);
  }
  bool startsWith(const char* p) const { return s_.rfind(p, 0) == 0; }
  bool endsWith(const char* p) const {
    size_t n = strlen(p);
    return s_.size() >= n && s_.compare(s_.size() - n, n, p) == 0;
  }
  String substring(size_t from) const { return from < s_.size() ? String(s_.substr(from)) : String(); }
  String substring(size_t from, size_t to) const {
    return from < s_.size() && to > from ? String(s_.substr(from, to - from)) : String();
  }
  long toInt() const { return atol(s_.c_str()); }
  int indexOf(char c, unsigned from = 0) const {
    size_t at = s_.find(c, from);
    return at == std::string::npos ? -1 : (int)at;
  }
  void setCharAt(unsigned i, char c) { if (i < s_.size()) s_[i] = c; }
  String& operator+=(const String& o) { s_ += o.s_; return *this; }
  String& operator+=(const char* o) { s_ += o; return *this; }
  String& operator+=(char c) { s_ += c; return *this; }
  bool operator==(const char* o) const { return s_ == o; }
  bool operator!=(const char* o) const { return s_ != o; }
  bool operator!=(const String& o) const { return s_ != o.s_; }
  friend String operator+(const String& a, const String& b) { return String(a.s_ + b.s_); }
  friend String operator+(const String& a, const char* b) { return String(a.s_ + b); }
  friend String operator+(const char* a, const String& b) { return String(std::string(a) + b.s_); }

 private:
  std::string s_;
};

class Print {
 public:
  virtual ~Print() {}
  virtual size_t write(uint8_t c) = 0;
  virtual size_t write(const uint8_t* buf, size_t n) {
    for (size_t i = 0; i < n; i++) write(buf[i]);
    return n;
  }
  size_t print(const char* s) { return write((const uint8_t*)s, strlen(s)); }
  size_t print(char c) { return write((uint8_t)c); }
  size_t print(const String& s) { return print(s.c_str()); }
  size_t println() { return print("\n"); }
  size_t println(const char* s) { return print(s) + println(); }
  size_t println(const String& s) { return print(s) + println(); }
  size_t printf(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return 0;
    return write((const uint8_t*)buf, std::min((size_t)n, sizeof buf - 1));
  }
};

class SerialPort : public Print {
 public:
  using Print::write;
  size_t write(uint8_t c) override { sim::serialOut += (char)c; return 1; }
  void begin(unsigned long) {}
  size_t setTxBufferSize(size_t n) { return n; }
  void setTxTimeoutMs(uint32_t) {}
  explicit operator bool() const { return true; }
  int available() { return (int)sim::serialIn.size(); }
  int read() {
    if (sim::serialIn.empty()) return -1;
    char c = sim::serialIn.front();
    sim::serialIn.pop_front();
    return (uint8_t)c;
  }
};
extern SerialPort Serial;

struct EspClass {
  uint32_t getFreeHeap() { return 210 * 1024; }
};
extern EspClass ESP;
