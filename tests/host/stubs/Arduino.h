// Arduino.h - the small part of the Arduino and ESP32 core that the host's
// sequencer, link and run storage use, for building them on a PC.
//
// TIME IS VIRTUAL.  millis() reads a counter the test advances, so a test
// that needs a 4 s link timeout takes microseconds to run and gives the same
// answer every time.  delay() advances the same counter and lets the fake
// RA4M1 answer, which is what the real delay() lets the UART do.
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <algorithm>

namespace harness {
extern uint32_t gNowMs;
void advance(uint32_t ms);          // move time on, delivering due replies
}

inline uint32_t millis(void) { return harness::gNowMs; }
inline uint32_t micros(void) { return harness::gNowMs * 1000UL; }
inline void delay(uint32_t ms) { harness::advance(ms); }
inline void yield(void) {}

float temperatureRead(void);        // the ESP32's own die sensor

using std::min;
using std::max;

// The UART to the RA4M1.  Lines the host prints go to the fake RA4M1 a
// whole line at a time; its replies come back through available()/read().
class HarnessSerial {
 public:
  int available(void);
  int read(void);
  size_t print(const char *s);
};
extern HarnessSerial Serial1;
