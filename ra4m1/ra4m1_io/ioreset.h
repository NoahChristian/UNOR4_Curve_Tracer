/**************************************************************************
ioreset.h - why this half just started
SPDX-License-Identifier: MIT

THE HALF THAT TOUCHES THE HARDWARE COULD NOT SAY WHY IT RESTARTED.  Once
iowhoami.h existed it could say what it was, which left the more useful
question unanswered: a reset erased its own cause, so "it rebooted" stayed an
observation with nothing behind it.  RSTSR0 and RSTSR1 answer it from
silicon, needing no retained RAM and surviving anything short of losing the
rail.

THE FLAGS ARE STICKY, AND THAT IS A TRAP.  Every one is documented in the
device header as "writable only to clear" - so a boot that reads without
clearing reports the union of every cause since the rail came up, and one
watchdog reset makes every later boot claim a watchdog reset for ever.  Read
once, here, then clear.

WHAT THE RA4M1 CAN SAY THAT THE HOST CANNOT.  RSTSR1 carries RPERF, REERF,
BUSSRF, BUSMRF and SPERF - RAM parity, RAM ECC, bus slave and master errors,
and stack-pointer error.  Those are the silent deaths: on the half that owns
the I2C bus, drives the DACs and holds the output lease, a bus fault or a
stack overflow is a plausible thing to have actually happened, and until now
it left no trace at all.

THERE IS DELIBERATELY NO `previous` FIELD HERE, AND THAT IS A MEASUREMENT
RATHER THAN AN OMISSION.  The host reports one, from a record in RTC_NOINIT
memory that outlives its resets.  The equivalent was built here and does not
work on this part:

  * A record was placed in `.noinit`, which the variant's linker script
    declares NOLOAD and places ahead of `.bss`, so startup neither loads nor
    zeroes it.  Verified in the map file rather than assumed - the record
    linked at __noinit_start, below __bss_start__.
  * After a plain reset button press it read back invalid, while the
    cold/warm flag guarding it had survived as warm.  That places the loss in
    the RAM and not in the flag.
  * The cause is structural: the sketch lives at 0x4000 because 0x0000-0x3FFF
    holds Arduino's resident USB bootloader, and EVERY reset runs it before
    the sketch.  It owns the low SRAM any retained record would sit in.  No
    other region is safe either - the top is its stack and the sketch's, the
    middle is `.bss` and the heap - and the linker script that would settle it
    belongs to the Arduino core, not to this repository.

So the question moved to the chip that can answer it.  The host survives this
chip's resets, already detects every one of them from a millis() that went
backwards, and now reports the count and the state at the time as its own
`slave` field.  The observer answers what the subject cannot.  See health.h
on the host side.

A BOOT COUNTER WOULD HAVE HAD THE SAME PROBLEM, and it is worth saying why it
is absent too: a count needs memory across a reset exactly as `previous`
does, so one kept here would have read 1 for ever - a constant wearing a
counter's clothes, which is worse than no field.  It is on the host for the
same reason as the rest.

NO HEAP, NO String, AND THE DECODE IS DEFERRED.  The raw registers are kept -
three bytes - and turned into text only when something asks for a report, so
the common case of nobody asking costs no buffer at all.
 **************************************************************************/
#pragma once

#include <Arduino.h>

static uint8_t  gIoRstsr0 = 0;      // as read, before clearing
static uint16_t gIoRstsr1 = 0;

// Append one cause, '+' separated.  More than one at a time should not happen
// now that they are cleared every boot, but reporting a union is strictly
// better than reporting whichever the decoder happened to test first - a
// reset with two causes is exactly when guessing is worst.
static void ioResetAddCause(char *b, size_t cap, const char *w) {
  const size_t n = strlen(b);
  if (n + 1 >= cap) return;
  snprintf(b + n, cap - n, "%s%s", n ? "+" : "", w);
}

// Call FIRST in setup(), before anything else can clear what it reads.
static void ioResetBegin(void) {
  gIoRstsr0 = R_SYSTEM->RSTSR0;
  gIoRstsr1 = R_SYSTEM->RSTSR1;

  // Clear the causes under the protect register covering the reset block.
  // PRC1, then locked again - leaving it unlocked would let any later stray
  // write to this block land.
  R_SYSTEM->PRCR   = (uint16_t)0xA502;
  R_SYSTEM->RSTSR0 = 0;
  R_SYSTEM->RSTSR1 = 0;
  R_SYSTEM->PRCR   = (uint16_t)0xA500;
}

static void ioResetText(char *buf, size_t cap) {
  char w[80];
  w[0] = '\0';

  if (gIoRstsr0 & (1u << 0))  ioResetAddCause(w, sizeof(w), "poweron");
  if (gIoRstsr0 & (1u << 1))  ioResetAddCause(w, sizeof(w), "lvd0");
  if (gIoRstsr0 & (1u << 2))  ioResetAddCause(w, sizeof(w), "lvd1");
  if (gIoRstsr0 & (1u << 3))  ioResetAddCause(w, sizeof(w), "lvd2");
  if (gIoRstsr0 & (1u << 7))  ioResetAddCause(w, sizeof(w), "deepstandby");
  if (gIoRstsr1 & (1u << 0))  ioResetAddCause(w, sizeof(w), "iwdt");
  if (gIoRstsr1 & (1u << 1))  ioResetAddCause(w, sizeof(w), "wdt");
  if (gIoRstsr1 & (1u << 2))  ioResetAddCause(w, sizeof(w), "software");
  if (gIoRstsr1 & (1u << 8))  ioResetAddCause(w, sizeof(w), "ram_parity");
  if (gIoRstsr1 & (1u << 9))  ioResetAddCause(w, sizeof(w), "ram_ecc");
  if (gIoRstsr1 & (1u << 10)) ioResetAddCause(w, sizeof(w), "bus_slave");
  if (gIoRstsr1 & (1u << 11)) ioResetAddCause(w, sizeof(w), "bus_master");
  if (gIoRstsr1 & (1u << 12)) ioResetAddCause(w, sizeof(w), "stack_error");
  if (gIoRstsr1 & (1u << 13)) ioResetAddCause(w, sizeof(w), "trustzone");
  if (gIoRstsr1 & (1u << 15)) ioResetAddCause(w, sizeof(w), "cache_parity");

  // NO FLAG IS A REAL ANSWER, NOT A FAILURE TO DECODE.  This part has no flag
  // for the reset pin, so a pin reset is exactly the case where every
  // register reads clear - and it is the common one here, because the OTA
  // path resets this chip by holding BOOT low and pulsing reset, and the
  // button on the board does the same thing.  Naming it honestly beats both
  // "unknown" and a guess.
  if (!w[0]) snprintf(w, sizeof(w), "pin or unknown");

  snprintf(buf, cap, "%s", w);
}
