// CurveTracer bring-up.  RA4M1.  The first sketch that writes a DAC.
//
// DUT: 2N2222, common emitter, emitter to ground, one channel on the base and
// one on the collector, no series base resistor.
//
// ---------------------------------------------------------------------------
// SLOT ROLES ARE DECLARED, NOT DISCOVERED.
//
// Which card sits on which node is a static bench fact: the DIP switch is set
// by hand and the leads are wired by hand.  So it is configuration, set once
// here, and NOT something the firmware rediscovers on every run.  The real
// sequencer takes the same information as a per-sweep role binding.
//
// What IS here is a one-shot guard, not a discovery phase.  It costs two
// readings, and it refuses to sweep if the declaration contradicts the
// hardware - naming the setting that would be right.  A guard is cheap; a
// discovery mechanism would become architecture.
//
// Evidence so far (first run, 2026-11-21): with slot 1 commanded to 1.0 V and
// slot 0 held at 0.200 V, slot 1 read 0.80832 V - 192 mV below its command,
// which over the 10 ohm shunt is 19.2 mA, essentially the 20 mA compliance.
// Clamping near 0.8 V while sourcing its full compliance is what a
// forward-biased base-emitter junction does, so slot 1 is probably the base.
// PROBABLY.  The guard below settles it rather than this comment.
// ---------------------------------------------------------------------------
#define SLOT_BASE       1
#define SLOT_COLLECTOR  0

#include <smuio.h>
#include <smucal.h>
#include <orderpolicy.h>

// Compliance.  The 2N2222 is not the fragile part - it tolerates hundreds of
// mA and the only real constraint is dissipation, so worst case here is
// Vce x Ilimit = 8 V x 20 mA = 160 mW against a ~500 mW rating.  The fault
// ceilings are therefore set ABOVE the compliance: they exist to catch a
// limiter that is not holding, not to second-guess the transistor.
#define ILIM_COLLECTOR_A   0.020f
#define ILIM_BASE_A        0.002f
#define ILIM_IDENT_A       0.002f    /* during the guard, both channels */

#define IC_FAULT_A         0.025f
#define IB_FAULT_A         0.0015f

#define VBE_OFF_A          0.000f    /* hold the base AT ground, not just low */
#define V_IDENT_A          1.000f    /* the guard's probe voltage */
#define VCE_READBACK_A     1.0f

// The stepped Vbe sweep.  Its output IS a Gummel plot - Ic and Ib against
// Vbe at fixed Vce - which is the standard name for the measurement; the
// stepping is just how this instrument gets there.
//
// Why force Vbe rather than command Ib: driving the base channel into
// compliance would give a commanded base current, but the compliance floor is
// about 1 mA and beta x 1 mA demands 100-300 mA of collector current, more
// than any limit the EasySMU can set, so the device would saturate across the
// whole sweep.  Forcing Vbe lets the junction set Ib, which lands in the
// microamps, and the current channel resolves 6.5 nA.  Ib is MEASURED at every
// point, so each curve carries the base current actually delivered rather than
// one assumed from a setting.
static const float kVbe[] = {
  0.200f, 0.300f, 0.400f, 0.450f, 0.500f, 0.520f, 0.540f, 0.555f,
  0.570f, 0.585f, 0.600f, 0.610f, 0.620f, 0.630f, 0.640f, 0.650f,
  0.660f, 0.670f,
};
#define VBE_N (sizeof(kVbe) / sizeof(kVbe[0]))

#define VCE_N      17
#define VCE_MAX_A  8.0f

// Base currents to aim the family's curves at, resolved against the measured
// sweep rather than guessed.  Choosing them from data is what keeps this to
// one flash: a guessed Vbe landing outside the useful range would cost
// another build, upload and run.
static const float kIbTarget[] = { 1.0e-6f, 3.0e-6f, 10.0e-6f, 30.0e-6f };
#define FAMILY_N (sizeof(kIbTarget) / sizeof(kIbTarget[0]))

#define SETTLE_MS    250UL
#define ANCHOR_EVERY 8

