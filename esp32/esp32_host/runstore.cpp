// Run storage on LittleFS.  See runstore.h for why the file is the record.

#include "runstore.h"

#include <LittleFS.h>
#include <Preferences.h>

#include "link.h"
#include "ctres.h"

static bool gReady = false;

#define RUNS_DIR "/runs"

static Preferences gPrefs;

/* --------------------------------------------- the run list, in memory --- */

/* THE RUN IDS AND THE FREE SPACE ARE KEPT IN RAM, because reading them from
 * the filesystem is what made the pages slow.  Measured by IP address, so
 * with no name lookup in it: /api/runs took 1.37 s on the board, every time,
 * and /api/status 0.31 s, against 0.01-0.08 s for routes that do not touch
 * the filesystem.  Two causes:
 *
 *   - Listing the runs walked /runs once to count them and once more per
 *     run to find the i-th, and each directory entry costs a file open.
 *   - LittleFS.usedBytes() walks every block of the filesystem, and the
 *     status poll called it every two seconds.
 *
 * Both block the loop task, which is also the task that runs the sweep.
 *
 * THE LIST IS BUILT ONCE, at begin, by one walk, and then follows every
 * change made through this file: runstoreOpen() adds, runstoreRemove()
 * removes.  Nothing else in the firmware creates or deletes a run directory.
 * If the walk ever finds more directories than the list holds, the list is
 * marked unusable and the old walking code answers instead, so an overflow
 * costs speed rather than giving a wrong list.
 *
 * THE FREE SPACE is recomputed only when something was written since the
 * last time, and while rows are being appended during a run, at most every
 * FREE_REFRESH_MS.  Opening, closing or removing a run makes the next read
 * recompute at once, so the storage line is current as soon as a run ends.
 * The flash_free gate does not use the cache at all: it calls
 * runstoreFreeBytesNow(), because refusing or allowing a run on a figure up
 * to ten seconds old is the wrong trade for one walk per start. */
#define IDS_MAX          64
#define FREE_REFRESH_MS  10000UL

static uint32_t gIds[IDS_MAX];     // ascending
static uint16_t gIdN = 0;
static bool     gIdsOk = false;

static uint32_t gFreeCache = 0;
static bool     gFreeDirty = true;
static uint32_t gFreeAtMs  = 0;
static bool     gFreeForce = true;

static uint32_t idOfEntry(File &e) {
  const char *nm = e.name();
  const char *slash = strrchr(nm, '/');
  if (slash) nm = slash + 1;
  return (uint32_t)strtoul(nm, nullptr, 10);
}

static void idsInsert(uint32_t id) {
  if (!gIdsOk) return;
  uint16_t at = 0;
  while (at < gIdN && gIds[at] < id) at++;
  if (at < gIdN && gIds[at] == id) return;        // already listed
  if (gIdN >= IDS_MAX) { gIdsOk = false; return; }
  for (uint16_t k = gIdN; k > at; k--) gIds[k] = gIds[k - 1];
  gIds[at] = id;
  gIdN++;
}

static void idsDelete(uint32_t id) {
  if (!gIdsOk) return;
  for (uint16_t k = 0; k < gIdN; k++) {
    if (gIds[k] != id) continue;
    for (uint16_t j = k; j + 1 < gIdN; j++) gIds[j] = gIds[j + 1];
    gIdN--;
    return;
  }
}

static void idsBuild(void) {
  gIdN = 0;
  gIdsOk = true;
  File d = LittleFS.open(RUNS_DIR);
  if (!d) { gIdsOk = false; return; }
  File e;
  while ((e = d.openNextFile())) {
    if (e.isDirectory()) idsInsert(idOfEntry(e));
    e.close();
  }
  d.close();
}

static void freeTouch(bool force) {
  gFreeDirty = true;
  if (force) gFreeForce = true;
}

/* --------------------------------------------------------------- begin --- */

