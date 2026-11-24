#pragma once
#include <Arduino.h>
// In-memory stand-in for LittleFS and File (signatures as in esp32 core 3.3.13).
#define FILE_READ "r"
#define FILE_WRITE "w"
#define FILE_APPEND "a"
struct FakeFSData { std::map<std::string, std::string> files; size_t total = 1408 * 1024; };
extern FakeFSData fake_fs;
class File : public Print {
  struct State { std::string path; bool writable = false; bool isDir = false; size_t pos = 0; std::vector<std::string> names; size_t next = 0; bool open = true; };
  std::shared_ptr<State> st;
  friend class FakeLittleFS;
public:
  File() {}
  explicit operator bool() const { return st && st->open; }
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *buf, size_t size) override {
    if (!*this || !st->writable) return 0;
    size_t used = 0; for (auto &f : fake_fs.files) used += f.second.size();
    if (used + size > fake_fs.total) return 0;
    fake_fs.files[st->path].append((const char *)buf, size); return size;
  }
  void flush() override {}
  void close() { if (st) st->open = false; }
  size_t size() const { return fake_fs.files.count(st->path) ? fake_fs.files[st->path].size() : 0; }
  int available() { return (int)(size() - st->pos); }
  size_t read(uint8_t *buf, size_t n) { size_t left = size() - st->pos; if (n > left) n = left; memcpy(buf, fake_fs.files[st->path].data() + st->pos, n); st->pos += n; return n; }
  const char *name() const { return st->path.c_str() + 1; }
  File openNextFile(const char * = FILE_READ) {
    File f; if (!st || !st->isDir || st->next >= st->names.size()) return f;
    f.st = std::make_shared<State>(); f.st->path = st->names[st->next++]; return f;
  }
};
class FakeLittleFS {
public:
  bool begin(bool = false, const char * = "/littlefs", uint8_t = 10, const char * = "spiffs") { return true; }
  size_t totalBytes() { return fake_fs.total; }
  size_t usedBytes() { size_t used = 0; for (auto &f : fake_fs.files) used += f.second.size(); return used; }
  bool exists(const char *path) { return fake_fs.files.count(path) > 0; }
  bool remove(const char *path) { return fake_fs.files.erase(path) > 0; }
  bool rename(const char *from, const char *to) {
    if (!exists(from)) return false;
    fake_fs.files[to] = fake_fs.files[from]; fake_fs.files.erase(from); return true;
  }
  File open(const char *path, const char *mode = FILE_READ, const bool = false) {
    File f; std::string p = path;
    if (p == "/") { f.st = std::make_shared<File::State>(); f.st->isDir = true; for (auto &e : fake_fs.files) f.st->names.push_back(e.first); return f; }
    if (mode[0] == 'r') { if (!exists(path)) return f; }
    else { if (mode[0] == 'w') fake_fs.files[p] = ""; else fake_fs.files[p]; }
    f.st = std::make_shared<File::State>(); f.st->path = p; f.st->writable = mode[0] != 'r'; return f;
  }
};
extern FakeLittleFS LittleFS;