static SmuCal gCal;
static bool   gArmed = false;
static float  gVbe[VBE_N];
static float  gIb[VBE_N];
static uint8_t gN = 0;

static void emitSafe(const char *why) {
  smuSafeAll();
  gArmed = false;
  Serial.print(F("# SAFE: "));
  Serial.println(why);
}

// Flush pass then collect pass, so the voltage and current windows overlap.
// The current reading requires that: it is cross-coupled to voltage through
// i_meas_rout, so the pair must come from one settled moment.
// A FAILED READ MUST SAY WHY, AT THE POINT OF FAILURE.
//
// An earlier version returned a bare bool and the caller printed "could not
// read both channels", which is undiagnosable - it does not even say which
// channel or which of the four reads.  Reporting here means every caller gets
// it for free and none of them can forget.
static bool readPair(uint8_t slot, float *v, float *a) {
  const SmuSlotAddr *s = &kSmuSlot[slot];
  SmuReading fv, fi, cv, ci;
  smuAdcRead(s->vadc, SMU_ADC_CFG, SMU_ADC_TIMEOUT_MS, &fv);
  smuAdcRead(s->iadc, SMU_ADC_CFG, SMU_ADC_TIMEOUT_MS, &fi);
  smuAdcRead(s->vadc, SMU_ADC_CFG, SMU_ADC_TIMEOUT_MS, &cv);
  smuAdcRead(s->iadc, SMU_ADC_CFG, SMU_ADC_TIMEOUT_MS, &ci);
  if (cv.rc != SMU_RC_OK || ci.rc != SMU_RC_OK || cv.ovr || ci.ovr) {
    *v = 0.0f; *a = 0.0f;
    Serial.print(F("# READFAIL slot")); Serial.print(slot);
    Serial.print(F(" flush_v_rc=")); Serial.print(fv.rc);
    Serial.print(F(" flush_i_rc=")); Serial.print(fi.rc);
    Serial.print(F(" v_rc=")); Serial.print(cv.rc);
    Serial.print(F(" i_rc=")); Serial.print(ci.rc);
    Serial.print(F(" v_ovr=")); Serial.print(cv.ovr ? 1 : 0);
    Serial.print(F(" i_ovr=")); Serial.print(ci.ovr ? 1 : 0);
    Serial.print(F(" v_code=")); Serial.print(cv.code);
    Serial.print(F(" i_code=")); Serial.print(ci.code);
    Serial.print(F(" v_dt=")); Serial.print(cv.t_end - cv.t_start);
    Serial.print(F(" i_dt=")); Serial.println(ci.t_end - ci.t_start);
    Serial.println(F("#   rc: 0=ok 1=timeout 2=short 3=eoc-still-set"
                     " 4=all-ones(unpowered)"));
    return false;
  }
  *v = smuVoltsFromCode(&gCal, cv.code);
  *a = smuAmpsFromCode(&gCal, ci.code, cv.code);
  return true;
}

static bool setVolts(uint8_t slot, float volts) {
  int32_t code = smuCodeFromVolts(&gCal, volts);
  if (!smuCodeInRange(code)) {
    Serial.print(F("# REFUSED: ")); Serial.print(volts, 4);
    Serial.println(F(" V is outside the DAC code range"));
    return false;
  }
  if (smuDacWrite(kSmuSlot[slot].dac, SMU_DAC_V, (uint16_t)code) != 0) {
    Serial.println(F("# REFUSED: DAC write failed"));
    return false;
  }
  return true;
}

static bool setCompliance(uint8_t slot, float amps) {
  int32_t hi = smuCodeFromAmpsHi(&gCal, amps);
  int32_t lo = smuCodeFromAmpsLo(&gCal, SMU_I_LIMIT_MIN_A);   /* sink: minimum */
  if (!smuCodeInRange(hi) || !smuCodeInRange(lo)) {
    Serial.println(F("# REFUSED: compliance code out of range"));
    return false;
  }
  if (smuDacWrite(kSmuSlot[slot].dac, SMU_DAC_ILIM_HI, (uint16_t)hi) != 0) return false;
  if (smuDacWrite(kSmuSlot[slot].dac, SMU_DAC_ILIM_LO, (uint16_t)lo) != 0) return false;
  return true;
}