bool runstoreBegin(void) {
  // formatOnFail true: an unformatted or corrupted partition should come up
  // empty and usable rather than leaving the instrument unable to record.
  // Losing old runs is recoverable; a board that cannot store a run is not
  // an instrument.
  if (!LittleFS.begin(true)) {
    gReady = false;
    return false;
  }
  if (!LittleFS.exists(RUNS_DIR)) LittleFS.mkdir(RUNS_DIR);
  gReady = true;
  idsBuild();
  runstoreRotate();
  return true;
}

bool runstoreReady(void) { return gReady; }

uint32_t runstoreFreeBytesNow(void) {
  if (!gReady) return 0;
  const size_t total = LittleFS.totalBytes();
  const size_t used  = LittleFS.usedBytes();
  gFreeCache = (total > used) ? (uint32_t)(total - used) : 0;
  gFreeDirty = false;
  gFreeForce = false;
  gFreeAtMs  = millis();
  return gFreeCache;
}

uint32_t runstoreFreeBytes(void) {
  if (!gReady) return 0;
  if (gFreeForce ||
      (gFreeDirty && millis() - gFreeAtMs >= FREE_REFRESH_MS)) {
    return runstoreFreeBytesNow();
  }
  return gFreeCache;
}

uint32_t runstoreTotalBytes(void) {
  if (!gReady) return 0;
  return (uint32_t)LittleFS.totalBytes();
}

// NAMED BY CARD, NOT BY POSITION.  `c0_v` is slot 0's measured volts
// whatever role it played, so a column joins straight to the `bind` table in
// meta.json. Naming them c1_, c2_ by order would make two runs with the same
// header mean different things, which is the failure the old transistor names
// already had in a louder form.
int runstoreCsvHeader(const CtPlan *p, char *b, size_t cap) {
  if (!p || !b || !cap) return 0;
  int n = snprintf(b, cap, "seq,curve,visit,idx,t_ms");
  for (uint8_t k = 0; k < p->n_bind && n > 0 && n < (int)cap; k++) {
    const unsigned c = p->bind[k].card;
    n += snprintf(b + n, cap - n,
                  ",c%u_vcmd,c%u_v,c%u_i,c%u_vcode,c%u_icode",
                  c, c, c, c, c);
  }
  if (n > 0 && n < (int)cap) n += snprintf(b + n, cap - n, ",skew_ms,clamp");
  // Resistance per card, LAST so the columns before it keep their places;
  // the readers go by header name in any case.  See ctres.h.
  for (uint8_t k = 0; k < p->n_bind && n > 0 && n < (int)cap; k++) {
    const unsigned c = p->bind[k].card;
    n += snprintf(b + n, cap - n, ",c%u_r,c%u_r_sd", c, c);
  }
  if (n > 0 && n < (int)cap) n += snprintf(b + n, cap - n, "\n");
  return n;
}

/* ----------------------------------------------------------------- ids --- */

// Monotonic, kept in NVS.  NOT a timestamp: this board may have no clock, and
// an id that looks like a time but is not is worse than one that obviously is
// not.  The chart and the API treat it as an opaque identifier.
static uint32_t nextRunId(void) {
  gPrefs.begin("ctrace", false);
  uint32_t id = gPrefs.getUInt("run_next", 1);
  gPrefs.putUInt("run_next", id + 1);
  gPrefs.end();
  return id;
}

static void runDir(uint32_t id, char *out, size_t n) {
  snprintf(out, n, RUNS_DIR "/%lu", (unsigned long)id);
}

static void runPath(uint32_t id, const char *leaf, char *out, size_t n) {
  snprintf(out, n, RUNS_DIR "/%lu/%s", (unsigned long)id, leaf);
}

// WRITE n BYTES AND PROVE THEY REACHED THE FLASH.  write()'s count proves
// nothing on this core: in 3.3.12 a File is a FILE* with a 4,096-byte buffer
// (libraries/FS/src/vfs_api.cpp), so write() only copies into RAM and
// reports every byte.  The real write happens at flush() or close(), and
// both discard the error - flush() returns void, and close() drops
// fclose()'s result.  So a full flash took rows that never landed, and
// could have let a rename put an empty meta.json over a good one (outside
// review, 2026-12-23).  size() re-reads the file's size from the filesystem
// once it has been written to, so after a flush it says what is really
// there: the size must have grown by exactly n.
static bool writeAll(File &f, const void *b, size_t n) {
  const size_t before = f.size();
  if (f.write((const uint8_t *)b, n) != n) return false;
  f.flush();
  return f.size() == before + n;
}

