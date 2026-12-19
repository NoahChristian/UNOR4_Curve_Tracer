/**************************************************************************
ctres.h - resistance as a reported measurement
SPDX-License-Identifier: MIT

WHAT IT IS.  The resistance one card sees at its own output: the voltage it
measured over the current it measured, R = V / I, both from the same reading.
A resistor from that card's output to ground reads as its value.  It is not a
mode and moves no output; it is computed from readings already taken.

ITS RESOLUTION, reported beside it as one standard deviation in ohms:

  sd_R^2 = (sd_V / I)^2 + (V * sd_I / I^2)^2

with sd_V and sd_I the instrument noise floor per reading, measured in
docs/noise-floor-2026-11-22.md (run 50, nothing connected, soaked: 21.9 uV
and 49.8 nA detrended SD).  Rounded up here.  THIS IS NOISE ONLY.  A gain
error in the calibration moves R without widening sd_R; the known-resistor
check in the bench session is what measures that.

ITS REFUSAL.  Below CT_R_I_MIN the current is too small to divide by: at
ten times the current noise, a reading's relative error from current noise
alone is 10 %.  There, and when either reading is invalid, no resistance is
reported - an empty field, never a number.  A near-open circuit therefore
reads as absent rather than as a large, precise-looking resistance.
 **************************************************************************/
#pragma once

#include <math.h>

#define CT_R_V_SD   25e-6f            // V, one reading, noise floor rounded up
#define CT_R_I_SD   50e-9f            // A, one reading, noise floor rounded up
#define CT_R_I_MIN  (10.0f * CT_R_I_SD)   // 0.5 uA

// True and fills r and sd (ohms) when a resistance can be reported; false
// when the current is below CT_R_I_MIN or either input is not finite.
static inline bool ctResistance(float v, float i, float *r, float *sd) {
  if (!isfinite(v) || !isfinite(i)) return false;
  if (fabsf(i) < CT_R_I_MIN) return false;
  const float a = CT_R_V_SD / i;
  const float b = v * CT_R_I_SD / (i * i);
  *r  = v / i;
  *sd = sqrtf(a * a + b * b);
  return true;
}
