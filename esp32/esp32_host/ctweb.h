/**************************************************************************
HTTP surface: status, manual force, sweeps, stored runs
SPDX-License-Identifier: MIT

POST /api/sweep ANSWERS 202 WITH A RUN ID AND NEVER THE RESULT.  The result is
a resource on flash, fetched separately.  That is what lets the live chart be
honest: it asks for points after the last sequence number it holds, so a
browser that reloaded, slept or was closed mid-run resumes exactly where the
file is rather than drawing a line across a gap it never observed.

A GATE VERDICT IS AN ANSWER, NOT A FAILED REQUEST.  /api/sweep/dryrun returns
200 with {"pass":false,...} - it did what was asked.  /api/sweep itself returns
422 when the plan parses but a gate refuses it, and 400 only when the request
is malformed.  Conflating those two makes a refusal indistinguishable from a
typo in the client.

NO String IN A RESPONSE PATH.  Every body is snprintf into a fixed buffer with
its truncation checked, and the long ones are streamed in chunks.  A run's CSV
can be hundreds of kilobytes against a heap that has to survive a sweep
lasting minutes.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include <LittleFS.h>
#include <WebServer.h>

#include "hwtoken.h"
#include "whoami.h"
#include "link.h"
#include "otaweb.h"
#include "runstore.h"
#include "sweep.h"
#include "ctres.h"
#include "wave.h"

#ifndef CTWEB_POLL_MS
// The client takes its cadence from the server rather than choosing one.  A
// point costs about a second, so polling faster buys nothing and costs the
// sweep its loop time.
#define CTWEB_POLL_MS 2000
#endif

static WebServer *gCtSrv = nullptr;

/* ------------------------------------------------------------- helpers --- */

static bool ctTokenOk(void) {
  return gCtSrv->hasArg("token") && hwTokenOk(gCtSrv->arg("token"));
}

static void ctDeny(void) {
  gCtSrv->send(403, "application/json", "{\"err\":\"token\"}");
}

// snprintf with the truncation actually checked.  A truncated JSON body is
// not a shorter answer, it is an unparseable one, and the browser reports it
// as a parse error that points at the client instead of at the server.
static void ctSendJson(int code, const char *buf, int n, size_t cap) {
  if (n <= 0 || (size_t)n >= cap) {
    gCtSrv->send(500, "application/json",
                 "{\"err\":\"response truncated\"}");
    return;
  }
  gCtSrv->send(code, "application/json", buf);
}

static float ctArgF(const char *name, float dflt) {
  if (!gCtSrv->hasArg(name)) return dflt;
  return gCtSrv->arg(name).toFloat();
}

static long ctArgI(const char *name, long dflt) {
  if (!gCtSrv->hasArg(name)) return dflt;
  return gCtSrv->arg(name).toInt();
}

// Parse "0.600,0.620,0.640" into the plan's Vbe list.  Returns the count, or
// 0 if nothing parsed - the caller treats 0 as "leave the default", never as
// "an empty sweep", because an empty axis is a plan that would run no points
// and report success.
// Stores at most cap values but COUNTS EVERY ONE, so a caller can tell a list
// that was too long from one that fit.  It used to stop at cap, and a request
// for 10 base voltages ran 8 curves with nothing said (outside review,
// 2026-12-23); ctPlanArgsOk() now refuses that list instead.
static uint8_t ctParseVbeList(const String &s, float *out, uint8_t cap) {
  uint8_t n = 0;
  int i = 0;
  while (i < (int)s.length() && n < 255) {
    int c = s.indexOf(',', i);
    if (c < 0) c = s.length();
    String tok = s.substring(i, c);
    tok.trim();
    if (tok.length()) {
      if (n < cap) out[n] = tok.toFloat();
      n++;
    }
    i = c + 1;
  }
  return n;
}

// EVERY ARGUMENT THE PLAN ROUTES ACCEPT, and nothing else is tolerated.
//
// WHY REFUSING BEATS IGNORING, and the reason is asymmetric rather than
// tidiness.  Until 2026-11-24 an unrecognized argument was dropped in
// silence, so a MISSPELLED CURRENT LIMIT ran at the STORED limit - which may
// be higher than the one that was asked for.  No gate can catch that, because
// every gate sees the value that was actually loaded and that value is
// perfectly legal; the request that wanted something safer is the only
// evidence, and it had already been discarded.
//
// It was found by making the mistake: a run was started with `ilim_coll_a`
// and `ilim_base_a`, which are the struct and JSON field names rather than
// the accepted argument names `ilim_c` and `ilim_b`.  Both were dropped and
// the run used the stored limits.  They happened to match, so that run is the
// one that was intended - by luck.  See docs/anchor-temp-2026-11-24.md.
//
// A typo that WIDENS a limit cannot announce itself.  That is the whole
// argument, and it is why this is a refusal rather than a warning.
//
// KEEP THIS LIST IN STEP WITH ctPlanFromArgs() BELOW.  A name read there and
// missing here is refused and the field becomes unreachable; a name here and
// not read there is accepted and silently does nothing - the very failure
// this exists to stop.  tools/planargcheck.py compares this list,
// ctPlanFromArgs() and web/app.js's planParams() on every commit, and
// refuses one where they differ.  It finds the route arguments that are not
// plan fields by the "Not plan fields" comment below, so keep that comment.
static const char *const kCtPlanArgs[] = {
  "base_s", "cool_ms", "cool_per_w_ms", "hold_power", "ilim_b", "ilim_c",
  "mclass", "n_samples", "n_vce", "noise_v", "order", "p_max_w", "relax_s",
  "selflin_ilim", "settle_ms", "slot_base", "slot_coll", "step_s", "vbe",
  "vce_break", "vce_low", "vce_max", "vce_min", "vce_n_low", "vce_sweep",
  // Not plan fields, but legitimately sent to these routes.
  "token",      // every gated route
  "clear",      // POST /api/sweep/defaults?clear=yes
};

// Copies the first argument that is not in the list above into `out`, and
// returns true if there was one.
//
// A BUFFER, NOT A POINTER, because WebServer::argName() returns a String BY
// VALUE.  The obvious `return gCtSrv->argName(i).c_str();` hands back a
// pointer into a temporary that is destroyed at the end of that expression -
// it would usually print the right thing, which is the worst kind of wrong.
static bool ctUnknownPlanArg(char *out, size_t cap) {
  for (int i = 0; i < gCtSrv->args(); i++) {
    const String name = gCtSrv->argName(i);
    bool known = false;
    for (size_t k = 0; k < sizeof(kCtPlanArgs) / sizeof(kCtPlanArgs[0]); k++) {
      if (name == kCtPlanArgs[k]) { known = true; break; }
    }
    if (!known) {
      snprintf(out, cap, "%s", name.c_str());
      return true;
    }
  }
  return false;
}

// 400, NOT 422.  The convention here is that 422 means a plan which parsed
// and then failed a gate - it carries `gate` and `why` so the refusal names
// the rule it broke.  An argument nobody can read is not a plan that failed a
// rule; it is a request that could not be understood, which is what 400 is
// for and what malformed JSON already returns.
static bool ctPlanArgsOk(void) {
  // A BASE LIST LONGER THAN THE PLAN HOLDS, refused for the same reason as an
  // unknown argument: the curves past the eighth would be dropped in silence.
  // Shaped as a gate refusal, so both pages report it as one.
  if (gCtSrv->hasArg("vbe")) {
    float tmp[SEQ_MAX_CURVES];
    const uint8_t nv = ctParseVbeList(gCtSrv->arg("vbe"), tmp, SEQ_MAX_CURVES);
    if (nv > SEQ_MAX_CURVES) {
      char b[160];
      const int n = snprintf(b, sizeof(b),
        "{\"pass\":false,\"gate\":\"curve_count\",\"why\":\"vbe lists %u "
        "values; the limit is %d curves\"}", (unsigned)nv, SEQ_MAX_CURVES);
      ctSendJson(422, b, n, sizeof(b));
      return false;
    }
  }

  char bad[40] = "";
  if (!ctUnknownPlanArg(bad, sizeof(bad))) return true;

  // The offending name is echoed, and it is ATTACKER-SUPPLIED TEXT going into
  // a JSON string - so the quote, backslash and control characters that would
  // break the document out of its own field are dropped rather than escaped.
  // Dropping is the right call here because the name is only ever an aid to
  // spotting a typo: a mangled echo of a nonsense argument is still useful,
  // where a reply that will not parse is not.
  for (char *q = bad; *q; q++) {
    if (*q == '"' || *q == '\\' || (unsigned char)*q < 0x20) *q = '?';
  }

  char b[200];
  const int n = snprintf(b, sizeof(b),
                         "{\"err\":\"unknown argument\",\"arg\":\"%s\","
                         "\"why\":\"refused rather than ignored: a dropped "
                         "limit would run at the stored one\"}", bad);
  ctSendJson(400, b, n, sizeof(b));
  return false;
}

