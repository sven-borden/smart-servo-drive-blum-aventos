#pragma once
// Stand-ins for the parts of the esp32 Arduino core that ble_scan.ino uses.
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cstdlib>
#include <string>
#include <deque>
#include <vector>
#include <map>
#include <memory>

#define ESP_ARDUINO_VERSION_MAJOR 3
#define ESP_ARDUINO_VERSION_MINOR 3
#define ESP_ARDUINO_VERSION_PATCH 13
#define ESP_ARDUINO_VERSION_VAL(major, minor, patch) ((major << 16) | (minor << 8) | (patch))
#define ESP_ARDUINO_VERSION ESP_ARDUINO_VERSION_VAL(ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR, ESP_ARDUINO_VERSION_PATCH)
#define ESP_ARDUINO_VERSION_STR "3.3.13"
#define ARDUINO_USB_MODE 1
#define ARDUINO_USB_CDC_ON_BOOT 1
#define PROGMEM
#include <functional>

extern uint32_t fake_ms;
extern bool fake_button_down, fake_usb_host, fake_terminal_open;
extern uint32_t fake_led;
inline uint32_t millis() { return fake_ms; }
inline void delay(uint32_t ms) { fake_ms += ms; }

#define LOW 0
#define HIGH 1
#define INPUT_PULLUP 5
static const uint8_t BOOT_PIN = 9;
#define RGB_BUILTIN 38
inline void pinMode(uint8_t, uint8_t) {}
inline int digitalRead(uint8_t) { return fake_button_down ? LOW : HIGH; }
inline void rgbLedWrite(uint8_t, uint8_t r, uint8_t g, uint8_t b) { fake_led = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b; }
struct HWCDC { static bool isPlugged() { return fake_usb_host; } };

class String {
  std::string s;
public:
  String(const char *c = "") : s(c) {}
  const char *c_str() const { return s.c_str(); }
};

class Print {
public:
  virtual ~Print() {}
  virtual void flush() {}
  virtual size_t write(uint8_t c) = 0;
  virtual size_t write(const uint8_t *buf, size_t size) { size_t n = 0; for (size_t i = 0; i < size; i++) n += write(buf[i]); return n; }
  size_t printf(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
    char buf[1024]; va_list ap; va_start(ap, fmt); int n = vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    return write((const uint8_t *)buf, (size_t)n);
  }
  size_t print(const char *s) { return write((const uint8_t *)s, strlen(s)); }
  size_t println(const char *s = "") { size_t n = print(s); return n + print("\n"); }
};

struct FakeSerial : public Print {
  std::deque<char> in;
  std::string out;
  void begin(unsigned long) {}
  explicit operator bool() const { return fake_terminal_open; }
  int available() { return (int)in.size(); }
  int read() { if (in.empty()) return -1; char c = in.front(); in.pop_front(); return (unsigned char)c; }
  size_t write(uint8_t c) override { out.push_back((char)c); fputc(c, stdout); return 1; }
  size_t write(const uint8_t *buf, size_t size) override { out.append((const char *)buf, size); fwrite(buf, 1, size, stdout); return size; }
};
extern FakeSerial Serial;

struct FakeQueue { size_t itemSize; size_t maxLen; std::deque<std::vector<uint8_t>> items; };
typedef FakeQueue *QueueHandle_t;
#define pdTRUE 1
#define pdFALSE 0
inline QueueHandle_t xQueueCreate(size_t len, size_t itemSize) { return new FakeQueue{itemSize, len, {}}; }
inline int xQueueSend(QueueHandle_t q, const void *item, uint32_t) {
  if (q->items.size() >= q->maxLen) return pdFALSE;
  const uint8_t *p = (const uint8_t *)item; q->items.emplace_back(p, p + q->itemSize); return pdTRUE;
}
inline int xQueueReceive(QueueHandle_t q, void *item, uint32_t) {
  if (q->items.empty()) return pdFALSE;
  memcpy(item, q->items.front().data(), q->itemSize); q->items.pop_front(); return pdTRUE;
}
