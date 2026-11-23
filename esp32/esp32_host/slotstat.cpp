// slotstat.cpp - per-OTA-slot reset counters.  See slotstat.h for why the
// cause is charged to the slot that was running before this boot rather than
// to the one running now, which is the only subtle thing in here.

#include "slotstat.h"

#include <Arduino.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <string.h>

// THE CRC COMES FROM shared/, not from a third copy written here.  sweep.cpp
// has a private seqCrc32() and smucalrec.h has smuCalRecCrc32(); of the two
// only the shared one is reachable, and reaching for it is what keeps this
// repository's count of CRC32 implementations from becoming three.  It is a
// standard polynomial rather than a project transform, so sharing it across
// unrelated records costs nothing in meaning.
#include <smucalrec.h>

#define SLOTSTAT_MAGIC   0x43545331UL    /* 'CTS1' */
#define SLOTSTAT_LAYOUT  1
#define SLOTSTAT_NS      "ctrace"
#define SLOTSTAT_PREV    "rst_prev"

// 0xFF is not a valid app-partition subtype, so it serves as "nothing stored"
// without a second key to say whether the first one is present.
#define SLOT_SUB_NONE    0xFF

typedef struct {
  uint32_t boots;                  // times this slot started executing
  uint32_t ends[SLOT_CAUSE_N];     // how its runs ended, by cause
  uint32_t reverts;                // times otaService() rolled it back off
} SlotStat;

typedef struct {
  uint32_t magic;
  uint16_t size;                   // sizeof(SlotStat) when written
  uint8_t  layout;                 // SLOTSTAT_LAYOUT; see slotstat.h
  uint8_t  pad;
  uint32_t crc;                    // over the SlotStat bytes only
  SlotStat s;
} SlotStatRec;

typedef struct {
  uint8_t  sub;
  bool     running;
  bool     have;                   // a valid stored record was found
  char     label[20];
  SlotStat s;
  char     line[256];
} Slot;

static Slot    gSlot[SLOTSTAT_MAX_SLOTS];
static uint8_t gSlots = 0;

// ONE TABLE, AND health.h READS IT.  These are the names that have always
// appeared in `reset` and in the README, so they are not free to change, and
// a second copy of them beside this one is the drift this bench has paid for
// more than once.
static const char *const kCause[SLOT_CAUSE_N] = {
  "poweron", "external", "software", "panic", "int_wdt", "task_wdt",
  "other_wdt", "deepsleep", "brownout", "sdio", "unknown",
};

const char *slotStatCauseName(uint8_t cause) {
  return (cause < SLOT_CAUSE_N) ? kCause[cause] : "unknown";
}

uint8_t slotStatCauseNow(void) {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return SLOT_CAUSE_POWERON;
    case ESP_RST_EXT:       return SLOT_CAUSE_EXTERNAL;
    case ESP_RST_SW:        return SLOT_CAUSE_SOFTWARE;
    case ESP_RST_PANIC:     return SLOT_CAUSE_PANIC;
    case ESP_RST_INT_WDT:   return SLOT_CAUSE_INT_WDT;
    case ESP_RST_TASK_WDT:  return SLOT_CAUSE_TASK_WDT;
    case ESP_RST_WDT:       return SLOT_CAUSE_OTHER_WDT;
    case ESP_RST_DEEPSLEEP: return SLOT_CAUSE_DEEPSLEEP;
    case ESP_RST_BROWNOUT:  return SLOT_CAUSE_BROWNOUT;
    case ESP_RST_SDIO:      return SLOT_CAUSE_SDIO;
    default:                return SLOT_CAUSE_UNKNOWN;
  }
}

/* ------------------------------------------------------------- storage --- */

static void slotKey(char *k, size_t cap, uint8_t sub) {
  snprintf(k, cap, "rst_s%02X", (unsigned)sub);
}