/* ---------------------------------------------------------------- open --- */

uint32_t runstoreOpen(const CtPlan *p) {
  if (!gReady || !p) return 0;

  runstoreRotate();

  const uint32_t id = nextRunId();
  char dir[48];
  runDir(id, dir, sizeof(dir));
  if (!LittleFS.mkdir(dir)) {
    // An existing directory is not a failure; a genuinely unwritable one will
    // fail at the first file open below and be reported there.
  }
  // Listed if the directory exists, whatever happens below, because a walk
  // would count it: an empty directory left by a failed open is still one.
  if (LittleFS.exists(dir)) idsInsert(id);
  freeTouch(true);

  char path[72];
  runPath(id, "points.csv", path, sizeof(path));
  File f = LittleFS.open(path, FILE_WRITE);
  if (!f) return 0;
  {
    char hdr[640];   // eight cards with resistance columns is ~520 characters
    const int hn = runstoreCsvHeader(p, hdr, sizeof(hdr));
    if (hn <= 0 || hn >= (int)sizeof(hdr)) { f.close(); return 0; }
    // Proved on the flash like every other write here; a run that cannot
    // write its header cannot write its rows, so it does not start.
    if (!writeAll(f, hdr, (size_t)hn)) {
      f.close();
      runstoreRemove(id);
      return 0;
    }
  }
  f.close();

  // WHAT THE ENGINE WILL ACTUALLY DO, as its own file beside the plan.
  //
  // The plan is what was asked for; this is what it was turned into, and the
  // two are not the same claim.  A reader of points.csv needs it to make
  // sense of two columns that are otherwise bare integers: `curve` is a
  // step's tag and `idx` is a position on a step's grid, and both are
  // meaningless without the list.
  //
  // A SEPARATE FILE, NOT A BLOCK IN meta.json, for a measured reason.  The
  // meta record is read whole, patched and written back by runstoreClose()
  // below, through three 2 kB buffers and a 2.5 kB one; a two-card record is
  // already about 1 kB and eight cards add 440 B.  Eight steps of step list
  // would be another kilobyte in every one of those buffers, on a path where
  // a short read writes a truncated record back and nothing downstream
  // notices.  The step list never needs patching, so it never needs to be in
  // the file that does.
  //
  // A run whose steps.json is missing is a record from before version 4,
  // which is the same reading as a missing `schema` block meaning version 0.
  {
    // 2 kB, static: a step holds about 170 characters at two bound cards and
    // the list can hold eight of them, so an eight-curve family writes about
    // 1.4 kB.  Static for the same reason as the meta buffer below - this is
    // the loop task, whose 8 kB stack a 3 kB automatic has already overflowed
    // once in this file.
    static char sj[2048];
    const int sn = seqStepsJson(seqSteps(), sj, sizeof(sj));
    if (sn > 0 && sn < (int)sizeof(sj)) {
      runPath(id, "steps.json", path, sizeof(path));
      File sf = LittleFS.open(path, FILE_WRITE);
      // Part of a version 4 record, so a step list that did not land
      // stops the run from starting rather than leaving a record that
      // reads as a pre-version-4 one.
      const bool sok = sf && writeAll(sf, sj, (size_t)sn);
      if (sf) sf.close();
      if (!sok) {
        runstoreRemove(id);
        return 0;
      }
    }
  }

  // meta.json with verdict null.  NULL WHILE RUNNING, not "clean" or "ok":
  // a reader that finds a verdict has a finished run, and a reader that finds
  // null knows the run is either in progress or was interrupted.  Those are
  // different states from a clean one and must not share a spelling.
  runPath(id, "meta.json", path, sizeof(path));
  f = LittleFS.open(path, FILE_WRITE);
  if (!f) return 0;

  // THE CLASS IS THE FIRST FIELD because it decides how every later field is
  // read.  A reader that does not know which measurement this was cannot
  // interpret `curve` (a family index, or a thermal phase), and cannot know
  // whether a time column or a voltage axis is the independent variable.
  //
  // THIS BLOCK CARRIED A FORMAT/ARGUMENT MISMATCH, found while adding to it:
  // two earlier edits appended arguments - cool_per_w_ms, then the three
  // sweep-kind fields replacing a removed `vce_warp` - without touching the
  // format string.  Eight arguments were passed to five specifiers, and a
  // uint32_t was handed to a %.3f.  Which is exactly the defect -Wformat=2
  // exists to catch, so the real lesson is that this file was last compiled
  // before that flag was added rather than that the flag failed.
  // THE PLAN OBJECT COMES FROM seqPlanJson(), NOT FROM A COPY HERE.  It used
  // to be spelled out in this function, and the saved-defaults route needed
  // the same object - so one of the two would have gone stale the first time
  // a field was added, and the symptom would have been a form loading one
  // value while meta.json recorded another.  The comment above about eight
  // arguments and five specifiers is what a second copy of this costs.
  // THE SCHEMA BLOCK COMES FIRST, so a reader can decide whether it can read
  // the rest before it starts.  A version buried after the data it describes
  // is one a streaming parser meets too late.
  //
  // `record` is this file's format; `dut` and `dut_ver` are the device
  // package.  They move independently - see sweep.h - and the two together
  // are what let a parser written today read a record written by hardware
  // that does not exist yet, and an old record after the package moved on.
  // STATIC AND 2 kB, FOR TWO SEPARATE REASONS.
  //
  // Size: a two-card record measured 869 B before the schema block (+45) and
  // the binding table (+110 for two cards) landed on it, which put it level
  // with the old 1024 cap. A record that overflows here is deleted and said
  // out loud, so it would not have been silent - but it would have deleted
  // every run. Eight bound cards add about 440 B more, which is what the
  // headroom is for.
  //
  // Static: this is called from the loop task, whose stack is 8 kB, and
  // runstoreClose() below already records a 3 kB automatic buffer overflowing
  // it. A kilobyte was survivable; two on top of this function's other frames
  // is not worth finding out about.
  static char buf[3584];   // eight bound cards of cal snapshot is ~2.3 kB alone
  int n = snprintf(buf, sizeof(buf),
                   "{\"schema\":{\"record\":%u,\"dut\":\"%s\",\"dut_ver\":%u},"
                   "\"run_id\":%lu,\"verdict\":null,\"why\":\"\",\"plan\":",
                   (unsigned)CT_RECORD_VERSION, seqDutName(p->mclass),
                   (unsigned)seqDutVersion(p->mclass),
                   (unsigned long)id);
  if (n > 0 && n < (int)sizeof(buf)) {
    n += seqPlanJson(p, buf + n, sizeof(buf) - n);
  }
  if (n > 0 && n < (int)sizeof(buf)) {
    n += snprintf(buf + n, sizeof(buf) - n, ",\"cal\":{");
  }

  // THE CAL SNAPSHOT IS PART OF THE RECORD.  Without it a stored run's codes
  // cannot be re-derived against a later cal, which is the entire reason the
  // codes are stored; and the question "what constants produced these volts"
  // has no answer a year later.
  // Over the BINDINGS, so a plan using one card or eight stores the cal for
  // exactly the cards it used. The old loop walked two named slots and would
  // have recorded a two-card snapshot for an eight-card run.
  for (uint8_t k = 0; k < p->n_bind && n > 0 && n < (int)sizeof(buf); k++) {
    const uint8_t s = p->bind[k].card;
    const SmuCal *c = linkCal(s);
    if (!c) continue;
    n += snprintf(buf + n, sizeof(buf) - n,
      "%s\"slot%u\":{\"key\":%d,\"v_src_lsb\":%.9g,\"v_meas_offset\":%ld,"
      "\"v_meas_lsb\":%.9g,\"i_meas_lsb\":%.9g,\"i_meas_rout\":%.9g,"
      "\"i_meas_offset\":%d,\"tdie_v\":%ld,\"tdie_i\":%ld,"
      "\"selfcheck\":%u,\"rec\":%d,\"unit_id\":%u,\"prov\":%lld}",
      k ? "," : "", s, (int)c->cal_key, (double)c->v_src_lsb,
      (long)c->v_meas_offset, (double)c->v_meas_lsb, (double)c->i_meas_lsb,
      (double)c->i_meas_rout, (int)c->i_meas_offset,
      // Each converter's code at 298.000 K, which turns temp.csv's codes into
      // degC: T = 298 K x code / tdie.  2272596 is the typical, not this
      // board's own.
      (long)linkTempR0(s, false), (long)linkTempR0(s, true),
      (unsigned)linkCalSelfCheck(s),
      // WHICH BOARD, not just which slot: the slot is a DIP setting, so a run
      // recorded after two boards traded places is told apart by this.
      linkUnitKnown(s) ? (int)linkUnitState(s) : -1,
      (unsigned)linkUnitId(s),
      // Which fields were measured on this unit (SMU_PROV_* in
      // shared/smucalrec.h); -1 from a slave image that does not send it.
      linkUnitProvKnown(s) ? (long long)linkUnitProv(s) : -1LL);
  }

  if (n > 0 && n < (int)sizeof(buf)) {
    n += snprintf(buf + n, sizeof(buf) - n, "}}");
  }

  // A truncated meta record is worse than none: it is unparseable JSON that
  // looks like a file.  Refuse the run rather than leave one behind.
  if (n <= 0 || n >= (int)sizeof(buf)) {
    f.close();
    runstoreRemove(id);
    return 0;
  }

  const bool mok = writeAll(f, buf, (size_t)n);
  f.close();
  if (!mok) {
    runstoreRemove(id);
    return 0;
  }
  return id;
}