static bool ctPlanFromArgs(CtPlan *p) {
  seqPlanDefaults(p);

  p->slot_base   = (uint8_t)ctArgI("slot_base", p->slot_base);
  p->slot_coll   = (uint8_t)ctArgI("slot_coll", p->slot_coll);
  p->vce_min     = ctArgF("vce_min", p->vce_min);
  p->vce_max     = ctArgF("vce_max", p->vce_max);
  p->n_vce       = (uint8_t)ctArgI("n_vce", p->n_vce);
  p->ilim_coll_a = ctArgF("ilim_c", p->ilim_coll_a);
  p->ilim_base_a = ctArgF("ilim_b", p->ilim_base_a);
  p->order       = (uint8_t)ctArgI("order", p->order);
  p->settle_ms   = (uint32_t)ctArgI("settle_ms", (long)p->settle_ms);
  p->cool_ms     = (uint32_t)ctArgI("cool_ms", (long)p->cool_ms);
  p->cool_per_w_ms = (uint32_t)ctArgI("cool_per_w_ms", (long)p->cool_per_w_ms);
  p->vce_sweep   = (uint8_t)ctArgI("vce_sweep", p->vce_sweep);
  p->vce_break   = ctArgF("vce_break", p->vce_break);
  p->vce_n_low   = (uint8_t)ctArgI("vce_n_low", p->vce_n_low);

  // An unstated split means half the points below the break.  Filled HERE,
  // where the plan is built, rather than left to the grid: the gate checks
  // this field and /api/sweep/plan reports it, so a value invented later would
  // be one the caller was never shown and the dry run never checked.
  //
  // THROUGH seqVceNLow(), not a second copy of the expression.  The wrapper
  // resolves the same field when it builds a step's grid, and the two have to
  // agree or the gate approves one split while the engine runs another.
  p->vce_n_low = seqVceNLow(p);
  p->p_max_w     = ctArgF("p_max_w", p->p_max_w);

  // The measurement class, and the fields only it uses.  Parsed for every
  // plan rather than switched on mclass: a field the caller set and the gate
  // then checked is one /api/sweep/plan can report back, which is what makes
  // a dry run a statement about the plan that will actually run.
  p->mclass      = (uint8_t)ctArgI("mclass", p->mclass);
  p->vce_low     = ctArgF("vce_low", p->vce_low);
  p->base_s      = (uint32_t)ctArgI("base_s", (long)p->base_s);
  p->step_s      = (uint32_t)ctArgI("step_s", (long)p->step_s);
  p->relax_s     = (uint32_t)ctArgI("relax_s", (long)p->relax_s);
  p->hold_power  = (uint8_t)ctArgI("hold_power", p->hold_power);
  p->n_samples   = (uint16_t)ctArgI("n_samples", p->n_samples);
  p->noise_v     = ctArgF("noise_v", p->noise_v);
  p->selflin_ilim_a = ctArgF("selflin_ilim", p->selflin_ilim_a);

  if (gCtSrv->hasArg("vbe")) {
    float tmp[SEQ_MAX_CURVES];
    const uint8_t n = ctParseVbeList(gCtSrv->arg("vbe"), tmp, SEQ_MAX_CURVES);
    // n counts every value; past the limit ctPlanArgsOk() has refused the
    // request, and copying n of them would overrun both arrays.
    if (n && n <= SEQ_MAX_CURVES) {
      for (uint8_t i = 0; i < n; i++) p->vbe[i] = tmp[i];
      p->n_vbe = n;
    }
  }

  // LAST, AND AFTER EVERYTHING IT READS.  The bindings are derived from the
  // class, the two named slots and the compliance fields, so deriving them
  // earlier would capture whatever those held before the caller's arguments
  // landed - and the gates would then check a binding list that does not
  // describe the plan about to run.
  seqBindDerive(p);
  return true;
}

/* -------------------------------------------------------------- status --- */

static void ctStatusBody(char *b, size_t cap, int *nOut) {
  const CtPlan *p = seqPlan();
  *nOut = snprintf(b, cap,
    "{\"link\":{\"up\":%s,\"slots\":%u,\"mask\":%u,\"en_mask\":%u,"
    "\"safe_unacked\":%u,\"note\":\"%s\"},"
    "\"sweep\":{\"running\":%s,\"phase\":%u,\"run_id\":%lu,"
    "\"done\":%u,\"total\":%u,\"elapsed_ms\":%lu,\"cool_max_ms\":%lu,"
    "\"verdict\":\"%s\",\"why\":\"%s\"},"
    "\"ota\":{\"running\":\"%s\",\"pending_confirm\":%s,"
    "\"confirm_remaining_ms\":%lu},"
    "\"token_configured\":%s,\"image_matches_board\":%s,"
    "\"fs\":{\"free\":%lu,\"runs\":%u},"
    "\"plan\":{\"slot_base\":%u,\"slot_coll\":%u,\"n_vbe\":%u,"
    "\"vce_min\":%.4f,\"vce_max\":%.4f,\"n_vce\":%u},"
    "\"poll_ms\":%d}",
    linkUp() ? "true" : "false", linkSlotCount(), linkSlotMask(),
    linkEnableMask(), linkSafeUnacked(),
    linkLastNote(),
    seqRunning() ? "true" : "false", (unsigned)seqPhase(),
    (unsigned long)seqRunId(), seqPointsDone(), seqPointsTotal(),
    (unsigned long)seqElapsedMs(), (unsigned long)seqCoolMaxSeenMs(),
    seqVerdictName(seqVerdict()), seqWhy(),
    otaRunningLabel(), otaPendingConfirm() ? "true" : "false",
    (unsigned long)otaConfirmRemainingMs(),
    hwTokenConfigured() ? "true" : "false",
    hwTokenImageMatchesBoard() ? "true" : "false",
    (unsigned long)runstoreFreeBytes(), runstoreRunCount(),
    p->slot_base, p->slot_coll, p->n_vbe,
    (double)p->vce_min, (double)p->vce_max, p->n_vce,
    CTWEB_POLL_MS);

  // Temperature rides along for the same reason health does: it is only
  // useful to whoever is already watching a run, and the question it answers
  // - did anything get warmer while that was going - is asked of a series of
  // status polls rather than of one reading.
  if (*nOut > 0 && *nOut < (int)cap - 1) {
    (*nOut)--;                                  // drop the closing '}'
    *nOut += snprintf(b + *nOut, cap - *nOut, ",\"temp\":");
    if (*nOut > 0 && *nOut < (int)cap) {
      // thermLatestJson(), not dieTempJson(): the status block now carries
      // the newest sample from the trend ring, which includes the four
      // converter dies as codes.  The host's own die is still in there under
      // the same key it has always had, so a client written against the old
      // shape keeps working.
      *nOut += thermLatestJson(b + *nOut, cap - *nOut);
      if (*nOut > 0 && *nOut < (int)cap) {
        *nOut += snprintf(b + *nOut, cap - *nOut, "}");
      }
    }
  }

  // Health goes on /api/status rather than an endpoint of its own because the
  // reset reason is only useful to whoever is already watching a sweep, and a
  // diagnostic that has to be asked for separately is one nobody asks for.
  // Appended by rewriting the closing brace, so the block above stays a single
  // snprintf whose truncation check still covers it.
  if (*nOut > 0 && *nOut < (int)cap - 1) {
    (*nOut)--;                                  // drop the closing '}'
    *nOut += snprintf(b + *nOut, cap - *nOut, ",\"health\":");
    if (*nOut > 0 && *nOut < (int)cap) {
      *nOut += healthJson(b + *nOut, cap - *nOut);
      if (*nOut > 0 && *nOut < (int)cap) {
        *nOut += snprintf(b + *nOut, cap - *nOut, "}");
      }
    }
  }
}