static bool recLoad(uint8_t sub, SlotStat *out) {
  char k[12];
  slotKey(k, sizeof(k), sub);

  Preferences p;
  if (!p.begin(SLOTSTAT_NS, true)) return false;   // absent namespace is fine
  SlotStatRec r;
  const size_t got = p.getBytes(k, &r, sizeof(r));
  p.end();

  if (got != sizeof(r)) return false;
  if (r.magic != SLOTSTAT_MAGIC) return false;
  if (r.layout != SLOTSTAT_LAYOUT) return false;
  if (r.size != (uint16_t)sizeof(SlotStat)) return false;
  if (r.crc != smuCalRecCrc32((const uint8_t *)&r.s, (uint16_t)sizeof(r.s)))
    return false;

  *out = r.s;
  return true;
}

static bool recSave(uint8_t sub, const SlotStat *s) {
  char k[12];
  slotKey(k, sizeof(k), sub);

  SlotStatRec r;
  memset(&r, 0, sizeof(r));
  r.magic  = SLOTSTAT_MAGIC;
  r.size   = (uint16_t)sizeof(SlotStat);
  r.layout = SLOTSTAT_LAYOUT;
  r.s      = *s;
  r.crc    = smuCalRecCrc32((const uint8_t *)&r.s, (uint16_t)sizeof(r.s));

  Preferences p;
  if (!p.begin(SLOTSTAT_NS, false)) return false;
  const size_t put = p.putBytes(k, &r, sizeof(r));
  p.end();
  return put == sizeof(r);
}

/* ---------------------------------------------------------- the slots ---- */

// Read the partition table once.  Sorted by subtype so the order is a
// property of the layout rather than of however the table happens to be
// written: factory (0x00) first, then app0 (0x10), app1 (0x11).
static void slotEnumerate(void) {
  const esp_partition_t *run = esp_ota_get_running_partition();

  gSlots = 0;
  esp_partition_iterator_t it = esp_partition_find(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, NULL);
  while (it) {
    if (gSlots >= SLOTSTAT_MAX_SLOTS) { esp_partition_iterator_release(it); break; }
    const esp_partition_t *p = esp_partition_get(it);
    if (p) {
      Slot *s = &gSlot[gSlots++];
      memset(s, 0, sizeof(*s));
      s->sub     = (uint8_t)p->subtype;
      s->running = (run && p->address == run->address);
      snprintf(s->label, sizeof(s->label), "%s", p->label);
    }
    it = esp_partition_next(it);
  }

  for (uint8_t i = 1; i < gSlots; i++) {
    for (uint8_t j = i; j && gSlot[j].sub < gSlot[j - 1].sub; j--) {
      const Slot t = gSlot[j]; gSlot[j] = gSlot[j - 1]; gSlot[j - 1] = t;
    }
  }
}

static uint32_t slotEndTotal(const SlotStat *s) {
  uint32_t t = 0;
  for (uint8_t c = 0; c < SLOT_CAUSE_N; c++) t += s->ends[c];
  return t;
}

// THE LEDGER CHECK, as a signed difference rather than a boolean.  A slot that
// is running now has one run still open, so its endings should be one behind
// its boots; one that is not running should balance exactly.  A non-zero
// result means a write did not land or the namespace was cleared, and the
// counts below it are a floor rather than a total.  Reported only - see
// slotstat.h on why a bookkeeping field never refuses anything.
static long slotLedgerOff(const Slot *s) {
  const uint32_t expect = s->running ? (s->s.boots ? s->s.boots - 1u : 0u)
                                     : s->s.boots;
  return (long)slotEndTotal(&s->s) - (long)expect;
}