/* ----------------------------------------------------------------- row --- */

bool runstoreRow(uint32_t runId, const RunRow *r) {
  if (!gReady || !r) return false;
  freeTouch(false);

  char path[72];
  runPath(runId, "points.csv", path, sizeof(path));
  File f = LittleFS.open(path, FILE_APPEND);
  if (!f) return false;

  // Precision chosen per column, not uniformly.  vbe and vce at six places
  // because the measure resolution is 2.16 uV; currents at nine because the
  // current channel resolves 6.5 nA.  Rounding a column below what the
  // hardware resolves discards real measurement, and doing it in the stored
  // file discards it permanently.
  // Static: eight channels at ~80 B each with resistance does not belong on
  // the loop task's 8 kB stack, and rows are written one at a time.
  static char buf[768];
  int n = snprintf(buf, sizeof(buf), "%u,%u,%u,%u,%lu",
                   r->seq, r->curve, r->visit, r->idx,
                   (unsigned long)r->t_ms);

  for (uint8_t k = 0; k < r->n_ch && k < CT_MAX_BIND &&
                      n > 0 && n < (int)sizeof(buf); k++) {
    n += snprintf(buf + n, sizeof(buf) - n, ",%.6f,%.6f,%.9f,%ld,%ld",
                  (double)r->v_cmd[k], (double)r->v[k], (double)r->i[k],
                  (long)r->vcode[k], (long)r->icode[k]);
  }

  if (n > 0 && n < (int)sizeof(buf)) {
    n += snprintf(buf + n, sizeof(buf) - n, ",%lu,%u",
                  (unsigned long)r->skew_ms, r->clamp);
  }

  // Resistance and its noise SD, or two empty fields where ctResistance()
  // refuses: an empty field reads as absent, a zero would read as a short.
  // Six significant figures: the SD column says how many of them mean
  // anything at that operating point.
  for (uint8_t k = 0; k < r->n_ch && k < CT_MAX_BIND &&
                      n > 0 && n < (int)sizeof(buf); k++) {
    float ohms = 0.0f, sd = 0.0f;
    if (ctResistance(r->v[k], r->i[k], &ohms, &sd)) {
      n += snprintf(buf + n, sizeof(buf) - n, ",%.6g,%.3g",
                    (double)ohms, (double)sd);
    } else {
      n += snprintf(buf + n, sizeof(buf) - n, ",,");
    }
  }
  if (n > 0 && n < (int)sizeof(buf)) {
    n += snprintf(buf + n, sizeof(buf) - n, "\n");
  }

  if (n <= 0 || n >= (int)sizeof(buf)) { f.close(); return false; }
  // EVERY BYTE OR A FAILURE.  The count was dropped, so a flash that took part
  // of a row, or none of it, still returned true and the run ended clean with
  // rows missing: 4 of 9 in the outside review, 2026-12-23.
  const bool ok = writeAll(f, buf, (size_t)n);
  f.close();
  return ok;
}

