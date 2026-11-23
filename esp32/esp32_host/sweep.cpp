// The sweep sequencer.  See sweep.h for the design and the two structural
// safety properties.

#include "sweep.h"

#include <math.h>
#include <orderpolicy.h>
#include <Preferences.h>

#include "link.h"
#include "runstore.h"

/* ------------------------------------------------------------- limits  --- */

// The compliance window the hardware can actually set.  Below about 1 mA the
// limit DAC is uncalibrated territory and the limit is not trustworthy; above
// 40 mA the output stage cannot hold it.  The project ceiling is 20 mA, well
// inside both.
// RAISED FROM 20 mA, which was a project decision rather than a hardware one,
// to the measured silicon limit less margin.
//
// The limit DAC's own code range ends at 41.32 mA on the source path and
// 40.65 mA on the SINK path - different constants, and `S` sets both in one
// line, so the sink is what binds.  40 mA sits inside it with a little room.
//
// What forced the change: a 7-curve BD139 family at V_BE up to 0.720 V had its
// top two curves pinned at the 20 mA limit with V_CE collapsed below 70 mV,
// which is a vertical line at the origin rather than an output characteristic.
// The device wanted about 30 mA at 0.690 V.
//
// DUT POWER IS NOT LOOSENED BY THIS.  p_max_w is a separate gate with no
// default that passes, so a plan reaching 40 mA at 12.5 V must declare the
// 0.5 W it implies. The compliance gate's job is only to refuse what the
// hardware cannot do.
//
// GATE_ILIM_MIN_A/MAX_A and GATE_V_MIN/MAX now live in sweep.h, because the
// manual setpoint behind the live monitor has to be held to the same
// envelope as a planned one. The reasoning that established those numbers
// moved with them rather than being left behind here.

#define GATE_SETTLE_MIN_MS   150UL   // below one conversion no window is clean

// THE TEMPERATURE SETTLING CEILING, and it was raised from 10 s to 200 s once
// the thermal relaxation had actually been measured rather than guessed at.
// The DUT relaxes with tau1 ~ 11.5 s (22% of the amplitude) and tau2 ~ 46 s
// (78%), so 10 s was 0.2 tau2: a rest that short does not return the junction
// to ambient, it just moves where on the decay the next point starts from.
// 200 s is ~4.3 tau2, which is the first value at which "cooled" is a
// statement about the device rather than about the clock.
//
// It is deliberately NOT unbounded.  cool_ms is paid on EVERY point, so this
// ceiling on a 4096-point plan is still a 9-day run - the gate bounds the
// per-point rest and the point_count gate bounds the product, and neither
// alone is enough.  See docs/thermal-stimulus-response-2026-11-22.md for the
// fits these numbers come from.
#define GATE_COOL_MAX_MS  200000UL

// 60 s/W: at the 0.26 W a BD139 draws here that is 15.6 s - comfortably inside
// the flat ceiling above, so for ordinary power the per-watt term is the one
// that binds, and a typo of a further decimal is not.
#define GATE_COOL_PER_W_MAX 60000UL
#define GATE_POINTS_MAX      4096

typedef enum {
  G_OK = 0, G_SLOTS, G_SAME_SLOT, G_SLOT_ABSENT, G_CAL,
  G_N_CURVES, G_N_VCE, G_V_RANGE, G_ILIM_RANGE, G_POWER,
  G_SETTLE, G_POINTS, G_FLASH, G_LINK
} GateId;

static char gWhy[128];
static char gRunWhy[96];

/* -------------------------------------------------------------- state  --- */

static CtPlan    gPlan;
static SeqPhase  gPhase      = SQ_IDLE;
static CtVerdict gVerdict    = CT_VERDICT_RUNNING;
static uint32_t  gRunId      = 0;
static uint32_t  gStartMs    = 0;
static uint32_t  gDueMs      = 0;
static uint32_t  gGroupSeqAt = 0;

static uint8_t   gCurve      = 0;   // outer axis position
static uint16_t  gVisit      = 0;   // inner axis visit counter
static uint16_t  gDone       = 0;
static uint16_t  gTotal      = 0;

// Power the DUT dissipated at the point just recorded, and the longest rest
// any point was actually given.  The second is reported because the per-watt
// term is decided from a measurement, so the rest a run really took is not
// something the plan or the estimate can state in advance.
static float     gLastPowerW    = 0.0f;
static uint32_t  gCoolMaxSeenMs = 0;

// Thermal run state.  gThPhaseMs is indexed by CT_TH_*, so the phase table and
// the phase constants cannot drift apart.
static uint32_t  gPhaseEndMs    = 0;
static uint32_t  gThPhaseMs[3]  = { 0, 0, 0 };
static float     gThPowerTarget = 0.0f;   // watts, 0 until the step begins

static bool      gOwns       = false;

// WHAT WAS COMMANDED, not what the plan holds.  Both are recorded on every
// row, and for three of the four classes they are not the same thing: a
// noise run parks the base at 0 V, a linearity run drives both channels to
// the swept voltage, and a thermal run holds vbe[0] for the whole run
// regardless of gCurve, which there counts phases rather than curves.
// row.vbe_cmd used to be written straight from gPlan.vbe[gCurve], so a noise
// record claimed a 0.600 V bias that was never applied - a row describing a
// measurement that did not happen, which is worse than a missing column
// because it reads as evidence.
static float     gVceNow     = 0.0f;
static float     gVbeNow     = 0.0f;

/* --------------------------------------------------------------- gates --- */

/* ------------------------------------------------------- saved defaults --- */
//
// WHAT A PLAN STARTS AS, KEPT ACROSS A REBOOT.  Every plan that arrives is
// built by filling in the defaults and then overlaying whatever the caller
// sent, so making the defaults settable makes the whole form settable without
// a second mechanism: the web page, a dry run and tools/runclass.py all
// inherit it, and a field nobody sent still has a considered value rather
// than a compiled-in one.
//
// NOT VALIDATED ON LOAD, DELIBERATELY.  The gates are the validator and they
// already run at ARM and at /api/sweep/dryrun, where the link is up and the
// inventory is known - neither of which is true at boot. A saved default
// that is out of range gets refused by name when it is used, which is a
// better failure than this file silently substituting something else and
// reporting a plan nobody asked for.
//
// THE SIZE AND A CRC GUARD THE BLOB, AND THE SIZE IS THE VERSION.  Add a
// field to CtPlan and sizeof changes, the stored record stops matching, and
// the compiled defaults come back - which is the right answer, because the
// new field would otherwise read as whatever those bytes happened to be.
#define SEQ_DEF_MAGIC  0x43544431UL     /* 'CTD1' */
#define SEQ_DEF_NS     "ctrace"
#define SEQ_DEF_KEY    "plan_def"

typedef struct {
  uint32_t magic;
  uint16_t size;          // sizeof(CtPlan) when written
  uint16_t pad;
  uint32_t crc;           // over the plan bytes only
  CtPlan   plan;
} SeqDefRec;

static CtPlan gSeqDef;              // what seqPlanDefaults() hands out
static bool   gSeqDefLoaded = false;
static bool   gSeqDefStored = false; // true when it came from flash

static uint32_t seqCrc32(const uint8_t *d, size_t n) {
  uint32_t c = 0xFFFFFFFFUL;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) {
      c = (c >> 1) ^ (0xEDB88320UL & (uint32_t)(-(int32_t)(c & 1)));
    }
  }
  return ~c;
}

// The compiled-in starting point.  Separate from seqPlanDefaults() so that
// "restore the factory settings" has something to restore.
static void seqPlanCompiled(CtPlan *p);

void seqDefaultsBegin(void) {
  seqPlanCompiled(&gSeqDef);
  gSeqDefLoaded = true;
  gSeqDefStored = false;

  Preferences prefs;
  if (!prefs.begin(SEQ_DEF_NS, true)) return;    // read-only; absent is fine
  SeqDefRec rec;
  const size_t got = prefs.getBytes(SEQ_DEF_KEY, &rec, sizeof(rec));
  prefs.end();

  if (got != sizeof(rec)) return;
  if (rec.magic != SEQ_DEF_MAGIC || rec.size != (uint16_t)sizeof(CtPlan)) return;
  if (rec.crc != seqCrc32((const uint8_t *)&rec.plan, sizeof(CtPlan))) return;

  gSeqDef = rec.plan;
  gSeqDefStored = true;
}

bool seqDefaultsSave(const CtPlan *p) {
  if (!p) return false;

  SeqDefRec rec;
  memset(&rec, 0, sizeof(rec));
  rec.magic = SEQ_DEF_MAGIC;
  rec.size  = (uint16_t)sizeof(CtPlan);
  rec.plan  = *p;
  rec.crc   = seqCrc32((const uint8_t *)&rec.plan, sizeof(CtPlan));

  Preferences prefs;
  if (!prefs.begin(SEQ_DEF_NS, false)) return false;
  const size_t put = prefs.putBytes(SEQ_DEF_KEY, &rec, sizeof(rec));
  prefs.end();
  if (put != sizeof(rec)) return false;

  gSeqDef = *p;
  gSeqDefStored = true;
  return true;
}