static void slotBuildLine(Slot *s) {
  char  *b = s->line;
  size_t cap = sizeof(s->line);

  int n = snprintf(b, cap, "%s%s: ", s->label, s->running ? " (running)" : "");
  if (n < 0 || (size_t)n >= cap) return;

  // NOT THE SAME AS ZERO BOOTS.  A slot with no record has never run under a
  // firmware that counted, which is the ordinary state of the other slot on a
  // board that has only ever been flashed over USB.  Saying "0 boots" there
  // would read as an image that was tried and never started.
  if (!s->have) {
    snprintf(b + n, cap - n, "nothing counted yet");
    return;
  }

  const uint32_t tot = slotEndTotal(&s->s);
  n += snprintf(b + n, cap - n, "%lu boot%s, %lu ended",
                (unsigned long)s->s.boots, s->s.boots == 1 ? "" : "s",
                (unsigned long)tot);
  if (n < 0 || (size_t)n >= cap) return;

  if (tot) {
    bool first = true;
    n += snprintf(b + n, cap - n, " (");
    for (uint8_t c = 0; c < SLOT_CAUSE_N && n > 0 && (size_t)n < cap; c++) {
      if (!s->s.ends[c]) continue;
      n += snprintf(b + n, cap - n, "%s%lu %s", first ? "" : ", ",
                    (unsigned long)s->s.ends[c], kCause[c]);
      first = false;
    }
    if (n > 0 && (size_t)n < cap) n += snprintf(b + n, cap - n, ")");
  }
  if (n < 0 || (size_t)n >= cap) return;

  if (s->s.reverts) {
    n += snprintf(b + n, cap - n, ", %lu revert%s",
                  (unsigned long)s->s.reverts, s->s.reverts == 1 ? "" : "s");
  }
  if (n < 0 || (size_t)n >= cap) return;

  const long off = slotLedgerOff(s);
  if (off) {
    snprintf(b + n, cap - n, ", ledger off by %+ld (counts are a floor)", off);
  }
}

static void slotBuildLines(void) {
  for (uint8_t i = 0; i < gSlots; i++) slotBuildLine(&gSlot[i]);
}

/* --------------------------------------------------------------- begin --- */

void slotStatBegin(void) {
  slotEnumerate();

  const uint8_t cause = slotStatCauseNow();

  uint8_t prev = SLOT_SUB_NONE;
  {
    Preferences p;
    if (p.begin(SLOTSTAT_NS, true)) {
      prev = p.getUChar(SLOTSTAT_PREV, SLOT_SUB_NONE);
      p.end();
    }
  }

  int8_t runIx = -1, prevIx = -1;
  for (uint8_t i = 0; i < gSlots; i++) {
    gSlot[i].have = recLoad(gSlot[i].sub, &gSlot[i].s);
    if (gSlot[i].running) runIx = (int8_t)i;
    if (prev != SLOT_SUB_NONE && gSlot[i].sub == prev) prevIx = (int8_t)i;
  }

  if (runIx >= 0 && prevIx == runIx) {
    // THE ORDINARY BOOT, AND THE REASON FOR THE SPECIAL CASE: the slot that
    // ended a run and the slot that started one are the same, so both
    // increments go into one record and cost one write.  Every boot that is
    // not an update or a revert lands here.
    gSlot[runIx].s.boots++;
    gSlot[runIx].s.ends[cause]++;
    gSlot[runIx].have = true;
    recSave(gSlot[runIx].sub, &gSlot[runIx].s);
  } else {
    // An update, a revert, or the first boot of all.  prevIx < 0 means there
    // is nothing to charge the ending to - a blank namespace, or a partition
    // table that no longer holds the slot the marker names - and dropping it
    // is right: a cause charged to the wrong image is worse than one nobody
    // recorded.
    if (prevIx >= 0) {
      gSlot[prevIx].s.ends[cause]++;
      gSlot[prevIx].have = true;
      recSave(gSlot[prevIx].sub, &gSlot[prevIx].s);
    }
    if (runIx >= 0) {
      gSlot[runIx].s.boots++;
      gSlot[runIx].have = true;
      recSave(gSlot[runIx].sub, &gSlot[runIx].s);
    }
  }

  // Only when it changed, so the common boot writes one record and nothing
  // else.  NVS skips a putUChar of an unchanged value itself, but relying on
  // that would make the write count a property of the library rather than of
  // this file.
  if (runIx >= 0 && prev != gSlot[runIx].sub) {
    Preferences p;
    if (p.begin(SLOTSTAT_NS, false)) {
      p.putUChar(SLOTSTAT_PREV, gSlot[runIx].sub);
      p.end();
    }
  }

  slotBuildLines();
}

