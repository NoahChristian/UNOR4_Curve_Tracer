// harness.cpp - virtual time, the UART to the fake RA4M1, the key-value
// store, a filesystem on a temporary directory, and the host's loop.
#include "harness.h"

#include <LittleFS.h>
#include <Preferences.h>

#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include <link.h>
#include <runstore.h>
#include <sweep.h>

namespace fs = std::filesystem;

namespace harness {

uint32_t gNowMs = 1000;
FakeRa4m1 ra;
std::function<void()> onLoop;

static std::deque<char> gRx;         // RA4M1 -> host bytes not yet read
static std::string gTxLine;          // host -> RA4M1, the line being built

static void deliver(void) {
  for (const std::string &l : ra.due(gNowMs)) {
    for (char c : l) gRx.push_back(c);
    gRx.push_back('\n');
  }
}

void advance(uint32_t ms) {
  for (uint32_t i = 0; i < ms; i++) {
    gNowMs++;
    deliver();
  }
}

std::map<std::string, std::vector<uint8_t>> &prefsStore(void) {
  static std::map<std::string, std::vector<uint8_t>> s;
  return s;
}

static std::string gRoot;
const std::string &fsRoot(void) { return gRoot; }
std::string &fsFailWritesTo(void) {
  static std::string s;
  return s;
}
size_t &fsTotalBytes(void) {
  static size_t t = 1536 * 1024;     // the host's LittleFS partition, about
  return t;
}

}  // namespace harness

/* --------------------------------------------------------------- serial --- */

HarnessSerial Serial1;

int HarnessSerial::available(void) { return (int)harness::gRx.size(); }

int HarnessSerial::read(void) {
  if (harness::gRx.empty()) return -1;
  char c = harness::gRx.front();
  harness::gRx.pop_front();
  return (unsigned char)c;
}

size_t HarnessSerial::print(const char *s) {
  size_t n = strlen(s);
  for (size_t i = 0; i < n; i++) {
    if (s[i] == '\n') {
      harness::ra.onLine(harness::gTxLine);
      harness::gTxLine.clear();
    } else {
      harness::gTxLine.push_back(s[i]);
    }
  }
  return n;
}

float temperatureRead(void) { return 31.0f; }

/* ----------------------------------------------------------- filesystem --- */

LittleFSClass LittleFS;

struct File::State {
  FILE *fp = nullptr;
  std::vector<fs::path> entries;     // a directory's listing
  size_t next = 0;
};

static fs::path hostPath(const char *p) {
  return fs::path(harness::fsRoot()) / fs::path(p).relative_path();
}

size_t File::write(const uint8_t *b, size_t n) {
  if (!open_ || dir_ || !st_->fp) return 0;
  // A FAILING FLASH ACCEPTS THE WRITE AND STORES NOTHING.  That is what the
  // ESP32 core does: a File is a FILE* with a 4,096-byte buffer, so write()
  // copies into RAM and reports every byte, and the error is lost at
  // close().  Returning 0 here tested a failure the board cannot produce.
  // Only the file's size, read back after a flush, shows it.
  const std::string &fail = harness::fsFailWritesTo();
  if (!fail.empty() && path_.find(fail) != std::string::npos) return n;
  return fwrite(b, 1, n, st_->fp);
}

size_t File::readBytes(char *b, size_t n) {
  if (!open_ || dir_ || !st_->fp) return 0;
  return fread(b, 1, n, st_->fp);
}

int File::available(void) {
  if (!open_ || dir_ || !st_->fp) return 0;
  long pos = ftell(st_->fp);
  return (int)((long)size() - pos);
}

size_t File::size(void) {
  if (!open_ || dir_ || !st_->fp) return 0;
  fflush(st_->fp);
  std::error_code ec;
  auto n = fs::file_size(hostPath(path_.c_str()), ec);
  return ec ? 0 : (size_t)n;
}

void File::flush(void) {
  if (open_ && st_ && st_->fp) fflush(st_->fp);
}

void File::close(void) {
  if (open_ && st_ && st_->fp) { fclose(st_->fp); st_->fp = nullptr; }
  open_ = false;
}