bool seqDefaultsClear(void) {
  Preferences prefs;
  if (prefs.begin(SEQ_DEF_NS, false)) {
    prefs.remove(SEQ_DEF_KEY);
    prefs.end();
  }
  seqPlanCompiled(&gSeqDef);
  gSeqDefStored = false;
  return true;
}

bool seqDefaultsStored(void) { return gSeqDefStored; }

void seqPlanDefaults(CtPlan *p) {
  if (!p) return;
  // Before setup() has run - a unit test, or an early caller - fall back to
  // the compiled values rather than handing out a zeroed struct.
  if (!gSeqDefLoaded) { seqPlanCompiled(p); return; }
  *p = gSeqDef;
}

static void seqPlanCompiled(CtPlan *p) {
  if (!p) return;
  memset(p, 0, sizeof(*p));
  p->slot_base   = 1;
  p->slot_coll   = 0;
  p->vbe[0]      = 0.600f;
  p->vbe[1]      = 0.620f;
  p->vbe[2]      = 0.640f;
  p->vbe[3]      = 0.655f;
  p->n_vbe       = 4;
  p->vce_min     = 0.0f;
  p->vce_max     = 8.0f;
  p->n_vce       = 17;
  p->ilim_coll_a = 0.020f;
  p->ilim_base_a = 0.002f;
  p->order       = ORD_INTERLEAVED;
  p->settle_ms   = 250UL;
  p->cool_ms     = 0UL;        // off unless asked for; it costs run time
  p->cool_per_w_ms = 0UL;      // the power-scaled part, also off by default
  p->mclass      = CT_CLASS_CURVE;
  p->vce_low     = 0.4f;       // clear of V_CE(sat); see sweep.h
  p->base_s      = 150UL;
  p->step_s      = 300UL;
  p->relax_s     = 300UL;
  p->hold_power  = 1;          // on by default: without it the step is a ramp
  p->n_samples   = 256;        // about 90 s, so the band reaches 0.011 Hz
  p->noise_v     = 0.0f;       // the floor is wanted at zero, not at a bias
  p->selflin_ilim_a = 0.001f;  // two sources tied together; keep it small
  p->vce_sweep   = CT_SWEEP_LIN;   // even spacing, exactly the old behavior
  p->vce_break   = 0.5f;           // only consulted by the piecewise kinds
  p->vce_n_low   = 0;              // 0 means "half the points", filled at arm
  p->p_max_w     = 0.300f;

  // A COMPILED PLAN IS A WHOLE PLAN, bindings included.  Without this the
  // defaults readback serves an empty `bind` list - and anything that took
  // the defaults and ran them without going through ctPlanFromArgs() would
  // be refused for binding nothing, which is true but baffling.
  seqBindDerive(p);
}

// The plan as a JSON object.  Moved here from runstore.cpp's meta writer so
// that the saved-defaults route serves the SAME object a stored run records;
// two writers for one struct would drift the first time a field moved, and
// the drift would show up as a form that loads one value and a meta.json that
// records another.
int seqPlanJson(const CtPlan *p, char *b, size_t cap) {
  if (!p || !b || !cap) return 0;

  int n = snprintf(b, cap,
    "{\"mclass\":%u,\"slot_base\":%u,\"slot_coll\":%u,"
    "\"vce_min\":%.4f,\"vce_max\":%.4f,\"n_vce\":%u,"
    "\"ilim_coll_a\":%.6f,\"ilim_base_a\":%.6f,"
    "\"order\":%u,\"settle_ms\":%lu,"
    "\"cool_ms\":%lu,\"cool_per_w_ms\":%lu,"
    "\"vce_sweep\":%u,\"vce_break\":%.4f,\"vce_n_low\":%u,"
    "\"vce_low\":%.4f,\"base_s\":%lu,\"step_s\":%lu,\"relax_s\":%lu,"
    "\"hold_power\":%u,\"n_samples\":%u,\"noise_v\":%.4f,"
    "\"selflin_ilim_a\":%.6f,"
    "\"p_max_w\":%.4f,\"vbe\":[",
    p->mclass, p->slot_base, p->slot_coll,
    (double)p->vce_min, (double)p->vce_max, p->n_vce,
    (double)p->ilim_coll_a, (double)p->ilim_base_a,
    p->order, (unsigned long)p->settle_ms,
    (unsigned long)p->cool_ms, (unsigned long)p->cool_per_w_ms,
    p->vce_sweep, (double)p->vce_break, p->vce_n_low,
    (double)p->vce_low, (unsigned long)p->base_s,
    (unsigned long)p->step_s, (unsigned long)p->relax_s,
    p->hold_power, p->n_samples, (double)p->noise_v,
    (double)p->selflin_ilim_a,
    (double)p->p_max_w);

  for (uint8_t i = 0; i < p->n_vbe && n > 0 && n < (int)cap; i++) {
    n += snprintf(b + n, cap - n, "%s%.4f", i ? "," : "", (double)p->vbe[i]);
  }

  // WHICH CARD DID WHAT, recorded with the run rather than inferable from it.
  // Without this a reader has to know that a diode plan's `slot_base` was the
  // return and a curve plan's was a base - which is exactly the knowledge the
  // binding table exists to stop being tribal.
  if (n > 0 && n < (int)cap) n += snprintf(b + n, cap - n, "],\"bind\":[");
  for (uint8_t i = 0; i < p->n_bind && n > 0 && n < (int)cap; i++) {
    n += snprintf(b + n, cap - n,
                  "%s{\"card\":%u,\"role\":\"%s\",\"ilim_a\":%.6f}",
                  i ? "," : "", p->bind[i].card,
                  seqRoleName(p->bind[i].role), (double)p->bind[i].ilim_a);
  }
  if (n > 0 && n < (int)cap) n += snprintf(b + n, cap - n, "]}");
  return n;
}

/* ------------------------------------------------------------ bindings --- */

const char *seqRoleName(uint8_t role) {
  switch ((CtRole)role) {
    case CT_ROLE_BASE:      return "base";
    case CT_ROLE_COLLECTOR: return "collector";
    case CT_ROLE_DRIVE:     return "drive";
    case CT_ROLE_RETURN:    return "return";
    case CT_ROLE_PEER:      return "peer";
    default:                return "none";
  }
}

const CtBind *seqBindOf(const CtPlan *p, uint8_t role) {
  if (!p) return NULL;
  for (uint8_t i = 0; i < p->n_bind && i < CT_MAX_BIND; i++) {
    if (p->bind[i].role == role) return &p->bind[i];
  }
  return NULL;
}

uint8_t seqBindCard(const CtPlan *p, uint8_t role) {
  const CtBind *b = seqBindOf(p, role);
  return b ? b->card : 0xFF;
}

uint8_t seqBindMask(const CtPlan *p) {
  uint8_t m = 0;
  if (!p) return 0;
  for (uint8_t i = 0; i < p->n_bind && i < CT_MAX_BIND; i++) {
    if (p->bind[i].card < LINK_MAX_SLOTS) m |= (uint8_t)(1u << p->bind[i].card);
  }
  return m;
}

static void bindAdd(CtPlan *p, uint8_t card, uint8_t role, float ilim) {
  if (p->n_bind >= CT_MAX_BIND) return;
  p->bind[p->n_bind].card   = card;
  p->bind[p->n_bind].role   = role;
  p->bind[p->n_bind].ilim_a = ilim;
  p->n_bind++;
}