/* -------------------------------------------------------------- revert --- */

void slotStatCountRevert(void) {
  for (uint8_t i = 0; i < gSlots; i++) {
    if (!gSlot[i].running) continue;
    gSlot[i].s.reverts++;
    gSlot[i].have = true;
    recSave(gSlot[i].sub, &gSlot[i].s);
    slotBuildLine(&gSlot[i]);
    return;
  }
}

/* ----------------------------------------------------------- reporting --- */

uint8_t slotStatLineCount(void) { return gSlots; }

const char *slotStatLine(uint8_t i) {
  return (i < gSlots) ? gSlot[i].line : "";
}

int slotStatJson(char *b, size_t cap) {
  int n = snprintf(b, cap, "[");
  if (n < 0 || (size_t)n >= cap) return n;

  for (uint8_t i = 0; i < gSlots; i++) {
    const Slot *s = &gSlot[i];
    n += snprintf(b + n, cap - n,
                  "%s{\"slot\":\"%s\",\"subtype\":%u,\"running\":%s,"
                  "\"counted\":%s,\"boots\":%lu,\"reverts\":%lu,"
                  "\"ledger_off\":%ld,\"ends\":{",
                  i ? "," : "", s->label, (unsigned)s->sub,
                  s->running ? "true" : "false",
                  s->have ? "true" : "false",
                  (unsigned long)s->s.boots, (unsigned long)s->s.reverts,
                  s->have ? slotLedgerOff(s) : 0L);
    if (n < 0 || (size_t)n >= cap) return n;

    // ONLY THE CAUSES THAT HAPPENED.  Eleven zeros per slot would triple the
    // response to say nothing, and a reader wanting the full set has the
    // names in slotstat.h.
    bool first = true;
    for (uint8_t c = 0; c < SLOT_CAUSE_N; c++) {
      if (!s->s.ends[c]) continue;
      n += snprintf(b + n, cap - n, "%s\"%s\":%lu", first ? "" : ",",
                    kCause[c], (unsigned long)s->s.ends[c]);
      first = false;
      if (n < 0 || (size_t)n >= cap) return n;
    }
    n += snprintf(b + n, cap - n, "}}");
    if (n < 0 || (size_t)n >= cap) return n;
  }

  n += snprintf(b + n, cap - n, "]");
  return n;
}

/* ------------------------------------------------------------- clearing --- */

bool slotStatClear(void) {
  Preferences p;
  if (!p.begin(SLOTSTAT_NS, false)) return false;
  for (uint8_t i = 0; i < gSlots; i++) {
    char k[12];
    slotKey(k, sizeof(k), gSlot[i].sub);
    p.remove(k);
  }
  p.remove(SLOTSTAT_PREV);
  p.end();

  for (uint8_t i = 0; i < gSlots; i++) {
    memset(&gSlot[i].s, 0, sizeof(gSlot[i].s));
    gSlot[i].have = false;
  }

  // THE RUNNING SLOT RESTARTS AT ONE BOOT, NOT AT ZERO.  It is executing, so
  // a baseline claiming it has never booted is false the moment it is written
  // - and it would also leave the ledger check reading -1 on a freshly
  // cleared board, which is exactly the alarm that should mean something.
  for (uint8_t i = 0; i < gSlots; i++) {
    if (!gSlot[i].running) continue;
    gSlot[i].s.boots = 1;
    gSlot[i].have    = true;
    recSave(gSlot[i].sub, &gSlot[i].s);
    if (p.begin(SLOTSTAT_NS, false)) {
      p.putUChar(SLOTSTAT_PREV, gSlot[i].sub);
      p.end();
    }
    break;
  }

  slotBuildLines();
  return true;
}