/* ------------------------------------------------------- temp anchor --- */

bool runstoreTempRow(uint32_t runId, const RunTempRow *r) {
  if (!gReady || !r) return false;
  freeTouch(false);

  char path[72];
  runPath(runId, "temp.csv", path, sizeof(path));

  // THE HEADER IS WRITTEN ON FIRST USE, not at runstoreOpen().  A run that
  // never reaches an anchor gets no temp.csv at all, which is the honest
  // state: an empty file with a header says "measured nothing", where a
  // missing file says "never sampled", and those are different facts about
  // a short or aborted run.
  //
  // The column count depends on the slot mask, so the header has to be
  // written once the first sample's mask is known rather than guessed at
  // open time from an inventory that may since have changed.
  const bool fresh = !LittleFS.exists(path);

  File f = LittleFS.open(path, fresh ? FILE_WRITE : FILE_APPEND);
  if (!f) return false;

  // Eight slots of header is ~290 characters and the coprocessor's columns
  // add ~45, so 320 would refuse the header of a fully populated stack.
  char buf[400];
  int n = 0;

  if (fresh) {
    n = snprintf(buf, sizeof(buf), "t_ms,seq,curve,host_die_c");
    for (uint8_t k = 0; k < LINK_MAX_SLOTS && n > 0 && n < (int)sizeof(buf); k++) {
      if (!(r->slotmask & (1u << k))) continue;
      n += snprintf(buf + n, sizeof(buf) - n,
                    ",s%u_vcode,s%u_icode,s%u_vok,s%u_iok", k, k, k, k);
    }
    // LAST, so a reader that indexes the earlier columns by position is
    // unchanged by them.
    if (n > 0 && n < (int)sizeof(buf)) {
      n += snprintf(buf + n, sizeof(buf) - n,
                    ",mcu_tcode,mcu_refcode,mcu_cal125,mcu_ok");
    }
    if (n > 0 && n < (int)sizeof(buf)) {
      n += snprintf(buf + n, sizeof(buf) - n, "\n");
    }
    if (n <= 0 || n >= (int)sizeof(buf)) { f.close(); return false; }
    if (!writeAll(f, buf, (size_t)n)) { f.close(); return false; }
    n = 0;
  }

  n = snprintf(buf, sizeof(buf), "%lu,%u,%u,",
               (unsigned long)r->t_ms, r->seq, r->curve);

  // AN UNREAD SENSOR IS EMPTY, NEVER ZERO.  A zero in a temperature column
  // reads as a measurement near freezing; an empty field reads as absent,
  // which is what it is.  Same rule as the null in the JSON.
  if (n > 0 && n < (int)sizeof(buf)) {
    if (isnan(r->host_c)) n += snprintf(buf + n, sizeof(buf) - n, "");
    else n += snprintf(buf + n, sizeof(buf) - n, "%.2f", (double)r->host_c);
  }

  for (uint8_t k = 0; k < LINK_MAX_SLOTS && n > 0 && n < (int)sizeof(buf); k++) {
    if (!(r->slotmask & (1u << k))) continue;
    // The code is recorded even when its plausibility check failed, with the
    // flag beside it: "the mode did not engage and this came back instead" is
    // evidence, and discarding it would leave a gap nobody could explain.
    // What the flag prevents is that code being read as a temperature.
    n += snprintf(buf + n, sizeof(buf) - n, ",%ld,%ld,%u,%u",
                  (long)r->vcode[k], (long)r->icode[k],
                  (r->okmask & (1u << (2 * k))) ? 1u : 0u,
                  (r->okmask & (1u << (2 * k + 1))) ? 1u : 0u);
  }

  // Empty, not zero, when no reading came: the same rule as host_die_c.
  if (n > 0 && n < (int)sizeof(buf)) {
    if (r->mcu_valid) {
      n += snprintf(buf + n, sizeof(buf) - n, ",%ld,%ld,%ld,%u",
                    (long)r->mcu_tcode, (long)r->mcu_refcode,
                    (long)r->mcu_cal125, r->mcu_ok ? 1u : 0u);
    } else {
      n += snprintf(buf + n, sizeof(buf) - n, ",,,,");
    }
  }

  if (n > 0 && n < (int)sizeof(buf)) {
    n += snprintf(buf + n, sizeof(buf) - n, "\n");
  }
  if (n <= 0 || n >= (int)sizeof(buf)) { f.close(); return false; }
  const bool ok = writeAll(f, buf, (size_t)n);
  f.close();
  return ok;
}