// WHAT THE TWO NAMED SLOTS MEANT, SAID OUT LOUD.
//
// Every class already used them for something, and the something differed:
// a curve family's `slot_base` really is a base, while a diode's is the
// return path and a linearity run's two cards are peers tied to each other.
// That knowledge was spread across the SQ_SET branches as a comment per
// class; here it is one table, which is what makes the engine able to stop
// caring.
void seqBindDerive(CtPlan *p) {
  if (!p) return;
  p->n_bind = 0;

  switch ((CtClass)p->mclass) {
    case CT_CLASS_CURVE:
    case CT_CLASS_THERMAL:
      bindAdd(p, p->slot_base, CT_ROLE_BASE,      p->ilim_base_a);
      bindAdd(p, p->slot_coll, CT_ROLE_COLLECTOR, p->ilim_coll_a);
      break;

    case CT_CLASS_DIODE:
      // The driven end is the one the current measurement is about, which is
      // why it inherits the collector's limit rather than the base's.
      //
      // ADDED slot_base FIRST EVEN THOUGH IT IS THE RETURN, because the row
      // format's two column groups are bind[0] and bind[1] and they have
      // always been slot_base then slot_coll. Deriving in role order instead
      // would swap `vbe,ib` with `vce,ic` in every diode CSV - a change that
      // alters no number, breaks every stored file, and announces itself
      // nowhere. The ordering is a property of the RECORD, not of the roles.
      bindAdd(p, p->slot_base, CT_ROLE_RETURN, p->ilim_base_a);
      bindAdd(p, p->slot_coll, CT_ROLE_DRIVE,  p->ilim_coll_a);
      break;

    case CT_CLASS_NOISE:
      // No DUT. One card sits at the measured voltage and the other at zero;
      // both are read, and the pair of them IS the measurement.
      bindAdd(p, p->slot_base, CT_ROLE_RETURN, p->ilim_base_a);
      bindAdd(p, p->slot_coll, CT_ROLE_DRIVE,  p->ilim_coll_a);
      break;

    case CT_CLASS_SELFLIN:
      // Tied to each other and driven together, so neither leads: PEER both,
      // and the one limit they share is what bounds how hard they can fight.
      bindAdd(p, p->slot_base, CT_ROLE_PEER, p->selflin_ilim_a);
      bindAdd(p, p->slot_coll, CT_ROLE_PEER, p->selflin_ilim_a);
      break;

    default:
      bindAdd(p, p->slot_base, CT_ROLE_BASE,      p->ilim_base_a);
      bindAdd(p, p->slot_coll, CT_ROLE_COLLECTOR, p->ilim_coll_a);
      break;
  }
}

// WHAT WAS UNDER TEST, NOT WHICH CLASS RAN.  Two classes measure a bipolar
// transistor by different means, and two measure no device at all - the noise
// floor and the cross-channel residual are properties of the INSTRUMENT, and
// calling them a DUT would make a reader look for a part that was never
// connected.
//
// Derived from mclass here and caller-declared from stage 3. The derivation
// is in one function precisely so that removing it later is one edit, and so
// that a run stored today keeps the same answer when it goes.
const char *seqDutName(uint8_t mclass) {
  switch ((CtClass)mclass) {
    case CT_CLASS_CURVE:   return "bjt";
    case CT_CLASS_THERMAL: return "bjt";
    case CT_CLASS_DIODE:   return "diode";
    case CT_CLASS_NOISE:   return "none";
    case CT_CLASS_SELFLIN: return "none";
    default:               return "unknown";
  }
}

// The device PACKAGE's version, not the firmware's.  It moves when what a
// `bjt` record contains changes - a column, a terminal, a convention - and a
// reader keyed to version 1 must refuse version 2 rather than read the
// fields it recognizes and invent the rest.
uint16_t seqDutVersion(uint8_t mclass) {
  (void)mclass;
  return 1;              // one package per device so far; all at v1
}

const char *seqGateName(uint8_t g) {
  switch ((GateId)g) {
    case G_OK:          return "ok";
    case G_SLOTS:       return "bound_exists";
    case G_SAME_SLOT:   return "no_double_bind";
    case G_SLOT_ABSENT: return "slot_absent";
    case G_CAL:         return "cal_selfcheck";
    case G_N_CURVES:    return "curve_count";
    case G_N_VCE:       return "point_count";
    case G_V_RANGE:     return "v_range";
    case G_ILIM_RANGE:  return "compliance_range";
    case G_POWER:       return "dut_power";
    case G_SETTLE:      return "settle_floor";
    case G_POINTS:      return "point_count";
    case G_FLASH:       return "flash_free";
    case G_LINK:        return "link_up";
  }
  return "unknown";
}

const char *seqGateWhy(void) { return gWhy; }

