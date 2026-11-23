// health.h - why the last reboot happened, and what the firmware was doing.
//
// WRITTEN BECAUSE A SWEEP REBOOTED THE HOST THREE TIMES IN FOUR RUNS and the
// console could not say why.  On this board the USB CDC belongs to this chip,
// so a reset takes the port down with it; re-enumeration measured about 15 s,
// while the panic handler prints its backtrace in the first milliseconds.  The
// evidence is therefore gone before anything can be listening, and attaching a
// listener does not help - it is not a question of when you attach.
//
// So the reset has to explain itself AFTER the fact, from the far side:
//
//   - esp_reset_reason() survives the reset by construction and separates the
//     four causes that look identical from outside - brownout, panic, task
//     watchdog, interrupt watchdog - which is the single fact that decides
//     where to look next.  A brownout is a bench problem, a panic is a bug in
//     this firmware, and a watchdog is a starvation problem; nothing else
//     distinguishes them.
//
//   - RTC_NOINIT_ATTR memory survives a software reset, a panic and a
//     watchdog, and is NOT zeroed by the startup code the way .bss is.  So the
//     sequencer's phase and point index can be written there as the sweep
//     advances and READ BACK on the next boot.  That answers "which phase was
//     running when it died" across the reboot, for the cost of a few stores
//     per point and no flash wear at all.  It does not survive a power cycle,
//     which is correct: after a power cycle there is nothing to report.
//
// A MAGIC VALUE GUARDS THE READBACK, and it has to.  RTC_NOINIT memory holds
// whatever the last power-up left there, so without a guard the first boot
// after power-on reports confident nonsense - a phase and a point index that
// were never executed.  That is worse than no diagnostic, because it is a
// plausible one.

#pragma once

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

// For the reset-cause names, which used to be a switch here and are now one
// table in slotstat.cpp.  The counters there need the same eleven causes under
// stable indices, and two lists of the same eleven strings is how `reset` and
// a per-slot count end up disagreeing about what killed the last run.
#include "slotstat.h"

// IT IS A LAYOUT VERSION, NOT JUST A PRESENCE MARKER, AND IT MUST BE BUMPED
// WHENEVER THE RTC_NOINIT SET BELOW CHANGES.  The guard answers "is this
// memory ours"; it cannot answer "does it still mean what it meant", and
// those come apart on exactly one boot: the first one after an OTA that added
// a variable.  The old image left the magic matching, so the new image takes
// the record-is-ours branch and reads words it never wrote.
//
// That is the same plausible-nonsense failure the guard exists to stop,
// arriving through the guard itself.  Adding the slave reboot counters would
// have had the first report after the update claim some arbitrary number of
// slave reboots, with nothing marking it as unreliable.
//
// The cost of a bump is one boot reporting `previous` as "none recorded",
// which is true: the record that existed was written to a different layout.
// 0xC0FFEE11 -> 0xC0FFEE12 when the slave fields were added.
#define HEALTH_MAGIC 0xC0FFEE12UL

// Deliberately NOT static: RTC_NOINIT_ATTR on a static would still work, but
// these are state of the whole image rather than of one translation unit.
RTC_NOINIT_ATTR uint32_t gHealthMagic;
RTC_NOINIT_ATTR uint8_t  gHealthPhase;
RTC_NOINIT_ATTR uint16_t gHealthPoint;
RTC_NOINIT_ATTR uint32_t gHealthRunId;
RTC_NOINIT_ATTR uint32_t gHealthHeap;
RTC_NOINIT_ATTR uint32_t gHealthUpMs;

// WHICH CALL IN loop() WAS EXECUTING.  The sequencer phase alone was not
// enough and the first reading of it was nearly misread: a phase is recorded
// AFTER seqPump() returns, so a recorded phase names the state the sequencer
// was left in, not the code that was running.  seqPump() is one of six calls
// in the pass, and a panic in any of the other five would carry the same
// phase - which is how a parser fault could be read as a sequencer fault.
//
// One store before each call removes the ambiguity for about two instructions
// of cost.
RTC_NOINIT_ATTR uint8_t  gHealthStage;

