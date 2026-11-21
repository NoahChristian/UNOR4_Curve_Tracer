// CurveTracer bring-up.  RA4M1.  Writes DACs; drives a real DUT.
//
// DUT: 2N2222, common emitter, emitter to ground, no series base resistor.
//
// SLOT ROLES ARE DECLARED, NOT DISCOVERED.  Which card sits on which node is a
// static bench fact - the DIP switch is set by hand and the leads are wired by
// hand - so it is configuration, set once here.  Confirmed by measurement
// 2026-11-21: with both channels disabled, slot 1 read 0.620 V (a
// forward-biased base-emitter junction) and slot 0 read 0.0037 V (a collector
// saturated by the base drive leaking through slot 1's disabled pull).
#define SLOT_BASE       1
#define SLOT_COLLECTOR  0

#include <smuio.h>
#include <smucal.h>
#include <orderpolicy.h>

// Compliance.  A 2N2222 tolerates hundreds of mA; dissipation is the only real
// constraint, and Vce x Ilimit stays at or under 160 mW against ~500 mW.  The
// fault ceilings sit ABOVE the compliance on purpose: they catch a limiter
// that is not holding, not a transistor misbehaving.
#define ILIM_COLLECTOR_A   0.020f
#define ILIM_BASE_A        0.002f
#define ILIM_IDENT_A       0.002f

#define IC_FAULT_A         0.025f
#define IB_FAULT_A         0.0015f

#define VBE_OFF_A          0.000f    /* holds the base AT ground */
#define V_IDENT_A          1.000f
#define VCE_READBACK_A     1.0f

// A stepped Vbe sweep.  Its output is a Gummel plot - Ic and Ib against Vbe at
// fixed Vce - which is the standard name for the measurement; the stepping is
// just how this instrument gets there.
//
// Vbe is FORCED and Ib is MEASURED, rather than commanding Ib through
// compliance.  The compliance floor is about 1 mA, and beta x 1 mA demands
// 100-300 mA of collector current - more than any limit the EasySMU can set,
// so a compliance-driven base would saturate the device across the whole
// sweep.  Letting the junction set Ib puts it in the microamps, which the
// current channel resolves to 6.5 nA.
static const float kVbe[] = {
  0.200f, 0.300f, 0.400f, 0.450f, 0.500f, 0.520f, 0.540f, 0.555f,
  0.570f, 0.585f, 0.600f, 0.610f, 0.620f, 0.630f, 0.640f, 0.650f,
  0.660f, 0.670f,
};
#define VBE_N (sizeof(kVbe) / sizeof(kVbe[0]))

#define VCE_N      17
#define VCE_MAX_A  8.0f

static const float kIbTarget[] = { 1.0e-6f, 3.0e-6f, 10.0e-6f, 30.0e-6f };
#define FAMILY_N (sizeof(kIbTarget) / sizeof(kIbTarget[0]))

#define SETTLE_MS    250UL
#define ANCHOR_EVERY 8

static SmuCal gCal;
static bool   gArmed = false;
static float  gVbe[VBE_N];
static float  gIb[VBE_N];
static uint8_t gN = 0;

// Live commanded state, so a setpoint change can re-apply the whole register
// set atomically instead of poking one channel.
typedef struct { uint16_t v, hi, lo; bool en; } SlotState;
static SlotState gSt[2];

static void emitSafe(const char *why) {
  smuSafeAll();
  gArmed = false;
  gSt[0].en = gSt[1].en = false;
  Serial.print(F("# SAFE: "));
  Serial.println(why);
}

static bool applySlot(uint8_t slot) {
  const SlotState *s = &gSt[slot];
  if (smuApply(slot, s->v, s->hi, s->lo, s->en) != 0) {
    Serial.print(F("# REFUSED: DAC write failed on slot"));
    Serial.println(slot);
    return false;
  }
  return true;
}

