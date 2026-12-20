// wave.h - the host's half of the waveform mode.
//
// The RA4M1 generates the wave (ra4m1/ra4m1_io/wavegen.h); this file starts
// and stops it, holds the return card at 0 V, and stands it down when
// something with a better claim to the outputs arrives.  Its shape follows
// monitor.h: never blocks, one state block, a pump called every loop pass.
//
// NO READINGS.  A converter read holds the bus for its whole conversion, so
// the RA4M1 refuses reads while a wave runs, and this file asks for none.
// What comes back is the generator's own count: writes, the write rate over
// the last second, and failed writes.
//
// THE INTERLOCKS, all checked where both sides are visible (ctweb.h and
// thermlog.h), because monitor.h cannot see this file without a cycle:
//
//   a sweep          refused while a wave runs; if one starts anyway, this stops
//   the live trace   refused while a wave runs, and a wave refused while it is up
//   the temperature  sampler stands down; its reads would stall the wave
//   the cal relay    refused
//   safe-all         stops it

#ifndef CT_WAVE_H
#define CT_WAVE_H

#include <Arduino.h>
#include "link.h"
#include "sweep.h"
#include "monitor.h"

#define WAVE_F_MIN      0.01f
#define WAVE_F_MAX      3800.0f      // two points a cycle on the RA4M1's 130 us tick
#define WAVE_V_MAX      12.5f        // the envelope every other mode uses
#define WAVE_ILIM_MIN   0.001f
#define WAVE_ILIM_MAX   0.040f
#define WAVE_POLL_MS    1000UL

static const char *const kWaveShapes[] = {
  "sine", "triangle", "square", "exp", "ramp" };
#define WAVE_N_SHAPES 5

static bool     gWvOn    = false;
static uint8_t  gWvSlot  = 0, gWvRet = 1, gWvShape = 0;
static bool     gWvBi    = false;
static float    gWvFreq  = 1.0f, gWvAmp = 1.0f, gWvIlim = 0.005f, gWvTau = 0.2f;
static uint32_t gWvPollMs = 0;
static uint32_t gWvStartMs = 0;
static uint32_t gWvSeqAt  = 0;
static char     gWvWhy[128] = "";

static bool waveOn(void) { return gWvOn; }

static int waveShapeIndex(const String &s) {
  for (int k = 0; k < WAVE_N_SHAPES; k++) if (s == kWaveShapes[k]) return k;
  return -1;
}

// Stop generating, bring both cards down, say why.
static void waveStop(const char *why) {
  if (gWvOn) {
    linkWaveStop();
    linkEnable(gWvSlot, false);
    linkEnable(gWvRet, false);
    linkSetpoint(gWvSlot, 0.0f, gWvIlim, gWvIlim);
    linkSetpoint(gWvRet, 0.0f, gWvIlim, gWvIlim);
  }
  gWvOn = false;
  if (why) snprintf(gWvWhy, sizeof(gWvWhy), "%s", why);
}

