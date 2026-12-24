// The sweep sequencer.  See sweep.h for the design and the two structural
// safety properties.

#include "sweep.h"

#include <math.h>
#include <orderpolicy.h>
#include <Preferences.h>

#include "dietemp.h"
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

// A CURVE FAMILY IS ONE STEP PER CURVE, so a list that cannot hold as many
// steps as a plan may hold curves would silently measure fewer curves than
// were asked for - seqStepsBuild() stops at CT_MAX_STEPS and the run would
// complete, cleanly, short.  A compile error instead of a comment, because
// the two numbers live in different sections of sweep.h and the edit that
// breaks this is the edit that lowers one of them without reading the other.
static_assert(CT_MAX_STEPS >= SEQ_MAX_CURVES,
              "a step list must hold one step per curve");

typedef enum {
  G_OK = 0, G_SLOTS, G_SAME_SLOT, G_SLOT_ABSENT, G_CAL,
  G_N_CURVES, G_N_VCE, G_V_RANGE, G_ILIM_RANGE, G_POWER,
  G_SETTLE, G_POINTS, G_FLASH, G_LINK,

  // The engine tier's own refusal: the step list it was handed is not one it
  // can execute.  A separate id rather than reusing G_V_RANGE, because the
  // caller needs to know the difference between "your plan asks for 20 volts"
  // and "the thing that turned your plan into steps produced something this
  // engine will not run".
  G_STEPS
} GateId;

static char gWhy[128];
static char gRunWhy[96];

/* -------------------------------------------------------------- state  --- */

static CtPlan    gPlan;
static SeqPhase  gPhase      = SQ_IDLE;
static CtVerdict gVerdict    = CT_VERDICT_RUNNING;
static uint32_t  gRunId      = 0;
static uint32_t  gStartMs    = 0;
static uint32_t  gEndMs      = 0;   // when the run stopped; 0 while it runs
static uint32_t  gDueMs      = 0;
static uint32_t  gGroupSeqAt = 0;

// WHERE THE ENGINE IS IN THE STEP LIST, and that is all its position is now.
// gStep used to be gCurve, which was a curve index for one class, a thermal
// phase for another and meaningless for the rest - three things under one
// name, which is why its value had to be interpreted differently in four
// branches.  A step index needs no interpretation, and what a reader should
// call it travels separately as the step's own tag.
static CtStepList gSteps;
static uint8_t   gStep       = 0;   // which step of gSteps
static uint16_t  gVisit      = 0;   // position within that step
static uint16_t  gDone       = 0;
static uint16_t  gTotal      = 0;
static uint32_t  gStepEndMs  = 0;   // CT_STEP_TIME deadline
static uint32_t  gTempAtMs   = 0;   // when the last temperature anchor fired
// gDone when the last anchor fired, so the end of the run can tell whether a
// reading was already taken after the final point.
static uint16_t  gTempSeqAt  = 0;
// Where SQ_TEMP_WAIT goes when the reading arrives or times out: SQ_ADVANCE
// for an anchor taken mid-run, SQ_DISABLE for the one taken at the run's end.
static SeqPhase  gTempNext   = SQ_ADVANCE;

// Set once, and only where the engine walks off the end of the list.  It is
// what "the run finished" means now; see SQ_SAFE_POST for what it replaced.
static bool      gRanToEnd   = false;
// Rows where an output missed its commanded voltage; see CT_VERDICT_INVALID.
static uint16_t  gClampRows  = 0;
// Re-reads taken at the current point after a failed conversion; see the
// check at the top of SQ_RECORD.  Reset when a point records cleanly.
#define SEQ_READ_RETRIES 2
static uint8_t   gReadRetries = 0;

// SCRATCH FOR EVERY CALLER THAT NEEDS A LIST WITHOUT RUNNING ONE - the gate,
// the point count, the estimate.  Static rather than automatic because a
// CtStepList is about 600 bytes and these are reached from the loop task,
// whose 8 kB stack this file has already overflowed once with a 3 kB
// automatic buffer.  Safe to share because everything here runs from that one
// task and none of these functions calls another that uses it.
static CtStepList gScratch;

// Power the DUT dissipated at the point just recorded, and the longest rest
// any point was actually given.  The second is reported because the per-watt
// term is decided from a measurement, so the rest a run really took is not
// something the plan or the estimate can state in advance.
static float     gLastPowerW    = 0.0f;
static uint32_t  gCoolMaxSeenMs = 0;

// THE SERVO'S TARGET, and the last of the thermal state to survive.
//
// gThPhaseMs[3] and gPhaseEndMs went with the mclass branches: a phase table
// indexed by CT_TH_* was the class's shape living in the engine, and a step's
// own `ms` and gStepEndMs say the same thing for any number of steps.  This
// one stays because it is not a schedule - it is the setpoint the feedback is
// servoing to, learned from the first reading of the step rather than
// declared, so the plan does not have to predict a power it cannot know.
// Reset per step, not per run: a second servoed step is a second step
// response and must not inherit the first one's target.
static float     gServoTarget   = 0.0f;   // watts, 0 until the step begins

static bool      gOwns       = false;

// WHAT WAS COMMANDED, PER CARD.  Recorded on every row, because the commanded
// value and the reached value are not the same thing and a compliance plateau
// is exactly where they part company.
//
// ONE ENTRY PER BINDING, WHICH WAS THE LAST PLACE TWO CHANNELS WERE ASSUMED.
// It used to be two floats, and the row writer chose between them with
// `(k == result) ? gVceNow : gVbeNow` - so every card that was not the result
// recorded the same commanded voltage.  True for two cards and silently wrong
// for three, in the column a reader would use to tell a held card from a
// swept one.  Nothing on this bench has run three cards yet, so no stored
// file is affected; the assumption is removed before one is.
static float     gVNow[CT_MAX_BIND] = { 0.0f };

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
    case G_STEPS:       return "step_list";
  }
  return "unknown";
}

const char *seqGateWhy(void) { return gWhy; }

// Defined with the rest of the grid arithmetic, below.  Declared here because
// the engine tier's whole job is to evaluate it: a gate that asked the grid
// what it will produce has to be able to call the grid.
static float stepGridAt(const CtStep *s, uint16_t idx);

// TIER ZERO: the plan's cards against the hardware that is actually there.
//
// Below the two tiers in sweep.h, and before either, because neither of them
// has an answer worth anything if the cards named do not exist.  It belongs
// to neither tier: a card's presence is not a device semantic and not an
// envelope, it is whether there is an instrument to run on at all.
static uint8_t gateHardware(const CtPlan *p) {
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
    // A record that is there and fails its CRC is how two boards set to the
    // same DIP position read.  The slave refuses to enable such a slot; this
    // says so before the run starts, rather than as a refusal at enable.
    if (linkUnitState(s) == SMU_REC_CORRUPT) {
      snprintf(gWhy, sizeof(gWhy),
               "slot %u calibration record fails its CRC - two boards on "
               "one DIP setting read this way", s);
      return G_CAL;
    }
  }

  return G_OK;
}

// THE WRAPPER TIER: is this plan a sensible description of the measurement it
// claims to be?  Everything here needs to know what the part is - whether one
// bias is right, whether a limit on the return would bind before the one on
// the drive, whether there are enough samples for the band the result will
// name, whether a DUT exists to declare a power for.
//
// NONE OF IT IS SAFETY ON ITS OWN.  The envelope is checked below, by the
// engine tier, against the step list this plan produces - so a wrapper that
// was wrong, or a future wrapper nobody here wrote, cannot widen what the
// instrument will do.  That is the one rule in this split that must not bend.
static uint8_t gateWrapper(const CtPlan *p) {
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
    // THE ROW-COUNT AND VOLTAGE CHECKS THIS BLOCK USED TO CARRY ARE GONE from
    // here, not dropped: the engine tier counts the rows of every step list
    // and walks every voltage in it, so a thermal plan is now held to the same
    // ceiling as a family by the same code rather than by a copy of it.  What
    // is left above is what only a thermal run can be wrong about.
  }

  // A NOISE RUN HAS NO DUT AND NO AXIS, so the family gates would refuse it
  // for every one of those.  What it does need is enough samples to mean
  // something: the low end of the band it reports is 1/record_length, so a
  // short record does not measure a slow process faster, it fails to measure
  // it at all.
  //
  // THE UPPER BOUND AND THE SETPOINT WINDOW LEFT THIS BLOCK TOO.  n_samples is
  // a step's row count and noise_v is a step's held voltage, so both are now
  // the engine's business, and the early `return 0` that used to skip the
  // whole shared tail went with them - which is the point of the split: this
  // class skipped eight checks to avoid two that did not apply to it.
  if (p->mclass == CT_CLASS_NOISE) {
    if (p->n_samples < 32) {
      snprintf(gWhy, sizeof(gWhy),
               "n_samples=%u; below 32 the band is too narrow to report",
               p->n_samples);
      return G_POINTS;
    }
    return G_OK;        // no DUT, so no p_max_w to declare and no axis
  }

  // A TWO-TERMINAL DEVICE HAS NO BASE, so only the V_BE checks below are
  // wrong for it.  Everything else in this function's tail applies unchanged
  // and is wanted - the sweep-shape and piecewise rules, and the declared
  // power.  Giving this class its own early return would have meant copying
  // all of that, and a copied gate is one that stops matching the original
  // the first time either moves.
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
    // The envelope check that used to be here has gone to the engine tier,
    // which walks the voltages the step actually commands rather than the two
    // numbers that describe them.
    return G_OK;   // no DUT, so no p_max_w to declare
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

  // THE V_BE AND V_CE ENVELOPE CHECKS THAT USED TO BE HERE ARE IN THE ENGINE
  // TIER, where they are made against every voltage a step will command
  // rather than against the numbers that describe the range.  What stays here
  // is the relation only a device makes sense of: that the range rises.
  if (isnan(p->vce_min) || isnan(p->vce_max) || p->vce_max <= p->vce_min) {
    snprintf(gWhy, sizeof(gWhy), "vce %.4f..%.4f is not a rising range",
             (double)p->vce_min, (double)p->vce_max);
    return G_V_RANGE;
  }

  // ABSENCE IS AN ERROR, NOT A DEFAULT, and this is the one input whose
  // default would make every power gate pass.  Whether a DUT exists to
  // declare a power for is device knowledge, so the requirement lives here;
  // the engine tier below is what measures the step list against the number.
  if (isnan(p->p_max_w) || p->p_max_w <= 0.0f) {
    snprintf(gWhy, sizeof(gWhy), "p_max_w not declared");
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
    // Checked against the RESOLVED count - seqVceNLow(), the same function the
    // wrapper builds the grid from - so the gate cannot approve one split and
    // the engine run another.
    const uint8_t nLow = seqVceNLow(p);
    if (nLow < 2 || nLow > p->n_vce - 1) {
      snprintf(gWhy, sizeof(gWhy),
               "vce_n_low=%u, limit is 2..%u for n_vce=%u",
               nLow, (unsigned)(p->n_vce - 1), p->n_vce);
      return G_V_RANGE;
    }
  }

  return G_OK;
}