#define HEALTH_STAGE_NONE    0
#define HEALTH_STAGE_HTTP    1
#define HEALTH_STAGE_OTA     2
#define HEALTH_STAGE_WIFI    3
#define HEALTH_STAGE_MDNS    4
#define HEALTH_STAGE_LINK    5
#define HEALTH_STAGE_SEQ     6
#define HEALTH_STAGE_TAIL    7

// THE SLAVE'S HISTORY, KEPT HERE BECAUSE THE SLAVE CANNOT KEEP IT.
//
// The RA4M1 can say why it restarted - its reset-status registers are in
// silicon - but not how its last run ended, because that needs memory
// outliving a reset and it has none available: every reset there runs the
// resident bootloader at 0x0000 before the sketch, and that bootloader owns
// the low SRAM a retained record would sit in.  Measured, not assumed: a
// record in `.noinit` was read back empty after a plain reset button press
// while the warm-start flag it was guarded by survived, which places the loss
// in RAM rather than in the flag.
//
// So the observer answers it.  This half survives the slave's resets, already
// detects every one of them from a millis() that went backwards, and keeps
// this in the same RTC_NOINIT memory that outlives its own resets - so the
// count is not lost when this chip restarts either.
//
// A POWER CYCLE CLEARS IT, and that is right: the count is "reboots since the
// rail came up", which is the question worth asking.  Two boards that have
// both been up for a week and differ by thirty slave reboots are not in the
// same condition, and nothing else on this instrument would have said so.
RTC_NOINIT_ATTR uint32_t gSlaveBoots;
RTC_NOINIT_ATTR uint32_t gSlavePrevUpMs;   // its uptime at its last ping
RTC_NOINIT_ATTR uint8_t  gSlavePrevEn;     // what IT said was live, not what
                                           // this side had asked for
RTC_NOINIT_ATTR uint16_t gSlavePrevPoint;
RTC_NOINIT_ATTR uint32_t gSlavePrevRunId;

// Snapshot of the above as it was on the PREVIOUS boot, taken once in
// healthBegin() before the live copies start being overwritten.  Without this
// the readback would be destroyed by the first point of the next run - the
// classic case of a diagnostic that erases the thing it is reporting.
static uint8_t  gHealthPrevPhase  = 0;
static uint16_t gHealthPrevPoint  = 0;
static uint32_t gHealthPrevRunId  = 0;
static uint32_t gHealthPrevHeap   = 0;
static uint32_t gHealthPrevUpMs   = 0;
static uint8_t  gHealthPrevStage  = 0;
static bool     gHealthPrevValid  = false;

static const char *healthStageName(uint8_t s) {
  switch (s) {
    case HEALTH_STAGE_HTTP: return "http";
    case HEALTH_STAGE_OTA:  return "ota";
    case HEALTH_STAGE_WIFI: return "wifi";
    case HEALTH_STAGE_MDNS: return "mdns";
    case HEALTH_STAGE_LINK: return "link";
    case HEALTH_STAGE_SEQ:  return "sweep";
    case HEALTH_STAGE_TAIL: return "tail";
    default:                return "none";
  }
}

// Longest single loop() pass since boot, in microseconds.  A task watchdog
// fires after seconds of starvation, so a loop that has ever taken hundreds of
// milliseconds is the suspect whether or not it was the one that tripped.
static uint32_t gHealthLoopMaxUs = 0;
static uint32_t gHealthLoopMarkUs = 0;

// The same eleven names this always emitted, now read from the one table
// rather than from a switch of its own.  The mapping moved rather than
// changed: every string here is byte-identical to what it was, because they
// appear in `reset`, in every captured whoami report, and in the README.
static const char *healthResetName(void) {
  return slotStatCauseName(slotStatCauseNow());
}