uint8_t seqGate(const CtPlan *p) {
  gWhy[0] = '\0';
  if (!p) { snprintf(gWhy, sizeof(gWhy), "no plan"); return G_SLOTS; }

  // GATED OVER THE BINDINGS, NOT OVER TWO NAMED FIELDS.  Every check below
  // walks the list, so a plan binding one card or eight is checked the same
  // way and nothing has to be added when the count changes.  That is the
  // whole reason the list exists: a gate that enumerates cannot be the thing
  // that forgot about the third one.
  if (p->n_bind == 0 || p->n_bind > CT_MAX_BIND) {
    snprintf(gWhy, sizeof(gWhy), "n_bind=%u, limit is 1..%d",
             p->n_bind, CT_MAX_BIND);
    return G_SLOTS;
  }
  for (uint8_t i = 0; i < p->n_bind; i++) {
    if (p->bind[i].card >= LINK_MAX_SLOTS) {
      snprintf(gWhy, sizeof(gWhy), "binding %u names slot %u, limit is 0..%d",
               i, p->bind[i].card, LINK_MAX_SLOTS - 1);
      return G_SLOTS;
    }
    // A CARD BOUND TWICE IS TWO ROLES FIGHTING FOR ONE OUTPUT, and whichever
    // setpoint is written second wins silently.
    for (uint8_t k = 0; k < i; k++) {
      if (p->bind[k].card == p->bind[i].card) {
        snprintf(gWhy, sizeof(gWhy), "slot %u is bound as both %s and %s",
                 p->bind[i].card, seqRoleName(p->bind[k].role),
                 seqRoleName(p->bind[i].role));
        return G_SAME_SLOT;
      }
    }
  }

  if (!linkUp()) {
    snprintf(gWhy, sizeof(gWhy), "link to the SMU controller is down");
    return G_LINK;
  }

  const uint8_t mask = linkSlotMask();
  for (uint8_t i = 0; i < p->n_bind; i++) {
    if (!(mask & (1u << p->bind[i].card))) {
      snprintf(gWhy, sizeof(gWhy),
               "inventory mask 0x%02X does not hold slot %u, bound as %s",
               mask, p->bind[i].card, seqRoleName(p->bind[i].role));
      return G_SLOT_ABSENT;
    }
  }

  // The cal self-check is a GATE, not a warning.  A record with a flipped bit
  // yields a curve that looks entirely reasonable and is wrong by a scale
  // factor; letting the run proceed produces data nobody can later identify
  // as bad.
  for (uint8_t i = 0; i < p->n_bind; i++) {
    const uint8_t s = p->bind[i].card;
    if (!linkCalValid(s)) {
      snprintf(gWhy, sizeof(gWhy),
               "slot %u cal self-check returned 0x%04X", s, linkCalSelfCheck(s));
      return G_CAL;
    }
  }

  if (p->mclass >= CT_CLASS__COUNT) {
    snprintf(gWhy, sizeof(gWhy), "mclass=%u, limit is 0..%d",
             p->mclass, CT_CLASS__COUNT - 1);
    return G_N_CURVES;
  }

  // A thermal plan is gated on its own terms.  Running it through the family
  // gates would refuse it for having one V_BE and no V_CE axis, which are not
  // defects in a measurement whose axis is time.
  if (p->mclass == CT_CLASS_THERMAL) {
    if (p->n_vbe != 1) {
      snprintf(gWhy, sizeof(gWhy),
               "a thermal run holds ONE bias; n_vbe=%u", p->n_vbe);
      return G_N_CURVES;
    }
    if (isnan(p->vce_low) || p->vce_low < 0.1f || p->vce_low >= p->vce_max) {
      snprintf(gWhy, sizeof(gWhy),
               "vce_low=%.4f must be 0.1..%.4f; below V_CE(sat) the current "
               "stops reporting temperature", (double)p->vce_low,
               (double)p->vce_max);
      return G_V_RANGE;
    }
    if (p->base_s < 5UL || p->step_s < 5UL || p->relax_s < 5UL) {
      snprintf(gWhy, sizeof(gWhy),
               "each phase needs at least 5 s; got %lu/%lu/%lu",
               (unsigned long)p->base_s, (unsigned long)p->step_s,
               (unsigned long)p->relax_s);
      return G_SETTLE;
    }
    if (seqThermalPoints(p) >= GATE_POINTS_MAX) {
      snprintf(gWhy, sizeof(gWhy),
               "%lu s of sampling exceeds the %d row limit",
               (unsigned long)(p->base_s + p->step_s + p->relax_s),
               GATE_POINTS_MAX);
      return G_POINTS;
    }
  }

  // A NOISE RUN HAS NO DUT AND NO AXIS, so the family gates would refuse it
  // for every one of those.  What it does need is enough samples to mean
  // something: the low end of the band it reports is 1/record_length, so a
  // short record does not measure a slow process faster, it fails to measure
  // it at all.
  if (p->mclass == CT_CLASS_NOISE) {
    if (p->n_samples < 32) {
      snprintf(gWhy, sizeof(gWhy),
               "n_samples=%u; below 32 the band is too narrow to report",
               p->n_samples);
      return G_POINTS;
    }
    if (p->n_samples > GATE_POINTS_MAX) {
      snprintf(gWhy, sizeof(gWhy), "n_samples=%u exceeds the %d row limit",
               p->n_samples, GATE_POINTS_MAX);
      return G_POINTS;
    }
    if (isnan(p->noise_v) || p->noise_v < GATE_V_MIN ||
        p->noise_v > GATE_V_MAX) {
      snprintf(gWhy, sizeof(gWhy), "noise_v=%.4f outside %.1f..%.1f",
               (double)p->noise_v, (double)GATE_V_MIN, (double)GATE_V_MAX);
      return G_V_RANGE;
    }
    return 0;      // nothing else applies; no DUT, no power, no axis
  }

  // A TWO-TERMINAL DEVICE HAS NO BASE, so the family gates would refuse it
  // for having no V_BE axis - which is not a defect in a measurement that has
  // one terminal pair.
  // A two-terminal device has no base, so only the V_BE checks below are
  // wrong for it.  EVERYTHING ELSE IN THE SHARED TAIL APPLIES UNCHANGED and
  // is wanted: the compliance window, the declared power, the sweep-shape and
  // piecewise rules, settle, point count, free flash.  Giving this class its
  // own early return would have meant copying all of that, and a copied gate
  // is one that stops matching the original the first time either moves.
  if (p->mclass == CT_CLASS_DIODE) {
    // THE ONE RELATION THAT IS GENUINELY NEW HERE.  The return channel
    // carries the same current as the forward one, so a lower limit on it
    // would quietly make the RETURN the limiting element - and the curve
    // would then be of the instrument fighting itself, at a knee that is not
    // the DUT's.  Both limits are already range-checked below; this is about
    // which of the two binds first.
    if (isnan(p->ilim_base_a) || isnan(p->ilim_coll_a) ||
        p->ilim_base_a < p->ilim_coll_a) {
      // Kept inside gWhy's 128 bytes.  The first version of this ran to 139
      // and arrived truncated mid-word, which is a refusal that stops
      // explaining itself at the point it was getting to the reason.
      snprintf(gWhy, sizeof(gWhy),
               "ilim_base_a=%.6f below ilim_coll_a=%.6f; the return carries "
               "the same current and would limit first",
               (double)p->ilim_base_a, (double)p->ilim_coll_a);
      return G_ILIM_RANGE;
    }
  }

  // CROSS-CHANNEL LINEARITY, where the compliance IS the safety gate.  The two
  // outputs are tied together, so a generous limit is two amplifiers fighting
  // rather than headroom.  Capped hard and deliberately low.
  if (p->mclass == CT_CLASS_SELFLIN) {
    if (isnan(p->selflin_ilim_a) || p->selflin_ilim_a <= 0.0f ||
        p->selflin_ilim_a > 0.005f) {
      snprintf(gWhy, sizeof(gWhy),
               "selflin_ilim_a=%.6f must be 0..0.005; the outputs are tied "
               "together and this bounds how hard they can fight",
               (double)p->selflin_ilim_a);
      return G_ILIM_RANGE;
    }
    if (p->n_vce < 3 || p->n_vce > SEQ_MAX_VCE) {
      snprintf(gWhy, sizeof(gWhy),
               "n_vce=%u; a line fit needs at least 3 points", p->n_vce);
      return G_N_VCE;
    }
    if (p->vce_max <= p->vce_min) {
      snprintf(gWhy, sizeof(gWhy), "vce_max=%.4f is not above vce_min=%.4f",
               (double)p->vce_max, (double)p->vce_min);
      return G_V_RANGE;
    }
    if (p->vce_min < GATE_V_MIN || p->vce_max > GATE_V_MAX) {
      snprintf(gWhy, sizeof(gWhy), "range %.4f..%.4f outside %.1f..%.1f",
               (double)p->vce_min, (double)p->vce_max,
               (double)GATE_V_MIN, (double)GATE_V_MAX);
      return G_V_RANGE;
    }
    return 0;      // no DUT, so no p_max and no compliance-power gate
  }

  // The V_BE axis, which a two-terminal device does not have.  Skipped rather
  // than satisfied with a dummy value: a diode plan carrying an invented
  // vbe[0] would pass a gate that had checked nothing about it, and the run's
  // own meta.json would then record a base bias that was never applied.
  const bool hasBase = (p->mclass != CT_CLASS_DIODE);

  if (hasBase && (p->n_vbe == 0 || p->n_vbe > SEQ_MAX_CURVES)) {
    snprintf(gWhy, sizeof(gWhy), "n_vbe=%u, limit is 1..%d",
             p->n_vbe, SEQ_MAX_CURVES);
    return G_N_CURVES;
  }
  if (p->n_vce < 2 || p->n_vce > SEQ_MAX_VCE) {
    snprintf(gWhy, sizeof(gWhy), "n_vce=%u, limit is 2..%d",
             p->n_vce, SEQ_MAX_VCE);
    return G_N_VCE;
  }

  for (uint8_t i = 0; hasBase && i < p->n_vbe; i++) {
    if (isnan(p->vbe[i]) || p->vbe[i] < GATE_V_MIN || p->vbe[i] > GATE_V_MAX) {
      snprintf(gWhy, sizeof(gWhy), "vbe[%u]=%.4f outside %.1f..%.1f V",
               i, (double)p->vbe[i], (double)GATE_V_MIN, (double)GATE_V_MAX);
      return G_V_RANGE;
    }
  }
  if (isnan(p->vce_min) || isnan(p->vce_max) ||
      p->vce_min < GATE_V_MIN || p->vce_max > GATE_V_MAX ||
      p->vce_max <= p->vce_min) {
    snprintf(gWhy, sizeof(gWhy), "vce %.4f..%.4f outside %.1f..%.1f V or not rising",
             (double)p->vce_min, (double)p->vce_max,
             (double)GATE_V_MIN, (double)GATE_V_MAX);
    return G_V_RANGE;
  }

  // Absence is an error, not a default.  A compliance limit that was never
  // stated is the one input whose default would make every power gate pass.
  if (isnan(p->ilim_coll_a) || p->ilim_coll_a < GATE_ILIM_MIN_A ||
      p->ilim_coll_a > GATE_ILIM_MAX_A ||
      isnan(p->ilim_base_a) || p->ilim_base_a < GATE_ILIM_MIN_A ||
      p->ilim_base_a > GATE_ILIM_MAX_A) {
    snprintf(gWhy, sizeof(gWhy),
             "compliance coll=%.4f base=%.4f A, window is %.3f..%.3f A",
             (double)p->ilim_coll_a, (double)p->ilim_base_a,
             (double)GATE_ILIM_MIN_A, (double)GATE_ILIM_MAX_A);
    return G_ILIM_RANGE;
  }

  if (isnan(p->p_max_w) || p->p_max_w <= 0.0f) {
    snprintf(gWhy, sizeof(gWhy), "p_max_w not declared");
    return G_POWER;
  }
  const float worst = fmaxf(fabsf(p->vce_max), fabsf(p->vce_min)) * p->ilim_coll_a;
  if (worst > p->p_max_w) {
    snprintf(gWhy, sizeof(gWhy),
             "worst case %.3f W (%.2f V x %.4f A) exceeds declared %.3f W",
             (double)worst, (double)p->vce_max, (double)p->ilim_coll_a,
             (double)p->p_max_w);
    return G_POWER;
  }

  if (p->vce_sweep >= CT_SWEEP__COUNT) {
    snprintf(gWhy, sizeof(gWhy), "vce_sweep=%u, limit is 0..%d",
             p->vce_sweep, CT_SWEEP__COUNT - 1);
    return G_V_RANGE;
  }

  // A logarithmic segment cannot start at zero, and a curve family almost
  // always wants vce_min = 0.  Refused rather than silently rescaled, because
  // a sweep that quietly started somewhere else would report the range it was
  // asked for and measure a different one.
  if ((p->vce_sweep == CT_SWEEP_LOG || p->vce_sweep == CT_SWEEP_LOG_LIN ||
       p->vce_sweep == CT_SWEEP_LOG_LOG) && p->vce_min <= 0.0f) {
    snprintf(gWhy, sizeof(gWhy),
             "a logarithmic low segment needs vce_min > 0, not %.4f",
             (double)p->vce_min);
    return G_V_RANGE;
  }

  if (CT_SWEEP_IS_PIECEWISE(p->vce_sweep)) {
    // The breakpoint must be strictly inside the range, or one segment gets
    // every point and the other none - an axis that runs to completion and
    // produces a plausible file with half its span unmeasured.
    if (isnan(p->vce_break) ||
        p->vce_break <= p->vce_min || p->vce_break >= p->vce_max) {
      snprintf(gWhy, sizeof(gWhy),
               "vce_break=%.4f must lie strictly between %.4f and %.4f",
               (double)p->vce_break, (double)p->vce_min, (double)p->vce_max);
      return G_V_RANGE;
    }
    // Both segments need points, and the low one needs two to span its ends.
    if (p->vce_n_low < 2 || p->vce_n_low > p->n_vce - 1) {
      snprintf(gWhy, sizeof(gWhy),
               "vce_n_low=%u, limit is 2..%u for n_vce=%u",
               p->vce_n_low, (unsigned)(p->n_vce - 1), p->n_vce);
      return G_V_RANGE;
    }
  }

  // Bounded, not refused for being zero: zero is off and is the default.  The
  // ceiling exists because cool_ms is paid on EVERY point, so a careless
  // 200000 on a 1024-point plan is a 57-hour run that looks like a typo only
  // after it has been accepted.
  if (p->cool_ms > GATE_COOL_MAX_MS) {
    snprintf(gWhy, sizeof(gWhy),
             "cool_ms=%lu exceeds %lu; it is paid once per point",
             (unsigned long)p->cool_ms, (unsigned long)GATE_COOL_MAX_MS);
    return G_SETTLE;
  }
  // The per-watt term is bounded on its OWN, not only by the clamp at run
  // time: a plan asking for 10 seconds per milliwatt would be accepted,
  // silently clamp at every point, and produce a run whose rests bore no
  // relation to what was asked for.
  if (p->cool_per_w_ms > GATE_COOL_PER_W_MAX) {
    snprintf(gWhy, sizeof(gWhy),
             "cool_per_w_ms=%lu exceeds %lu ms/W",
             (unsigned long)p->cool_per_w_ms,
             (unsigned long)GATE_COOL_PER_W_MAX);
    return G_SETTLE;
  }

  if (p->settle_ms < GATE_SETTLE_MIN_MS) {
    snprintf(gWhy, sizeof(gWhy),
             "settle %lums is under one conversion (%lums), so no reading "
             "window is clean",
             (unsigned long)p->settle_ms, (unsigned long)GATE_SETTLE_MIN_MS);
    return G_SETTLE;
  }

  const uint32_t pts = (uint32_t)p->n_vbe * (uint32_t)p->n_vce;
  if (pts > GATE_POINTS_MAX) {
    snprintf(gWhy, sizeof(gWhy), "%lu points exceeds %d",
             (unsigned long)pts, GATE_POINTS_MAX);
    return G_POINTS;
  }

  // 20% headroom, not "will it fit".  A run that fills the filesystem leaves
  // no room for the meta record that says what it was, and an unidentifiable
  // run is not a record.
  const uint32_t need = pts * RUNSTORE_BYTES_PER_ROW + 4096UL;
  const uint32_t have = runstoreFreeBytes();
  if (have < need + need / 5UL) {
    snprintf(gWhy, sizeof(gWhy),
             "needs %lu B plus 20%% headroom, %lu B free",
             (unsigned long)need, (unsigned long)have);
    return G_FLASH;
  }

  return G_OK;
}

