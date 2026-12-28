#pragma once
#include "Arduino.h"
namespace sim {
extern std::map<std::string, std::string> nvs;   // outlives a restart of the sketch
extern int nvsWrites;
}
class Preferences {
 public:
  bool begin(const char*, bool) { return true; }
  size_t putBytes(const char* k, const void* v, size_t n) { return put(k, std::string((const char*)v, n)); }
  size_t getBytesLength(const char* k) { return sim::nvs.count(k) ? sim::nvs[k].size() : 0; }
  size_t getBytes(const char* k, void* out, size_t n) {
    size_t have = std::min(n, getBytesLength(k));
    if (have) memcpy(out, sim::nvs[k].data(), have);
    return have;
  }
  bool remove(const char* k) { return sim::nvs.erase(k) > 0; }
  size_t putBool(const char* k, bool v) { return put(k, v ? "1" : "0"); }
  size_t putUChar(const char* k, uint8_t v) { return put(k, std::to_string(v)); }
  size_t putUInt(const char* k, uint32_t v) { return put(k, std::to_string(v)); }
  size_t putString(const char* k, const String& v) { return put(k, v.c_str()); }
  bool getBool(const char* k, bool d) { return sim::nvs.count(k) ? sim::nvs[k] == "1" : d; }
  uint8_t getUChar(const char* k, uint8_t d) { return sim::nvs.count(k) ? (uint8_t)atoi(sim::nvs[k].c_str()) : d; }
  uint32_t getUInt(const char* k, uint32_t d) { return sim::nvs.count(k) ? (uint32_t)strtoul(sim::nvs[k].c_str(), nullptr, 10) : d; }
  String getString(const char* k, const char* d) { return sim::nvs.count(k) ? String(sim::nvs[k]) : String(d); }

 private:
  size_t put(const char* k, const std::string& v) {
    if (strlen(k) > 15) abort();   // the real limit of a name
    sim::nvs[k] = v;
    sim::nvsWrites++;
    return v.size();
  }
};
