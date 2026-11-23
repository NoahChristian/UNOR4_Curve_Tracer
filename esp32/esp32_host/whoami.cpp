/**************************************************************************
whoami.cpp - this board's values for the shared identity report.
SPDX-License-Identifier: MIT

See whoami.h for what this is and why the structure is vendored rather than
written here.  This file holds only what is true of THIS board.
 **************************************************************************/
#include <Arduino.h>
#include <stdio.h>
#include <string.h>

#include "whoami.h"
#include "otaweb.h"
#include "slotstat.h"

// health.h IS NOT INCLUDED HERE, and that is deliberate rather than an
// oversight.  Its RTC_NOINIT globals are definitions, so a second
// translation unit including it fails to link.  The reset reason and the
// previous boot's ending therefore arrive as arguments from the sketch,
// which owns that header - an explicit dependency instead of a hidden one.

#ifndef CT_BUILD_ID
#define CT_BUILD_ID "dev"
#endif
#ifndef CT_HOSTNAME
#define CT_HOSTNAME "curvetracer"
#endif

// THE REGISTERED TOKEN.  It is how a host decides which application it is
// holding, so it is not a free-text name and must not be changed casually: a
// rename is a breaking change that fails silently, because everything
// matching the old token simply stops matching.  Registered as one unit, so
// the appid line carries no `unit` field - see SPEC.md.
#define WHOAMI_TOKEN   "curvetracer"
#define WHOAMI_UNIT    (-1)          /* < 0 omits the field entirely */
#define WHOAMI_PROJECT "CurveTracer"

// esp32s3 on the Arduino core.  The FULL FQBN is not used: it carries build
// options that say nothing about what hardware a host is talking to, and it
// would put the flash size and partition scheme of this bench into every
// report any host ever captures.
#define WHOAMI_BOARD   "arduino/esp32/esp32s3"

// ---------------------------------------------------------------- state ---
//
// Assembled once by whoamiBegin() and never recomputed.  A report is a
// format operation over these bytes; see whoami.h on why that is a rule
// rather than an optimization.
static struct whoami_info gInfo;
static char gAppid[96];
static char gBuilt[40];
static char gUptime[24];
static char gImage[48];
static char gPrevious[96];
static char gReset[24];

// THE ONE FIELD THAT IS NOT ASSEMBLED ONCE, AND WHY IT IS ALLOWED TO BE.
// Every string above describes this image and is fixed for its lifetime.
// This one describes the OTHER chip's history, which changes while this image
// keeps running - that being the entire point of keeping it here.
//
// It is here because the RA4M1 cannot keep it.  Every reset on that chip runs
// the resident bootloader at 0x0000 before the sketch, and that bootloader
// owns the low SRAM a retained record would live in, so the slave can report
// why it restarted but never how its last run ended.  This half survives
// those resets, already detects every one of them, and has RTC_NOINIT memory
// that outlives its own.  The observer answers what the subject cannot.
//
// NOT INJECTED INTO THE RELAYED SLAVE REPORT, deliberately.  That relay is
// verbatim; a relay that adds a field is a second emitter whose conformance
// nobody checks.  This is the host's own extra, about the link.
static char gSlave[128];

// `built` IS THIS FIRMWARE, not the core it was compiled against.  __DATE__
// and __TIME__ expand in THIS translation unit, which is rebuilt whenever
// the sketch is, so they cannot drift onto a prebuilt artifact's date - the
// failure SPEC.md records, where a board reported September for an image
// compiled in November.
static void buildBuilt(void) {
  snprintf(gBuilt, sizeof(gBuilt), "%s %s", __DATE__, __TIME__);
}

// `image` is which OTA slot is executing and whether it has been confirmed.
// An unconfirmed image is one a reader needs to know about: it is the state
// in which the board reverts on its own, so a capture taken during it may
// not describe the firmware that is running an hour later.
static void buildImage(void) {
  snprintf(gImage, sizeof(gImage), "%s%s",
           otaRunningLabel(),
           otaPendingConfirm() ? " (unconfirmed, reverts on its own)" : "");
}

static void buildUptime(void) {
  const uint32_t s = (uint32_t)(millis() / 1000UL);
  snprintf(gUptime, sizeof(gUptime), "%lud %02lu:%02lu:%02lu",
           (unsigned long)(s / 86400UL), (unsigned long)((s / 3600UL) % 24UL),
           (unsigned long)((s / 60UL) % 60UL), (unsigned long)(s % 60UL));
}

