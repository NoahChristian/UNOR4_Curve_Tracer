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

#include "sweep.h"

// Used by the flash_free gate to size a run before starting it.  Measured
// against the real row format below, with room for sign characters and the
// widest plausible values.
#define RUNSTORE_BYTES_PER_ROW   128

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
uint32_t runstoreFreeBytes(void);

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
