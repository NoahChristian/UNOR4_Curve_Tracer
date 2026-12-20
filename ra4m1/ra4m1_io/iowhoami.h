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

#include "ioreset.h"

// THE REPOSITORY IS THE SOURCE OF THIS, NOT THE COMMAND LINE.  It arrived as
// a -D on one invocation that nothing recorded, so the documented compile
// produced an image reporting a different `fw` than the one on the board and
// no file in here said what the right answer was.  A build id that cannot be
// reproduced from the tree identifies nothing.  The override is kept for a
// one-off test build; the default is what ships.
#ifndef IO_BUILD_ID
#define IO_BUILD_ID "ioreset1"
#endif

// Registered separately from the host's `curvetracer`; see the header.
#define IOWHO_TOKEN   "curvetracer-io"
#define IOWHO_PROJECT "CurveTracer I/O"
#define IOWHO_BOARD   "arduino/renesas_uno/unor4wifi (RA4M1)"

// A short write is not an error here, it is the normal case, and `println`
// discards the fact.  _SerialUSB::write() breaks out of its own loop and
// returns the count so far whenever tud_cdc_write() cannot take more, so the
// tail of a line is dropped with nothing returning false anywhere.  Honor the
// return value and retry the remainder.
//
// BOUNDED, BECAUSE THIS RUNS UNDER A 2 s WATCHDOG.  Giving up after 20 ms a
// line caps the whole report near 280 ms even if the console is wedged, which
// is the right trade: a truncated diagnostic beats a reset that takes the
// outputs down mid-sweep to finish printing one.
#define IOWHO_PUT_TMO_MS 20UL

static void iowhoPut(Print *p, const char *s, size_t n) {
  size_t off = 0;
  uint32_t t0 = millis();
  while (off < n) {
    const size_t w = p->write((const uint8_t *)s + off, n - off);
    if (w) {
      off += w;
      t0 = millis();
      continue;
    }
    if ((uint32_t)(millis() - t0) >= IOWHO_PUT_TMO_MS) return;
    p->flush();
  }
}

// The emit seam: one finished line to whatever stream asked.  The core never
// learns which, which is what lets the same report go to the link and to the
// USB console without a second code path.
static void iowhoEmit(void *ctx, const char *line) {
  Print *p = (Print *)ctx;

  // Exactly the bytes println() would have written, so the host's capture and
  // every stored report stay byte-comparable with the ones taken before this.
  iowhoPut(p, line, strlen(line));
  iowhoPut(p, "\r\n", 2);

  // FLUSH PER LINE, BECAUSE THE WHOLE REPORT NO LONGER FITS IN ONE BUFFER.
  // The core's USB CDC transmit FIFO is 256 bytes (CFG_TUD_CDC_TX_BUFSIZE in
  // the variant's tusb_config.h).  At twelve fields the report was ~290 bytes
  // and got through only because the PC was draining it as it went; adding
  // `reset` and `previous` took it to ~400 and it outran the drain, which
  // arrives as lines spliced into each other and whole fields missing rather
  // than as any kind of error.  Flushing each line keeps at most one line in
  // flight, so the burst size stops mattering.
  //
  // IT COST NOTHING TO FIND AND WOULD HAVE COST A LOT TO MISS.  The link and
  // the host's HTTP relay were carrying the same report perfectly throughout,
  // so every production path said this was fine; only tools/slavetalk.py,
  // which is the documented way to verify this half with no host firmware at
  // all, could see it.  On a HardwareSerial this waits for the shift register
  // instead - about 3 ms for the whole report at 115200, and only when
  // somebody asked for one.
  p->flush();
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
// NOINLINE AND STATIC BUFFERS, for the stack.  Inlined, these buffers sat in
// handleLine()'s frame for every command, and this report already runs on
// top of the vendored core's 784 bytes: the 1 KB main stack peaked at 1,608
// (docs/open-items.md).  Static is safe because nothing re-enters it.
__attribute__((noinline))
static void iowhoReport(Print *out, int major) {
  static char uptime[24];
  static char built[40];
  iowhoUptime(uptime, sizeof(uptime));

  // `built` is THIS firmware.  __DATE__/__TIME__ expand in this translation
  // unit, which is rebuilt whenever the sketch is, so they cannot drift onto
  // a prebuilt artifact's date.
  snprintf(built, sizeof(built), "%s %s", __DATE__, __TIME__);

  static struct whoami_info info;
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
  static char b[48];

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

  // WHY THIS BOOT HAPPENED, LAST, AFTER PRESENT STATE.  The fields above are
  // what this board is doing now; this one is how it got here, which is the
  // host's order as well.
  //
  // THERE IS NO `previous` HERE AND THAT IS DELIBERATE.  The host reports
  // one; this half cannot, because every reset on this chip runs the resident
  // bootloader first and it owns the RAM a retained record would need.
  // ioreset.h records what was built, measured and removed, and the host's
  // `slave` field is where the question went instead.  Emitting an empty or
  // always-"unknown" `previous` to match the host would be worse than the
  // field's absence: a reader comparing two reports learns something from a
  // missing field and nothing from a present one that never says anything.
  static char why[96];
  ioResetText(why, sizeof(why));
  whoami_field(iowhoEmit, (void *)out, "reset", why);
}
