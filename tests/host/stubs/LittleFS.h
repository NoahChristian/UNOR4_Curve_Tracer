// LittleFS.h - the ESP32 flash filesystem, backed by a real directory on the
// PC so sizes, appends and directory listings behave as files do.
//
// harness::fsRoot() is a fresh temporary directory per test.  totalBytes()
// is a figure the test sets, and usedBytes() is the sum of file sizes, so a
// test can make the flash look nearly full.
#pragma once

#include <Arduino.h>
#include <memory>
#include <string>
#include <vector>

#define FILE_READ   "r"
#define FILE_WRITE  "w"
#define FILE_APPEND "a"

namespace harness {
const std::string &fsRoot(void);
size_t &fsTotalBytes(void);
// Writes to any file whose path contains this text report every byte and
// store none, as a full flash does behind the ESP32 core's file buffer.
// Empty, the default, fails nothing.
std::string &fsFailWritesTo(void);
}

class File {
 public:
  File() {}
  explicit operator bool() const { return open_; }

  size_t write(const uint8_t *b, size_t n);
  size_t write(uint8_t c) { return write(&c, 1); }
  size_t print(const char *s) { return write((const uint8_t *)s, strlen(s)); }
  size_t readBytes(char *b, size_t n);
  int read(uint8_t *b, size_t n) { return (int)readBytes((char *)b, n); }
  int available(void);
  size_t size(void);
  void close(void);
  bool isDirectory(void) const { return dir_; }
  const char *name(void) const { return name_.c_str(); }
  const char *path(void) const { return path_.c_str(); }
  File openNextFile(void);
  void flush(void);

 private:
  friend class LittleFSClass;
  struct State;
  std::shared_ptr<State> st_;
  bool open_ = false;
  bool dir_ = false;
  std::string name_, path_;
};

class LittleFSClass {
 public:
  bool begin(bool formatOnFail = false, const char *base = "/littlefs",
             uint8_t maxOpen = 10, const char *label = "spiffs");
  bool exists(const char *p);
  bool mkdir(const char *p);
  bool rmdir(const char *p);
  bool remove(const char *p);
  bool rename(const char *a, const char *b);
  File open(const char *p, const char *mode = FILE_READ, bool create = false);
  size_t totalBytes(void);
  size_t usedBytes(void);
};
extern LittleFSClass LittleFS;