static bool enableSlot(uint8_t slot) {
  return smuDacWrite(kSmuSlot[slot].dac, SMU_DAC_ENABLE, 0xFFFF) == 0;
}

static bool faulted(float ib, float ic) {
  if (ic > IC_FAULT_A) {
    Serial.print(F("# FAULT: ic ")); Serial.print(ic * 1e3f, 3);
    Serial.println(F(" mA is above the compliance - the limiter is not holding"));
    return true;
  }
  if (ib > IB_FAULT_A) {
    Serial.print(F("# FAULT: ib ")); Serial.print(ib * 1e6f, 1);
    Serial.println(F(" uA is above the base limit"));
    return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// The guard.  Not a discovery phase: it checks the DECLARATION above and
// refuses if it is wrong.
//
// Both channels enabled and held at 0 V, then the declared COLLECTOR is raised
// to 1 V while the declared BASE stays at 0 V.  With the base at ground the
// transistor is off, so a real collector draws almost nothing and sits at its
// command.  A base in that position instead clamps near 0.7-0.8 V and sources
// its whole compliance into the junction.  The two outcomes are orders of
// magnitude apart, so this cannot be ambiguous.
// ---------------------------------------------------------------------------
// Which converters are answering, right now.  A ping is one transaction, so
// this is cheap enough to call at every stage - and it localizes a converter
// that stops acknowledging to the exact step that did it, instead of leaving
// a timeout to be theorized about.
// A ping is too weak a test.  It sends an address and nothing else, and the
// current converters ACK that happily while refusing the config byte that a
// real read has to send.  So attempt an actual read at every stage: that is
// the operation which fails, so it is the operation to watch.
// Both transaction shapes, both converters, both slots, at every stage.
//
// A ping is too weak a test: it sends an address and nothing else, and the
// current converters ACK that happily while refusing the config byte a real
// read must send.  So attempt real reads - and attempt them BOTH WAYS, because
// the vendor's repeated-start form and the proven split form are exactly what
// is in question.
static void pingConverters(const char *stage) {
  for (uint8_t s = 0; s < 2; s++) {
    SmuReading rv, ri, sv, si;
    smuAdcRead(kSmuSlot[s].vadc, SMU_ADC_CFG, 250UL, &rv);
    smuAdcRead(kSmuSlot[s].iadc, SMU_ADC_CFG, 250UL, &ri);
    smuAdcReadSplit(kSmuSlot[s].vadc, SMU_ADC_CFG_BOTH_REJ, SMU_ADC_CONV_MS, &sv);
    smuAdcReadSplit(kSmuSlot[s].iadc, SMU_ADC_CFG_BOTH_REJ, SMU_ADC_CONV_MS, &si);
    Serial.print(F("stage ")); Serial.print(stage);
    Serial.print(F(" slot")); Serial.print(s);
    Serial.print(F(" | rstart v_rc=")); Serial.print(rv.rc);
    Serial.print(F(" i_rc=")); Serial.print(ri.rc);
    Serial.print(F(" i_code=")); Serial.print(ri.code);
    Serial.print(F(" | split v_rc=")); Serial.print(sv.rc);
    Serial.print(F(" i_rc=")); Serial.print(si.rc);
    Serial.print(F(" i_code=")); Serial.print(si.code);
    Serial.print(F(" v_code=")); Serial.println(sv.code);
  }
}

// A converter that did not answer in the normal window: is it slow, or gone?
// Yesterday's measurement showed the temperature-mode bit stalls a converter
// past 2500 ms, so "slow" is a real category here and worth distinguishing.
static void retryLong(uint8_t slot, bool current) {
  uint8_t addr = current ? kSmuSlot[slot].iadc : kSmuSlot[slot].vadc;
  SmuReading r;
  Serial.print(F("retry slot")); Serial.print(slot);
  Serial.print(current ? F(" iadc") : F(" vadc"));
  Serial.print(F(" at 3000 ms: "));
  smuAdcRead(addr, SMU_ADC_CFG, 3000UL, &r);
  Serial.print(F("rc=")); Serial.print(r.rc);
  Serial.print(F(" code=")); Serial.print(r.code);
  Serial.print(F(" dt=")); Serial.println(r.t_end - r.t_start);
}

static bool guardRoles(void) {
  pingConverters("before-anything");

  if (!setCompliance(SLOT_BASE, ILIM_IDENT_A) ||
      !setCompliance(SLOT_COLLECTOR, ILIM_IDENT_A)) return false;
  pingConverters("after-compliance");

  if (!setVolts(SLOT_BASE, 0.0f) || !setVolts(SLOT_COLLECTOR, 0.0f)) return false;
  pingConverters("after-setpoints");

  if (!enableSlot(SLOT_BASE) || !enableSlot(SLOT_COLLECTOR)) {
    Serial.println(F("# ABORT: an enable write failed"));
    return false;
  }
  gArmed = true;
  delay(SETTLE_MS);
  pingConverters("after-enable");

  if (!setVolts(SLOT_COLLECTOR, V_IDENT_A)) return false;
  delay(SETTLE_MS);
  pingConverters("after-vce");

  float vc, ic, vb, ib;
  if (!readPair(SLOT_COLLECTOR, &vc, &ic) || !readPair(SLOT_BASE, &vb, &ib)) {
    Serial.println(F("# the guard could not read both channels - localizing"));
    pingConverters("at-failure");
    retryLong(SLOT_COLLECTOR, true);
    retryLong(SLOT_COLLECTOR, false);
    retryLong(SLOT_BASE, true);
    retryLong(SLOT_BASE, false);
    pingConverters("after-retries");
    return false;
  }

  Serial.print(F("guard declared_coll=slot")); Serial.print(SLOT_COLLECTOR);
  Serial.print(F(" cmd=")); Serial.print(V_IDENT_A, 3);
  Serial.print(F(" v=")); Serial.print(vc, 5);
  Serial.print(F(" ma=")); Serial.print(ic * 1e3f, 4);
  Serial.print(F(" | declared_base=slot")); Serial.print(SLOT_BASE);
  Serial.print(F(" v=")); Serial.print(vb, 5);
  Serial.print(F(" ua=")); Serial.println(ib * 1e6f, 3);

  // A collector with the base grounded should be near its command and drawing
  // far less than a junction would.
  bool looksLikeCollector = (fabsf(vc - V_IDENT_A) < 0.100f) && (ic < 0.0005f);
  bool looksLikeJunction  = (vc < 0.900f) && (ic > 0.0005f);

  if (looksLikeCollector) {
    Serial.println(F("# guard: declaration holds"));
    return true;
  }

  if (looksLikeJunction) {
    Serial.print(F("# ABORT: slot ")); Serial.print(SLOT_COLLECTOR);
    Serial.println(F(" behaves as a JUNCTION, not a collector - it clamped"
                     " below its command while sourcing its compliance."));
    Serial.print(F("#   Set SLOT_BASE ")); Serial.print(SLOT_COLLECTOR);
    Serial.print(F(" and SLOT_COLLECTOR ")); Serial.print(SLOT_BASE);
    Serial.println(F(", rebuild, and run again."));
  } else {
    Serial.println(F("# ABORT: the guard matched neither a collector nor a"
                     " junction. Check the wiring and the emitter ground"
                     " before sweeping."));
  }
  return false;
}

static bool phaseVbeSweep(void) {
  Serial.println(F("# vbe sweep (Gummel plot data) at fixed vce"));
  gN = 0;

  for (uint8_t k = 0; k < VBE_N; k++) {
    if (!setVolts(SLOT_BASE, kVbe[k])) { emitSafe("base setpoint refused"); return false; }
    delay(SETTLE_MS);

    float vb, ib, vc, ic;
    if (!readPair(SLOT_BASE, &vb, &ib) || !readPair(SLOT_COLLECTOR, &vc, &ic)) {
      emitSafe("a reading failed during the vbe sweep");
      return false;
    }

    Serial.print(F("vbe ")); Serial.print(k);
    Serial.print(F(" cmd=")); Serial.print(kVbe[k], 4);
    Serial.print(F(" vbe=")); Serial.print(vb, 5);
    Serial.print(F(" ib_ua=")); Serial.print(ib * 1e6f, 4);
    Serial.print(F(" vce=")); Serial.print(vc, 5);
    Serial.print(F(" ic_ma=")); Serial.print(ic * 1e3f, 5);
    if (ib > 2e-8f) { Serial.print(F(" beta=")); Serial.print(ic / ib, 1); }
    else            { Serial.print(F(" beta=NA")); }
    Serial.println();

    gVbe[gN] = kVbe[k];
    gIb[gN]  = ib;
    gN++;

    if (faulted(ib, ic)) { emitSafe("fault during the vbe sweep"); return false; }
  }
  return true;
}

// Lowest measured Vbe whose Ib reached the target.  NAN if the sweep never got
// there, and the caller then skips that curve rather than substituting a guess.
static float vbeForIb(float target) {
  for (uint8_t i = 0; i < gN; i++) if (gIb[i] >= target) return gVbe[i];
  return NAN;
}

static bool phaseFamily(void) {
  Serial.println(F("# family: ic against vce, one curve per measured ib"));

  for (uint8_t cv = 0; cv < FAMILY_N; cv++) {
    float vbe = vbeForIb(kIbTarget[cv]);
    if (isnan(vbe)) {
      Serial.print(F("# curve ")); Serial.print(cv);
      Serial.print(F(" SKIPPED: the sweep never reached ib="));
      Serial.print(kIbTarget[cv] * 1e6f, 1);
      Serial.println(F(" uA, so there is no measured Vbe to use"));
      continue;
    }
    if (!setVolts(SLOT_BASE, vbe)) { emitSafe("base setpoint refused"); return false; }
    delay(SETTLE_MS);

    float anchor0 = NAN;

    for (uint8_t v = 0; v < VCE_N; v++) {
      // Interleaved order: drift becomes a high-frequency residual instead of
      // a slope correlated with the Vce axis, and a run cut short is still a
      // valid coarse sweep of the whole axis.
      uint32_t idx = ctVisitIndex(ORD_INTERLEAVED, VCE_N, v, 0);
      float vce = VCE_MAX_A * (float)idx / (float)(VCE_N - 1);

      if (!setVolts(SLOT_COLLECTOR, vce)) { emitSafe("vce refused"); return false; }
      delay(SETTLE_MS);

      float vb, ib, vc, ic;
      if (!readPair(SLOT_BASE, &vb, &ib) || !readPair(SLOT_COLLECTOR, &vc, &ic)) {
        emitSafe("a reading failed during the family");
        return false;
      }

      Serial.print(F("fam ")); Serial.print(cv);
      Serial.print(F(" vbe_cmd=")); Serial.print(vbe, 4);
      Serial.print(F(" vce_cmd=")); Serial.print(vce, 4);
      Serial.print(F(" vce=")); Serial.print(vc, 5);
      Serial.print(F(" ic_ma=")); Serial.print(ic * 1e3f, 5);
      Serial.print(F(" ib_ua=")); Serial.print(ib * 1e6f, 4);
      Serial.print(F(" visit=")); Serial.print(v);
      Serial.print(F(" idx=")); Serial.println(idx);

      if (faulted(ib, ic)) { emitSafe("fault during the family"); return false; }

      // Drift anchor: re-measure a fixed point periodically, so drift is
      // measured rather than assumed.  Its own row, so it cannot be mistaken
      // for a sweep point.
      if (v > 0 && (v % ANCHOR_EVERY) == 0) {
        if (!setVolts(SLOT_COLLECTOR, VCE_MAX_A)) { emitSafe("anchor refused"); return false; }
        delay(SETTLE_MS);
        float av, aa, bv, ba;
        if (readPair(SLOT_COLLECTOR, &av, &aa) && readPair(SLOT_BASE, &bv, &ba)) {
          if (isnan(anchor0)) anchor0 = aa;
          Serial.print(F("anc ")); Serial.print(cv);
          Serial.print(F(" at_visit=")); Serial.print(v);
          Serial.print(F(" vce=")); Serial.print(av, 5);
          Serial.print(F(" ic_ma=")); Serial.print(aa * 1e3f, 5);
          Serial.print(F(" ib_ua=")); Serial.print(ba * 1e6f, 4);
          Serial.print(F(" dic_ua=")); Serial.println((aa - anchor0) * 1e6f, 3);
        }
      }
    }
  }
  return true;
}

static void runBringup(void) {
  smuCalDefaults(&gCal);

  Serial.println();
  Serial.println(F("# CurveTracer bring-up - 2N2222 common emitter"));
  Serial.println(F("# UNCALIBRATED: both EEPROMs are blank, reference typicals in use"));
  Serial.print(F("# declared: base=slot")); Serial.print(SLOT_BASE);
  Serial.print(F(" collector=slot")); Serial.println(SLOT_COLLECTOR);
  Serial.print(F("# ilim_c_ma=")); Serial.print(ILIM_COLLECTOR_A * 1e3f, 1);
  Serial.print(F(" ilim_b_ma=")); Serial.print(ILIM_BASE_A * 1e3f, 1);
  Serial.print(F(" vce_max=")); Serial.print(VCE_MAX_A, 1);
  Serial.print(F(" worst_mw=")); Serial.println(VCE_MAX_A * ILIM_COLLECTOR_A * 1e3f, 0);

  if (smuCalSelfCheck(&gCal) != 0) {
    Serial.println(F("# ABORT: calibration self-check failed"));
    return;
  }

  emitSafe("pre-run");

  if (!smuPing(kSmuSlot[SLOT_BASE].dac) || !smuPing(kSmuSlot[SLOT_COLLECTOR].dac)) {
    Serial.println(F("# ABORT: a DAC did not answer"));
    return;
  }

  // With everything disabled both outputs should read the measured ~2.77 V
  // pull.  That is also the reading that proves the converters are alive
  // before any output is driven.
  float v0, a0, v1, a1;
  if (readPair(SLOT_BASE, &v0, &a0) && readPair(SLOT_COLLECTOR, &v1, &a1)) {
    Serial.print(F("survey disabled slot")); Serial.print(SLOT_BASE);
    Serial.print(F("_v=")); Serial.print(v0, 5);
    Serial.print(F(" slot")); Serial.print(SLOT_COLLECTOR);
    Serial.print(F("_v=")); Serial.println(v1, 5);
  }

  if (!guardRoles()) { emitSafe("role guard refused"); return; }

  // Real compliance only after the roles are confirmed.
  if (!setCompliance(SLOT_BASE, ILIM_BASE_A) ||
      !setCompliance(SLOT_COLLECTOR, ILIM_COLLECTOR_A)) {
    emitSafe("compliance write failed");
    return;
  }
  if (!setVolts(SLOT_BASE, VBE_OFF_A))           { emitSafe("base off refused"); return; }
  if (!setVolts(SLOT_COLLECTOR, VCE_READBACK_A)) { emitSafe("vce refused");      return; }
  delay(SETTLE_MS);

  if (!phaseVbeSweep()) return;
  if (!phaseFamily())   return;

  emitSafe("run complete");
  Serial.println(F("# done"));
}

void setup(void) {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && (millis() - t0) < 3000) { }

  Wire.begin();
  Wire.setClock(100000);

  // Before the first report: if this sketch is reached by a reset while
  // outputs were live, they must not stay live.
  smuSafeAll();

  runBringup();
}

void loop(void) {
  if (Serial.available()) {
    while (Serial.available()) Serial.read();
    runBringup();
  }
  // If a run leaves the loop armed, something returned without going through
  // emitSafe().  Do not wait for a trigger to fix that.
  if (gArmed) emitSafe("loop found outputs still armed");
}
