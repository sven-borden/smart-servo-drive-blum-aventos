// What autoclose.ino uses of the ESP32 core beyond the stand-ins of
// nrf24_check: the light, the watchdog, tasks. Included first
// (run.sh, -include), so that the sketch finds it as part of the core.
#pragma once
#include "Arduino.h"
#define RGB_BUILTIN 72
namespace sim {
extern uint32_t led;          // the colour shown, RRGGBB
}
inline void rgbLedWrite(uint8_t, uint8_t r, uint8_t g, uint8_t b) { sim::led = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b; }
inline int xTaskCreate(void (*)(void*), const char*, uint32_t, void*, unsigned, void*) { return 1; }   // sim.cpp plays the task
inline void enableLoopWDT() {}