// How many samples a thermal run will take, give or take.  One group read is
// about 330 ms and the settle is paid once per phase, not per point.
// HOW MANY ROWS THIS PLAN WILL PRODUCE, in one place.
//
// This expression existed three times - here in seqStart, and open-coded as
// `n_vbe * n_vce` at both of ctweb.h's reporting sites - and only the first
// copy knew about the classes.  So /api/sweep answered "points":68 for a
// 64-sample noise run and "points":68 for a thermal run that records on a
// clock, each being the family's arithmetic applied to a plan that is not a
// family.  Wrong in the response that tells the caller what was accepted,
// which is the one place a caller checks that the instrument understood.
uint32_t seqPlanPoints(const CtPlan *p) {
  if (!p) return 0;
  switch (p->mclass) {
    case CT_CLASS_THERMAL: return seqThermalPoints(p);
    case CT_CLASS_NOISE:   return p->n_samples;
    case CT_CLASS_SELFLIN: return p->n_vce;
    case CT_CLASS_DIODE:   return p->n_vce;
    default:               return (uint32_t)p->n_vbe * (uint32_t)p->n_vce;
  }
}

uint32_t seqThermalPoints(const CtPlan *p) {
  if (!p) return 0;
  const uint32_t secs = p->base_s + p->step_s + p->relax_s;
  const uint32_t per  = 330UL + 20UL;
  uint32_t n = (secs * 1000UL) / per;
  if (n > GATE_POINTS_MAX) n = GATE_POINTS_MAX;
  return n ? n : 1;
}

uint32_t seqEstimateMs(const CtPlan *p) {
  if (!p) return 0;
  if (p->mclass == CT_CLASS_THERMAL) {
    // Known exactly, unlike a family's: it is the sum of the phases plus one
    // settle each.
    return (p->base_s + p->step_s + p->relax_s) * 1000UL + 3UL * p->settle_ms;
  }
  // THE FOURTH SITE that open-coded the family's point count.  A 1024-sample
  // noise run was estimated at 39 s and took 619: the number a caller sees
  // before committing to a run was 16x short, on the class whose only
  // parameter IS how long the record is.
  //
  // The per-point formula below is kept for every class rather than special-
  // cased.  For noise it charges the settle to all N samples when only the
  // first pays it, so 1024 samples estimate at ~750 s against a measured 619.
  // That is an over-estimate, which is the direction this function already
  // argues for below, and it beats a second formula that can disagree with
  // the sequencer about what a run costs.
  const uint32_t pts = seqPlanPoints(p);
  // Per point: the setpoint write, the settle, then a group read costing a
  // discard pass, one conversion and a collect pass.  ~310 ms for the read on
  // measured hardware, which is I2C-bound and does not grow with channel
  // count.
  // cool_ms is paid on every point, including the first.
  //
  // The per-watt term is estimated at the plan's WORST CASE - the largest
  // |V_CE| against the collector compliance limit - because the real figure
  // depends on measurements that have not happened yet.  Over-stating it is
  // the right direction: an estimate that said 3 minutes for a run that took
  // 40 would be worse than useless, and the actual longest rest any point got
  // is reported afterwards.
  uint32_t cool = p->cool_ms;
  if (p->cool_per_w_ms) {
    const float worstW =
        fmaxf(fabsf(p->vce_max), fabsf(p->vce_min)) * p->ilim_coll_a;
    float extra = (float)p->cool_per_w_ms * worstW;
    if (extra > (float)GATE_COOL_MAX_MS) extra = (float)GATE_COOL_MAX_MS;
    cool += (uint32_t)extra;
    if (cool > GATE_COOL_MAX_MS) cool = GATE_COOL_MAX_MS;
  }
  return pts * (p->settle_ms + cool + 310UL + 20UL);
}

/* --------------------------------------------------------------- start --- */

static float vceForIndex(const CtPlan *p, uint16_t idx);

static float vceAt(const CtPlan *p, uint16_t visit, uint32_t *idxOut) {
  const uint32_t idx =
      ctVisitIndex((CtOrderPolicy)p->order, p->n_vce, visit, 0);
  if (idxOut) *idxOut = idx;
  if (p->n_vce < 2) return p->vce_min;

  return vceForIndex(p, (uint16_t)idx);
}

// One index to one V_CE, for whichever sweep kind the plan asked for.
//
// EVERY KIND HITS BOTH ENDPOINTS EXACTLY - index 0 gives vce_min and the last
// index gives vce_max - so an axis never quietly stops short of what was asked
// for, and a plan's stated range is always the range it measured.
static float vceForIndex(const CtPlan *p, uint16_t idx) {
  const uint16_t n = p->n_vce;
  if (n < 2) return p->vce_min;

  const float lo = p->vce_min, hi = p->vce_max;

  if (!CT_SWEEP_IS_PIECEWISE(p->vce_sweep)) {
    const float t = (float)idx / (float)(n - 1);
    if (p->vce_sweep == CT_SWEEP_LOG && lo > 0.0f) {
      return lo * powf(hi / lo, t);
    }
    return lo + (hi - lo) * t;      // CT_SWEEP_LIN, and log's safe fallback
  }

  // Piecewise.  The low segment holds n_low points and spans [lo, brk]
  // inclusive at BOTH ends; the high segment holds the rest and spans
  // (brk, hi], so the breakpoint appears exactly once rather than twice.
  const float brk = p->vce_break;
  const uint16_t nLow = p->vce_n_low;
  const bool logLow = (p->vce_sweep == CT_SWEEP_LOG_LIN ||
                       p->vce_sweep == CT_SWEEP_LOG_LOG);
  const bool logHigh = (p->vce_sweep == CT_SWEEP_LIN_LOG ||
                        p->vce_sweep == CT_SWEEP_LOG_LOG);

  if (idx < nLow) {
    if (nLow < 2) return lo;
    const float t = (float)idx / (float)(nLow - 1);
    // A logarithmic low segment cannot start at zero, and zero is exactly
    // where a curve tracer wants its first point - the saturation corner.  So
    // a log request from zero falls back to linear rather than refusing: the
    // gate already warned, and losing V_CE = 0 would cost more than the
    // spacing gains.
    if (logLow && lo > 0.0f) return lo * powf(brk / lo, t);
    return lo + (brk - lo) * t;
  }

  const uint16_t nHigh = (uint16_t)(n - nLow);
  if (nHigh < 1) return brk;
  const float t = (float)(idx - nLow + 1) / (float)nHigh;
  if (logHigh && brk > 0.0f) return brk * powf(hi / brk, t);
  return brk + (hi - brk) * t;
}

