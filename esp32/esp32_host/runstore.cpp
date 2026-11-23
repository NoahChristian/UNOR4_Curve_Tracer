// Run storage on LittleFS.  See runstore.h for why the file is the record.

#include "runstore.h"

#include <LittleFS.h>
#include <Preferences.h>

#include "link.h"

static bool gReady = false;

#define RUNS_DIR "/runs"

static Preferences gPrefs;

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
  runstoreRotate();
  return true;
}

bool runstoreReady(void) { return gReady; }

uint32_t runstoreFreeBytes(void) {
  if (!gReady) return 0;
  const size_t total = LittleFS.totalBytes();
  const size_t used  = LittleFS.usedBytes();
  return (total > used) ? (uint32_t)(total - used) : 0;
}

uint32_t runstoreTotalBytes(void) {
  if (!gReady) return 0;
  return (uint32_t)LittleFS.totalBytes();
}

const char *runstoreCsvHeader(void) {
  return "seq,curve,visit,idx,t_ms,vbe_cmd,vce_cmd,vbe,ib,vce,ic,"
         "vbe_code,ib_code,vce_code,ic_code,skew_ms,clamp\n";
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

  char path[72];
  runPath(id, "points.csv", path, sizeof(path));
  File f = LittleFS.open(path, FILE_WRITE);
  if (!f) return 0;
  f.print(runstoreCsvHeader());
  f.close();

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
  static char buf[2048];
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
      "\"i_meas_offset\":%d,\"selfcheck\":%u}",
      k ? "," : "", s, (int)c->cal_key, (double)c->v_src_lsb,
      (long)c->v_meas_offset, (double)c->v_meas_lsb, (double)c->i_meas_lsb,
      (double)c->i_meas_rout, (int)c->i_meas_offset,
      (unsigned)linkCalSelfCheck(s));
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

  f.print(buf);
  f.close();
  return id;
}

/* ----------------------------------------------------------------- row --- */

bool runstoreRow(uint32_t runId, const RunRow *r) {
  if (!gReady || !r) return false;

  char path[72];
  runPath(runId, "points.csv", path, sizeof(path));
  File f = LittleFS.open(path, FILE_APPEND);
  if (!f) return false;

  // Precision chosen per column, not uniformly.  vbe and vce at six places
  // because the measure resolution is 2.16 uV; currents at nine because the
  // current channel resolves 6.5 nA.  Rounding a column below what the
  // hardware resolves discards real measurement, and doing it in the stored
  // file discards it permanently.
  char buf[160];
  int n = snprintf(buf, sizeof(buf),
    "%u,%u,%u,%u,%lu,%.6f,%.6f,%.6f,%.9f,%.6f,%.9f,"
    "%ld,%ld,%ld,%ld,%lu,%u\n",
    r->seq, r->curve, r->visit, r->idx, (unsigned long)r->t_ms,
    (double)r->vbe_cmd, (double)r->vce_cmd,
    (double)r->vbe, (double)r->ib, (double)r->vce, (double)r->ic,
    (long)r->vbe_code, (long)r->ib_code, (long)r->vce_code, (long)r->ic_code,
    (unsigned long)r->skew_ms, r->clamp);

  if (n <= 0 || n >= (int)sizeof(buf)) { f.close(); return false; }
  f.write((const uint8_t *)buf, (size_t)n);
  f.close();
  return true;
}

/* --------------------------------------------------------------- close --- */

bool runstoreClose(uint32_t runId, CtVerdict verdict, const char *why) {
  if (!gReady) return false;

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
  static char buf[2048];
  const size_t got = f.readBytes(buf, sizeof(buf) - 1);
  buf[got] = '\0';
  f.close();

  const char *needle = "\"verdict\":null,\"why\":\"\"";
  char *at = strstr(buf, needle);
  if (!at) return false;

  // Static for the same reason as the stream buffer in ctweb.h: three
  // kilobytes of automatic storage here sat in a frame beside a four-kilobyte
  // one and overflowed the loop task's 8 KB stack.  `buf` above was already
  // static, which is what makes the rest standing out as stack so easy to
  // miss. Only ever reached from the loop task.
  static char tail[2048];
  snprintf(tail, sizeof(tail), "%s", at + strlen(needle));

  static char head[2048];
  const size_t headLen = (size_t)(at - buf);
  if (headLen >= sizeof(head)) return false;
  memcpy(head, buf, headLen);
  head[headLen] = '\0';

  // SIZED FOR THE RECORD PLUS THE LONGEST `why`, with room spare.  A real
  // two-slot record measures 869 B against the 1024 the writer allows, and
  // `why` comes from a 128-byte buffer - so the patched result can reach
  // about 1170 today and more as the schema block and a third slot's cal
  // arrive.
  //
  // IT MATTERS MORE HERE THAN AT CREATION.  An overflow in the writer removes
  // the run and says so; an overflow here just returns false, and the run
  // keeps `verdict:null` - which a reader is told means STILL RUNNING. A
  // finished run that reads as running forever is the quiet failure.
  static char out[2560];
  int n = snprintf(out, sizeof(out), "%s\"verdict\":\"%s\",\"why\":\"%s\"%s",
                   head, seqVerdictName(verdict), why ? why : "", tail);
  if (n <= 0 || n >= (int)sizeof(out)) return false;

  f = LittleFS.open(path, FILE_WRITE);
  if (!f) return false;
  f.print(out);
  f.close();
  return true;
}

/* ------------------------------------------------------------ listing  --- */

uint16_t runstoreRunCount(void) {
  if (!gReady) return 0;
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
  char dir[48];
  runDir(runId, dir, sizeof(dir));
  return LittleFS.rmdir(dir);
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
