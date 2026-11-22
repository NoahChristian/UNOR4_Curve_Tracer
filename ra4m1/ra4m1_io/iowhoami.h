/**************************************************************************
iowhoami.h - the I/O half's identity report
SPDX-License-Identifier: MIT

WHY THE SLAVE NEEDS ITS OWN.  This instrument is two processors with two
independently flashed images that must agree about one link protocol.  The
host could already say what it was; this half could not, so "what am I
holding" had an answer for one chip and a shrug for the other - and the
chip without the answer is the one that owns the I2C bus, the calibration
records and every conversion between codes and SI.

It matters most exactly when it is hardest to get at.  Since the RA4M1 can
be reflashed over the air, the question "which I/O firmware is actually on
there" stopped being answerable by remembering what you last uploaded.

ONE CORE, TWO CHIPS.  whoami_core.c lives in shared/ and is compiled into
both images - the same rule smucal.h already follows, and for the same
reason: two copies of a format that must agree is a failure mode this bench
has already paid for.  The core is a byte-identical vendored copy of the
reference emitter; tools/whoami_vendor_check.py proves it has not drifted.

A SEPARATE appid TOKEN FROM THE HOST, deliberately.  These are two
applications, not one application on two boards: different firmware,
different build dates, different roles.  A reader that got one token from
both could not tell which half it had just reflashed, which is the whole
question this answers.

NO HEAP AND NO String.  This runs in 32 KB of RAM beside the converter
buffers.  Everything here is a fixed buffer sized at compile time, and the
report is rendered straight to the asking stream rather than assembled.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include <whoami_core.h>

#ifndef IO_BUILD_ID
#define IO_BUILD_ID "dev"
#endif

// Registered separately from the host's `curvetracer`; see the header.
#define IOWHO_TOKEN   "curvetracer-io"
#define IOWHO_PROJECT "CurveTracer I/O"
#define IOWHO_BOARD   "arduino/renesas_uno/unor4wifi (RA4M1)"

// The emit seam: one finished line to whatever stream asked.  The core never
// learns which, which is what lets the same report go to the link and to the
// USB console without a second code path.
static void iowhoEmit(void *ctx, const char *line) {
  Print *p = (Print *)ctx;
  p->println(line);
}

// Preformatted; the core does no time arithmetic.
static void iowhoUptime(char *buf, size_t cap) {
  const uint32_t s = millis() / 1000UL;
  snprintf(buf, cap, "%lud %02lu:%02lu:%02lu",
           (unsigned long)(s / 86400UL), (unsigned long)((s / 3600UL) % 24UL),
           (unsigned long)((s / 60UL) % 60UL), (unsigned long)(s % 60UL));
}

// `major` is what the caller asked for, or WHOAMI_CORE_MAJOR for a bare
// request.  A major this image cannot emit gets the preamble and stops,
// which is a successful read rather than an error.
static void iowhoReport(Print *out, int major) {
  char uptime[24];
  char built[40];
  iowhoUptime(uptime, sizeof(uptime));

  // `built` is THIS firmware.  __DATE__/__TIME__ expand in this translation
  // unit, which is rebuilt whenever the sketch is, so they cannot drift onto
  // a prebuilt artifact's date.
  snprintf(built, sizeof(built), "%s %s", __DATE__, __TIME__);

  struct whoami_info info;
  info.token        = IOWHO_TOKEN;
  info.unit         = -1;          // one unit, so the field is omitted
  info.fw           = IO_BUILD_ID;
  info.project      = IOWHO_PROJECT;
  info.board        = IOWHO_BOARD;
  info.built        = built;
  info.uptime       = uptime;
  // Nothing here can prove its own report, and the API token lives on the
  // other chip.  `none` is the honest answer.
  info.attest       = "none";
  info.speaks       = NULL;        // this core's major only
  info.speaks_count = 0;

  const int rc = whoami_render(iowhoEmit, (void *)out, &info, major);
  if (rc != 1) return;             // conformant refusal, or someone else's body

  // EXTRAS THAT ONLY THIS HALF KNOWS.  The host cannot answer any of these
  // about the slave without asking, which is the point.
  char b[48];

  snprintf(b, sizeof(b), "%u", (unsigned)gSlotCount);
  whoami_field(iowhoEmit, (void *)out, "slots", b);

  snprintf(b, sizeof(b), "0x%02X", (unsigned)gSlotMask);
  whoami_field(iowhoEmit, (void *)out, "slotmask", b);

  // Whether any output is live, and whether it went safe on its own.  A
  // slave that safed itself because the host went quiet and one that was
  // never asked for anything look identical otherwise.
  whoami_field(iowhoEmit, (void *)out, "outputs",
               gSafeByLease ? "safe (lease expired)"
                            : ((gSt[0].en || gSt[1].en) ? "ARMED" : "safe"));

  snprintf(b, sizeof(b), "%lu ms", (unsigned long)IO_LINK_TIMEOUT_MS);
  whoami_field(iowhoEmit, (void *)out, "lease", b);
}