bool seqStart(const CtPlan *p, uint32_t *runIdOut) {
  if (seqRunning()) return false;
  if (!p) return false;
  if (seqGate(p) != G_OK) return false;

  gPlan    = *p;
  gPhase   = SQ_ARM;
  gVerdict = CT_VERDICT_RUNNING;
  gCurve   = 0;
  gVisit   = 0;
  gDone    = 0;
  // A thermal run's length is a DURATION, so its point count is an estimate
  // rather than a fact - the real number depends on how long each group read
  // takes.  Estimated here only so progress can be reported as a fraction;
  // SQ_ADVANCE ends each phase on the clock, never on this count.
  gTotal = (uint16_t)seqPlanPoints(&gPlan);
  gStartMs = millis();
  gDueMs   = gStartMs;
  gOwns    = true;

  // Cleared per run, or the first rest of a new sweep would be sized by the
  // last point of the previous one - which may have been a different DUT.
  gLastPowerW    = 0.0f;
  gCoolMaxSeenMs = 0;
  gThPowerTarget = 0.0f;
  gThPhaseMs[CT_TH_BASE]  = gPlan.base_s  * 1000UL;
  gThPhaseMs[CT_TH_STEP]  = gPlan.step_s  * 1000UL;
  gThPhaseMs[CT_TH_RELAX] = gPlan.relax_s * 1000UL;
  gPhaseEndMs    = gStartMs;
  gRunWhy[0] = '\0';

  gRunId = runstoreOpen(&gPlan);
  if (!gRunId) {
    gPhase   = SQ_FAULT;
    gVerdict = CT_VERDICT_FAULTED;
    snprintf(gRunWhy, sizeof(gRunWhy), "could not open a run directory");
    return false;
  }
  if (runIdOut) *runIdOut = gRunId;
  return true;
}

// Enter the thermal-recovery rest: park both channels at a real 0 V and set
// the deadline.  Called on the way into SQ_COOL so that phase only has to
// wait, matching every other timed phase here.
//
// DRIVEN TO 0 V, NOT DISABLED, and the difference is the whole point.  A
// disabled output is not open - it pulls to about 2.76 V through about 50 kohm,
// which on a grounded-emitter transistor feeds roughly 40 uA into the base and
// leaves the device CONDUCTING.  "Disable to cool" would keep it dissipating.
// Measured on this bench: a disabled base channel held a BD139 on hard enough
// to sink a 1 mA collector limit and sag that channel to 55 mV.
//
// The compliance limits are passed through unchanged, because this is a
// setpoint change and not a limit change - dropping the limits here would make
// the next point's first instants current-limited while they recovered.
// Every bound card to zero volts at its own limit.  One helper rather than a
// pair written out at four sites: the old code had to name both cards each
// time, which is how a third card would have been forgotten at one of them.
static void seqAllToZero(void) {
  for (uint8_t i = 0; i < gPlan.n_bind && i < CT_MAX_BIND; i++) {
    const CtBind *b = &gPlan.bind[i];
    linkSetpoint(b->card, 0.0f, b->ilim_a, b->ilim_a);
  }
}

static void seqAllEnable(bool on) {
  for (uint8_t i = 0; i < gPlan.n_bind && i < CT_MAX_BIND; i++) {
    linkEnable(gPlan.bind[i].card, on);
  }
}

// WHICH BOUND CARD CARRIES THE RESULT.  A COLLECTOR if the plan has one,
// otherwise the DRIVE; failing both, the last card bound, because a plan
// whose cards are all peers has no single answer and the last is as
// defensible as any. Never a fixed index: that is the assumption this whole
// refactor exists to remove.
uint8_t seqResultBind(const CtPlan *p) {
  if (!p || !p->n_bind) return 0;
  for (uint8_t i = 0; i < p->n_bind; i++) {
    if (p->bind[i].role == CT_ROLE_COLLECTOR) return i;
  }
  for (uint8_t i = 0; i < p->n_bind; i++) {
    if (p->bind[i].role == CT_ROLE_DRIVE) return i;
  }
  return (uint8_t)(p->n_bind - 1);
}

// Drive one bound card to a voltage AT ITS OWN LIMIT.  The limit is never
// passed in, which is the point: it belongs to the card, so no caller can
// hand one card another's compliance by writing the wrong field name.  That
// was possible at every one of the five setpoint sites before this.
static void seqDrive(uint8_t i, float volts) {
  if (i >= gPlan.n_bind || i >= CT_MAX_BIND) return;
  const CtBind *b = &gPlan.bind[i];
  linkSetpoint(b->card, volts, b->ilim_a, b->ilim_a);
}

// The same, addressed by role.  Used where the roles in a plan are distinct;
// cross-channel linearity binds two PEERs and has to walk the list instead,
// because "the peer" is not a thing.
static void seqDriveRole(uint8_t role, float volts) {
  for (uint8_t i = 0; i < gPlan.n_bind && i < CT_MAX_BIND; i++) {
    if (gPlan.bind[i].role == role) { seqDrive(i, volts); return; }
  }
}

static void seqEnterCool(uint32_t now) {
  seqAllToZero();

  // Fixed floor plus a term proportional to the power the DUT just put out.
  // gLastPowerW is zero before the first point of a run, so the first rest is
  // the floor alone - correct, because nothing has been dissipated yet.
  uint32_t rest = gPlan.cool_ms;
  if (gPlan.cool_per_w_ms && gLastPowerW > 0.0f) {
    const float extra = (float)gPlan.cool_per_w_ms * gLastPowerW;
    rest += (extra > (float)GATE_COOL_MAX_MS) ? GATE_COOL_MAX_MS
                                              : (uint32_t)extra;
  }
  // Clamped, not refused: the per-watt term depends on a measurement, so a
  // plan the gate accepted could still ask for an unbounded rest at run time.
  // A refusal here would abandon a run halfway for a reason the dry run could
  // not have caught.
  if (rest > GATE_COOL_MAX_MS) rest = GATE_COOL_MAX_MS;
  if (rest > gCoolMaxSeenMs) gCoolMaxSeenMs = rest;

  gDueMs = now + rest;
  gPhase = SQ_COOL;
}

void seqAbort(const char *why) {
  if (!seqRunning()) return;
  snprintf(gRunWhy, sizeof(gRunWhy), "%s", why ? why : "aborted");
  // Cooperative: the pump notices at the next boundary and walks out through
  // DISABLE and SAFE_POST, so the outputs come down in the right order and
  // the run file is closed properly.
  gVerdict = CT_VERDICT_ABORTED;
  gPhase   = SQ_DISABLE;
}

void seqPanic(const char *why) {
  snprintf(gRunWhy, sizeof(gRunWhy), "%s", why ? why : "panic");
  // Disable first, then safe-all, both NOW.  Not queued, not at the next
  // boundary.  Ordering matters: the enable register is the one write that
  // stops current flowing, so it goes before anything that moves a setpoint.
  seqAllEnable(false);
  linkSafeAll();
  runstoreClose(gRunId, CT_VERDICT_FAULTED, gRunWhy);
  gVerdict = CT_VERDICT_FAULTED;
  gPhase   = SQ_FAULT;
  gOwns    = false;
}

/* ---------------------------------------------------------------- pump --- */