/* --------------------------------------------------- streamed run data --- */

// Stream a stored run's CSV, or its points as JSON, in chunks.
//
// LINE-WISE, NOT BLOCK-WISE, and that is the whole point.  A block boundary
// falls in the middle of a row, and a client that assembles blocks as text
// then splits on newlines gets one torn row per chunk - which parses as a row
// with the wrong number of columns and lands on the chart as a spike.  Whole
// lines only.
static void ctStreamRun(uint32_t id, bool asJson, uint16_t fromSeq) {
  char path[72];
  snprintf(path, sizeof(path), "/runs/%lu/points.csv", (unsigned long)id);

  File f = LittleFS.open(path, FILE_READ);
  if (!f) {
    gCtSrv->send(404, "application/json", "{\"err\":\"no such run\"}");
    return;
  }

  gCtSrv->setContentLength(CONTENT_LENGTH_UNKNOWN);
  gCtSrv->send(200, asJson ? "application/json" : "text/csv", "");

  if (asJson) gCtSrv->sendContent("{\"run_id\":");
  if (asJson) {
    char h[48];
    snprintf(h, sizeof(h), "%lu,\"points\":[", (unsigned long)id);
    gCtSrv->sendContent(h);
  }

  // STATIC, NOT ON THE STACK, and this is a fix rather than a style choice.
  // 4 KB of automatic storage in this frame, on top of the ~3 KB that
  // runstoreClose() puts in a frame beside it, drove the Arduino loop task's
  // 8 KB stack down to 104 BYTES of headroom and tripped the canary - which
  // surfaces as esp_reset_reason() == PANIC with no backtrace reachable,
  // because the USB CDC belongs to this chip and goes down with it.  Measured
  // by `stack_min` in health.h; see docs/host-reboot-2026-11-21.md.
  //
  // Static is safe here SPECIFICALLY because WebServer is synchronous and
  // every handler runs on the loop task: there is no second caller, so there
  // is nothing to race with and no reentrancy to protect against.  That is a
  // property of this server, not a general license - an async server would
  // make this a shared-buffer bug instead of a fix.
  // Room for eight cards: a row grows by about 68 characters per card with
  // its resistance pair, so 192 held two and would have split a three-card
  // row into two garbage lines.
  static char line[768];
  static char out[4096];
  size_t outN = 0;
  bool first = true;
  bool header = true;

  // Filled from the header line; see the comment where it is read.
  bool legacy = false;
  int  hdrCards[CT_MAX_BIND];
  uint8_t hdrN = 0;
  for (uint8_t k = 0; k < CT_MAX_BIND; k++) hdrCards[k] = -1;

  while (f.available()) {
    const int got = f.readBytesUntil('\n', line, sizeof(line) - 1);
    if (got <= 0) break;
    line[got] = '\0';

    // THE HEADER IS READ, NOT SKIPPED, because it is what says which shape
    // this file is.  A record-3 file names one column group per card; a file
    // written before it has fixed transistor columns in a DIFFERENT order -
    // two commanded volts together, then four measurements, then four codes.
    //
    // Both happen to have 17 columns for two cards, so a parser that counted
    // columns and did not look at names would read a legacy row as
    // (vbe_cmd, vce_cmd, vbe, ib, vce) for channel 0 and plot it. Garbage
    // that charts. The names are the only thing that tells them apart.
    if (header) {
      header = false;
      if (!asJson) { /* keep it: the CSV is served verbatim */ }
      else {
        legacy = (strstr(line, "vbe_cmd") != NULL);
        if (!legacy) {
          const char *q = line;
          while (hdrN < CT_MAX_BIND && (q = strstr(q, "_vcmd")) != NULL) {
            const char *s = q;
            while (s > line && s[-1] != ',') s--;
            if (*s == 'c') hdrCards[hdrN++] = (int)strtol(s + 1, NULL, 10);
            q += 5;
          }
        }
        continue;
      }
    }

    if (!asJson) {
      if (outN + got + 1 >= sizeof(out)) {
        gCtSrv->sendContent(out, outN);
        outN = 0;
      }
      memcpy(out + outN, line, got);
      outN += got;
      out[outN++] = '\n';
      continue;
    }

    // JSON: a view of the CSV, reshaped into one channel array per row so the
    // chart does not have to know how many cards a run used.
    //
    // COLUMN-COUNTED RATHER THAN sscanf'd AGAINST A FIXED FORMAT. The old
    // parser demanded exactly 17 fields in one spelling, which is precisely
    // what stops a record format from ever changing. This splits on commas
    // and uses the count, so it reads BOTH shapes: the five-per-card layout
    // written from record 3, and the fixed transistor columns written before
    // it - which are still on this board and still have to render.
    // EVERY FIELD COUNTED, AN EMPTY ONE AS NaN.  Since 2026-12-18 each row
    // ends with two resistance columns per card, after skew_ms and clamp -
    // added within record version 4, without a version bump, which is why
    // the header and not the version decides how a row is read -
    // and they are empty where no resistance could be computed.  The parser
    // used to stop at the first empty field and then judge the row by how
    // many it had read: a row whose cards all had a resistance came to
    // 7 + 7n fields, failed the 7 + 5n test, and was dropped - the chart
    // got 0 of 9 rows on such a run (outside review, 2026-12-23).  Rows with
    // an empty resistance passed only by accident.  Static, for the stack
    // reason above.
    static double f[5 + 7 * CT_MAX_BIND];
    uint8_t nf = 0;
    {
      const char *q = line;
      while (nf < (uint8_t)(sizeof(f) / sizeof(f[0]))) {
        char *end = NULL;
        const double v = strtod(q, &end);
        f[nf++] = (end == q) ? NAN : v;
        const char *comma = strchr(q, ',');
        if (!comma) break;
        q = comma + 1;
      }
    }

    // Channel groups, gathered into one shape whichever layout this file is.
    // The chart then needs no idea which, which is the whole reason the
    // server reshapes rather than letting the browser branch on a version.
    uint8_t nch = 0;
    double  cv[CT_MAX_BIND], cvm[CT_MAX_BIND], ci[CT_MAX_BIND];
    int     ccard[CT_MAX_BIND];

    if (legacy) {
      if (nf != 17) continue;
      nch = 2;
      cvm[0] = f[5];  cv[0] = f[7];  ci[0] = f[8];   ccard[0] = -1;
      cvm[1] = f[6];  cv[1] = f[9];  ci[1] = f[10];  ccard[1] = -1;
    } else {
      // 5 common columns + 5 per card + skew_ms and clamp, then whatever
      // later rows append (the resistance pairs, from 2026-12-18).  The
      // card count comes from the HEADER, so appended columns cannot be
      // mistaken for cards.  A header with no _vcmd columns cannot happen
      // in a record of this layout; it falls back to the count the row
      // implies without a tail.
      nch = hdrN ? hdrN : (uint8_t)((nf >= 7) ? (nf - 7) / 5 : 0);
      if (nch == 0 || nch > CT_MAX_BIND || nf < 7 + 5 * nch) continue;
      for (uint8_t k = 0; k < nch; k++) {
        const double *g = &f[5 + 5 * k];
        cvm[k] = g[0]; cv[k] = g[1]; ci[k] = g[2];
        ccard[k] = (k < hdrN) ? hdrCards[k] : -1;
      }
    }

    // An empty voltage or current field would print as nan, which is not
    // JSON, and one bad token breaks the whole response, not just the row.
    // Those fields are never empty in a written row; skipping is the guard.
    {
      bool hole = isnan(f[0]) || isnan(f[1]) || isnan(f[4]);
      for (uint8_t k = 0; k < nch; k++) {
        if (isnan(cvm[k]) || isnan(cv[k]) || isnan(ci[k])) hole = true;
      }
      if (hole) continue;
    }

    const unsigned seq   = (unsigned)f[0];
    const unsigned curve = (unsigned)f[1];
    const unsigned long t_ms = (unsigned long)f[4];
    // By position after the card groups, not from the end of the row:
    // the end moved when the resistance columns were added.
    const uint8_t tail = legacy ? (uint8_t)(nf - 2) : (uint8_t)(5 + 5 * nch);
    const unsigned long skew = isnan(f[tail]) ? 0UL : (unsigned long)f[tail];
    const unsigned clamp = isnan(f[tail + 1]) ? 0U : (unsigned)f[tail + 1];
    if (seq < fromSeq) continue;

    char row[128 + 72 * CT_MAX_BIND];
    int n = snprintf(row, sizeof(row),
                     "%s{\"seq\":%u,\"c\":%u,\"t\":%lu,\"skew\":%lu,"
                     "\"clamp\":%u,\"ch\":[",
                     first ? "" : ",", seq, curve, t_ms, skew, clamp);

    for (uint8_t k = 0; k < nch && n > 0 && n < (int)sizeof(row); k++) {
      n += snprintf(row + n, sizeof(row) - n,
                    "%s{\"card\":%d,\"vcmd\":%.4f,\"v\":%.6f,\"i\":%.9f}",
                    k ? "," : "", ccard[k], cvm[k], cv[k], ci[k]);
    }
    if (n > 0 && n < (int)sizeof(row)) n += snprintf(row + n, sizeof(row) - n,
                                                     "]}");
    if (n <= 0 || n >= (int)sizeof(row)) continue;
    first = false;

    if (outN + n >= sizeof(out)) {
      gCtSrv->sendContent(out, outN);
      outN = 0;
    }
    memcpy(out + outN, row, n);
    outN += n;
  }

  if (outN) gCtSrv->sendContent(out, outN);
  if (asJson) gCtSrv->sendContent("]}");
  gCtSrv->sendContent("");
  f.close();
}