// THE ENGINE TIER: the envelope, against the step list rather than against a
// description of it.
//
// EVERY NUMBER HERE IS ENUMERATED, not inferred from a range, and that is the
// whole difference between this and what it replaced.  The old gate checked
// `vce_min` and `vce_max` and trusted the grid between them; this walks every
// index of every step and asks what voltage will actually be commanded.  A
// generator with a bug - a logarithmic segment overshooting, a breakpoint
// splitting wrong, a future wrapper nobody here wrote - is therefore caught
// by the thing that computes the setpoints rather than by the thing that
// described them.
//
// IT KNOWS NOTHING ABOUT THE DEVICE and must not learn: there is no mclass in
// this function, and the plan is read only for the fields that belong to the
// instrument - the bindings, the settle, the rests, the declared power.
static uint8_t gateEngine(const CtPlan *p, const CtStepList *l) {
  // A LIST THIS ENGINE CANNOT SPEAK IS REFUSED WHOLE.  Unreachable today,
  // because seqStepsBuild() is the only producer and is compiled into this
  // image - and present for exactly that reason: the day a list arrives from
  // outside, half-executing a bias plan is not a safe fraction of one.
  if (l->version != CT_STEPLIST_VERSION) {
    snprintf(gWhy, sizeof(gWhy),
             "step list version %u; this engine speaks %d",
             l->version, CT_STEPLIST_VERSION);
    return G_STEPS;
  }
  if (l->n_step == 0 || l->n_step > CT_MAX_STEPS) {
    snprintf(gWhy, sizeof(gWhy), "n_step=%u, limit is 1..%d",
             l->n_step, CT_MAX_STEPS);
    return G_STEPS;
  }
  // Every index in the list points into the plan's binding array, so a list
  // built against a different count is a list whose indices mean something
  // else.  Said by name rather than discovered by reading past the end of
  // one of the two.
  if (l->n_bind != p->n_bind) {
    snprintf(gWhy, sizeof(gWhy),
             "step list was built for %u bindings, plan has %u",
             l->n_bind, p->n_bind);
    return G_STEPS;
  }

  // Compliance, per card, from the binding that owns it.  Walked rather than
  // read from two named plan fields, so a plan binding eight cards has eight
  // limits checked and nothing has to be added when the count changes.
  for (uint8_t i = 0; i < p->n_bind; i++) {
    const float a = p->bind[i].ilim_a;
    if (isnan(a) || a < GATE_ILIM_MIN_A || a > GATE_ILIM_MAX_A) {
      snprintf(gWhy, sizeof(gWhy),
               "slot %u (%s) compliance %.6f A, window is %.3f..%.3f A",
               p->bind[i].card, seqRoleName(p->bind[i].role), (double)a,
               (double)GATE_ILIM_MIN_A, (double)GATE_ILIM_MAX_A);
      return G_ILIM_RANGE;
    }
  }

  const uint8_t rix = seqResultBind(p);
  uint32_t rows  = 0;
  float    worstV = 0.0f;      // largest |V| ever commanded on the result card

  for (uint8_t si = 0; si < l->n_step; si++) {
    const CtStep *s = &l->step[si];

    if (s->n == 0) {
      snprintf(gWhy, sizeof(gWhy), "step %u records no rows", si);
      return G_STEPS;
    }
    if (s->kind == CT_STEP_TIME && s->ms == 0) {
      snprintf(gWhy, sizeof(gWhy), "step %u ends on the clock at 0 ms", si);
      return G_STEPS;
    }
    // A sweep or a track naming a binding the plan does not have would drive
    // nothing, silently, and record a held voltage as a swept one.
    if (s->sweep_ix != CT_STEP_NO_SWEEP && s->sweep_ix >= p->n_bind) {
      snprintf(gWhy, sizeof(gWhy),
               "step %u sweeps binding %u of %u", si, s->sweep_ix, p->n_bind);
      return G_STEPS;
    }
    const uint8_t bound = (p->n_bind >= 8) ? 0xFFu
                                           : (uint8_t)((1u << p->n_bind) - 1u);
    if (s->track_mask & (uint8_t)~bound) {
      snprintf(gWhy, sizeof(gWhy),
               "step %u tracks mask 0x%02X past binding %u",
               si, s->track_mask, p->n_bind);
      return G_STEPS;
    }
    if (s->sweep_kind >= CT_SWEEP__COUNT) {
      snprintf(gWhy, sizeof(gWhy), "step %u sweep kind %u, limit is 0..%d",
               si, s->sweep_kind, CT_SWEEP__COUNT - 1);
      return G_STEPS;
    }

    // Every HELD voltage.
    for (uint8_t k = 0; k < p->n_bind; k++) {
      const float v = s->v_hold[k];
      if (isnan(v) || v < GATE_V_MIN || v > GATE_V_MAX) {
        snprintf(gWhy, sizeof(gWhy),
                 "step %u holds slot %u at %.4f V, window is %.1f..%.1f",
                 si, p->bind[k].card, (double)v,
                 (double)GATE_V_MIN, (double)GATE_V_MAX);
        return G_V_RANGE;
      }
      if (k == rix && fabsf(v) > worstV) worstV = fabsf(v);
    }

    // Every SWEPT voltage, index by index.  The grid is piecewise and can be
    // logarithmic, so its extremes are not always at its ends - enumerating
    // is cheap (a few thousand evaluations once, at ARM) and cannot be fooled
    // by a shape nobody anticipated.
    if (s->sweep_ix != CT_STEP_NO_SWEEP) {
      for (uint16_t ix = 0; ix < s->n; ix++) {
        const float v = stepGridAt(s, ix);
        if (isnan(v) || v < GATE_V_MIN || v > GATE_V_MAX) {
          snprintf(gWhy, sizeof(gWhy),
                   "step %u point %u commands %.4f V, window is %.1f..%.1f",
                   si, ix, (double)v,
                   (double)GATE_V_MIN, (double)GATE_V_MAX);
          return G_V_RANGE;
        }
        const bool onResult = (s->sweep_ix == rix) ||
                              (s->track_mask & (uint8_t)(1u << rix));
        if (onResult && fabsf(v) > worstV) worstV = fabsf(v);
      }
    }

    // The servo's clamp, which is what keeps bounded feedback bounded.  A
    // clamp reaching outside the envelope would let the one place measurement
    // moves a setpoint move it somewhere the gate had refused.
    if (s->servo != CT_SERVO_NONE) {
      if (s->servo_ix >= p->n_bind) {
        snprintf(gWhy, sizeof(gWhy), "step %u servos binding %u of %u",
                 si, s->servo_ix, p->n_bind);
        return G_STEPS;
      }
      if (isnan(s->servo_lo) || isnan(s->servo_hi) ||
          s->servo_lo >= s->servo_hi ||
          s->servo_lo < GATE_V_MIN || s->servo_hi > GATE_V_MAX) {
        snprintf(gWhy, sizeof(gWhy),
                 "step %u servo clamp %.4f..%.4f outside %.1f..%.1f",
                 si, (double)s->servo_lo, (double)s->servo_hi,
                 (double)GATE_V_MIN, (double)GATE_V_MAX);
        return G_V_RANGE;
      }
      if (s->servo_ix == rix && fabsf(s->servo_hi) > worstV) {
        worstV = fabsf(s->servo_hi);
      }
      if (s->servo_ix == rix && fabsf(s->servo_lo) > worstV) {
        worstV = fabsf(s->servo_lo);
      }
    }

    rows += s->n;
  }

  // DECLARED POWER, against the worst voltage the list will put on the result
  // card and that card's own compliance.
  //
  // THE RESULT CARD ONLY, and that is a stated limit rather than an
  // oversight.  Summing every card's worst case would conflate two devices on
  // two cards into one budget, and p_max_w describes one part; real per-device
  // accounting needs a device model the engine deliberately does not have.
  // See "What this does not buy" in docs/architecture-channels-and-steps.md.
  if (p->p_max_w > 0.0f) {
    const float worst = worstV * p->bind[rix].ilim_a;
    if (worst > p->p_max_w) {
      snprintf(gWhy, sizeof(gWhy),
               "worst case %.3f W (%.2f V x %.4f A) exceeds declared %.3f W",
               (double)worst, (double)worstV, (double)p->bind[rix].ilim_a,
               (double)p->p_max_w);
      return G_POWER;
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

  // THE LIST'S OWN EXTENT, not a class's arithmetic.  `n_vbe * n_vce` was
  // right for a family and wrong for every other class - a thermal run got a
  // ceiling of its own a few lines up and the two no-DUT classes got none at
  // all, because they returned before reaching here.  Summing the steps holds
  // all five to one number, and a sixth class would inherit it.
  if (rows > GATE_POINTS_MAX) {
    snprintf(gWhy, sizeof(gWhy), "%lu rows exceeds %d",
             (unsigned long)rows, GATE_POINTS_MAX);
    return G_POINTS;
  }

  // 20% headroom, not "will it fit".  A run that fills the filesystem leaves
  // no room for the meta record that says what it was, and an unidentifiable
  // run is not a record.
  const uint32_t need = rows * RUNSTORE_BYTES_PER_ROW(p->n_bind) + 4096UL;
  const uint32_t have = runstoreFreeBytesNow();   // fresh, not the cache
  if (have < need + need / 5UL) {
    snprintf(gWhy, sizeof(gWhy),
             "needs %lu B plus 20%% headroom, %lu B free",
             (unsigned long)need, (unsigned long)have);
    return G_FLASH;
  }

  return G_OK;
}

// The three tiers in order, and the order is the argument.  Hardware first,
// because neither later answer means anything without cards to run on; the
// wrapper next, so a plan that does not describe its own measurement is
// refused in its own vocabulary; the engine last, on the list the wrapper
// produced, because that is the only thing the instrument will actually do.
uint8_t seqGate(const CtPlan *p) {
  gWhy[0] = '\0';
  if (!p) { snprintf(gWhy, sizeof(gWhy), "no plan"); return G_SLOTS; }

  uint8_t g = gateHardware(p);
  if (g != G_OK) return g;

  g = gateWrapper(p);
  if (g != G_OK) return g;

  seqStepsBuild(p, &gScratch);
  return gateEngine(p, &gScratch);
}

// HOW MANY ROWS THIS PLAN WILL PRODUCE: the step list's own extent, summed.
//
// This expression existed three times - open-coded as `n_vbe * n_vce` at both
// of ctweb.h's reporting sites and again in seqStart - and only one copy knew
// about the classes.  So /api/sweep answered "points":68 for a 64-sample
// noise run, which is the family's arithmetic applied to a plan that is not a
// family, in the response that tells a caller the instrument understood.
//
// NOW IT IS NOT AN EXPRESSION ABOUT CLASSES AT ALL.  It asks the wrapper for
// the list and adds up what is there, so it CANNOT disagree with what the
// engine will run: both read the same list, and a class the switch had never
// heard of would have fallen through to the family arithmetic.
uint32_t seqPlanPoints(const CtPlan *p) {
  if (!p) return 0;
  seqStepsBuild(p, &gScratch);
  uint32_t n = 0;
  for (uint8_t i = 0; i < gScratch.n_step; i++) n += gScratch.step[i].n;
  return n;
}

// seqThermalPoints() IS GONE, not kept as a wrapper.  It existed because one
// class's row count needed an answer the family arithmetic could not give;
// once the count comes from the step list, every class's answer is
// seqPlanPoints() and a second name for the same number is a second thing to
// keep in step.  Its one caller was the thermal row-count gate, which the
// engine tier now covers for all five classes.

uint32_t seqEstimateMs(const CtPlan *p) {
  if (!p) return 0;
  seqStepsBuild(p, &gScratch);

  // The per-watt rest is estimated at the plan's WORST CASE - the largest
  // |V| any step commands on the result card, against that card's own
  // compliance - because the real figure depends on measurements that have
  // not happened yet.  Over-stating it is the right direction: an estimate
  // that said 3 minutes for a run that took 40 would be worse than useless,
  // and the longest rest any point actually got is reported afterwards.
  //
  // The engine rests between points when EITHER term is set (seqRests()), so
  // the estimate charges a rest under the same condition.
  uint32_t cool = p->cool_ms;
  if (p->cool_per_w_ms) {
    const uint8_t rix = seqResultBind(p);
    const float worstW = fmaxf(fabsf(p->vce_max), fabsf(p->vce_min)) *
                         p->bind[rix].ilim_a;
    float extra = (float)p->cool_per_w_ms * worstW;
    if (extra > (float)GATE_COOL_MAX_MS) extra = (float)GATE_COOL_MAX_MS;
    cool += (uint32_t)extra;
    if (cool > GATE_COOL_MAX_MS) cool = GATE_COOL_MAX_MS;
  }

  const uint32_t rest = (p->cool_ms || p->cool_per_w_ms) ? cool : 0UL;

  // THE ENGINE'S OWN RULES, ONE FOR ONE, so a plan's estimate and its run are
  // the same sequence of waits:
  //
  //   - Before the first point, SQ_SAFE_PRE and SQ_LIMITS wait 50 ms each.
  //     SQ_ENABLE then sets a settle_ms deadline, which seqEnterCool()
  //     overwrites when cool_ms is set: the run pays the first rest or the
  //     enable settle, never both.  A per-watt-only plan pays the settle,
  //     because its first rest would be 0 ms (see SQ_ENABLE).
  //   - Every step is entered through SQ_SET and pays one settle.
  //   - A SWEPT step pays the setpoint write and the settle on every row, and
  //     the rest between rows.  A rest is also taken before a swept step that
  //     follows another step.
  //   - A STATIC step goes straight from one reading to the next: no settle
  //     and no rest after its first row (SQ_ADVANCE, "NOTHING SWEPT").
  //
  // Charging a settle to every row of a static step, as this did before,
  // estimated run 50 of the 2026-11-22 noise floor (1024 rows, settle_ms
  // 300 s) at about 85 hours.  Its last point landed at 1157 s.
  //
  // THE READ COST DIFFERS BY KIND, and both figures are measured.  A swept
  // row's group read is a discard pass, one conversion and a collect pass,
  // ~310 ms, plus 20 ms of setpoint write.  A static row is a collect pass
  // back to back with the next: 523-605 ms per row across runs 47-50, so
  // 610 ms is charged, which covers all four.
  uint32_t ms = 50UL + 50UL + (p->cool_ms ? rest : p->settle_ms);
  for (uint8_t i = 0; i < gScratch.n_step; i++) {
    const CtStep *s = &gScratch.step[i];
    const bool swept = s->sweep_ix < p->n_bind;
    if (i > 0 && swept) ms += rest;
    if (s->kind == CT_STEP_TIME) {
      // Known exactly: the step runs for its duration, plus the one settle it
      // pays on the way in.
      ms += s->ms + p->settle_ms;
      continue;
    }
    if (swept) {
      ms += (uint32_t)s->n * (p->settle_ms + 310UL + 20UL);
      if (s->n > 1) ms += (uint32_t)(s->n - 1) * rest;
    } else {
      ms += p->settle_ms + (uint32_t)s->n * 610UL;
    }
  }

  // TEMPERATURE READINGS, which pause the run: one after the first point,
  // one after the last, and one each SEQ_TEMP_MS between.  700 ms each,
  // measured: run 97's gap after its first point was 1226 ms against
  // ~505 ms for the others.  Leaving them out estimated run 97 at 7 s when
  // it took about 8.7 s.
  ms += (2UL + ms / SEQ_TEMP_MS) * 700UL;
  return ms;
}

/* ------------------------------------------------------------ the grid --- */

// One index to one voltage, for whichever sweep kind the step asked for.
//
// EVERY KIND HITS BOTH ENDPOINTS EXACTLY - index 0 gives v_min and the last
// index gives v_max - so an axis never quietly stops short of what was asked
// for, and a step's stated range is always the range it measured.
//
// MOVED FROM THE PLAN TO THE STEP, unchanged arithmetic.  It read vce_min,
// vce_max, vce_break, n_vce and vce_n_low straight out of CtPlan, which meant
// a run could have exactly one grid shape; a step list of eight steps can
// give each one its own, and the engine no longer has to know that the fields
// were named after a collector.
static float stepGridAt(const CtStep *s, uint16_t idx) {
  const uint16_t n = s->n;
  if (n < 2) return s->v_min;

  const float lo = s->v_min, hi = s->v_max;

  if (!CT_SWEEP_IS_PIECEWISE(s->sweep_kind)) {
    const float t = (float)idx / (float)(n - 1);
    if (s->sweep_kind == CT_SWEEP_LOG && lo > 0.0f) {
      return lo * powf(hi / lo, t);
    }
    return lo + (hi - lo) * t;      // CT_SWEEP_LIN, and log's safe fallback
  }

  // Piecewise.  The low segment holds n_low points and spans [lo, brk]
  // inclusive at BOTH ends; the high segment holds the rest and spans
  // (brk, hi], so the breakpoint appears exactly once rather than twice.
  const float brk = s->v_break;
  const uint16_t nLow = s->n_low;
  const bool logLow = (s->sweep_kind == CT_SWEEP_LOG_LIN ||
                       s->sweep_kind == CT_SWEEP_LOG_LOG);
  const bool logHigh = (s->sweep_kind == CT_SWEEP_LIN_LOG ||
                        s->sweep_kind == CT_SWEEP_LOG_LOG);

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

float seqStepVoltage(const CtStep *s, uint16_t visit, uint16_t *idxOut) {
  if (!s) { if (idxOut) *idxOut = 0; return 0.0f; }
  const uint32_t idx =
      ctVisitIndex((CtOrderPolicy)s->order, s->n ? s->n : 1, visit, 0);
  if (idxOut) *idxOut = (uint16_t)idx;
  return stepGridAt(s, (uint16_t)idx);
}

/* ----------------------------------------------------------- the wrapper -- */

uint8_t seqVceNLow(const CtPlan *p) {
  if (!p) return 0;
  if (!CT_SWEEP_IS_PIECEWISE(p->vce_sweep)) return p->vce_n_low;
  // Zero means "split the budget evenly" rather than "no low segment".  A
  // piecewise sweep with no points below its breakpoint is a sweep that
  // measured half the span it claimed.
  return p->vce_n_low ? p->vce_n_low : (uint8_t)(p->n_vce / 2);
}

// Every bound card parked at one voltage, with no sweep and no servo.  The
// starting shape of every step: a wrapper then overwrites the entries it
// means to move.
static void stepHoldAll(const CtPlan *p, CtStep *s, float v) {
  memset(s, 0, sizeof(*s));
  s->kind     = CT_STEP_COUNT;
  s->sweep_ix = CT_STEP_NO_SWEEP;
  s->servo    = CT_SERVO_NONE;
  s->order    = p->order;
  for (uint8_t k = 0; k < p->n_bind && k < CT_MAX_BIND; k++) s->v_hold[k] = v;
}

// Park the card holding a role.  Silent when no card holds it, which is
// correct and not a swallowed error: a wrapper asking for a role its own
// class did not bind is asking about a terminal the plan does not have.
static void stepHoldRole(const CtPlan *p, CtStep *s, uint8_t role, float v) {
  for (uint8_t k = 0; k < p->n_bind && k < CT_MAX_BIND; k++) {
    if (p->bind[k].role == role) { s->v_hold[k] = v; return; }
  }
}

// Give a step the plan's voltage grid.  The plan's fields are still named
// after a collector; this is where that spelling stops traveling.
static void stepTakeGrid(const CtPlan *p, CtStep *s) {
  s->sweep_kind = p->vce_sweep;
  s->v_min      = p->vce_min;
  s->v_max      = p->vce_max;
  s->v_break    = p->vce_break;
  s->n_low      = seqVceNLow(p);
  s->n          = p->n_vce;
}

// How many rows a timed step can produce, which is the BOUND the gates get.
// One group read is about 330 ms and the settle is paid once per step.
static uint16_t timeStepRows(uint32_t secs) {
  const uint32_t per = 330UL + 20UL;
  uint32_t n = (secs * 1000UL) / per;
  if (n > GATE_POINTS_MAX) n = GATE_POINTS_MAX;
  return (uint16_t)(n ? n : 1);
}

// THE ONE PLACE LEFT THAT KNOWS WHAT A CLASS MEANS.
//
// Five classes, five shapes, and every one of them is the same three
// questions: where does each card sit, which card moves, and what ends it.
// That is the whole of what used to be four branches in SQ_SET and four more
// in SQ_ADVANCE, and the engine below this line has no switch on mclass at
// all - which is the test of whether the layering is real rather than a curve
// engine wearing extra fields.
void seqStepsBuild(const CtPlan *p, CtStepList *out) {
  if (!out) return;
  memset(out, 0, sizeof(*out));
  out->version = CT_STEPLIST_VERSION;
  if (!p || !p->n_bind) return;
  out->n_bind = (p->n_bind < CT_MAX_BIND) ? p->n_bind : CT_MAX_BIND;

  // The card whose current IS the measurement, by role and never by index.
  const uint8_t rix = seqResultBind(p);

  switch ((CtClass)p->mclass) {

    // THREE TIMED STEPS, because a step response needs a baseline taken
    // BEFORE the stimulus.  Measuring the reference after the step has begun
    // reads the response against a point already partway up itself - on this
    // bench that reported 0.97 degC where the true rise was 2.14 degC.
    case CT_CLASS_THERMAL: {
      const uint32_t secs[3] = { p->base_s, p->step_s, p->relax_s };
      const float    vce[3]  = { p->vce_low, p->vce_max, p->vce_low };
      const uint8_t  tag[3]  = { CT_TH_BASE, CT_TH_STEP, CT_TH_RELAX };
      for (uint8_t k = 0; k < 3; k++) {
        CtStep *s = &out->step[out->n_step++];
        stepHoldAll(p, s, 0.0f);
        stepHoldRole(p, s, CT_ROLE_BASE,      p->vbe[0]);
        stepHoldRole(p, s, CT_ROLE_COLLECTOR, vce[k]);
        s->kind = CT_STEP_TIME;
        s->tag  = tag[k];
        s->ms   = secs[k] * 1000UL;
        s->n    = timeStepRows(secs[k]);
        // The constant-power trim, on the stimulus step only.  Without it the
        // step is not a step: at fixed V_BE the current rises with
        // temperature, so the power rises too - measured here as +15% across
        // one run - and the response is to a ramp.  Its floor is vce_low
        // because below V_CE(sat) the collector current stops reporting
        // temperature, and its ceiling is the envelope.
        if (tag[k] == CT_TH_STEP && p->hold_power) {
          s->servo    = CT_SERVO_HOLD_POWER;
          s->servo_ix = rix;
          s->servo_lo = p->vce_low;
          s->servo_hi = GATE_V_MAX;
        }
      }
      break;
    }

    // ONE STATIC STEP, N ROWS.  Nothing sweeps, which is what makes every row
    // after the first an independent conversion at 150 ms rather than a
    // settle-and-read at a second.
    //
    // THE RETURN CARD SITS AT A REAL 0 V, NOT AT vbe[0].  A noise run has no
    // DUT: what it measures is the instrument, and four other figures divide
    // by it - the gain floor, the dut/floor ratio test, instrument_err_lsb,
    // and the per-point SD outlier threshold.  This read vbe[0] until it was
    // measured, and vbe[0] defaults to 0.600 V, so a run billed as the
    // instrument's own floor sat forward-biasing whatever was on the bench:
    // 159 uA through a BD139, ic SD 4529 nA against a predicted 25-45.  See
    // docs/noise-floor-2026-11-22.md.
    case CT_CLASS_NOISE: {
      CtStep *s = &out->step[out->n_step++];
      stepHoldAll(p, s, 0.0f);
      stepHoldRole(p, s, CT_ROLE_DRIVE, p->noise_v);
      s->n = p->n_samples;
      break;
    }

    // BOTH CARDS TO THE SAME VOLTAGE.  Their outputs are tied to each other,
    // so commanding them apart would be commanding a short between two
    // amplifiers; one sweeps and every other binding tracks it, because peers
    // have no leader and "the other one" is not addressable by role.
    case CT_CLASS_SELFLIN: {
      CtStep *s = &out->step[out->n_step++];
      stepHoldAll(p, s, 0.0f);
      s->sweep_ix = 0;
      for (uint8_t k = 1; k < p->n_bind && k < CT_MAX_BIND; k++) {
        s->track_mask |= (uint8_t)(1u << k);
      }
      stepTakeGrid(p, s);
      break;
    }

    // ONE TERMINAL PAIR: drive one end, hold the other at 0 V.
    //
    // The return card is ENABLED and commanded to zero rather than left
    // disabled, because a disabled output here is not open - it pulls to
    // ~2.76 V through ~50 kOhm, which across a junction is a bias nobody
    // asked for.  See the class comment in sweep.h.
    case CT_CLASS_DIODE: {
      CtStep *s = &out->step[out->n_step++];
      stepHoldAll(p, s, 0.0f);
      s->sweep_ix = rix;
      stepTakeGrid(p, s);
      break;
    }

    // ONE STEP PER CURVE: the base held, the collector swept.  The family is
    // the step list, which is the whole reason the engine does not need to
    // know what a family is.
    default: {
      for (uint8_t c = 0; c < p->n_vbe && out->n_step < CT_MAX_STEPS; c++) {
        CtStep *s = &out->step[out->n_step++];
        stepHoldAll(p, s, 0.0f);
        stepHoldRole(p, s, CT_ROLE_BASE, p->vbe[c]);
        s->tag      = c;
        s->sweep_ix = rix;
        stepTakeGrid(p, s);
      }
      break;
    }
  }
}

const CtStepList *seqSteps(void) { return &gSteps; }

// WHAT WAS EXECUTED, beside the plan it was built from.  The plan says what
// was asked for; this says what the engine turned it into, which is the
// quantity a reader of the rows actually needs - a row's `curve` is a step's
// tag, and a row's `idx` is a position on a step's grid.
int seqStepsJson(const CtStepList *l, char *b, size_t cap) {
  if (!l || !b || !cap) return 0;
  int n = snprintf(b, cap, "{\"steplist\":%u,\"n_bind\":%u,\"step\":[",
                   l->version, l->n_bind);
  for (uint8_t i = 0; i < l->n_step && n > 0 && n < (int)cap; i++) {
    const CtStep *s = &l->step[i];
    n += snprintf(b + n, cap - n,
                  "%s{\"tag\":%u,\"ends\":\"%s\",\"n\":%u,\"ms\":%lu,"
                  "\"sweep\":%d,\"track\":%u,\"kind\":%u,"
                  "\"v_min\":%.4f,\"v_max\":%.4f,\"v_break\":%.4f,"
                  "\"n_low\":%u,\"order\":%u,\"servo\":%u,\"hold\":[",
                  i ? "," : "", s->tag,
                  s->kind == CT_STEP_TIME ? "time" : "count",
                  s->n, (unsigned long)s->ms,
                  s->sweep_ix == CT_STEP_NO_SWEEP ? -1 : (int)s->sweep_ix,
                  s->track_mask, s->sweep_kind,
                  (double)s->v_min, (double)s->v_max, (double)s->v_break,
                  s->n_low, s->order, s->servo);
    // Every BOUND card's held voltage, in binding order, so a column group in
    // points.csv can be matched to the voltage its card was parked at.  Only
    // the bound ones: eight entries for a two-card run is the same padding
    // stage 3 took out of the rows, and it would push an eight-step list past
    // the buffer that writes it.
    for (uint8_t k = 0; k < l->n_bind && n > 0 && n < (int)cap; k++) {
      n += snprintf(b + n, cap - n, "%s%.4f", k ? "," : "",
                    (double)s->v_hold[k]);
    }
    if (n > 0 && n < (int)cap) n += snprintf(b + n, cap - n, "]}");
  }
  if (n > 0 && n < (int)cap) n += snprintf(b + n, cap - n, "]}");
  return n;
}

/* --------------------------------------------------------------- start --- */

bool seqStart(const CtPlan *p, uint32_t *runIdOut) {
  if (seqRunning()) return false;
  if (!p) return false;
  if (seqGate(p) != G_OK) return false;

  gPlan    = *p;
  gPhase   = SQ_ARM;
  gVerdict = CT_VERDICT_RUNNING;

  // THE LIST THE ENGINE WILL RUN, built once from the plan the gate approved.
  // Built again at SQ_ARM after the re-gate, deliberately: between the HTTP
  // request and the first pump pass a slot can go away, and the list that
  // gets executed must be the one the gate most recently walked.
  seqStepsBuild(&gPlan, &gSteps);

  gStep     = 0;
  gVisit    = 0;
  gDone     = 0;
  gRanToEnd = false;
  // A TIMED step's length is a DURATION, so its row count is a bound rather
  // than a fact - the real number depends on how long each group read takes.
  // Summed here only so progress can be reported as a fraction; SQ_ADVANCE
  // ends a timed step on the clock, never on this count.
  gTotal = (uint16_t)seqPlanPoints(&gPlan);
  gStartMs = millis();
  gEndMs   = 0;
  gDueMs   = gStartMs;
  // Not gStartMs: the first point anchors unconditionally, and seeding this
  // to "now" would then make the second anchor fall SEQ_TEMP_MS after the
  // run began rather than after the first anchor.  Left at 0 so the clock
  // starts from the anchor that actually fires.
  gTempAtMs = 0;
  gTempSeqAt = 0;
  gTempNext  = SQ_ADVANCE;
  gOwns    = true;

  // Cleared per run, or the first rest of a new sweep would be sized by the
  // last point of the previous one - which may have been a different DUT.
  gLastPowerW    = 0.0f;
  gCoolMaxSeenMs = 0;
  gServoTarget   = 0.0f;
  gStepEndMs     = gStartMs;
  gRunWhy[0] = '\0';
  gClampRows = 0;
  gReadRetries = 0;

  gRunId = runstoreOpen(&gPlan);
  if (!gRunId) {
    gPhase   = SQ_FAULT;
    gEndMs   = millis();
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

// THERE IS NO seqDriveRole() ANY MORE, and its absence is the measure of
// stage 4.  The engine addressed cards by role - BASE here, COLLECTOR there,
// DRIVE and RETURN for a diode - which meant every setpoint site had to know
// which roles its class had bound.  Roles now stop at the wrapper: it writes
// voltages into a step by role once, and the engine drives bind[k] for every
// k without ever asking what k is for.

// Whether a plan rests between points: either term asks for it.  A per-watt
// rate with no fixed floor is a rest that scales with the power just put out,
// and it is taken.  (Before 2026-12-18 only cool_ms switched rests on, so that
// plan was accepted and then never rested.)
static bool seqRests(const CtPlan *p) {
  return p->cool_ms != 0UL || p->cool_per_w_ms != 0UL;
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

// Close the run's record, and say so when that fails.  runstoreClose()'s
// return was ignored, so a meta.json that kept `verdict: null` on the flash
// sat beside a status that reported the run clean (outside review,
// 2026-12-23).  The record on the flash cannot be corrected here - that
// write is what failed - so the verdict reported from memory stops claiming
// clean, and the reason leads with what happened.
static CtVerdict seqClose(CtVerdict v) {
  if (runstoreClose(gRunId, v, gRunWhy)) return v;
  char was[sizeof(gRunWhy)];
  snprintf(was, sizeof(was), "%s", gRunWhy);
  snprintf(gRunWhy, sizeof(gRunWhy), "RUN RECORD NOT CLOSED: meta.json "
           "write failed%s%s", was[0] ? "; " : "", was);
  return (v == CT_VERDICT_CLEAN) ? CT_VERDICT_PARTIAL : v;
}

void seqPanic(const char *why) {
  snprintf(gRunWhy, sizeof(gRunWhy), "%s", why ? why : "panic");
  // Disable first, then safe-all, both NOW.  Not queued, not at the next
  // boundary.  Ordering matters: the enable register is the one write that
  // stops current flowing, so it goes before anything that moves a setpoint.
  seqAllEnable(false);
  linkSafeAll();
  (void)seqClose(CT_VERDICT_FAULTED);
  gVerdict = CT_VERDICT_FAULTED;
  gPhase   = SQ_FAULT;
  gEndMs   = millis();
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
  // A REBOOT FAULTS THE RUN BEFORE ANYTHING JUDGES ITS OUTPUTS.  The RA4M1
  // announces its boot with a ping and `x 0` together; the main loop's
  // reboot handling runs after this function, so without this the cleared
  // enable mask was found first and the run ended "output not enabled",
  // partial, instead of faulted with the reason (tests/host/tests.cpp,
  // ra4m1_reboot_mid_run_faults_it).
  if (gPhase != SQ_SAFE_POST && linkSlaveRebootPending()) {
    seqPanic("the RA4M1 rebooted during the run");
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
      // AND REBUILT FROM THE PLAN THE GATE JUST WALKED.  seqGate() enumerates
      // its own copy; running a list built a moment earlier would mean the
      // gated list and the executed list were two objects that merely ought
      // to match.
      seqStepsBuild(&gPlan, &gSteps);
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
      //
      // THE FIXED FLOOR ONLY, not seqRests().  gLastPowerW is reset at run
      // start, so a per-watt-only rest is 0 ms here, and entering it would
      // overwrite the settle deadline just set with nothing.  That plan pays
      // the enable settle instead, the same as a plan with no rest.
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

      // THE WHOLE OF WHAT USED TO BE FOUR BRANCHES ON mclass.
      //
      // Hold every bound card where the step says; move the one card the step
      // sweeps, and any card tied to it.  That is it - a transistor family, a
      // diode, two amplifiers wired to each other and a noise record with
      // nothing connected are all this, and the engine cannot tell which it
      // is running.  Each branch this replaced carried its own comment about
      // why its two channels went where they went, and those comments moved
      // to seqStepsBuild() with the knowledge.
      const CtStep *s = &gSteps.step[gStep];

      for (uint8_t k = 0; k < gPlan.n_bind && k < CT_MAX_BIND; k++) {
        gVNow[k] = s->v_hold[k];
      }
      if (s->sweep_ix < gPlan.n_bind) {
        // Through the ordering policy, so EVERY swept class inherits it.  A
        // linearity residual or a diode knee measured in axis order cannot be
        // told apart from drift, and the dense low segment of a piecewise
        // grid is what makes a knee a few tens of millivolts wide resolvable
        // at all.
        const float v = seqStepVoltage(s, gVisit, NULL);
        gVNow[s->sweep_ix] = v;
        for (uint8_t k = 0; k < gPlan.n_bind && k < CT_MAX_BIND; k++) {
          if (s->track_mask & (uint8_t)(1u << k)) gVNow[k] = v;
        }
      }

      // A timed step's deadline is set on the way in, once, like every other
      // timed phase here.  A servoed step learns its target from its own
      // first reading, so the target is cleared here rather than at run
      // start: two servoed steps are two step responses.
      if (gVisit == 0) {
        gStepEndMs   = now + s->ms;
        gServoTarget = 0.0f;
      }

      for (uint8_t k = 0; k < gPlan.n_bind && k < CT_MAX_BIND; k++) {
        seqDrive(k, gVNow[k]);
      }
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
      const CtStep *s = &gSteps.step[gStep];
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

      // EVERY BOUND CARD'S LAST SETPOINT WAS ACKNOWLEDGED.  linkSetpoint()
      // clears the flag and the RA4M1's `s` echo sets it, and the RA4M1 sends
      // that echo only after its DAC writes succeed.  It handles commands in
      // order, so the echo for this point's setpoint always arrives before
      // this point's readings.  No echo here therefore means the setpoint was
      // refused, and the output is still at the previous bias while the row
      // would record the new command beside it.  That was caught only by the
      // 50 mV clamp test, and only when the two differed by more (accuracy
      // review, 2026-12-23).
      {
        int unacked = -1;
        for (uint8_t k = 0; k < gPlan.n_bind && k < CT_MAX_BIND; k++) {
          if (!linkLastSetpointCodes(gPlan.bind[k].card, nullptr, nullptr,
                                     nullptr)) {
            unacked = gPlan.bind[k].card;
            break;
          }
        }
        if (unacked >= 0) {
          snprintf(gRunWhy, sizeof(gRunWhy),
                   "slot %d setpoint not acknowledged at point %u",
                   unacked, gDone);
          gVerdict = CT_VERDICT_PARTIAL;
          gPhase   = SQ_DISABLE;
          break;
        }
      }

      // AND EVERY BOUND CARD'S OUTPUT IS ON.  The setpoint check above cannot
      // see this: the RA4M1 acknowledges a setpoint whether or not the output
      // is enabled.  So a refused enable, or a lease that expired mid-run,
      // left the sweep recording rows at the disabled-output voltage with a
      // clean verdict (outside review, 2026-12-23: all nine rows, and five
      // rows, in simulation).  The enable mask is the slave's own word: an
      // `e <slot> 1` echo sets a bit only after the enable write lands, and
      // an `x` clears it, which the lease path now sends.  An echo arrives
      // before the readings that follow it, so this is current.
      {
        const uint8_t en = linkEnableMask();
        int off = -1;
        for (uint8_t k = 0; k < gPlan.n_bind && k < CT_MAX_BIND; k++) {
          if (!(en & (1u << gPlan.bind[k].card))) {
            off = gPlan.bind[k].card;
            break;
          }
        }
        if (off >= 0) {
          snprintf(gRunWhy, sizeof(gRunWhy),
                   linkSlaveState() == 2
                     ? "slot %d output off at point %u: the RA4M1's lease expired"
                     : "slot %d output not enabled at point %u",
                   off, gDone);
          gVerdict = CT_VERDICT_PARTIAL;
          gPhase   = SQ_DISABLE;
          break;
        }
      }

      // A FAILED CONVERSION IS NOT DATA.  `valid` says a reading line
      // arrived; `vok` and `iok` say each conversion came back and fell in
      // its plausible window.  This step used to check only `valid`, so a
      // dead voltage read was stored as 3.2936 V and a dead current read as
      // -89 uA, both in runs whose verdict was clean (found by an outside
      // review running this file against a simulated link, 2026-12-23).
      //
      // The read is taken again, up to SEQ_READ_RETRIES times, at the same
      // bias, because a single failed conversion is more often a bus hiccup
      // than a dead converter and one bad read should not end a long run.
      // After that the run ends PARTIAL, naming the card and the channel.
      //
      // EXCEPT A CURRENT OVERRANGE, which panics at once.  The current
      // converter reads to about +-54.9 mA and the highest limit a card can
      // be given is 40 mA, so an overranged current is not a failed
      // conversion: it is current the limiter did not hold.  Retrying it
      // kept the output on for 960 ms in the reviewer's simulation (second
      // outside review, 2026-12-23, which corrected the first one's advice
      // to treat it as a failed read).
      for (uint8_t k = 0; k < gPlan.n_bind && k < CT_MAX_BIND; k++) {
        const LinkReading *rd = linkReading(gPlan.bind[k].card);
        if (rd && rd->valid && (rd->flags & LINK_FLAG_I_OVR)) {
          char w[96];
          snprintf(w, sizeof(w),
                   "slot %u current overrange at point %u: the limiter is "
                   "not holding", gPlan.bind[k].card, gDone);
          seqPanic(w);
          return;
        }
      }
      {
        int bad = -1;
        bool badV = false;
        for (uint8_t k = 0; k < gPlan.n_bind && k < CT_MAX_BIND; k++) {
          const LinkReading *rd = linkReading(gPlan.bind[k].card);
          if (rd && rd->valid && (!rd->vok || !rd->iok)) {
            bad = gPlan.bind[k].card;
            badV = !rd->vok;
            break;
          }
        }
        if (bad >= 0) {
          if (gReadRetries < SEQ_READ_RETRIES) {
            gReadRetries++;
            gPhase = SQ_READ_REQ;
            break;
          }
          snprintf(gRunWhy, sizeof(gRunWhy),
                   "slot %d %s read failed %u times at point %u", bad,
                   badV ? "voltage" : "current",
                   (unsigned)(SEQ_READ_RETRIES + 1), gDone);
          gVerdict = CT_VERDICT_PARTIAL;
          gPhase   = SQ_DISABLE;
          break;
        }
        gReadRetries = 0;
      }

      // WHAT EACH CARD WAS COMMANDED TO WHEN THIS READING WAS TAKEN.  The
      // power servo below moves gVNow before the row is written, so the row
      // must not read gVNow after it: it used to, which stored the NEXT
      // command beside this point's measurement and, for a correction over
      // 50 mV, set the clamp flag on a point that was not clamped (same
      // review).
      float vAt[CT_MAX_BIND];
      for (uint8_t k = 0; k < CT_MAX_BIND; k++) vAt[k] = gVNow[k];

      // COMPLIANCE VIOLATED BY MEASUREMENT IS A PANIC, and now checked on
      // EVERY bound card against ITS OWN limit.  The limiter is supposed to
      // hold this; a measured current above the limit means the limiter is
      // not working, and no further point should be taken.
      //
      // It used to test the result card alone, against the plan-wide
      // ilim_coll_a - so a base card driven into its own limiter, or any
      // third card, was not checked at all, and the one card that was got
      // compared against a field that belongs to a different card the moment
      // the two differ.  fabsf because a saturated point can read a negative
      // current, and a limiter failing in that direction is still failing.
      bool overLimit = false;
      for (uint8_t k = 0; k < gPlan.n_bind && k < CT_MAX_BIND; k++) {
        const LinkReading *rd = linkReading(gPlan.bind[k].card);
        if (rd && rd->valid &&
            fabsf(rd->amps) > gPlan.bind[k].ilim_a * 1.25f) {
          overLimit = true;
        }
      }
      if (overLimit) {
        seqPanic("measured current above a card's own compliance limit");
        break;
      }

      // What the DUT just dissipated, for the per-watt part of the rest.
      // The result card only: the other terms are a volt or so times a
      // current three orders of magnitude smaller, so including them would
      // change nothing a thermal time constant could notice.  fabsf because a
      // saturated point can read a negative current, and heating does not
      // care which way the current went.
      gLastPowerW = fabsf(c->volts * c->amps);

      // THE BOUNDED SERVO - the one place a measurement moves a setpoint.
      //
      // Declared by the step rather than branched on a class, and clamped to
      // a window the engine gate verified, so this cannot leave the envelope
      // and cannot change how many rows the run produces.
      //
      // The first reading of the step sets the target, so the plan does not
      // have to predict a power it cannot know in advance.  After that each
      // reading trims the voltage by dP/I - which is exactly the voltage
      // error, since P = V x I and I is what moved.
      //
      // Half the correction per reading, not all of it: the measurement lags
      // the correction by one group read, and a loop that fully corrects an
      // error it sees one cycle late oscillates.  Observed on the bench
      // version at full gain as a two-state hunt.
      if (s->servo == CT_SERVO_HOLD_POWER && s->servo_ix < gPlan.n_bind) {
        const LinkReading *sv = linkReading(gPlan.bind[s->servo_ix].card);
        const float pw = (sv && sv->valid) ? fabsf(sv->volts * sv->amps)
                                           : 0.0f;
        if (gServoTarget <= 0.0f) {
          gServoTarget = pw;
        // A POSITIVE CURRENT, not a magnitude: dv = dP/I carries the sign of
        // I, so dividing by a magnitude would correct the wrong way whenever
        // the current ran backwards.  Below a microamp the division is noise
        // against a vanishing denominator and the trim is skipped.
        } else if (sv && sv->valid && sv->amps > 1e-6f) {
          const float dv = 0.5f * (gServoTarget - pw) / sv->amps;
          gVNow[s->servo_ix] = fminf(s->servo_hi,
                                     fmaxf(s->servo_lo,
                                           gVNow[s->servo_ix] + dv));
          seqDrive(s->servo_ix, gVNow[s->servo_ix]);
        }
      }

      // The grid index this row sat at, or - on a step where nothing sweeps -
      // the row's position in the step.
      //
      // IT USED TO BE A GRID INDEX EITHER WAY, which for a static step was an
      // index into a voltage axis the run never visited: a 256-sample noise
      // record's `idx` column walked a 17-point V_CE grid it had no
      // relationship to.  Part of why the record version moved.
      uint16_t idx = gVisit;
      if (s->sweep_ix < gPlan.n_bind) {
        (void)seqStepVoltage(s, gVisit, &idx);
      }

      RunRow row;
      row.seq       = gDone;
      // THE STEP'S OWN TAG, copied through without interpretation.  This is
      // the seam: a reader knows a family index from a thermal phase because
      // the wrapper stamped it, not because the engine knew the difference.
      row.curve     = s->tag;
      row.visit     = gVisit;
      row.idx       = idx;
      row.t_ms      = now - gStartMs;

      // EVERY BOUND CARD, in binding order, matching the header written at
      // run creation.  A card with no valid reading records zeros rather than
      // being skipped: a row with fewer columns than its header is a row no
      // parser can line up, and the `valid` flag it would be hiding is
      // already visible as a reading that did not move.
      row.n_ch = (gPlan.n_bind < CT_MAX_BIND) ? gPlan.n_bind : CT_MAX_BIND;
      for (uint8_t k = 0; k < row.n_ch; k++) {
        const LinkReading *rd = linkReading(gPlan.bind[k].card);
        // What THIS card was commanded to for this reading, which only the
        // engine knows - the snapshot, not gVNow, which the servo may have
        // moved since.
        row.v_cmd[k] = vAt[k];
        row.v[k]     = (rd && rd->valid) ? rd->volts : 0.0f;
        row.i[k]     = (rd && rd->valid) ? rd->amps  : 0.0f;
        row.vcode[k] = (rd && rd->valid) ? rd->vcode : 0;
        row.icode[k] = (rd && rd->valid) ? rd->icode : 0;
      }

      // THE SPREAD ACROSS EVERY BOUND CARD, not the gap between two of them.
      // Identical at two cards - the span of two stamps IS their difference -
      // and the only definition that keeps meaning the same thing at eight.
      // A two-card difference generalized to eight would have had to pick a
      // reference card, and whichever it picked would understate the spread.
      uint32_t lo = 0xFFFFFFFFUL, hi = 0;
      for (uint8_t k = 0; k < row.n_ch; k++) {
        const LinkReading *rd = linkReading(gPlan.bind[k].card);
        if (!rd || !rd->valid) continue;
        if (rd->t1_ms < lo) lo = rd->t1_ms;
        if (rd->t1_ms > hi) hi = rd->t1_ms;
      }
      row.skew_ms   = (hi >= lo) ? (hi - lo) : 0;

      // A forced voltage the channel did not reach means the current limit is
      // holding it, so this row is a point on a COMPLIANCE PLATEAU and not a
      // point on an output characteristic.  Recorded per row, because without
      // it a clamped flat top plots as saturation behavior and reads as a
      // real device property.
      row.clamp     = (fabsf(c->volts - vAt[rix]) > 0.050f) ? 1 : 0;

      // SELF-LINEARITY HAS NO RESULT CARD TO SPEAK FOR THE PAIR: both are
      // peers, and either one held in its limit means the outputs are
      // pushing against something other than each other.  So any channel
      // counts, and the count decides the verdict at the end of the run.
      if (gPlan.mclass == CT_CLASS_SELFLIN) {
        for (uint8_t k = 0; k < row.n_ch; k++) {
          const LinkReading *rd = linkReading(gPlan.bind[k].card);
          if (rd && rd->valid && fabsf(rd->volts - vAt[k]) > 0.050f) {
            row.clamp = 1;
          }
        }
      }
      if (row.clamp && gClampRows < 0xFFFF) gClampRows++;

      // A ROW THAT DID NOT REACH THE FLASH ENDS THE RUN.  Its return was
      // ignored, so a run with rows missing closed clean (outside review,
      // 2026-12-23).  Not counted in gDone: the count is of rows stored.
      if (!runstoreRow(gRunId, &row)) {
        snprintf(gRunWhy, sizeof(gRunWhy),
                 "row %u not stored: the flash write failed", gDone);
        gVerdict = CT_VERDICT_PARTIAL;
        gPhase   = SQ_DISABLE;
        break;
      }
      gDone++;

      // THE TEMPERATURE ANCHOR, DIVERTED FROM HERE AND NOWHERE ELSE.
      //
      // One way in and one way out.  SQ_ADVANCE has four exits - static step,
      // cool, next step, end of run - and threading a detour through all of
      // them would be four chances to lose a point.  Taking it at the tail of
      // RECORD means the row is already written, so an anchor can never sit
      // between a measurement and its record.
      //
      // IT TOUCHES NO DAC.  The Tm verb reads converters and puts their mode
      // back; the bias stays exactly where this point set it, so the DUT is
      // simply held at the same operating point ~550 ms longer.  On a DC
      // instrument that is thermally soaked anyway, that is not a
      // perturbation of the measurement - it is more of the same one.
      const bool firstPoint = (gDone == 1);
      const bool lastPoint  = (gDone >= gTotal);
      const bool dueByClock = (uint32_t)(now - gTempAtMs) >= SEQ_TEMP_MS;
      if (linkSlotMask() && (firstPoint || lastPoint || dueByClock)) {
        gTempAtMs   = now;
        gTempSeqAt  = gDone;
        gTempNext   = SQ_ADVANCE;
        gGroupSeqAt = linkGroupSeq();
        linkReadTemp(linkSlotMask());
        gPhase = SQ_TEMP_REQ;
        break;
      }

      gPhase = SQ_ADVANCE;
      break;
    }

    // Split in two for the same reason the point read is: the request and the
    // wait cannot share a pass, because the pump owns the link and must
    // return to loop() between them.  REQ exists only to be the state the
    // wait is entered from, so a reader of /api/status can tell a sweep
    // waiting on a temperature from one waiting on a point.
    case SQ_TEMP_REQ:
      gPhase = SQ_TEMP_WAIT;
      break;

    case SQ_TEMP_WAIT:
      // Completion is the group terminator advancing, exactly as for a point
      // read - `rt` lines are several and the first says nothing about the
      // rest.
      if (linkGroupSeq() != gGroupSeqAt) {
        RunTempRow t;
        memset(&t, 0, sizeof(t));
        t.t_ms     = millis();
        t.seq      = gDone;
        // Clamped: the end-of-run anchor fires after gStep has moved past
        // the last step, and belongs to that last step.
        t.curve    = gSteps.step[gStep < gSteps.n_step ? gStep
                                                       : gSteps.n_step - 1].tag;
        t.host_c   = dieTempC();
        t.slotmask = linkSlotMask();
        for (uint8_t k = 0; k < LINK_MAX_SLOTS; k++) {
          if (!(t.slotmask & (1u << k))) continue;
          const LinkTemp *lt = linkTemp(k);
          if (!lt || !lt->valid) continue;
          t.vcode[k] = lt->vcode;
          t.icode[k] = lt->icode;
          if (lt->vok) t.okmask |= (uint16_t)(1u << (2 * k));
          if (lt->iok) t.okmask |= (uint16_t)(1u << (2 * k + 1));
        }
        const LinkMcuTemp *mt = linkMcuTemp();
        if (mt && mt->valid) {
          t.mcu_valid   = true;
          t.mcu_ok      = mt->ok;
          t.mcu_tcode   = mt->tcode;
          t.mcu_refcode = mt->refcode;
          t.mcu_cal125  = mt->cal125;
        }
        // A diagnostic beside the measurement, like a timed-out anchor below:
        // a failed write costs this sample and is said, not hidden.
        if (!runstoreTempRow(gRunId, &t) && !gRunWhy[0]) {
          snprintf(gRunWhy, sizeof(gRunWhy),
                   "temperature anchor not stored at point %u: the flash "
                   "write failed; run continues", gDone);
        }
        gPhase = gTempNext;
        break;
      }
      // A TEMPERATURE THAT DID NOT ARRIVE DOES NOT FAIL THE RUN.  It is a
      // diagnostic beside the measurement, not part of it, so a timed-out
      // anchor costs this one sample and the sweep carries on - where the
      // same timeout on a POINT read is a partial run, because that reading
      // IS the measurement.  Marking a curve family partial over a missing
      // temperature would be the diagnostic damaging the thing it exists to
      // explain.
      if (linkGroupTimedOut()) {
        snprintf(gRunWhy, sizeof(gRunWhy),
                 "temperature anchor timed out at point %u; %s", gDone,
                 gTempNext == SQ_DISABLE ? "run ended" : "run continues");
        gPhase = gTempNext;
      }
      break;

    case SQ_ADVANCE: {
      // FOUR BRANCHES ON mclass BECAME TWO QUESTIONS ABOUT THE STEP: is it
      // over, and did anything move.  Every class's advance rule was one of
      // the four combinations of those, which is why each one had to be
      // written out and why a fifth class arrived with its own copy of one.
      const CtStep *s = &gSteps.step[gStep];
      gVisit++;

      // OVER ON THE COUNT ALWAYS, AND ON THE CLOCK AS WELL IF IT IS TIMED.
      //
      // `n` is the bound the gates were given, so honoring it unconditionally
      // is what makes the flash and row-count gates true rather than
      // approximate; the clock is a timed step's real axis and normally
      // fires first.  A timed step ending on `n` instead means the group read
      // ran slower than the estimate - the run is short, not corrupt, and
      // SQ_SAFE_POST marks it partial for exactly that.
      bool over = (gVisit >= s->n);
      if (!over && s->kind == CT_STEP_TIME &&
          (int32_t)(now - gStepEndMs) >= 0) {
        over = true;
      }

      if (!over) {
        // NOTHING SWEPT MEANS STRAIGHT BACK TO A READING - no setpoint write
        // and no settle.  The settle exists to let a CHANGED bias arrive, and
        // nothing changed; at a static setpoint every collect pass after the
        // first is already an independent conversion.  That property is what
        // makes a noise record cost 150 ms a sample instead of a second, and
        // what keeps a thermal run's time axis from being needlessly sparse.
        //
        // AND IT IS WHY THE REST IS SKIPPED TOO.  Parking at 0 V between rows
        // of a static step would destroy the measurement it is part of: a
        // thermal response interrupted every row is not a response, and a
        // noise floor taken with the output cycling is a record of the
        // cycling.  The rest exists to make a MOVED bias start from a
        // comparable thermal state.
        if (s->sweep_ix >= gPlan.n_bind) { gPhase = SQ_READ_REQ; break; }
        if (seqRests(&gPlan)) seqEnterCool(now); else gPhase = SQ_SET;
        break;
      }

      // On to the next step, or out.  THE LIST'S LENGTH IS WHAT ENDS THE RUN,
      // so the engine agrees with seqPlanPoints() by construction rather than
      // by a convention held somewhere else.  This is where a diode plan used
      // to end on `gCurve >= n_vbe` and run four passes of the same sweep
      // into one file, reporting 8 points and writing 32.
      gVisit = 0;
      gStep++;
      if (gStep >= gSteps.n_step) {
        gRanToEnd = true;
        gVerdict  = CT_VERDICT_CLEAN;
        gPhase    = SQ_DISABLE;

        // A FINAL ANCHOR, UNLESS ONE WAS ALREADY TAKEN AFTER THE LAST POINT.
        //
        // RECORD anchors the last point by count (gDone >= gTotal), but a
        // timed step ends on the clock with fewer rows than its bound, so
        // that test never fires for it and temp.csv ended on whatever the
        // 30 s clock last produced.  Deciding it HERE, where the run actually
        // ends, covers every way a step can end.  Testing the clock back in
        // RECORD would race: the anchor itself takes ~550 ms, enough for the
        // deadline to pass between RECORD and this branch.
        //
        // Before SQ_DISABLE, so the reading is taken at the last point's bias,
        // the same as every other anchor.  The abort path does not come
        // through here and is not delayed by it.
        if (linkSlotMask() && gTempSeqAt != gDone) {
          gTempAtMs   = now;
          gTempSeqAt  = gDone;
          gTempNext   = SQ_DISABLE;
          gGroupSeqAt = linkGroupSeq();
          linkReadTemp(linkSlotMask());
          gPhase = SQ_TEMP_REQ;
        }
        break;
      }
      if (seqRests(&gPlan) && gSteps.step[gStep].sweep_ix < gPlan.n_bind) {
        seqEnterCool(now);
      } else {
        gDueMs = now;
        gPhase = SQ_SET;      // the next step, which does move the bias
      }
      break;
    }

    case SQ_DISABLE:
      // Disable before anything else, always.  This is the write that stops
      // current; moving a setpoint first would briefly drive the DUT with the
      // run already over.
      seqAllEnable(false);
      gDueMs = now + 50UL;
      gPhase = SQ_SAFE_POST;
      break;

    case SQ_SAFE_POST: {
      if ((int32_t)(now - gDueMs) < 0) break;
      // WAIT FOR THE OUTCOME, and keep it with the run.  This was a
      // fire-and-forget linkSafeAll(), so a run closed `done` while an output
      // whose safe writes were refused might still be live, and nothing on
      // the run said so (code review, 2026-12-23).  1500 ms for the same
      // reason as /api/smu/safe: a temperature read ahead of the X holds the
      // RA4M1 about 0.75 s.  Blocks that long only when it does not answer.
      uint8_t unsafe = 0xFF;
      const bool replied = linkSafeAllWait(1500, &unsafe);
      if (gVerdict == CT_VERDICT_RUNNING) gVerdict = CT_VERDICT_CLEAN;

      // PARTIAL MEANS THE LIST WAS NOT FINISHED, not that the row count came
      // in under the estimate.
      //
      // The test was `gDone < gTotal`, and gTotal is a SUM OF BOUNDS: a timed
      // step's row count is the most it could produce, and it normally ends
      // on its clock well short of that.  So every thermal run that completed
      // exactly as designed was recorded `partial`, with an empty `why` to
      // explain it - a verdict that says the record is incomplete, on a
      // record that is not.  Verified against run 80 before this changed.
      //
      // Walking off the end of the step list is the thing that actually means
      // finished, and it is only now expressible: there was no object before
      // this stage whose end could be reached.  Every genuine partial - a
      // group read that timed out, a group that terminated without its
      // readings - already sets the verdict and a reason at the point it
      // happens, so this is a backstop and names itself as one.
      if (!gRanToEnd && gVerdict == CT_VERDICT_CLEAN) {
        gVerdict = CT_VERDICT_PARTIAL;
        if (!gRunWhy[0]) {
          snprintf(gRunWhy, sizeof(gRunWhy),
                   "stopped in step %u of %u after %u rows",
                   gStep, gSteps.n_step, gDone);
        }
      }

      // A SELF-LINEARITY RUN WITH A LIMITED OUTPUT IS NOT CLEAN.  Run 100
      // was: slot 0 jumpered to ground rather than to slot 1, current-limited
      // on all 49 rows, recorded `clean`, and its rows a 1.5 ohm load.
      if (gPlan.mclass == CT_CLASS_SELFLIN && gClampRows > 0 &&
          gVerdict == CT_VERDICT_CLEAN) {
        gVerdict = CT_VERDICT_INVALID;
        snprintf(gRunWhy, sizeof(gRunWhy),
                 "%u of %u rows current-limited: are the two outputs tied "
                 "to each other and nothing else?", gClampRows, gDone);
      }

      // The data's verdict stands - rows already taken are not made wrong by
      // the shutdown after them - but the reason says the outputs were not
      // confirmed safe, ahead of anything else it said, so it is the first
      // thing read.  /api/status carries the live mask as `safe_unacked`.
      if (!replied || unsafe) {
        char was[sizeof(gRunWhy)];
        snprintf(was, sizeof(was), "%s", gRunWhy);
        if (!replied) {
          snprintf(gRunWhy, sizeof(gRunWhy),
                   "OUTPUTS NOT CONFIRMED SAFE: no reply to the final safe%s%s",
                   was[0] ? "; " : "", was);
        } else {
          snprintf(gRunWhy, sizeof(gRunWhy),
                   "OUTPUTS NOT CONFIRMED SAFE: slot mask 0x%02X%s%s",
                   (unsigned)unsafe, was[0] ? "; " : "", was);
        }
      }
      gVerdict = seqClose(gVerdict);
      gOwns  = false;
      gPhase = (gVerdict == CT_VERDICT_ABORTED) ? SQ_ABORT : SQ_DONE;
      gEndMs = millis();
      break;
    }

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

// STOPS AT THE END OF THE RUN.  It used to be millis() - gStartMs at every
// call, so a finished run's elapsed_ms was the time until someone asked:
// run 97 read 12.2 s at a 3 s poll when it had ended at about 8.7 s.
uint32_t seqElapsedMs(void) {
  if (!gStartMs) return 0;
  return (gEndMs ? gEndMs : millis()) - gStartMs;
}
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
    case CT_VERDICT_INVALID: return "invalid";
  }
  return "unknown";
}
