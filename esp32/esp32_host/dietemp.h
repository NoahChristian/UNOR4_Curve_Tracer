/**************************************************************************
dietemp.h - this chip's own die temperature, and what it is not
SPDX-License-Identifier: MIT

WHY ANY TEMPERATURE AT ALL.  A sweep takes minutes and the thing that limits
every multi-minute measurement here is drift, not noise.  Drift is only
actionable when it can be attributed - "the transistor is heating" and "my
converter is heating" call for opposite responses, and a run that reports a
slope without a temperature beside it cannot tell them apart.

WHAT THIS IS NOT, said first because the name invites the wrong reading:

  * NOT the converter's die temperature.  That is the LTC2485's own internal
    sensor, which is what drift attribution actually wants, and it remains
    unavailable - every config byte carrying the IM bit stops the converter
    producing conversions.  See docs/phase0-2026-11-21.md section 6.
  * NOT the instrument's temperature.  This chip is the web host.  It sits
    away from the cards, and it is the one part here with a radio in it.
  * NOT ambient.  An ESP32-S3 serving WiFi runs tens of degrees above the air
    around it, so this number's resting value says more about duty cycle than
    about the room.

WHAT IT IS GOOD FOR IS THE DELTA, NOT THE ABSOLUTE.  The core configures this
sensor for a 10..50 degC range and the part is least accurate outside it,
which matters not at all for the question being asked of it: a reading that
is offset by some degrees but tracks changes faithfully still answers "did
anything get warmer while that run was going".  Quote it as a change; do not
put it in a report as the temperature of anything.

THE STEP IS ABOUT 1 degC, MEASURED.  82 samples over 60 s of continuous
polling, 2026-11-23: exactly two values, 39.3 and 40.3, nothing between them.
That is adequate for the job - logging die temperature beside a collect and
watching it trend with power dissipation - because a monotone rise crosses
the grid repeatedly and the crossings carry the trend.  What it will not do
is make one reading mean anything to a fraction of a degree.  Whether the
step is uniform across the range is a question for a platform that can sweep
a part's temperature; nothing here waits on it.

IT HAD TO BE PROVED ALIVE FIRST, which is why those samples exist.  The first
eight reads were byte-identical - the signature of a dead sensor reporting a
plausible steady number.  Only loading the chip and watching the value move
showed it reads anything at all.  A temperature that never changes is not
evidence of a stable temperature.

NAN BECOMES null, NEVER `nan` OR A NUMBER.  temperatureRead() returns NAN
when the sensor could not be installed or read, and snprintf writes that as
`nan`, which is not JSON and blanks a page at JSON.parse.  A sensor that did
not answer is reported as null - absent, not zero, and not the last value
that happened to be in the variable.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include <math.h>

// Read at most this often.  The die's thermal time constant is seconds, the
// status poll is two seconds, and a web handler should not be paying for a
// sensor transaction it cannot use.  Not a correctness device - just a floor.
#define DIETEMP_MIN_MS  1000UL

static float    gDieTempC   = NAN;
static uint32_t gDieTempAt  = 0;

// This chip's die temperature in degC, or NAN.  Cheap to call repeatedly.
static float dieTempC(void) {
  const uint32_t now = millis();
  if (!gDieTempAt || (uint32_t)(now - gDieTempAt) >= DIETEMP_MIN_MS) {
    gDieTempAt = now ? now : 1;
    gDieTempC = temperatureRead();
  }
  return gDieTempC;
}

// The temperature block for /api/status.
//
// ONE KEY PER SENSOR THAT EXISTS, and no placeholder keys for the two that do
// not.  A key that is always null cannot be told apart from a sensor that
// failed this second, and the absent ones are absent for reasons a client
// cannot do anything about anyway: the coprocessor's own sensor is not read
// yet, and the converters' is blocked on a datasheet table nobody here has.
// When either arrives it arrives as a new key.
static int dieTempJson(char *b, size_t cap) {
  const float t = dieTempC();
  if (isnan(t)) {
    return snprintf(b, cap, "{\"host_die_c\":null}");
  }
  return snprintf(b, cap, "{\"host_die_c\":%.2f}", (double)t);
}