/* --------------------------------------------------------------- close --- */

bool runstoreClose(uint32_t runId, CtVerdict verdict, const char *why) {
  if (!gReady) return false;
  freeTouch(true);

  char path[72];
  runPath(runId, "meta.json", path, sizeof(path));

  // Read, patch the two fields, write back.  The record is small and this is
  // once per run, so a rewrite is cheaper to reason about than an in-place
  // edit of a JSON file - and an in-place edit that gets the length wrong
  // produces a file that parses into the wrong value rather than failing.
  File f = LittleFS.open(path, FILE_READ);
  if (!f) return false;
  // MUST BE AT LEAST AS LARGE AS THE WRITER'S.  A short read here would
  // truncate `tail` and write that truncation back as the whole file - the
  // needle sits near the front, so strstr() would still succeed and the
  // record would be silently replaced by a prefix of itself. Unlike the
  // writer, nothing downstream would notice.
  //
  // IT WAS NOT.  This was 2048 while the writer allows 3584 (eight bound
  // cards of calibration snapshot), so a run on more than about four cards
  // would have been closed as a prefix of itself (outside review,
  // 2026-12-23).  Now larger than the writer's buffer, and a file that still
  // does not fit is refused rather than truncated: the run then keeps
  // `verdict:null`, which is wrong but visibly so.
  //
  // Static for the same reason as the stream buffer in ctweb.h: automatic
  // storage this size overflowed the loop task's 8 KB stack.  Only ever
  // reached from the loop task.
  static char buf[4096];
  const size_t fsz = f.size();
  if (fsz >= sizeof(buf)) { f.close(); return false; }
  const size_t got = f.readBytes(buf, sizeof(buf) - 1);
  buf[got] = '\0';
  f.close();
  if (got != fsz) return false;

  const char *needle = "\"verdict\":null,\"why\":\"\"";
  char *at = strstr(buf, needle);
  if (!at) return false;

  // WRITTEN IN THREE PIECES STRAIGHT FROM `buf` - the part before the
  // placeholder, the two fields, and the part after it - rather than
  // assembled in head, tail and out buffers first.  Those were three more
  // static buffers, 6.5 KB, each of which needed its own size kept ahead of
  // the writer's, and the last of them is where an overflow returned false
  // and left a finished run reading as still running.
  const size_t headLen = (size_t)(at - buf);
  const char *tail = at + strlen(needle);

  char fields[200];
  const int fn = snprintf(fields, sizeof(fields), "\"verdict\":\"%s\",\"why\":\"%s\"",
                          seqVerdictName(verdict), why ? why : "");
  if (fn <= 0 || fn >= (int)sizeof(fields)) return false;

  // WRITTEN BESIDE IT, THEN RENAMED OVER IT.  Opening meta.json to write
  // truncates it, so a write that failed partway left it EMPTY - the plan,
  // the calibration snapshot and the run id gone with the verdict (found by
  // tests/host/tests.cpp, a_record_that_cannot_be_closed_is_not_reported_
  // clean).  A rename replaces the old file only once every byte of the new
  // one is down, so a failure leaves the record as it was: `verdict: null`,
  // which is wrong but visibly so.
  char tmp[80];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  f = LittleFS.open(tmp, FILE_WRITE);
  if (!f) return false;
  // Each piece proved on the flash (writeAll), so the file the rename puts
  // in place is the whole record: head, fields and tail added together.
  const size_t tailLen = strlen(tail);
  const bool ok = writeAll(f, buf, headLen) &&
                  writeAll(f, fields, (size_t)fn) &&
                  writeAll(f, tail, tailLen) &&
                  f.size() == headLen + (size_t)fn + tailLen;
  f.close();
  if (!ok || !LittleFS.rename(tmp, path)) {
    LittleFS.remove(tmp);
    return false;
  }
  return true;
}