// Call once, early in setup(), BEFORE anything starts a sweep.
static void healthBegin(void) {
  const esp_reset_reason_t r = esp_reset_reason();

  // A power-on clears the slate: RTC_NOINIT content from before the power cut
  // is not ours and must not be reported as though it were.
  if (r == ESP_RST_POWERON || gHealthMagic != HEALTH_MAGIC) {
    gHealthPrevValid = false;

    // The slave's count lives in the same unguarded memory, so it has to be
    // initialized on exactly the same condition.  Leaving it out would let a
    // cold boot report whatever those four words happened to hold as a reboot
    // count, which is the failure HEALTH_MAGIC exists to prevent - one field
    // short of covering everything it guards.
    gSlaveBoots     = 0;
    gSlavePrevUpMs  = 0;
    gSlavePrevEn    = 0;
    gSlavePrevPoint = 0;
    gSlavePrevRunId = 0;
  } else {
    gHealthPrevValid = true;
    gHealthPrevPhase = gHealthPhase;
    gHealthPrevPoint = gHealthPoint;
    gHealthPrevRunId = gHealthRunId;
    gHealthPrevHeap  = gHealthHeap;
    gHealthPrevUpMs  = gHealthUpMs;
    gHealthPrevStage = gHealthStage;
  }

  gHealthMagic = HEALTH_MAGIC;
  gHealthPhase = 0;
  gHealthPoint = 0;
  gHealthRunId = 0;
  gHealthHeap  = 0;
  gHealthUpMs  = 0;
  gHealthStage = HEALTH_STAGE_NONE;

  USBSerial.print("[health] reset reason: ");
  USBSerial.println(healthResetName());
  if (gHealthPrevValid) {
    USBSerial.print("[health] previous image died in ");
    USBSerial.print(healthStageName(gHealthPrevStage));
    USBSerial.print(", sweep phase ");
    USBSerial.print(gHealthPrevPhase);
    USBSerial.print(" at point ");
    USBSerial.print(gHealthPrevPoint);
    USBSerial.print(" of run ");
    USBSerial.print(gHealthPrevRunId);
    USBSerial.print(", free heap ");
    USBSerial.print(gHealthPrevHeap);
    USBSerial.print(" B, up ");
    USBSerial.print(gHealthPrevUpMs / 1000UL);
    USBSerial.println(" s");
  }
}

// The previous boot's ending, as one line, for anything that needs it as a
// string rather than as printed output.
//
// THIS HEADER IS SINGLE-TRANSLATION-UNIT BY CONSTRUCTION: the RTC_NOINIT
// globals above are definitions, not declarations, so a second .cpp that
// includes it fails to link with "multiple definition".  That is why a
// caller which wants these values gets them through a function and a buffer
// rather than by including this file.
static void healthPreviousSummary(char *buf, size_t cap) {
  if (!buf || !cap) return;
  if (!gHealthPrevValid) {
    snprintf(buf, cap, "none recorded");
    return;
  }
  // "last seen in", NOT "died in".  This record says where the previous
  // image WAS, and nothing here knows why it stopped: an OTA reboot and a
  // panic leave identical marks, because the mark is written continuously
  // and the ending is not written at all.  The whoami report pairs this with
  // `reset`, which does distinguish them - software against panic - so the
  // two fields together are informative and neither has to guess.
  //
  // It said "died in" until a report served it to a host, claiming a death
  // for an image that had finished its run and been deliberately replaced.
  // (healthBegin()'s console line above still says "died"; it is the same
  // overstatement, left alone here only because this change is about the
  // served field.)
  snprintf(buf, cap,
           "last seen in %s, sweep phase %u at point %u of run %lu, up %lu s",
           healthStageName(gHealthPrevStage),
           (unsigned)gHealthPrevPhase, (unsigned)gHealthPrevPoint,
           (unsigned long)gHealthPrevRunId,
           (unsigned long)(gHealthPrevUpMs / 1000UL));
}

// Call when linkTakeSlaveReboot() reports one.  `upMs` is the slave's own
// millis() at its last ping and `enMask` what it last echoed as live, both
// read before the link is re-seeded - after that they describe the new run.
static void healthSlaveRebooted(uint32_t upMs, uint8_t enMask) {
  gSlaveBoots++;
  gSlavePrevUpMs  = upMs;
  gSlavePrevEn    = enMask;

  // THE HOST'S SWEEP POSITION WHEN IT NOTICED, WHICH IS NOT QUITE WHEN IT
  // HAPPENED.  A reboot is detected at the next ping, up to LINK_PING_MS
  // later, so this names where this side had got to rather than the exact
  // point the slave died on.  Said plainly in the reported string too - a
  // field that implies more precision than it has is worse than a coarser
  // one that admits it.
  gSlavePrevPoint = gHealthPoint;
  gSlavePrevRunId = gHealthRunId;
}

