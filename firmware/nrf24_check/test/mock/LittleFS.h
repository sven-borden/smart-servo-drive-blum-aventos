#pragma once
#include "Arduino.h"
#define FILE_READ "r"
#define FILE_APPEND "a"
namespace sim {
extern std::map<std::string, std::vector<uint8_t>> flash;
}
class File : public Print {
 public:
  File() {}
  File(const std::string& path, bool dir) : st_(std::make_shared<State>()) {
    st_->path = path;
    st_->dir = dir;
    if (dir)
      for (auto& kv : sim::flash) st_->names.push_back(kv.first);
  }
  explicit operator bool() const { return st_ && st_->open; }
  using Print::write;
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* b, size_t n) override {
    if (!*this) return 0;
    auto& v = sim::flash[st_->path];
    v.insert(v.end(), b, b + n);
    return n;
  }
  void flush() {}
  int read(uint8_t* b, size_t n) {
    if (!*this) return -1;
    auto& v = sim::flash[st_->path];
    size_t k = std::min(n, v.size() - std::min(v.size(), st_->pos));
    memcpy(b, v.data() + st_->pos, k);
    st_->pos += k;
    return (int)k;
  }
  size_t size() const { return st_ ? sim::flash[st_->path].size() : 0; }
  void close() { if (st_) st_->open = false; }
  const char* name() const { return st_->path.c_str() + 1; }
  File openNextFile() {
    if (!st_ || st_->next >= st_->names.size()) return File();
    return File(st_->names[st_->next++], false);
  }

 private:
  struct State {
    std::string path;
    bool dir = false, open = true;
    size_t pos = 0, next = 0;
    std::vector<std::string> names;
  };
  std::shared_ptr<State> st_;
};
class LittleFSClass {
 public:
  bool begin(bool) { return true; }
  File open(const char* path, const char* mode = FILE_READ) {
    std::string p(path);
    if (p == "/") return File(p, true);
    if (mode[0] == 'r' && !sim::flash.count(p)) return File();
    sim::flash[p];
    return File(p, false);
  }
  bool exists(const char* p) { return sim::flash.count(p) > 0; }
  bool remove(const char* p) { return sim::flash.erase(p) > 0; }
  bool rename(const char* from, const char* to) {
    if (!sim::flash.count(from)) return false;
    sim::flash[to] = sim::flash[from];
    return sim::flash.erase(from) > 0;
  }
  size_t totalBytes() { return 1920 * 1024; }
  size_t usedBytes() {
    size_t n = 0;
    for (auto& kv : sim::flash) n += kv.second.size();
    return n;
  }
};
extern LittleFSClass LittleFS;