void seqPump(void) {
  if (gPhase == SQ_IDLE || gPhase == SQ_DONE ||
      gPhase == SQ_ABORT || gPhase == SQ_FAULT) return;

  const uint32_t now = millis();

  // The link going away mid-sweep is a panic, not an abort.  A cooperative
  // walk-out needs the link to issue its disables, so waiting for a boundary
  // to discover the link is gone would leave the bias up.  The slave's own
  // watchdog is the backstop underneath this, not a substitute for it.
  if (gPhase != SQ_SAFE_POST && !linkUp()) {
    seqPanic("link went down mid-sweep");
    return;
  }

  switch (gPhase) {

    case SQ_ARM:
      // Re-gated here even though seqStart() gated already: between the HTTP
      // request and this pass the link may have dropped or a slot gone away.
      if (seqGate(&gPlan) != G_OK) {
        snprintf(gRunWhy, sizeof(gRunWhy), "gate %s at arm", seqGateWhy());
        gVerdict = CT_VERDICT_FAULTED;
        gPhase   = SQ_SAFE_POST;
        break;
      }
      gPhase = SQ_SAFE_PRE;
      break;

    case SQ_SAFE_PRE:
      linkSafeAll();
      gDueMs = now + 50UL;
      gPhase = SQ_LIMITS;
      break;

    case SQ_LIMITS:
      if ((int32_t)(now - gDueMs) < 0) break;
      // Limits before enable, and this is the ONLY edge into SQ_ENABLE.
      seqAllToZero();
      gDueMs = now + 50UL;
      gPhase = SQ_ENABLE;
      break;

    case SQ_ENABLE:
      if ((int32_t)(now - gDueMs) < 0) break;
      seqAllEnable(true);
      gDueMs = now + gPlan.settle_ms;
      // The FIRST point gets a rest too, so it has the same thermal history
      // as every other one.  Without this the first point of each run is the
      // only one measured from cold, and it would sit off the curve.
      if (gPlan.cool_ms) seqEnterCool(now); else gPhase = SQ_SET;
      break;

    case SQ_COOL:
      // Nothing to do but wait: the 0 V setpoints and the deadline were
      // applied on the way in, by seqEnterCool(), the same way every other
      // timed phase in this machine works.
      if ((int32_t)(now - gDueMs) < 0) break;
      gPhase = SQ_SET;
      break;

    case SQ_SET: {
      if ((int32_t)(now - gDueMs) < 0) break;

      // A thermal run sets its bias once per PHASE, not once per point.  The
      // axis is time, so between points nothing moves except the servo's trim
      // - which is why SQ_ADVANCE below comes straight back here only when
      // the phase changes.
      // ZERO AXES.  One setpoint, applied once, and SQ_ADVANCE never comes
      // back here - which is the whole point of the class: if this needed a
      // new phase or a new read path, the abstraction would not be real.
      if (gPlan.mclass == CT_CLASS_NOISE) {
        gVceNow = gPlan.noise_v;
        // THE BASE CHANNEL IS PARKED AT 0 V, NOT AT vbe[0].  A noise run has
        // no DUT: what it measures is the instrument, and four other figures
        // are allowed to quote it - the gain-measurement floor, the dut/floor
        // ratio test, instrument_err_lsb, and the per-point SD outlier
        // threshold.  A floor contaminated by a DUT is worse than no floor,
        // because every one of those gets quietly wider and still looks like
        // a measurement.
        //
        // This read vbe[0] until it was measured.  vbe[0] defaults to 0.600 V,
        // which the noise form never offers and the caller therefore never
        // set, so a run billed as the instrument's own floor sat forward-
        // biasing whatever was on the bench.  With a BD139 connected that was
        // 159 uA through the junction, and it showed: ic SD 4529 nA against a
        // predicted 25-45 nA, and a first half four times noisier than the
        // second as the junction came to temperature.  The form was right and
        // the firmware read a field from a different class anyway - the exact
        // hazard the form's own comment describes, with the polarity
        // reversed.  See docs/noise-floor-2026-11-22.md.
        gVbeNow = 0.0f;
        seqDriveRole(CT_ROLE_RETURN, gVbeNow);
        seqDriveRole(CT_ROLE_DRIVE,  gPlan.noise_v);
        gDueMs = now + gPlan.settle_ms;
        gPhase = SQ_SETTLE;
        break;
      }

      // ONE TERMINAL PAIR: drive the anode, hold the cathode at 0 V.
      //
      // The return channel is ENABLED and commanded to zero rather than left
      // disabled, because a disabled output here is not open - it pulls to
      // ~2.76 V through ~50 kOhm, which across a junction is a bias nobody
      // asked for. See the class comment in sweep.h.
      if (gPlan.mclass == CT_CLASS_DIODE) {
        // vceAt(), so the ordering policy and the piecewise grid both apply
        // unchanged.  Both matter more here than on a transistor family: the
        // interesting part of a diode curve is a few tens of millivolts wide,
        // so a dense low segment is what makes the knee resolvable at all.
        const float v = vceAt(&gPlan, gVisit, NULL);
        gVceNow = v;
        gVbeNow = 0.0f;     // the cathode, held
        seqDriveRole(CT_ROLE_RETURN, 0.0f);
        seqDriveRole(CT_ROLE_DRIVE,  v);
        gDueMs = now + gPlan.settle_ms;
        gPhase = SQ_SETTLE;
        break;
      }

      // BOTH CHANNELS TO THE SAME VOLTAGE.  Their outputs are tied together,
      // so commanding them apart would be commanding a short between two
      // amplifiers; the compliance bounds what their residual disagreement
      // can push.
      if (gPlan.mclass == CT_CLASS_SELFLIN) {
        // vceAt(), not a raw index, so a cross-channel sweep inherits the
        // SAME ordering policy as a family: drift becomes a high-frequency
        // residual instead of a slope along the axis.  A linearity residual
        // measured in axis order cannot be told apart from drift.
        const float v = vceAt(&gPlan, gVisit, NULL);
        gVceNow = v;
        gVbeNow = v;        // both channels, same node, same commanded volts
        // Every bound card, not two named ones: these are PEERs and neither
        // leads, so there is nothing to address by role.
        for (uint8_t i = 0; i < gPlan.n_bind; i++) seqDrive(i, v);
        gDueMs = now + gPlan.settle_ms;
        gPhase = SQ_SETTLE;
        break;
      }

      if (gPlan.mclass == CT_CLASS_THERMAL) {
        const float vce = (gCurve == CT_TH_STEP) ? gPlan.vce_max
                                                 : gPlan.vce_low;
        gVceNow = vce;
        gVbeNow = gPlan.vbe[0];   // held all run; gCurve here is the phase
        seqDriveRole(CT_ROLE_BASE,      gPlan.vbe[0]);
        seqDriveRole(CT_ROLE_COLLECTOR, vce);
        gPhaseEndMs = now + gThPhaseMs[gCurve];
        gDueMs = now + gPlan.settle_ms;
        gPhase = SQ_SETTLE;
        break;
      }
      uint32_t idx = 0;
      gVceNow = vceAt(&gPlan, gVisit, &idx);
      gVbeNow = gPlan.vbe[gCurve];
      seqDriveRole(CT_ROLE_BASE,      gPlan.vbe[gCurve]);
      seqDriveRole(CT_ROLE_COLLECTOR, gVceNow);
      gDueMs = now + gPlan.settle_ms;
      gPhase = SQ_SETTLE;
      break;
    }

    case SQ_SETTLE:
      if ((int32_t)(now - gDueMs) < 0) break;
      gPhase = SQ_READ_REQ;
      break;

    case SQ_READ_REQ:
      gGroupSeqAt = linkGroupSeq();
      // Every bound card in one group read. Still one flush pass and one
      // collect pass whatever the count, because the group read is
      // I2C-bandwidth-bound - which is what makes eight cards cost what two
      // do, and why the binding list could grow without the read changing.
      linkReadGroup(seqBindMask(&gPlan));
      gPhase = SQ_READ_WAIT;
      break;

    case SQ_READ_WAIT:
      // Completion is the GROUP TERMINATOR advancing, not a reading arriving.
      // A group is several lines, and the first of them arriving says nothing
      // about the rest.
      if (linkGroupSeq() != gGroupSeqAt) { gPhase = SQ_RECORD; break; }
      if (linkGroupTimedOut()) {
        snprintf(gRunWhy, sizeof(gRunWhy),
                 "group read timed out at point %u", gDone);
        gVerdict = CT_VERDICT_PARTIAL;
        gPhase   = SQ_DISABLE;
      }
      break;

    case SQ_RECORD: {
      // THE RESULT CHANNEL, BY ROLE.  `c` is the card whose current IS the
      // measurement - the collector of a transistor, the driven end of a
      // diode - and everything below that judges the point uses it: the
      // clamp flag, the dissipated power, the compliance panic, the thermal
      // servo. It used to be "the second slot", which was true only because
      // every class happened to order them that way.
      //
      // `b` is the other half of the pair those same judgments compare
      // against, and remains the first bound card.
      const uint8_t rix = seqResultBind(&gPlan);
      const LinkReading *b = linkReading(gPlan.bind[0].card);
      const LinkReading *c = linkReading(gPlan.bind[rix].card);
      if (!b || !c || !b->valid || !c->valid) {
        snprintf(gRunWhy, sizeof(gRunWhy),
                 "group terminated without both readings at point %u", gDone);
        gVerdict = CT_VERDICT_PARTIAL;
        gPhase   = SQ_DISABLE;
        break;
      }

      // Compliance violated BY MEASUREMENT is a panic.  The limiter is
      // supposed to hold this; if the measured current is above the limit the
      // limiter is not working, and no further point should be taken.
      if (c->amps > gPlan.ilim_coll_a * 1.25f) {
        seqPanic("measured collector current above its compliance limit");
        break;
      }

      // What the DUT just dissipated, for the per-watt part of the rest.
      // Collector only: the base term is V_BE times a base current three
      // orders of magnitude smaller, so including it would change nothing a
      // thermal time constant could notice.  fabsf because a saturated point
      // can read a negative collector current, and heating does not care
      // which way the current went.
      gLastPowerW = fabsf(c->volts * c->amps);

      // THE CONSTANT-POWER SERVO, applied only during the step.
      //
      // The first reading of the step sets the target, so the plan does not
      // have to predict a power it cannot know in advance.  After that each
      // reading trims V_CE by dP/I_C - which is exactly the voltage error,
      // since P = V x I and I is what moved.
      //
      // Half the correction per reading, not all of it: the measurement lags
      // the correction by one group read, and a loop that fully corrects an
      // error it sees one cycle late oscillates.  Observed on the bench
      // version at full gain as a two-state hunt.
      if (gPlan.mclass == CT_CLASS_THERMAL && gPlan.hold_power &&
          gCurve == CT_TH_STEP) {
        if (gThPowerTarget <= 0.0f) {
          gThPowerTarget = gLastPowerW;
        } else if (c->amps > 1e-6f) {
          const float dv = 0.5f * (gThPowerTarget - gLastPowerW) / c->amps;
          gVceNow = fminf(GATE_V_MAX, fmaxf(gPlan.vce_low, gVceNow + dv));
          seqDriveRole(CT_ROLE_COLLECTOR, gVceNow);
        }
      }

      uint32_t idx = 0;
      (void)vceAt(&gPlan, gVisit, &idx);

      RunRow row;
      row.seq       = gDone;
      row.curve     = gCurve;
      row.visit     = gVisit;
      row.idx       = (uint16_t)idx;
      row.t_ms      = now - gStartMs;

      // EVERY BOUND CARD, in binding order, matching the header written at
      // run creation.  A card with no valid reading records zeros rather than
      // being skipped: a row with fewer columns than its header is a row no
      // parser can line up, and the `valid` flag it would be hiding is
      // already visible as a reading that did not move.
      row.n_ch = (gPlan.n_bind < CT_MAX_BIND) ? gPlan.n_bind : CT_MAX_BIND;
      for (uint8_t k = 0; k < row.n_ch; k++) {
        const LinkReading *rd = linkReading(gPlan.bind[k].card);
        // The commanded voltage for this card, which only the engine knows:
        // the result channel got gVceNow and everything else got gVbeNow.
        row.v_cmd[k] = (k == rix) ? gVceNow : gVbeNow;
        row.v[k]     = (rd && rd->valid) ? rd->volts : 0.0f;
        row.i[k]     = (rd && rd->valid) ? rd->amps  : 0.0f;
        row.vcode[k] = (rd && rd->valid) ? rd->vcode : 0;
        row.icode[k] = (rd && rd->valid) ? rd->icode : 0;
      }
      row.skew_ms   = (c->t1_ms >= b->t1_ms) ? (c->t1_ms - b->t1_ms)
                                             : (b->t1_ms - c->t1_ms);
      // A forced voltage the channel did not reach means the current limit is
      // holding it, so this row is a point on a COMPLIANCE PLATEAU and not a
      // point on an output characteristic.  Recorded per row, because without
      // it a clamped flat top plots as saturation behavior and reads as a
      // real device property.
      row.clamp     = (fabsf(c->volts - gVceNow) > 0.050f) ? 1 : 0;

      runstoreRow(gRunId, &row);
      gDone++;
      gPhase = SQ_ADVANCE;
      break;
    }

    case SQ_ADVANCE:
      // A noise run advances its SAMPLE counter and nothing else.  No
      // setpoint write, no settle: the setpoint has not changed, and at a
      // static setpoint every collect pass after the first is already an
      // independent conversion.  That property is what makes a noise record
      // cost 150 ms a sample instead of a second.
      if (gPlan.mclass == CT_CLASS_NOISE) {
        gVisit++;
        if (gVisit >= gPlan.n_samples) {
          gVerdict = CT_VERDICT_CLEAN;
          gPhase   = SQ_DISABLE;
        } else {
          gPhase = SQ_READ_REQ;
        }
        break;
      }

      if (gPlan.mclass == CT_CLASS_THERMAL) {
        gVisit++;
        if ((int32_t)(now - gPhaseEndMs) < 0) {
          // Same phase: straight back to a reading, with no setpoint write
          // and no settle.  The settle exists to let a CHANGED bias arrive,
          // and nothing changed - waiting again would only sparsen the time
          // axis the measurement is made of.
          gPhase = SQ_READ_REQ;
          break;
        }
        gCurve++;
        if (gCurve > CT_TH_RELAX) {
          gVerdict = CT_VERDICT_CLEAN;
          gPhase   = SQ_DISABLE;
        } else {
          gDueMs = now;
          gPhase = SQ_SET;      // next phase, which does move the bias
        }
        break;
      }
      // ONE AXIS, SO THE V_BE COUNT MUST NOT DECIDE WHEN THIS ENDS.
      //
      // These classes have no base: their whole extent is n_vce, which is
      // exactly what seqPlanPoints() reports for them. The family path below
      // ends on gCurve >= n_vbe, and a plan that never set n_vbe inherits the
      // default - so a diode plan reporting 8 points ran 32 of them, writing
      // four passes of the same sweep into one file. Found by running one and
      // watching the progress line read 19/8.
      //
      // Cross-channel linearity was already relying on its form sending
      // vbe=0 to make n_vbe land at 1. That worked and was never a stated
      // property, so the same plan submitted by hand without a vbe field had
      // the identical defect waiting. Terminating on the axis these classes
      // actually have makes the engine agree with seqPlanPoints() by
      // construction rather than by a convention held somewhere else.
      if (gPlan.mclass == CT_CLASS_DIODE || gPlan.mclass == CT_CLASS_SELFLIN) {
        gVisit++;
        if (gVisit >= gPlan.n_vce) {
          gVerdict = CT_VERDICT_CLEAN;
          gPhase   = SQ_DISABLE;
        } else if (gPlan.cool_ms) {
          seqEnterCool(now);
        } else {
          gPhase = SQ_SET;
        }
        break;
      }

      gVisit++;
      if (gVisit >= gPlan.n_vce) {
        gVisit = 0;
        gCurve++;
      }
      if (gCurve >= gPlan.n_vbe) {
        gVerdict = CT_VERDICT_CLEAN;
        gPhase   = SQ_DISABLE;
      } else if (gPlan.cool_ms) {
        seqEnterCool(now);
      } else {
        gPhase = SQ_SET;
      }
      break;

    case SQ_DISABLE:
      // Disable before anything else, always.  This is the write that stops
      // current; moving a setpoint first would briefly drive the DUT with the
      // run already over.
      seqAllEnable(false);
      gDueMs = now + 50UL;
      gPhase = SQ_SAFE_POST;
      break;

    case SQ_SAFE_POST:
      if ((int32_t)(now - gDueMs) < 0) break;
      linkSafeAll();
      if (gVerdict == CT_VERDICT_RUNNING) gVerdict = CT_VERDICT_CLEAN;
      if (gDone < gTotal && gVerdict == CT_VERDICT_CLEAN) {
        gVerdict = CT_VERDICT_PARTIAL;
      }
      runstoreClose(gRunId, gVerdict, gRunWhy);
      gOwns  = false;
      gPhase = (gVerdict == CT_VERDICT_ABORTED) ? SQ_ABORT : SQ_DONE;
      break;

    default:
      break;
  }
}