static bool setVolts(uint8_t slot, float volts) {
  int32_t code = smuCodeFromVolts(&gCal, volts);
  if (!smuCodeInRange(code)) {
    Serial.print(F("# REFUSED: ")); Serial.print(volts, 4);
    Serial.println(F(" V is outside the DAC code range"));
    return false;
  }
  gSt[slot].v = (uint16_t)code;
  return applySlot(slot);
}

static bool armSlot(uint8_t slot, float volts, float ilimA) {
  int32_t v  = smuCodeFromVolts(&gCal, volts);
  int32_t hi = smuCodeFromAmpsHi(&gCal, ilimA);
  int32_t lo = smuCodeFromAmpsLo(&gCal, SMU_I_LIMIT_MIN_A);
  if (!smuCodeInRange(v) || !smuCodeInRange(hi) || !smuCodeInRange(lo)) {
    Serial.println(F("# REFUSED: a code is out of range"));
    return false;
  }
  gSt[slot].v = (uint16_t)v;
  gSt[slot].hi = (uint16_t)hi;
  gSt[slot].lo = (uint16_t)lo;
  gSt[slot].en = true;
  gArmed = true;
  return applySlot(slot);
}

// THE GROUP READ.  One discard pass across every converter, then one collect
// pass, with a single conversion wait between them.
//
// Both halves are necessary and for different reasons.  The discard pass
// exists because the data a converter returns is from the conversion that ran
// under the PREVIOUS configuration, so a reading taken straight after a
// setpoint change straddles the step.  Reading every converter before waiting
// is what makes their conversions run in PARALLEL, so a group costs one
// conversion rather than one per converter.
//
// Continuous reads throughout - no configuration byte.  The config is set once
// at startup and never changes, and a config write would only add a NACK to
// retry around.
static bool readGroup(float *vb, float *ib, float *vc, float *ic) {
  SmuReading d;
  smuAdcReadNow(kSmuSlot[SLOT_BASE].vadc,      &d);
  smuAdcReadNow(kSmuSlot[SLOT_BASE].iadc,      &d);
  smuAdcReadNow(kSmuSlot[SLOT_COLLECTOR].vadc, &d);
  smuAdcReadNow(kSmuSlot[SLOT_COLLECTOR].iadc, &d);

  delay(SMU_ADC_CONV_MS);

  SmuReading bv, bi, cv, ci;
  smuAdcReadNow(kSmuSlot[SLOT_BASE].vadc,      &bv);
  smuAdcReadNow(kSmuSlot[SLOT_BASE].iadc,      &bi);
  smuAdcReadNow(kSmuSlot[SLOT_COLLECTOR].vadc, &cv);
  smuAdcReadNow(kSmuSlot[SLOT_COLLECTOR].iadc, &ci);

  if (bv.rc || bi.rc || cv.rc || ci.rc || bv.ovr || bi.ovr || cv.ovr || ci.ovr) {
    Serial.print(F("# READFAIL rc=")); Serial.print(bv.rc);
    Serial.print(','); Serial.print(bi.rc);
    Serial.print(','); Serial.print(cv.rc);
    Serial.print(','); Serial.print(ci.rc);
    Serial.print(F(" ovr=")); Serial.print(bv.ovr ? 1 : 0);
    Serial.print(bi.ovr ? 1 : 0); Serial.print(cv.ovr ? 1 : 0);
    Serial.print(ci.ovr ? 1 : 0);
    Serial.println(F("  rc: 1=timeout 2=short 3=eoc 4=all-ones"));
    // A partial transfer leaves a converter with no conversion running and it
    // then NACKs forever.  Clear that before giving up.
    smuAdcRecover(kSmuSlot[SLOT_BASE].vadc);
    smuAdcRecover(kSmuSlot[SLOT_BASE].iadc);
    smuAdcRecover(kSmuSlot[SLOT_COLLECTOR].vadc);
    smuAdcRecover(kSmuSlot[SLOT_COLLECTOR].iadc);
    return false;
  }

  *vb = smuVoltsFromCode(&gCal, bv.code);
  *ib = smuAmpsFromCode(&gCal, bi.code, bv.code);
  *vc = smuVoltsFromCode(&gCal, cv.code);
  *ic = smuAmpsFromCode(&gCal, ci.code, cv.code);
  return true;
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

// A guard on the DECLARATION above, not a discovery phase.  Both channels at
// 0 V, then the declared collector raised to 1 V while the base stays at
// ground.  With the base grounded the transistor is off, so a real collector
// draws almost nothing and sits at its command; a base in that position clamps
// near 0.7-0.8 V and sources its whole compliance into the junction.  Orders
// of magnitude apart, so it cannot be ambiguous.
static bool guardRoles(void) {
  if (!armSlot(SLOT_BASE, 0.0f, ILIM_IDENT_A)) return false;
  if (!armSlot(SLOT_COLLECTOR, 0.0f, ILIM_IDENT_A)) return false;
  delay(SETTLE_MS);

  if (!setVolts(SLOT_COLLECTOR, V_IDENT_A)) return false;
  delay(SETTLE_MS);

  float vb, ib, vc, ic;
  if (!readGroup(&vb, &ib, &vc, &ic)) return false;

  Serial.print(F("guard base(slot")); Serial.print(SLOT_BASE);
  Serial.print(F(") v=")); Serial.print(vb, 5);
  Serial.print(F(" ua=")); Serial.print(ib * 1e6f, 3);
  Serial.print(F(" | coll(slot")); Serial.print(SLOT_COLLECTOR);
  Serial.print(F(") cmd=")); Serial.print(V_IDENT_A, 3);
  Serial.print(F(" v=")); Serial.print(vc, 5);
  Serial.print(F(" ma=")); Serial.println(ic * 1e3f, 4);

  bool looksLikeCollector = (fabsf(vc - V_IDENT_A) < 0.100f) && (ic < 0.0005f);
  bool looksLikeJunction  = (vc < 0.900f) && (ic > 0.0005f);

  if (looksLikeCollector) { Serial.println(F("# guard: declaration holds")); return true; }

  if (looksLikeJunction) {
    Serial.print(F("# ABORT: slot ")); Serial.print(SLOT_COLLECTOR);
    Serial.println(F(" behaves as a JUNCTION, not a collector."));
    Serial.print(F("#   Set SLOT_BASE ")); Serial.print(SLOT_COLLECTOR);
    Serial.print(F(" and SLOT_COLLECTOR ")); Serial.print(SLOT_BASE);
    Serial.println(F(", rebuild, run again."));
  } else {
    Serial.println(F("# ABORT: neither a collector nor a junction. Check the"
                     " wiring and the emitter ground."));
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
    if (!readGroup(&vb, &ib, &vc, &ic)) { emitSafe("read failed in the vbe sweep"); return false; }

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

    if (faulted(ib, ic)) { emitSafe("fault in the vbe sweep"); return false; }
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
      // Interleaved order: drift becomes a high-frequency residual rather than
      // a slope correlated with the Vce axis, and a run cut short is still a
      // valid coarse sweep of the whole axis.
      uint32_t idx = ctVisitIndex(ORD_INTERLEAVED, VCE_N, v, 0);
      float vce = VCE_MAX_A * (float)idx / (float)(VCE_N - 1);

      if (!setVolts(SLOT_COLLECTOR, vce)) { emitSafe("vce refused"); return false; }
      delay(SETTLE_MS);

      float vb, ib, vc, ic;
      if (!readGroup(&vb, &ib, &vc, &ic)) { emitSafe("read failed in the family"); return false; }

      Serial.print(F("fam ")); Serial.print(cv);
      Serial.print(F(" vbe_cmd=")); Serial.print(vbe, 4);
      Serial.print(F(" vce_cmd=")); Serial.print(vce, 4);
      Serial.print(F(" vce=")); Serial.print(vc, 5);
      Serial.print(F(" ic_ma=")); Serial.print(ic * 1e3f, 5);
      Serial.print(F(" ib_ua=")); Serial.print(ib * 1e6f, 4);
      Serial.print(F(" visit=")); Serial.print(v);
      Serial.print(F(" idx=")); Serial.println(idx);

      if (faulted(ib, ic)) { emitSafe("fault in the family"); return false; }

      if (v > 0 && (v % ANCHOR_EVERY) == 0) {
        if (!setVolts(SLOT_COLLECTOR, VCE_MAX_A)) { emitSafe("anchor refused"); return false; }
        delay(SETTLE_MS);
        float av, aa, bv2, ba;
        if (readGroup(&bv2, &ba, &av, &aa)) {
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
  for (uint8_t s = 0; s < 2; s++) { gSt[s].v = 0; gSt[s].hi = 0; gSt[s].lo = 0; gSt[s].en = false; }

  Serial.println();
  Serial.println(F("# CurveTracer bring-up - 2N2222 common emitter"));
  Serial.println(F("# UNCALIBRATED: both EEPROMs are blank, reference typicals in use"));
  Serial.print(F("# declared: base=slot")); Serial.print(SLOT_BASE);
  Serial.print(F(" collector=slot")); Serial.println(SLOT_COLLECTOR);
  Serial.print(F("# ilim_c_ma=")); Serial.print(ILIM_COLLECTOR_A * 1e3f, 1);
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

  // Set each converter's configuration ONCE.  Every read after this is a
  // continuous read, so there is no config write in the measurement path.
  for (uint8_t s = 0; s < 2; s++) {
    if (!smuAdcSetConfig(kSmuSlot[s].vadc, SMU_ADC_CFG) ||
        !smuAdcSetConfig(kSmuSlot[s].iadc, SMU_ADC_CFG)) {
      Serial.print(F("# ABORT: could not configure a converter on slot"));
      Serial.println(s);
      return;
    }
  }
  delay(SMU_ADC_CONV_MS);

  float vb, ib, vc, ic;
  if (readGroup(&vb, &ib, &vc, &ic)) {
    Serial.print(F("survey disabled base_v=")); Serial.print(vb, 5);
    Serial.print(F(" base_ua=")); Serial.print(ib * 1e6f, 3);
    Serial.print(F(" coll_v=")); Serial.print(vc, 5);
    Serial.print(F(" coll_ua=")); Serial.println(ic * 1e6f, 3);
  }

  if (!guardRoles()) { emitSafe("role guard refused"); return; }

  // Real compliance only after the roles are confirmed.
  if (!armSlot(SLOT_BASE, VBE_OFF_A, ILIM_BASE_A)) { emitSafe("base arm failed"); return; }
  if (!armSlot(SLOT_COLLECTOR, VCE_READBACK_A, ILIM_COLLECTOR_A)) { emitSafe("coll arm failed"); return; }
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

  // Free a bus a previous run may have left held, BEFORE touching Wire.
  if (!smuBusRecover()) {
    Serial.println(F("# WARNING: SDA still low after bus recovery - a slave is"
                     " holding it and transactions will block"));
  }
  Wire.begin();
  Wire.setClock(100000);
  smuSafeAll();

  // THE RUN DOES NOT START HERE, DELIBERATELY.
  //
  // It used to, and that made every capture a race: the report streamed during
  // the host's attach window and was gone, and the board could not act on a
  // trigger because it does not read serial until setup() returns.  Worse, a
  // run that hangs inside setup() leaves the board unable to print, unable to
  // be triggered, and unable to answer the upload's bootloader entry - which
  // needs the physical reset button.
  //
  // Idling here instead means a reset always yields a responsive board that
  // announces itself and waits.
  Serial.println();
  Serial.println(F("# ready (bring-up) - send any byte to run"));
}

void loop(void) {
  if (Serial.available()) {
    while (Serial.available()) Serial.read();
    runBringup();
    Serial.println(F("# ready - send any byte to run again"));
  }
  if (gArmed) emitSafe("loop found outputs still armed");
}