File File::openNextFile(void) {
  File f;
  if (!open_ || !dir_ || st_->next >= st_->entries.size()) return f;
  const fs::path e = st_->entries[st_->next++];
  std::string child = path_;
  if (child.empty() || child.back() != '/') child += "/";
  child += e.filename().string();
  return LittleFS.open(child.c_str(), FILE_READ);
}

bool LittleFSClass::begin(bool, const char *, uint8_t, const char *) {
  std::error_code ec;
  fs::create_directories(harness::fsRoot(), ec);
  return !ec;
}

bool LittleFSClass::exists(const char *p) { return fs::exists(hostPath(p)); }

bool LittleFSClass::mkdir(const char *p) {
  std::error_code ec;
  fs::create_directories(hostPath(p), ec);
  return !ec;
}

bool LittleFSClass::rmdir(const char *p) {
  std::error_code ec;
  return fs::remove(hostPath(p), ec) && !ec;
}

bool LittleFSClass::remove(const char *p) {
  std::error_code ec;
  if (fs::is_directory(hostPath(p))) return false;
  return fs::remove(hostPath(p), ec) && !ec;
}

bool LittleFSClass::rename(const char *a, const char *b) {
  std::error_code ec;
  fs::rename(hostPath(a), hostPath(b), ec);
  return !ec;
}

File LittleFSClass::open(const char *p, const char *mode, bool) {
  File f;
  const fs::path hp = hostPath(p);
  f.path_ = p;
  f.name_ = fs::path(p).filename().string();
  f.st_ = std::make_shared<File::State>();
  if (fs::is_directory(hp)) {
    for (auto &e : fs::directory_iterator(hp)) f.st_->entries.push_back(e.path());
    std::sort(f.st_->entries.begin(), f.st_->entries.end());
    f.dir_ = true;
    f.open_ = true;
    return f;
  }
  const char *m = !strcmp(mode, FILE_WRITE) ? "wb"
                : !strcmp(mode, FILE_APPEND) ? "ab" : "rb";
  f.st_->fp = fopen(hp.string().c_str(), m);
  f.open_ = (f.st_->fp != nullptr);
  return f;
}

size_t LittleFSClass::totalBytes(void) { return harness::fsTotalBytes(); }

size_t LittleFSClass::usedBytes(void) {
  size_t n = 0;
  std::error_code ec;
  for (auto &e : fs::recursive_directory_iterator(harness::fsRoot(), ec)) {
    if (e.is_regular_file()) n += (size_t)e.file_size();
  }
  return n;
}

/* ----------------------------------------------------------- host loop --- */

namespace harness {

void hostLoop(void) {
  linkPump();
  seqPump();
  // esp32_host.ino's reboot block, the part that touches the sequencer.
  if (linkTakeSlaveReboot()) {
    if (seqRunning()) seqPanic("the RA4M1 rebooted during the run");
    linkSafeAll();
    linkRequestInventory();
  }
  if (onLoop) onLoop();
  advance(1);
}

bool runUntil(const std::function<bool()> &pred, uint32_t ms) {
  const uint32_t t0 = gNowMs;
  while ((uint32_t)(gNowMs - t0) < ms) {
    if (pred()) return true;
    hostLoop();
  }
  return pred();
}

bool boot(void) {
  char tmpl[] = "/tmp/hosttests-XXXXXX";
  const char *d = mkdtemp(tmpl);
  gRoot = d ? std::string(d) + "/fs" : std::string("/tmp/hosttests-fs");
  linkBegin();
  if (!runstoreBegin()) return false;
  seqDefaultsBegin();
  linkRequestInventory();
  // Pings start the link; the inventory and calibration follow.
  return runUntil([] { return linkUp() && linkSlotCount() == 2 &&
                              linkCalValid(0) && linkCalValid(1); },
                  6000);
}

std::string readFile(const std::string &p) {
  std::ifstream in(hostPath(p.c_str()), std::ios::binary);
  if (!in) return "";
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

bool fileExists(const std::string &p) { return fs::exists(hostPath(p.c_str())); }

std::vector<std::string> csvRows(const std::string &p) {
  std::vector<std::string> rows;
  std::istringstream in(readFile(p));
  std::string l;
  bool header = true;
  while (std::getline(in, l)) {
    if (l.empty() || l[0] == '#') continue;
    if (header) { header = false; continue; }
    rows.push_back(l);
  }
  return rows;
}

}  // namespace harness