// The slave's history as one line, for the whoami report.  Same buffer-and-
// function seam as healthPreviousSummary(), for the same single-TU reason.
static void healthSlaveSummary(char *buf, size_t cap) {
  if (!buf || !cap) return;

  // NO REBOOTS IS A RESULT, NOT A MISSING VALUE.  "none seen" and a field
  // that is absent because nobody looked are different states, and only the
  // first is worth reading.
  if (!gSlaveBoots) {
    snprintf(buf, cap, "no reboots seen since this host powered up");
    return;
  }

  char outs[20];
  if (gSlavePrevEn) {
    // The one that is not merely diagnostic.  A reset does not reach the SMU
    // boards: their DACs hold whatever they were last given, so a slave that
    // went while outputs were live left a DUT biased with nobody watching
    // until its setup() safed everything.  Nothing else records that.
    snprintf(outs, sizeof(outs), "ARMED 0x%02X", (unsigned)gSlavePrevEn);
  } else {
    snprintf(outs, sizeof(outs), "safe");
  }

  snprintf(buf, cap,
           "%lu reboot(s) seen; last after %lu s up, outputs %s, "
           "host near point %u of run %lu",
           (unsigned long)gSlaveBoots,
           (unsigned long)(gSlavePrevUpMs / 1000UL), outs,
           (unsigned)gSlavePrevPoint, (unsigned long)gSlavePrevRunId);
}

// Call from the sweep pump, every pass.  Cheap on purpose: six stores to RTC
// memory, no formatting and no flash.
static void healthMark(uint8_t phase, uint16_t point, uint32_t runId) {
  gHealthPhase = phase;
  gHealthPoint = point;
  gHealthRunId = runId;
  gHealthHeap  = (uint32_t)ESP.getFreeHeap();
  gHealthUpMs  = millis();
}

// Call at the top and bottom of loop() to time one pass.
static inline void healthStage(uint8_t s) { gHealthStage = s; }

static void healthLoopIn(void)  { gHealthLoopMarkUs = micros(); }
static void healthLoopOut(void) {
  const uint32_t d = micros() - gHealthLoopMarkUs;
  if (d > gHealthLoopMaxUs) gHealthLoopMaxUs = d;
}

// Returns the length written, or a value >= cap if it did not fit, matching
// snprintf's contract so the caller's existing truncation check still works.
// Written as two plain steps rather than one nested expression: the clever
// version mixed snprintf return values with strlen() of a buffer that may have
// been truncated, which is exactly the arithmetic that goes wrong only in the
// case the check exists to catch.
static int healthJson(char *b, size_t cap) {
  // stack_min is the LOW WATER MARK of this task's stack, in bytes: the least
  // headroom it has ever had, not what is free now.  It is the number that
  // decides the stack-overflow hypothesis, because an overflow is a momentary
  // excursion and an instantaneous reading would miss it by construction.  A
  // panic with this in the hundreds is an overflow; the same panic with it in
  // the thousands is not, and the difference is not otherwise observable.
  int n = snprintf(b, cap,
    "{\"reset\":\"%s\",\"loop_max_us\":%lu,\"stack_min\":%lu,"
    "\"heap_free\":%lu,\"heap_min\":%lu,\"heap_block\":%lu,\"prev\":",
    healthResetName(), (unsigned long)gHealthLoopMaxUs,
    (unsigned long)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)),
    (unsigned long)ESP.getFreeHeap(),
    (unsigned long)ESP.getMinFreeHeap(),
    (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  if (n < 0 || (size_t)n >= cap) return n;

  if (!gHealthPrevValid) {
    n += snprintf(b + n, cap - n, "null}");
  } else {
    n += snprintf(b + n, cap - n,
      "{\"stage\":\"%s\",\"phase\":%u,\"point\":%u,\"run_id\":%lu,"
      "\"heap_free\":%lu,\"up_ms\":%lu}}",
      healthStageName(gHealthPrevStage),
      (unsigned)gHealthPrevPhase, (unsigned)gHealthPrevPoint,
      (unsigned long)gHealthPrevRunId, (unsigned long)gHealthPrevHeap,
      (unsigned long)gHealthPrevUpMs);
  }
  return n;
}