// `reset` is why THIS boot happened; `previous` is why the last run ended.
// The second cannot be derived from the first, because restarting a board to
// fix it destroys the evidence of what broke it - which is the whole reason
// the health layer keeps that record across a reset at all.  Both are COPIED
// here: whoami_info borrows its strings for the duration of a call, but this
// board keeps them for the life of the image.
void whoamiBegin(const char *reset, const char *previous) {
  snprintf(gReset, sizeof(gReset), "%s", reset ? reset : "unknown");
  snprintf(gPrevious, sizeof(gPrevious), "%s",
           previous ? previous : "none recorded");

  gSlave[0] = '\0';          // omitted entirely until somebody sets it

  buildBuilt();
  buildImage();
  buildUptime();

  gInfo.token        = WHOAMI_TOKEN;
  gInfo.unit         = WHOAMI_UNIT;
  gInfo.fw           = CT_BUILD_ID;
  gInfo.project      = WHOAMI_PROJECT;
  gInfo.board        = WHOAMI_BOARD;
  gInfo.built        = gBuilt;
  gInfo.uptime       = gUptime;
  // NOTHING ON THIS BOARD CAN PROVE ITS OWN REPORT.  The API token gates
  // actions, not identity, and hashing it into a report would publish a
  // fingerprint of a secret in an ungated response.  `none` is the honest
  // answer and SPEC.md says it is the common one.
  gInfo.attest       = "none";
  gInfo.speaks       = NULL;      // this core's major only
  gInfo.speaks_count = 0;

  if (whoami_appid_line(gAppid, sizeof(gAppid), &gInfo) < 0) {
    snprintf(gAppid, sizeof(gAppid), "appid      %s fw %s",
             WHOAMI_TOKEN, CT_BUILD_ID);
  }
}

const char *whoamiAppid(void) { return gAppid; }

// COPIED, not borrowed, for the same reason `reset` and `previous` are: the
// caller formats this from RTC_NOINIT values in a header that cannot be
// included twice, so the string it hands over lives on its stack.
void whoamiSetSlave(const char *line) {
  snprintf(gSlave, sizeof(gSlave), "%s", line ? line : "");
}

// WHAT THE OPERATOR NEEDS TOLD AND THE SCHEMA NEVER DEFINED.  A counted
// block: a reader that has never heard of this tag skips exactly two lines
// and carries on, which is what makes an unknown thing a shrug rather than a
// desync.
//
// Nothing here is load-bearing, by rule.  It does not change how any field
// parses and no reader has to act on it.  It is here because a host pulling
// thermal numbers off this board should not have to find out from a document
// that the absolute scale rests on a coefficient nobody measured.
static const char *const kNotes[] = {
  "thermal absolute degC and degC/W rest on a PLACEHOLDER tempco "
  "(textbook, not measured on this device): >=10% systematic. Time "
  "constants are unaffected. See tools/tempco.py.",
  "voltage settling has a step-dependent tail, about 0.02% of the "
  "preceding step with a time constant of minutes. See "
  "docs/noise-floor-2026-11-22.md.",
};

void whoamiReport(whoami_emit_fn emit, void *ctx, int major) {
  if (!emit) return;

  // Only the live values are refreshed, and both are arithmetic on values
  // already in RAM.  Still no flash, no partition walk, no hashing.
  buildUptime();
  buildImage();

  const int rc = whoami_render(emit, ctx, &gInfo, major);

  // 0 is a conformant REFUSAL: the preamble has gone out and the caller must
  // emit nothing further.  -1 means the major is declared but belongs to a
  // body this core does not write; this board declares only its own, so it
  // cannot happen - and if it ever does, emitting nothing is still correct.
  if (rc != 1) return;

  whoami_field(emit, ctx, "hostname", CT_HOSTNAME);
  whoami_field(emit, ctx, "image",    gImage);
  whoami_field(emit, ctx, "reset",    gReset);
  whoami_field(emit, ctx, "previous", gPrevious);
  if (gSlave[0]) whoami_field(emit, ctx, "slave", gSlave);

  whoami_special(emit, ctx, "note.operator", kNotes,
                 sizeof(kNotes) / sizeof(kNotes[0]));

  // HOW EACH IMAGE SLOT HAS BEHAVED - a block rather than a field, because it
  // is one line per app partition and the count of them is a property of the
  // partition table rather than of the schema.  A reader that has never heard
  // of the tag skips exactly that many lines; see whoami_core.h.
  //
  // A BLOCK, ALSO, BECAUSE NOTHING IN IT MAY BE LOAD-BEARING, which is the
  // rule for a special and is true here: `image` already says which slot is
  // running and whether it is confirmed, and that is the field a reader acts
  // on.  This is the history behind it, and no client has to parse it.
  //
  // `slots` WOULD HAVE BEEN THE WRONG NAME.  The relayed slave report uses
  // that label for the number of SMU boards on the I2C bus, so a reader
  // keying on it would find two unrelated meanings across the two halves of
  // one instrument.
  {
    const char *lines[SLOTSTAT_MAX_SLOTS];
    const uint8_t n = slotStatLineCount() > SLOTSTAT_MAX_SLOTS
                        ? (uint8_t)SLOTSTAT_MAX_SLOTS : slotStatLineCount();
    for (uint8_t i = 0; i < n; i++) lines[i] = slotStatLine(i);
    // Built at boot, so reading them here is a pointer copy - the no-I/O-on-
    // the-request-path rule at the top of this file still holds.
    if (n) whoami_special(emit, ctx, "slot.resets", lines, n);
  }
}