/* -------------------------------------------------------------- routes --- */

static void ctwebRoutes(WebServer &server) {
  gCtSrv = &server;

  // IDENTITY, UNGATED AND AS TEXT.  Ungated because identity is a claim that
  // anything answering on this port could make, so there is nothing in it to
  // protect and requiring a token to learn what a board is defeats the point
  // of asking.  text/plain because the report IS the format - wrapping the
  // lines in JSON would make this endpoint a second, divergent spelling of a
  // thing that already has a specification and a conformance checker.
  //
  // ?major=<n> negotiates.  A major this board cannot emit gets the preamble
  // alone and stops, which is a successful read: it is how a reader that has
  // fallen behind learns WHICH major it met and what else it could have
  // asked for, instead of failing to parse. Try ?major=9999.
  server.on("/api/whoami", HTTP_GET, []() {
    static char body[1024];
    static size_t used;
    used = 0;

    // ?dev=slave RELAYS THE OTHER HALF'S REPORT.  Two processors, two
    // independently flashed images, two identities - and since the RA4M1 can
    // now be reflashed over the air, "which I/O firmware is on there" stopped
    // being answerable by remembering what you last uploaded.
    //
    // Served verbatim from the link's capture, NOT reformatted: this host is
    // a relay, and a relay that re-renders a report is a second emitter whose
    // conformance nobody checks.
    if (gCtSrv->arg("dev") == "slave") {
      const char *w = linkSlaveWhoami();
      if (!w) {
        gCtSrv->send(503, "text/plain; charset=utf-8",
                     "no report captured yet; the slave answers W? at "
                     "discovery, which runs at boot and on its reboot\n");
        return;
      }
      gCtSrv->send(200, "text/plain; charset=utf-8", w);
      return;
    }

    const int major = (int)ctArgI("major", WHOAMI_CORE_MAJOR);
    whoamiReport([](void *ctx, const char *line) {
      (void)ctx;
      const size_t n = strlen(line);
      // Truncate rather than overrun, and never emit a partial line: a
      // half-written line is a parse error at the far end, where a short
      // report is just a short report.
      if (used + n + 1 >= sizeof(body)) return;
      memcpy(body + used, line, n);
      used += n;
      body[used++] = '\n';
    }, NULL, major);
    body[used] = '\0';
    gCtSrv->send(200, "text/plain; charset=utf-8", body);
  });

  server.on("/api/status", HTTP_GET, []() {
    // +health block, +the temperature block, which grew from one number to
    // the newest trend sample: five sensors, their validity flags and the
    // sample's age, and now each converter in degC with whether its own R0
    // is known.  About 360 bytes at two slots and ~1,300 at eight, on a
    // status of about 1 kB without it.
    char b[2560];
    int n = 0;
    ctStatusBody(b, sizeof(b), &n);
    ctSendJson(200, b, n, sizeof(b));
  });

  // THE TREND, streamed rather than built in a buffer.  A ring of 120 samples
  // is several kB of JSON and has no business in the two-second status poll,
  // so it is its own route and the client fetches it when a chart is actually
  // being looked at.
  //
  // Rows are [t_ms, host_c, v0, i0, v1, i1, ...] oldest first, with null for
  // a host reading that did not answer and for a converter code whose value
  // check failed - because a failed check plotted as a temperature is exactly
  // the frozen-plausible-reading failure, and null draws as a gap.
  server.on("/api/temp", HTTP_GET, []() {
    const uint16_t cnt = thermCount();
    const uint8_t  mask = linkSlotMask();

    gCtSrv->setContentLength(CONTENT_LENGTH_UNKNOWN);
    gCtSrv->send(200, "application/json", "");

    char h[640];   // ~220 B fixed + ~35 B of r0 per slot, eight slots
    int hn = snprintf(h, sizeof(h),
                      "{\"period_ms\":%lu,\"ring\":%u,\"n\":%u,"
                      "\"samples\":%lu,\"lost\":%lu,\"slotmask\":%u,"
                      "\"units\":{\"host_c\":\"degC\",\"conv\":\"code\",\"mcu\":\"code\"},"
                      "\"mcu_cal125\":%ld,\"mcu_vref\":%.4f,\"mcu_slope\":%.5f,",
                      (unsigned long)THERM_PERIOD_MS, (unsigned)THERM_RING,
                      (unsigned)cnt, (unsigned long)gThermTaken,
                      (unsigned long)gThermLost, (unsigned)mask,
                      (long)(linkMcuTemp() ? linkMcuTemp()->cal125 : -1),
                      // What turns each row's RA4M1 codes into degC, the
                      // same as linkMcuTempC(): T = 125 + (vref x tcode /
                      // refcode - 3.3 x cal125 / 4096) / slope.
                      (double)LINK_MCU_VREF, (double)LINK_MCU_SLOPE);
    // Each present slot's R0 pair, the code at 298.000 K for its voltage and
    // current converter, and whether each is the board's own or the typical:
    // the rows stay codes, and this is what turns them into degC,
    // T = 298 K x code / R0.
    hn += snprintf(h + hn, sizeof(h) - hn, "\"r0\":[");
    bool firstR0 = true;
    for (uint8_t k = 0; k < LINK_MAX_SLOTS; k++) {
      if (!(mask & (1u << k))) continue;
      hn += snprintf(h + hn, sizeof(h) - hn, "%s[%u,%ld,%ld,%s,%s]",
                     firstR0 ? "" : ",", (unsigned)k,
                     (long)linkTempR0(k, false), (long)linkTempR0(k, true),
                     linkTempOwn(k, false) ? "true" : "false",
                     linkTempOwn(k, true) ? "true" : "false");
      firstR0 = false;
    }
    hn += snprintf(h + hn, sizeof(h) - hn, "],\"rows\":[");
    // snprintf returns what it WANTED to write, so a header that outgrew h
    // would otherwise send bytes past its end.  Clamped, it sends malformed
    // JSON, which the page reports, instead of memory.
    if (hn >= (int)sizeof(h)) hn = (int)sizeof(h) - 1;
    gCtSrv->sendContent(h, hn);

    char out[512];
    int outN = 0;
    for (uint16_t i = 0; i < cnt; i++) {
      const ThermSample *s = thermAt(i);
      if (!s) break;

      char row[224];
      int rn = snprintf(row, sizeof(row), "%s[%lu,", i ? "," : "",
                        (unsigned long)s->at_ms);
      if (isnan(s->host_c)) rn += snprintf(row + rn, sizeof(row) - rn, "null");
      else rn += snprintf(row + rn, sizeof(row) - rn, "%.2f",
                          (double)s->host_c);
      for (uint8_t k = 0; k < LINK_MAX_SLOTS; k++) {
        if (!(s->slotmask & (1u << k))) continue;
        if (s->okmask & (1u << (2 * k)))
          rn += snprintf(row + rn, sizeof(row) - rn, ",%ld", (long)s->vcode[k]);
        else rn += snprintf(row + rn, sizeof(row) - rn, ",null");
        if (s->okmask & (1u << (2 * k + 1)))
          rn += snprintf(row + rn, sizeof(row) - rn, ",%ld", (long)s->icode[k]);
        else rn += snprintf(row + rn, sizeof(row) - rn, ",null");
      }
      // The RA4M1's die code and reference code, LAST so the slot columns
      // keep their positions for the page.  null where none arrived or its
      // own check failed: a failed check must never be read as a temperature.
      if ((s->mcu_state & 3u) == 3u)
        rn += snprintf(row + rn, sizeof(row) - rn, ",%d,%d",
                       (int)s->mcu_tcode, (int)s->mcu_refcode);
      else rn += snprintf(row + rn, sizeof(row) - rn, ",null,null");
      rn += snprintf(row + rn, sizeof(row) - rn, "]");

      // Flush a whole row at a time, never a partial one - a torn row is
      // malformed JSON, and the same reason ctStreamRun() sends whole lines.
      if (outN + rn >= (int)sizeof(out)) {
        gCtSrv->sendContent(out, outN);
        outN = 0;
      }
      memcpy(out + outN, row, rn);
      outN += rn;
    }
    if (outN) gCtSrv->sendContent(out, outN);
    gCtSrv->sendContent("]}");
    gCtSrv->sendContent("");
  });

  // Inventory plus whatever the last group read left behind.  The readings
  // are LABELED WITH THEIR AGE rather than presented as current: a converter
  // that stopped answering leaves its last value in place, and a frozen
  // plausible number is the most dangerous thing this endpoint could serve.
  server.on("/api/smu", HTTP_GET, []() {
    // ~270 B a slot at eight slots, with rec, unit_id, vok, iok and flags.
    // Static: only the loop task serves HTTP, and 2.5 KB of stack beside the
    // other handlers is how this firmware has overflowed the loop task before.
    static char b[2560];
    int n = snprintf(b, sizeof(b),
      "{\"link_up\":%s,\"mask\":%u,\"count\":%u,\"group_seq\":%lu,"
      "\"reading_age_ms\":%lu,\"slots\":[",
      linkUp() ? "true" : "false", linkSlotMask(), linkSlotCount(),
      (unsigned long)linkGroupSeq(),
      (unsigned long)(millis() - linkLastRxMs()));

    bool first = true;
    for (uint8_t s = 0; s < LINK_MAX_SLOTS; s++) {
      if (!(linkSlotMask() & (1u << s))) continue;
      const LinkReading *r = linkReading(s);
      const SmuCal *c = linkCal(s);
      // EACH VALUE ON ITS OWN vok / iok.  `valid` says only that a reading
      // line arrived; a conversion that timed out inside it decodes as code 0
      // - about +3.29 V and microamps - and was served as a number (accuracy
      // review, 2026-12-23).  A failed channel is null, and the raw code and
      // the flags are still served so the failure can be diagnosed.
      const bool vok = r && r->valid && r->vok;
      const bool iok = r && r->valid && r->iok;
      char vs[20], is[20];
      if (vok) snprintf(vs, sizeof(vs), "%.6f", (double)r->volts);
      else     snprintf(vs, sizeof(vs), "null");
      if (iok) snprintf(is, sizeof(is), "%.9f", (double)r->amps);
      else     snprintf(is, sizeof(is), "null");
      // Which calibration fields were measured on this unit (SMU_PROV_* in
      // shared/smucalrec.h); null from a slave image that does not send it.
      // A record can be real and still hold typical values in some fields,
      // and `rec` alone cannot say which (accuracy review, 2026-12-23).
      char ps[12];
      if (linkUnitProvKnown(s)) snprintf(ps, sizeof(ps), "%lu",
                                         (unsigned long)linkUnitProv(s));
      else                      snprintf(ps, sizeof(ps), "null");
      n += snprintf(b + n, sizeof(b) - n,
        "%s{\"slot\":%u,\"cal_ok\":%s,\"cal_key\":%d,\"selfcheck\":%u,"
        "\"rec\":%d,\"unit_id\":%u,\"prov\":%s,"
        "\"owned\":%s,\"valid\":%s,\"vok\":%s,\"iok\":%s,\"flags\":%u,"
        "\"v\":%s,\"i\":%s,"
        "\"vcode\":%ld,\"icode\":%ld",
        first ? "" : ",", s,
        linkCalValid(s) ? "true" : "false",
        c ? (int)c->cal_key : 0, (unsigned)linkCalSelfCheck(s),
        // -1 when the slave sent no `u` line (an older image).
        linkUnitKnown(s) ? (int)linkUnitState(s) : -1,
        (unsigned)linkUnitId(s), ps,
        seqOwns(s) ? "true" : "false",
        (r && r->valid) ? "true" : "false",
        vok ? "true" : "false", iok ? "true" : "false",
        (unsigned)(r ? r->flags : 0),
        vs, is,
        (r ? (long)r->vcode : 0L), (r ? (long)r->icode : 0L));

      // Resistance from this reading, and its noise SD.  null, not 0, where
      // ctResistance() refuses or the reading is not valid: a zero would
      // read as a short.  See ctres.h.
      float ohms = 0.0f, rsd = 0.0f;
      if (n > 0 && n < (int)sizeof(b)) {
        if (vok && iok && ctResistance(r->volts, r->amps, &ohms, &rsd)) {
          n += snprintf(b + n, sizeof(b) - n, ",\"r\":%.6g,\"r_sd\":%.3g}",
                        (double)ohms, (double)rsd);
        } else {
          n += snprintf(b + n, sizeof(b) - n, ",\"r\":null,\"r_sd\":null}");
        }
      }
      first = false;
      if (n <= 0 || n >= (int)sizeof(b)) break;
    }
    if (n > 0 && n < (int)sizeof(b)) {
      n += snprintf(b + n, sizeof(b) - n, "]}");
    }
    ctSendJson(200, b, n, sizeof(b));
  });

  // NEVER GATED BEHIND A RUNNING SWEEP.  The one request that must always be
  // answerable is the one that removes the bias.
  // THE TOKEN CHECK: 200 for the right token, 403 for anything else, and
  // nothing else happens.  The Token Admin page uses it so a token can be
  // tested without starting or stopping anything.  It tells a caller nothing
  // the gated routes do not already: each of those answers 403 the same way.
  server.on("/api/token/check", HTTP_POST, []() {
    if (!ctTokenOk()) { ctDeny(); return; }
    gCtSrv->send(200, "application/json", "{\"ok\":true}");
  });

  server.on("/api/smu/safe", HTTP_POST, []() {
    if (!ctTokenOk()) { ctDeny(); return; }
    if (seqRunning()) seqAbort("safe requested over HTTP");

    // THE LIVE PANEL HAS TO LET GO TOO, not just the hardware.  A safe-all
    // took the outputs down and left the monitor still believing it was
    // driving them - harmless while that was a word in a state line, and a
    // false statement now that `driving` is a field a panel renders.  It
    // says why rather than going quiet, because a mode that stopped on its
    // own and one that was never started look identical otherwise.
    if (monOn()) monRefuse("stopped: a safe-all was requested");
    if (waveOn()) waveStop("stopped: a safe-all was requested");

    // THE OUTCOME, NOT THE REQUEST.  This answered {"safe":true} the moment
    // the command was queued, including when the DAC then refused the
    // disable (outside review, 2026-12-23).  It now waits for the slave's
    // `x` reply and reports it: safe only if the reply came and every
    // present output acknowledged.  `unacked` is the mask of slots that may
    // still be live; the slave keeps retrying those.
    uint8_t bad = 0xFF;
    // 1500 ms, not 500: the RA4M1 handles commands in order, and a
    // temperature read ahead of the X holds it about 0.75 s, so a shorter
    // wait reported NOT CONFIRMED SAFE for a safe that had worked (outside
    // review, 2026-12-23).
    const bool replied = linkSafeAllWait(1500, &bad);
    char b[96];
    snprintf(b, sizeof(b),
             "{\"safe\":%s,\"replied\":%s,\"unacked\":%u}",
             (replied && bad == 0) ? "true" : "false",
             replied ? "true" : "false", replied ? (unsigned)bad : 255u);
    gCtSrv->send((replied && bad == 0) ? 200 : 503, "application/json", b);
  });

  // THE CALIBRATION RELAY: one line to the RA4M1, its reply lines back.
  // With no USB path to the RA4M1 this is the only way tools/writecal.py
  // reaches the EEPROM.  Four verbs and nothing else:
  //
  //   ?     status       C?    the record in use
  //   B?    rediscover, which re-reads every slot's record from its EEPROM
  //   G     read a page  W     write a page
  //
  // REFUSED WHILE A RUN OR THE SUPPLY HOLDS THE OUTPUTS, because the relay
  // blocks the loop for its wait and a write takes the I2C bus.  The RA4M1
  // refuses W on its own while any output is enabled, and refuses the
  // protected pages; this route adds nothing to either and removes neither.
  server.on("/api/cal/cmd", HTTP_POST, []() {
    if (!ctTokenOk()) { ctDeny(); return; }
    if (seqRunning() || monOn() || waveOn()) {
      gCtSrv->send(409, "application/json",
                   "{\"err\":\"a run, the supply or a waveform holds the outputs\"}");
      return;
    }
    const String cmd = gCtSrv->arg("cmd");
    const int sp = cmd.indexOf(' ');
    const String verb = (sp < 0) ? cmd : cmd.substring(0, sp);
    if (cmd.length() > 90 ||
        !(verb == "?" || verb == "C?" || verb == "B?" ||
          verb == "G" || verb == "W")) {
      gCtSrv->send(400, "application/json",
                   "{\"err\":\"cmd must be one line: ?, C?, B?, G or W\"}");
      return;
    }
    for (size_t k = 0; k < cmd.length(); k++) {
      const char ch = cmd[k];
      if (ch < 0x20 || ch > 0x7E) {
        gCtSrv->send(400, "application/json",
                     "{\"err\":\"cmd must be printable ASCII\"}");
        return;
      }
    }
    uint32_t wait = gCtSrv->hasArg("wait_ms")
                  ? (uint32_t)gCtSrv->arg("wait_ms").toInt() : 800UL;
    if (wait < 100UL)  wait = 100UL;
    if (wait > 3000UL) wait = 3000UL;

    static char raw[1536];
    const int rn = linkRelay(cmd.c_str(), wait, raw, sizeof(raw));
    if (rn < 0) {
      gCtSrv->send(503, "application/json",
                   "{\"err\":\"the link is quiesced\"}");
      return;
    }

    // Lines as a JSON array of strings.  The RA4M1 sends printable ASCII,
    // so only the quote and the backslash need escaping.
    static char b[3200];
    int n = snprintf(b, sizeof(b), "{\"cmd\":\"%s\",\"lines\":[", verb.c_str());
    bool first = true;
    const char *p = raw;
    while (*p && n > 0 && n < (int)sizeof(b) - 8) {
      const char *e = strchr(p, '\n');
      const size_t len = e ? (size_t)(e - p) : strlen(p);
      n += snprintf(b + n, sizeof(b) - n, "%s\"", first ? "" : ",");
      for (size_t k = 0; k < len && n < (int)sizeof(b) - 8; k++) {
        if (p[k] == '"' || p[k] == '\\') b[n++] = '\\';
        b[n++] = p[k];
      }
      b[n++] = '"';
      first = false;
      p += len + (e ? 1 : 0);
    }
    n += snprintf(b + n, sizeof(b) - n, "]}");
    ctSendJson(200, b, n, sizeof(b));
  });

  server.on("/api/sweep/dryrun", HTTP_POST, []() {
    if (!ctTokenOk()) { ctDeny(); return; }
    // Checked HERE TOO, and not only on the route that drives an output.  A
    // dry run exists to be trusted about what the real run will do, so one
    // that quietly tested a different plan than the caller described is worse
    // than no dry run at all.
    if (!ctPlanArgsOk()) return;
    CtPlan p;
    ctPlanFromArgs(&p);
    const uint8_t g = seqGate(&p);
    char b[512];
    const int n = snprintf(b, sizeof(b),
      "{\"pass\":%s,\"gate\":\"%s\",\"why\":\"%s\","
      "\"points\":%u,\"est_s\":%lu}",
      g == 0 ? "true" : "false", seqGateName(g), seqGateWhy(),
      (unsigned)seqPlanPoints(&p),
      (unsigned long)(seqEstimateMs(&p) / 1000UL));
    // 200 even on a refusal: the dry run answered the question it was asked.
    ctSendJson(200, b, n, sizeof(b));
  });

  server.on("/api/sweep", HTTP_POST, []() {
    if (!ctTokenOk()) { ctDeny(); return; }
    // BEFORE the busy check, so a typo is reported as a typo whether or not
    // something happens to be running.  A 409 for a request that was also
    // malformed would send the caller to look at the wrong thing.
    if (!ctPlanArgsOk()) return;
    if (waveOn()) {
      gCtSrv->send(409, "application/json",
                   "{\"err\":\"a waveform owns the outputs; stop it first\"}");
      return;
    }
    if (seqRunning()) {
      char b[96];
      const int n = snprintf(b, sizeof(b),
        "{\"err\":\"busy\",\"run_id\":%lu}", (unsigned long)seqRunId());
      ctSendJson(409, b, n, sizeof(b));
      return;
    }
    CtPlan p;
    ctPlanFromArgs(&p);

    const uint8_t g = seqGate(&p);
    if (g != 0) {
      char b[448];
      const int n = snprintf(b, sizeof(b),
        "{\"gate\":\"%s\",\"why\":\"%s\"}", seqGateName(g), seqGateWhy());
      ctSendJson(422, b, n, sizeof(b));     // parsed, but refused
      return;
    }

    uint32_t id = 0;
    if (!seqStart(&p, &id)) {
      gCtSrv->send(500, "application/json",
                   "{\"err\":\"could not start\"}");
      return;
    }
    char b[224];
    const int n = snprintf(b, sizeof(b),
      "{\"run_id\":%lu,\"points\":%u,\"est_s\":%lu,\"poll_ms\":%d}",
      (unsigned long)id, (unsigned)seqPlanPoints(&p),
      (unsigned long)(seqEstimateMs(&p) / 1000UL), CTWEB_POLL_MS);
    ctSendJson(202, b, n, sizeof(b));       // accepted, result is elsewhere
  });

  server.on("/api/sweep", HTTP_GET, []() {
    char b[1408];   // +health block
    int n = 0;
    ctStatusBody(b, sizeof(b), &n);
    ctSendJson(200, b, n, sizeof(b));
  });

  // WHAT A PLAN STARTS AS.  Ungated for reading - it is a settings readback,
  // and the form needs it before anybody has typed a token.
  server.on("/api/sweep/defaults", HTTP_GET, []() {
    CtPlan p;
    seqPlanDefaults(&p);
    char b[1024];
    int n = snprintf(b, sizeof(b), "{\"stored\":%s,\"plan\":",
                     seqDefaultsStored() ? "true" : "false");
    if (n > 0 && n < (int)sizeof(b)) n += seqPlanJson(&p, b + n, sizeof(b) - n);
    if (n > 0 && n < (int)sizeof(b)) n += snprintf(b + n, sizeof(b) - n, "}");
    ctSendJson(200, b, n, sizeof(b));
  });

  // SAVE THE POSTED PLAN AS THE DEFAULTS, parsed by the SAME ctPlanFromArgs()
  // a real sweep uses.  That is the point: the form sends exactly the fields
  // it would send to /api/sweep, so what gets saved is what would have run,
  // not a second encoding of it that could disagree.
  //
  // NOT GATED ON seqRunning().  Saving touches no output and no sequencer
  // state - it writes a starting point for the NEXT plan - so refusing it
  // during a sweep would be a rule with nothing behind it.
  server.on("/api/sweep/defaults", HTTP_POST, []() {
    if (!ctTokenOk()) { ctDeny(); return; }
    // AND HERE MOST OF ALL.  A typo saved into a default is worse than one in
    // a single run: it is silently wrong for every run started from the form
    // afterwards, and the value it failed to overwrite is the one that keeps
    // being used.  This is the route that made the point - 100000 ms/W sat in
    // flash for days.
    if (!ctPlanArgsOk()) return;

    if (gCtSrv->arg("clear") == "yes") {
      seqDefaultsClear();
      gCtSrv->send(200, "application/json",
                   "{\"stored\":false,\"note\":\"compiled defaults restored\"}");
      return;
    }

    CtPlan p;
    if (!ctPlanFromArgs(&p)) {
      gCtSrv->send(400, "application/json", "{\"err\":\"could not parse\"}");
      return;
    }

    // SAVED WITHOUT RUNNING THE GATES, and that is deliberate - see sweep.h.
    // The gates need the link up and the inventory read; this route can be
    // called with the slave down. A default that would be refused gets
    // refused by name at dry run, where the refusal can say which gate and
    // why, instead of being quietly rejected here with neither.
    if (!seqDefaultsSave(&p)) {
      gCtSrv->send(500, "application/json", "{\"err\":\"could not write\"}");
      return;
    }

    char b[1024];
    int n = snprintf(b, sizeof(b), "{\"stored\":true,\"plan\":");
    if (n > 0 && n < (int)sizeof(b)) n += seqPlanJson(&p, b + n, sizeof(b) - n);
    if (n > 0 && n < (int)sizeof(b)) n += snprintf(b + n, sizeof(b) - n, "}");
    ctSendJson(200, b, n, sizeof(b));
  });

  server.on("/api/sweep/abort", HTTP_POST, []() {
    if (!ctTokenOk()) { ctDeny(); return; }
    if (!seqRunning()) {
      gCtSrv->send(200, "application/json",
                   "{\"aborted\":false,\"note\":\"not running\"}");
      return;
    }
    seqAbort("aborted over HTTP");
    gCtSrv->send(200, "application/json", "{\"aborted\":true}");
  });

  server.on("/api/runs", HTTP_GET, []() {
    char b[640];
    int n = snprintf(b, sizeof(b), "{\"runs\":[");
    const uint16_t cnt = runstoreRunCount();
    bool first = true;
    for (uint16_t i = 0; i < cnt; i++) {
      uint32_t id = 0;
      if (!runstoreRunIdAt(i, &id)) continue;
      n += snprintf(b + n, sizeof(b) - n, "%s%lu", first ? "" : ",",
                    (unsigned long)id);
      first = false;
      if (n <= 0 || n >= (int)sizeof(b)) break;
    }
    if (n > 0 && n < (int)sizeof(b)) {
      n += snprintf(b + n, sizeof(b) - n,
                    "],\"keep\":%d,\"free\":%lu,\"total\":%lu}",
                    RUNSTORE_KEEP_RUNS, (unsigned long)runstoreFreeBytes(),
                    (unsigned long)runstoreTotalBytes());
    }
    ctSendJson(200, b, n, sizeof(b));
  });

  // /api/run?id=<n>&fmt=csv|json&from=<seq>
  //
  // Query arguments rather than a path, because WebServer matches literal
  // paths only and a hand-rolled path splitter is one more thing to get
  // wrong for no benefit.
  server.on("/api/run", HTTP_GET, []() {
    if (!gCtSrv->hasArg("id")) {
      gCtSrv->send(400, "application/json", "{\"err\":\"id required\"}");
      return;
    }
    const uint32_t id = (uint32_t)gCtSrv->arg("id").toInt();
    const bool json = !gCtSrv->hasArg("fmt") || gCtSrv->arg("fmt") == "json";
    const uint16_t from = (uint16_t)ctArgI("from", 0);
    ctStreamRun(id, json, from);
  });

  server.on("/api/run/meta", HTTP_GET, []() {
    if (!gCtSrv->hasArg("id")) {
      gCtSrv->send(400, "application/json", "{\"err\":\"id required\"}");
      return;
    }
    char path[72];
    snprintf(path, sizeof(path), "/runs/%ld/meta.json",
             gCtSrv->arg("id").toInt());
    File f = LittleFS.open(path, FILE_READ);
    if (!f) {
      gCtSrv->send(404, "application/json", "{\"err\":\"no such run\"}");
      return;
    }
    gCtSrv->streamFile(f, "application/json");
    f.close();
  });

  // THE LIST THAT RAN, as stored.  Separate from /api/run/meta because it is
  // a separate file for a separate reason - see runstoreOpen() - and because
  // a reader that only wants to decode `curve` and `idx` should not have to
  // pull a kilobyte of cal snapshot to get it.
  //
  // 404 means a record from before version 4, not a broken run.
  server.on("/api/run/steps", HTTP_GET, []() {
    if (!gCtSrv->hasArg("id")) {
      gCtSrv->send(400, "application/json", "{\"err\":\"id required\"}");
      return;
    }
    char path[72];
    snprintf(path, sizeof(path), "/runs/%ld/steps.json",
             gCtSrv->arg("id").toInt());
    File f = LittleFS.open(path, FILE_READ);
    if (!f) {
      gCtSrv->send(404, "application/json",
                   "{\"err\":\"no step list; record predates version 4\"}");
      return;
    }
    gCtSrv->streamFile(f, "application/json");
    f.close();
  });

  // THE RUN'S TEMPERATURE ANCHORS, as stored.  Streamed straight off flash
  // like the step list, because it is already CSV and re-rendering a file to
  // serve it is how a server ends up with two formats of one record.
  //
  // 404 is the ordinary case for a short run and does NOT mean a broken one:
  // temp.csv is created at the first anchor, so a run that ended before one
  // was due has none.  An absent file says "never sampled", which is a
  // different fact from an empty one saying "sampled and measured nothing" -
  // which is why the header is not written at open time.
  server.on("/api/run/temp", HTTP_GET, []() {
    if (!gCtSrv->hasArg("id")) {
      gCtSrv->send(400, "application/json", "{\"err\":\"id required\"}");
      return;
    }
    char path[72];
    snprintf(path, sizeof(path), "/runs/%ld/temp.csv",
             gCtSrv->arg("id").toInt());
    File f = LittleFS.open(path, FILE_READ);
    if (!f) {
      gCtSrv->send(404, "application/json",
                   "{\"err\":\"no temperature anchors in this run\"}");
      return;
    }
    gCtSrv->streamFile(f, "text/csv");
    f.close();
  });

  server.on("/api/run/delete", HTTP_POST, []() {
    if (!ctTokenOk()) { ctDeny(); return; }
    if (!gCtSrv->hasArg("id") || gCtSrv->arg("confirm") != "yes") {
      gCtSrv->send(400, "application/json",
                   "{\"err\":\"id and confirm=yes required\"}");
      return;
    }
    const uint32_t id = (uint32_t)gCtSrv->arg("id").toInt();
    if (seqRunning() && id == seqRunId()) {
      gCtSrv->send(409, "application/json",
                   "{\"err\":\"that run is in progress\"}");
      return;
    }
    const bool ok = runstoreRemove(id);
    gCtSrv->send(ok ? 200 : 404, "application/json",
                 ok ? "{\"deleted\":true}" : "{\"err\":\"no such run\"}");
  });

  // ERASE EVERY STORED RUN.  Same token and the same explicit confirm=yes as
  // the single delete, because this is the same action applied wholesale and
  // a wholesale version of a guarded action does not get to be less guarded.
  //
  // IDS ARE COLLECTED BEFORE ANY REMOVAL, not walked while deleting.  The
  // index is rebuilt by a directory listing, so removing during the walk
  // moves the ground under it and skips entries - the kind of loop that
  // appears to work because the leftovers look like the run in progress.
  //
  // A run in progress is SKIPPED, not refused.  Refusing the whole call over
  // one live run would mean the button does nothing at the exact moment
  // somebody is trying to free space, and the reply says how many it left.
  // THE LIVE TRACE.  Ungated for reading - it is a view of what the outputs
  // are already doing - and token-gated for anything that drives them, which
  // is the same line every other route here draws.
  // THE WAVEFORM MODE.  See wave.h, and ra4m1/ra4m1_io/wavegen.h for the
  // generator.  POST on=1 starts, on=0 stops; GET reports.
  //
  //   slot   the driven card            ret    held at 0 V (default the other)
  //   shape  sine|triangle|square|exp|ramp
  //   freq   0.01..5000 Hz             amp    peak volts, at most 12.5
  //   mode   uni: 0..amp   bi: -amp..+amp
  //   ilim   0.001..0.040 A, both cards     tau    exp only, in half-periods
  server.on("/api/wave", HTTP_GET, []() {
    char b[704];    // the state, the generator's counters and a 128-byte reason
    const int n = waveStateJson(b, sizeof(b));
    ctSendJson(200, b, n, sizeof(b));
  });

  server.on("/api/wave", HTTP_POST, []() {
    if (!ctTokenOk()) { ctDeny(); return; }
    const bool on = (gCtSrv->arg("on") != "0");
    if (!on) {
      waveStop("stopped on request");
    } else {
      const uint8_t slot = (uint8_t)gCtSrv->arg("slot").toInt();
      const uint8_t ret  = gCtSrv->hasArg("ret")
                         ? (uint8_t)gCtSrv->arg("ret").toInt() : (uint8_t)(slot ^ 1);
      const int shape = waveShapeIndex(gCtSrv->hasArg("shape")
                                       ? gCtSrv->arg("shape") : String("sine"));
      const String md = gCtSrv->hasArg("mode") ? gCtSrv->arg("mode") : String("uni");
      if (shape < 0 || (md != "uni" && md != "bi")) {
        gCtSrv->send(400, "application/json",
                     "{\"err\":\"shape is sine|triangle|square|exp|ramp, "
                     "mode is uni|bi\"}");
        return;
      }
      const float freq = gCtSrv->hasArg("freq") ? gCtSrv->arg("freq").toFloat() : 1.0f;
      const float amp  = gCtSrv->hasArg("amp")  ? gCtSrv->arg("amp").toFloat()  : 1.0f;
      const float ilim = gCtSrv->hasArg("ilim") ? gCtSrv->arg("ilim").toFloat() : 0.005f;
      const float tau  = gCtSrv->hasArg("tau")  ? gCtSrv->arg("tau").toFloat()  : 0.2f;
      const char *why = waveStart(slot, ret, (uint8_t)shape, freq, amp,
                                  md == "bi", ilim, tau);
      if (why) {
        char e[160];
        const int n = snprintf(e, sizeof(e), "{\"err\":\"%s\"}", why);
        ctSendJson(409, e, n, sizeof(e));
        return;
      }
    }
    char b[704];
    const int n = waveStateJson(b, sizeof(b));
    ctSendJson(200, b, n, sizeof(b));
  });

  server.on("/api/monitor", HTTP_GET, []() {
    char b[768];      // the refusal text is part of the state, and it is long
    const int n = monStateJson(b, sizeof(b));
    ctSendJson(200, b, n, sizeof(b));
  });

  // Samples only, so the poll that keeps a chart moving is not also dragging
  // the state block along behind it every time.
  server.on("/api/monitor/data", HTTP_GET, []() {
    static char b[8192];      // static: 8 kB does not belong on a task stack
    const uint32_t from = gCtSrv->hasArg("from")
                        ? (uint32_t)strtoul(gCtSrv->arg("from").c_str(), NULL, 10)
                        : 0UL;
    const int n = monSamplesJson(b, sizeof(b), from);
    ctSendJson(200, b, n, sizeof(b));
  });

  server.on("/api/monitor", HTTP_POST, []() {
    if (!ctTokenOk()) { ctDeny(); return; }

    const bool on = (gCtSrv->arg("on") != "0");
    const uint8_t slot = (uint8_t)gCtSrv->arg("slot").toInt();
    const uint8_t ret  = gCtSrv->hasArg("ret")
                       ? (uint8_t)gCtSrv->arg("ret").toInt() : (uint8_t)(slot ^ 1);
    // THE OLD SPELLINGS STILL MEAN WHAT THEY MEANT.  `v` and `i` were the
    // whole vocabulary before there was anything to meter, and a saved
    // bookmark or a script holding one of them is asking for the same mode
    // it always got.
    const String ms = gCtSrv->arg("mode");
    const uint8_t mode = (ms == "i")       ? MON_MODE_I
                       : (ms == "meter_v") ? MON_MODE_METER_V
                       : (ms == "meter_i") ? MON_MODE_METER_I
                       : (ms == "temp")    ? MON_MODE_TEMP
                       : (ms == "probe")   ? MON_MODE_PROBE
                                           : MON_MODE_V;
    const float   v    = gCtSrv->arg("v").toFloat();
    const float   ilim = gCtSrv->arg("ilim").toFloat();
    const uint32_t win = gCtSrv->hasArg("window_s")
                       ? (uint32_t)gCtSrv->arg("window_s").toInt() : 60UL;

    if (on) {
      // THE SAME WINDOW AND COMPLIANCE LIMITS THE PLAN GATES USE.  A manual
      // setpoint that could reach somewhere a planned one is refused would
      // make the gates advisory - the DUT does not know which route the
      // volts arrived by.
      if (slot == ret || slot >= LINK_MAX_SLOTS || ret >= LINK_MAX_SLOTS) {
        gCtSrv->send(400, "application/json",
                     "{\"err\":\"slot and ret must differ and be 0..7\"}");
        return;
      }
      const uint8_t mask = linkSlotMask();
      if (!(mask & (1u << slot)) || !(mask & (1u << ret))) {
        gCtSrv->send(400, "application/json",
                     "{\"err\":\"a requested slot is not in the inventory\"}");
        return;
      }
      // A METER IS NOT ASKED WHAT TO FORCE, so `v` is not checked for one -
      // it is not read either.  Checking a field the mode ignores would
      // refuse a request for a value that was never going to be used, which
      // teaches the caller a rule that is not true.
      if (!MON_MODE_IS_METER(mode) &&
          (isnan(v) || v < GATE_V_MIN || v > GATE_V_MAX)) {
        char e[96];
        snprintf(e, sizeof(e), "{\"err\":\"v=%.4f outside %.1f..%.1f\"}",
                 (double)v, (double)GATE_V_MIN, (double)GATE_V_MAX);
        gCtSrv->send(400, "application/json", e);
        return;
      }
      // AND A MODE THAT CLOSES NO OUTPUT IS NOT ASKED FOR A CURRENT LIMIT,
      // for exactly the reason given above about `v`.  The voltmeter and the
      // thermometer enable nothing, so the limit registers they write can
      // never pass current and a zero there is the safe value rather than an
      // illegal one - refusing it teaches a rule that is not true.  The
      // ammeter is NOT exempt: its burden does close, and that limit is real.
      if (MON_MODE_ENABLES(mode) &&
          (isnan(ilim) || ilim < GATE_ILIM_MIN_A || ilim > GATE_ILIM_MAX_A)) {
        char e[112];
        snprintf(e, sizeof(e),
                 "{\"err\":\"ilim=%.6f outside %.3f..%.3f\"}",
                 (double)ilim, (double)GATE_ILIM_MIN_A,
                 (double)GATE_ILIM_MAX_A);
        gCtSrv->send(400, "application/json", e);
        return;
      }
    }

    if (on && waveOn()) {
      gCtSrv->send(409, "application/json",
                   "{\"err\":\"a waveform owns the outputs; stop it first\"}");
      return;
    }
    if (!monSet(on, slot, ret, mode, v, ilim, win)) {
      char e[96];
      snprintf(e, sizeof(e),
               "{\"err\":\"run %lu owns the outputs\"}",
               (unsigned long)seqRunId());
      gCtSrv->send(409, "application/json", e);
      return;
    }

    char b[768];
    const int n = monStateJson(b, sizeof(b));
    ctSendJson(200, b, n, sizeof(b));
  });

  server.on("/api/runs/erase", HTTP_POST, []() {
    if (!ctTokenOk()) { ctDeny(); return; }
    if (gCtSrv->arg("confirm") != "yes") {
      gCtSrv->send(400, "application/json",
                   "{\"err\":\"confirm=yes required\"}");
      return;
    }

    uint32_t ids[RUNSTORE_KEEP_RUNS + 4];
    uint16_t n = 0;
    const uint16_t cnt = runstoreRunCount();
    for (uint16_t i = 0; i < cnt && n < (uint16_t)(sizeof(ids) / sizeof(ids[0]));
         i++) {
      uint32_t id = 0;
      if (runstoreRunIdAt(i, &id)) ids[n++] = id;
    }

    uint16_t gone = 0, kept = 0;
    for (uint16_t i = 0; i < n; i++) {
      if (seqRunning() && ids[i] == seqRunId()) { kept++; continue; }
      if (runstoreRemove(ids[i])) gone++;
    }

    char b[128];
    snprintf(b, sizeof(b),
             "{\"erased\":%u,\"kept\":%u,\"free\":%lu,\"total\":%lu}",
             (unsigned)gone, (unsigned)kept,
             (unsigned long)runstoreFreeBytes(),
             (unsigned long)runstoreTotalBytes());
    gCtSrv->send(200, "application/json", b);
  });
}
