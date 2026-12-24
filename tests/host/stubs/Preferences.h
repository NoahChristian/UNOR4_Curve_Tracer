// Preferences.h - the ESP32's key-value store, held in memory.  Cleared by
// harness::reset() so every test starts from an empty store.
#pragma once

#include <map>
#include <string>
#include <vector>
#include <Arduino.h>

namespace harness {
std::map<std::string, std::vector<uint8_t>> &prefsStore(void);
}

class Preferences {
 public:
  bool begin(const char *ns, bool readOnly = false) {
    (void)readOnly;
    ns_ = ns;
    return true;
  }
  void end(void) {}

  uint32_t getUInt(const char *key, uint32_t def = 0) {
    auto &s = harness::prefsStore();
    auto it = s.find(k(key));
    if (it == s.end() || it->second.size() != 4) return def;
    uint32_t v;
    memcpy(&v, it->second.data(), 4);
    return v;
  }
  size_t putUInt(const char *key, uint32_t v) {
    std::vector<uint8_t> b(4);
    memcpy(b.data(), &v, 4);
    harness::prefsStore()[k(key)] = b;
    return 4;
  }
  size_t getBytes(const char *key, void *buf, size_t len) {
    auto &s = harness::prefsStore();
    auto it = s.find(k(key));
    if (it == s.end()) return 0;
    size_t n = std::min(len, it->second.size());
    memcpy(buf, it->second.data(), n);
    return n;
  }
  size_t putBytes(const char *key, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    harness::prefsStore()[k(key)] = std::vector<uint8_t>(p, p + len);
    return len;
  }
  size_t getBytesLength(const char *key) {
    auto &s = harness::prefsStore();
    auto it = s.find(k(key));
    return it == s.end() ? 0 : it->second.size();
  }
  bool isKey(const char *key) {
    return harness::prefsStore().count(k(key)) != 0;
  }
  bool remove(const char *key) {
    return harness::prefsStore().erase(k(key)) != 0;
  }

 private:
  std::string k(const char *key) const { return ns_ + "/" + key; }
  std::string ns_;
};
