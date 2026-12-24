/**************************************************************************
Run storage on LittleFS - the record IS the file
SPDX-License-Identifier: MIT

A sweep's result is not held in RAM and not returned from the request that
started it.  It is a directory on flash:

    /runs/<id>/meta.json     the plan as accepted, the cal snapshot, verdict
    /runs/<id>/points.csv    one row per point, appended as it is measured

POST /api/sweep therefore answers 202 with a run id, and the result is fetched
separately.  A browser that reloads, sleeps or closes mid-run loses nothing,
and the live chart cannot join two ends of a gap it never observed - it asks
for points after the last sequence number it holds, and the file is the
authority on what exists.

OPEN-APPEND-CLOSE PER ROW, deliberately, rather than holding a handle open for
the minutes a run takes.  A held handle loses the tail of the file on a reset
or a brownout, and the tail is the part that was not yet safe anywhere else.
The cost is one open per point, which against a 1 s point interval is nothing.

ROWS CARRY CODES AS WELL AS SI, which is what makes a stored run
recalibratable later.  Re-deriving volts and amps from a better cal record
needs the raw converter codes; a file holding only the SI values is a
measurement frozen against whatever constants were loaded that day.
 **************************************************************************/
#pragma once

#include <Arduino.h>

#include "link.h"      // LINK_MAX_SLOTS, for the temperature anchor row
#include "sweep.h"

// Used by the flash_free gate to size a run before starting it.
//
// PER CARD, NOT PER ROW.  This was one figure, 128, measured on two-card
// runs whose rows reach 126 characters; a row grows by seven columns per
// card, so on more cards the gate passed runs that could not fit (outside
// review, 2026-12-23).  The common columns (seq, curve, visit, idx, t_ms,
// skew_ms, clamp and their commas) measure about 25 characters; each card
// adds vcmd, v, i, the two codes and the resistance pair, about 52
// measured and 64 with room for signs, wide codes and a resistance in the
// megohms.
#define RUNSTORE_ROW_BASE_BYTES    32
#define RUNSTORE_ROW_CARD_BYTES    64
#define RUNSTORE_BYTES_PER_ROW(nCards) \
  (RUNSTORE_ROW_BASE_BYTES + RUNSTORE_ROW_CARD_BYTES * (uint32_t)(nCards))

#define RUNSTORE_KEEP_RUNS         12

// ONE ROW, N CHANNELS, IN BINDING ORDER.
//
// It carried exactly four measured quantities under transistor names -
// `vbe, ib, vce, ic` - which was two things at once: a ceiling at two cards,
// and a lie for every device that is not a transistor. A diode run filled
// `vbe` and `ib` with its RETURN channel, which is worse than leaving them
// empty because a reader cannot see it.
//
// Channel k here is bind[k] of the plan that produced the run, and the CSV
// header names each by its CARD rather than its position, so a column joins
// to the binding table in meta.json without anyone having to remember the
// order.
typedef struct {
  uint16_t seq;
  uint8_t  curve;
  uint16_t visit;
  uint16_t idx;
  uint32_t t_ms;
  uint8_t  n_ch;
  float    v_cmd[CT_MAX_BIND];
  float    v[CT_MAX_BIND];
  float    i[CT_MAX_BIND];
  int32_t  vcode[CT_MAX_BIND];
  int32_t  icode[CT_MAX_BIND];
  uint32_t skew_ms;
  uint8_t  clamp;
} RunRow;

bool     runstoreBegin(void);
bool     runstoreReady(void);
// Free space.  runstoreFreeBytes() is cached - see the top of runstore.cpp
// for when it refreshes - and is for display.  runstoreFreeBytesNow() walks
// the filesystem every time and is for decisions: the flash_free gate.
uint32_t runstoreFreeBytes(void);
uint32_t runstoreFreeBytesNow(void);

// The filesystem's size, so a reader can say "532 kB of 1.5 MB" rather than
// a free figure with nothing to measure it against.  Free alone cannot tell
// a nearly empty board from a nearly full one.
uint32_t runstoreTotalBytes(void);

// Creates /runs/<id>/ and writes meta.json with verdict null.  Returns the
// run id, or 0 on failure.  A run id is a wall-clock-free monotonic counter
// kept in NVS, so ids do not collide across reboots and do not imply a time
// the board may not know.
uint32_t runstoreOpen(const CtPlan *p);
bool     runstoreRow(uint32_t runId, const RunRow *row);

// ONE TEMPERATURE ANCHOR, INTO ITS OWN FILE.
//
// /runs/<id>/temp.csv, not extra columns on points.csv, and not a block in
// meta.json.  Three reasons, and the middle one is the same reason steps.json
// is a separate file:
//
//  * THE CADENCE IS DIFFERENT.  A temperature sample costs four conversion
//    windows - about 550 ms - against a point's two, so it is taken on a
//    clock rather than per point.  Columns on points.csv would be empty on
//    most rows, and an empty column is read as a missing measurement rather
//    than as one that was never due.
//  * meta.json IS READ, PATCHED AND WRITTEN BACK by runstoreClose() through
//    fixed buffers, where a short read writes a truncated record and nothing
//    downstream notices.  A growing series has no business in that file.
//  * points.csv's COLUMN COUNT DEPENDS ON THE BINDING, and every reduction
//    tool and the chart parse it.  Widening that contract to carry a
//    different quantity at a different rate would break them for no gain.
//
// CODES, NOT DEGREES, for the converters.  The conversion needs one code per
// converter at a known temperature and both calibration EEPROMs are blank, so
// a degree here would carry another unit's initial-value variation.  A ratio
// of codes is already a temperature ratio, which is what a drift figure needs.
typedef struct {
  uint32_t t_ms;              // host millis(), same clock as a point's t_ms
  uint16_t seq;               // the point count when this was taken
  uint8_t  curve;             // which step the run was on
  float    host_c;            // NAN if that sensor did not answer
  uint8_t  slotmask;          // which slots the sample covers
  int32_t  vcode[LINK_MAX_SLOTS];
  int32_t  icode[LINK_MAX_SLOTS];
  uint16_t okmask;            // bit 2s = V plausible, bit 2s+1 = I plausible
  // The coprocessor's die sensor, as codes (LinkMcuTemp in link.h).  mcu_valid
  // false writes empty fields: an older coprocessor image sends no reading.
  bool     mcu_valid, mcu_ok;
  int32_t  mcu_tcode, mcu_refcode, mcu_cal125;
} RunTempRow;

bool     runstoreTempRow(uint32_t runId, const RunTempRow *row);
bool     runstoreClose(uint32_t runId, CtVerdict verdict, const char *why);

// The CSV header, so the file is self-describing and so the writer and the
// reader cannot drift into disagreeing about column order.
// The CSV header for a given plan.  NOT A CONSTANT ANY MORE: the columns
// depend on how many cards the plan bound and which ones, which is the whole
// point of stage 3.  Writes into the caller's buffer and returns its length.
int runstoreCsvHeader(const CtPlan *p, char *b, size_t cap);

uint16_t runstoreRunCount(void);
bool     runstoreRunIdAt(uint16_t i, uint32_t *idOut);
bool     runstoreRemove(uint32_t runId);
void     runstoreRotate(void);