/* -------------------------------------------------------------- report --- */

SeqPhase seqPhase(void)        { return gPhase; }
uint32_t seqRunId(void)        { return gRunId; }
uint16_t seqPointsDone(void)   { return gDone; }
uint16_t seqPointsTotal(void)  { return gTotal; }
uint32_t seqCoolMaxSeenMs(void) { return gCoolMaxSeenMs; }

uint32_t seqElapsedMs(void)    { return gStartMs ? (millis() - gStartMs) : 0; }
CtVerdict seqVerdict(void)     { return gVerdict; }
const char *seqWhy(void)       { return gRunWhy; }
const CtPlan *seqPlan(void)    { return &gPlan; }

bool seqRunning(void) {
  return gPhase != SQ_IDLE && gPhase != SQ_DONE &&
         gPhase != SQ_ABORT && gPhase != SQ_FAULT;
}

bool seqOwns(uint8_t slot) {
  if (!gOwns) return false;
  return (seqBindMask(&gPlan) & (uint8_t)(1u << slot)) != 0;
}

const char *seqVerdictName(CtVerdict v) {
  switch (v) {
    case CT_VERDICT_RUNNING: return "running";
    case CT_VERDICT_CLEAN:   return "clean";
    case CT_VERDICT_PARTIAL: return "partial";
    case CT_VERDICT_ABORTED: return "aborted";
    case CT_VERDICT_FAULTED: return "faulted";
  }
  return "unknown";
}
