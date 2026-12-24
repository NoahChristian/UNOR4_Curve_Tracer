// harness.h - what a test sees: time, the fake RA4M1, the host loop, and a
// few readers for what a run left on the filesystem.
#pragma once

#include <Arduino.h>
#include <string>
#include <vector>
#include <functional>

#include "fake_ra4m1.h"

namespace harness {

extern FakeRa4m1 ra;

// A fresh process state for one test: empty key-value store, an empty
// filesystem in a new temporary directory, time at 1000 ms, a fake RA4M1
// with two cards, and the host's begin calls in the order setup() makes them.
// Returns false if the link never came up, which every test then reports.
bool boot(void);

// One pass of the host's loop(): the link, the sequencer, and the RA4M1
// reboot handling, in the order esp32_host.ino runs them, then 1 ms.
void hostLoop(void);

// Run hostLoop() until pred() is true or `ms` of virtual time pass.
bool runUntil(const std::function<bool()> &pred, uint32_t ms);

// Hook run once per hostLoop() pass, after the host's own work: a test uses
// it to do what the HTTP routes would at a given moment.
extern std::function<void()> onLoop;

std::string readFile(const std::string &fsPath);   // "" if absent
bool fileExists(const std::string &fsPath);
std::vector<std::string> csvRows(const std::string &fsPath);  // data rows

}  // namespace harness