/* ------------------------------------------------------------ listing  --- */

uint16_t runstoreRunCount(void) {
  if (!gReady) return 0;
  if (gIdsOk) return gIdN;
  File d = LittleFS.open(RUNS_DIR);
  if (!d) return 0;
  uint16_t n = 0;
  File e;
  while ((e = d.openNextFile())) { if (e.isDirectory()) n++; e.close(); }
  d.close();
  return n;
}

bool runstoreRunIdAt(uint16_t i, uint32_t *idOut) {
  if (!gReady) return false;
  if (gIdsOk) {
    if (i >= gIdN) return false;
    if (idOut) *idOut = gIds[i];
    return true;
  }
  File d = LittleFS.open(RUNS_DIR);
  if (!d) return false;
  uint16_t k = 0;
  File e;
  bool found = false;
  while ((e = d.openNextFile())) {
    if (e.isDirectory()) {
      if (k == i) {
        const char *nm = e.name();
        const char *slash = strrchr(nm, '/');
        if (slash) nm = slash + 1;
        if (idOut) *idOut = (uint32_t)strtoul(nm, nullptr, 10);
        found = true;
      }
      k++;
    }
    e.close();
    if (found) break;
  }
  d.close();
  return found;
}

bool runstoreRemove(uint32_t runId) {
  if (!gReady) return false;
  char path[72];
  runPath(runId, "points.csv", path, sizeof(path));
  LittleFS.remove(path);
  runPath(runId, "meta.json", path, sizeof(path));
  LittleFS.remove(path);
  // EVERY FILE A RUN CAN HOLD, named here.  rmdir() below fails on a
  // non-empty directory, so a file this list forgets leaves the directory
  // behind - and a directory with no meta.json still counts as a run in the
  // listing, so rotation would keep deleting around it forever.  A record
  // from before version 4 has no steps.json and remove() on a missing file is
  // not an error.
  runPath(runId, "steps.json", path, sizeof(path));
  LittleFS.remove(path);
  // temp.csv was missing from this list, so every run that reached a
  // temperature anchor kept its directory: delete and rotation both failed
  // on it, and the board held 15 runs against a limit of 12 (found by an
  // outside review, 2026-12-23, and seen on /api/runs the same day).
  runPath(runId, "temp.csv", path, sizeof(path));
  LittleFS.remove(path);
  // runstoreClose()'s scratch file, left behind only by a power cut between
  // its write and its rename.
  runPath(runId, "meta.json.tmp", path, sizeof(path));
  LittleFS.remove(path);
  char dir[48];
  runDir(runId, dir, sizeof(dir));
  freeTouch(true);
  const bool gone = LittleFS.rmdir(dir);
  // Off the list only if the directory really went, because a walk would
  // still count one that did not.
  if (gone || !LittleFS.exists(dir)) idsDelete(runId);
  return gone;
}

void runstoreRotate(void) {
  if (!gReady) return;
  // Oldest-first by id, which is monotonic, so the lowest id is the oldest
  // run.  Deliberately simple: a rotation policy that needs sorting needs
  // memory proportional to the run count, and the point of rotating is to
  // bound resources.
  while (runstoreRunCount() > RUNSTORE_KEEP_RUNS) {
    uint32_t lowest = 0xFFFFFFFFUL;
    const uint16_t n = runstoreRunCount();
    for (uint16_t i = 0; i < n; i++) {
      uint32_t id = 0;
      if (runstoreRunIdAt(i, &id) && id < lowest) lowest = id;
    }
    if (lowest == 0xFFFFFFFFUL) break;
    if (!runstoreRemove(lowest)) break;
  }
}