// Returns NULL on success, or why it was refused.  The gates are here rather
// than in the route so nothing that calls this can skip them.
static const char *waveStart(uint8_t slot, uint8_t ret, uint8_t shape,
                             float freq, float amp, bool bi, float ilim,
                             float tau) {
  if (seqRunning()) return "a sweep owns the outputs";
  if (monOn())      return "the live trace owns the outputs; stop it first";
  if (gWvOn)        return "a wave is already running; stop it first";
  if (!linkUp())    return "the link to the RA4M1 is down";
  const uint8_t mask = linkSlotMask();
  if (slot == ret || !(mask & (1u << slot)) || !(mask & (1u << ret))) {
    return "slot and ret must be two different cards that are present";
  }
  if (shape >= WAVE_N_SHAPES) return "unknown shape";
  if (!(freq >= WAVE_F_MIN && freq <= WAVE_F_MAX)) return "freq must be 0.01..3800 Hz";
  if (!(amp > 0.0f && amp <= WAVE_V_MAX)) return "amp must be above 0 and at most 12.5 V";
  if (!(ilim >= WAVE_ILIM_MIN && ilim <= WAVE_ILIM_MAX)) return "ilim must be 0.001..0.040 A";
  if (!(tau >= 0.01f && tau <= 10.0f)) return "tau must be 0.01..10 half-periods";

  gWvSlot = slot; gWvRet = ret; gWvShape = shape; gWvBi = bi;
  gWvFreq = freq; gWvAmp = amp; gWvIlim = ilim; gWvTau = tau;
  gWvWhy[0] = '\0';

  // The return card first, at 0 V with the same limit, as monitor.h does:
  // there is no instant where the driven side is live against nothing.
  linkSetpoint(gWvRet, 0.0f, ilim, ilim);
  linkEnable(gWvRet, true);
  // Then the generator, which sets the driven card's limits, its first
  // point and its enable itself, in that order.
  linkWaveStart(slot, shape, freq, bi ? -amp : 0.0f, amp, ilim, tau);

  gWvOn      = true;
  gWvStartMs = millis();
  gWvPollMs  = millis();
  gWvSeqAt   = linkWave()->seq;
  return nullptr;
}

// Every loop pass, after seqPump().  Never blocks.
static void wavePump(void) {
  if (!gWvOn) return;
  if (seqRunning()) { waveStop("stopped: a sweep started"); return; }
  if (!linkUp())    { waveStop("stopped: the link to the RA4M1 dropped"); return; }

  const uint32_t now = millis();
  const LinkWave *w = linkWave();

  // THE RA4M1 HAS THE LAST WORD on whether it is running.  A start it
  // refused, or a wave it stopped on its own (failed writes, an expired
  // lease), shows up here as an `a` line saying 0, and the return card is
  // then brought down too rather than left enabled for nothing.
  if (w->seq != gWvSeqAt && !w->on) {
    const char *n = linkLastNote();
    char why[sizeof(gWvWhy)];
    snprintf(why, sizeof(why), "stopped by the RA4M1%s%s",
             (n && n[0]) ? ": " : "", (n && n[0]) ? n : "");
    waveStop(why);
    return;
  }
  // A start that got no answer at all.
  if (w->seq == gWvSeqAt && (uint32_t)(now - gWvStartMs) > 3000UL) {
    waveStop("stopped: the RA4M1 did not acknowledge the start");
    return;
  }
  if ((uint32_t)(now - gWvPollMs) >= WAVE_POLL_MS) {
    gWvPollMs = now;
    linkWaveQuery();
  }
}

static int waveStateJson(char *b, size_t cap) {
  const LinkWave *w = linkWave();
  const float vlo = gWvBi ? -gWvAmp : 0.0f;
  return snprintf(b, cap,
      "{\"on\":%s,\"slot\":%u,\"ret\":%u,\"shape\":\"%s\",\"freq\":%.4f,"
      "\"mode\":\"%s\",\"v_lo\":%.4f,\"v_hi\":%.4f,\"ilim\":%.4f,\"tau\":%.3f,"
      "\"gen\":{\"on\":%s,\"writes\":%lu,\"rate\":%ld,\"errs\":%lu,"
      "\"gap_max_us\":%lu,\"gaps\":%lu,\"tx_bytes\":%lu,\"rx_lines\":%lu,"
      "\"age_ms\":%lu},\"why\":\"%s\"}",
      gWvOn ? "true" : "false", gWvSlot, gWvRet, kWaveShapes[gWvShape],
      (double)gWvFreq, gWvBi ? "bi" : "uni", (double)vlo, (double)gWvAmp,
      (double)gWvIlim, (double)gWvTau,
      (w->valid && w->on) ? "true" : "false", (unsigned long)w->writes,
      (long)w->rate, (unsigned long)w->errs,
      (unsigned long)w->gap_max_us, (unsigned long)w->gaps,
      (unsigned long)w->tx_bytes, (unsigned long)w->rx_lines,
      w->valid ? (unsigned long)(millis() - w->t_ms) : 0UL, gWvWhy);
}

#endif  // CT_WAVE_H
