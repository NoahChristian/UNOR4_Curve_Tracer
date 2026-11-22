// CurveTracer self-test.  RA4M1, standalone, TOUCHES NO HARDWARE.
//
// No Wire.begin(), no I2C, no DAC, no SMU boards needed - unplug them if you
// like.  This exercises the pure logic of the shipping headers on the shipping
// chip, which is the only way to test them on this machine: there is no host C
// compiler here, and a Python reimplementation would test the
// reimplementation rather than the code that ships.
//
// It is also written to run in ONE flash cycle.  Flashing costs erase cycles
// and minutes; building is free.  Everything that needs new firmware is
// batched here, and the report is re-runnable by sending any byte.
//
// Pass criterion: the last line reads "# RESULT pass" with 0 failures.

#include <smucal.h>
#include <smucalrec.h>
#include <orderpolicy.h>

static uint32_t g_cases = 0;
static uint32_t g_fails = 0;

static void ok(bool cond, const char *label) {
  g_cases++;
  if (cond) {
    Serial.print(F("  ok    "));
  } else {
    g_fails++;
    Serial.print(F("  FAIL  "));
  }
  Serial.println(label);
}

static void okf(bool cond, const char *label, double got, double want) {
  g_cases++;
  if (cond) {
    Serial.print(F("  ok    "));
  } else {
    g_fails++;
    Serial.print(F("  FAIL  "));
  }
  Serial.print(label);
  Serial.print(F("  got="));
  Serial.print(got, 9);
  Serial.print(F(" want="));
  Serial.println(want, 9);
}

static bool near_rel(double got, double want, double tol) {
  if (want == 0.0) return fabs(got) <= tol;
  double e = (got - want) / want;
  return (e < 0 ? -e : e) <= tol;
}

// ---------------------------------------------------------------------------
// Ordering: every policy must be a BIJECTION on [0, n).
//
// Checked by visiting all n steps and marking a bitmap.  A duplicate or an
// out-of-range index fails immediately.  This is the property the sequencer's
// completeness count depends on, so it is tested exhaustively rather than
// argued for.
// ---------------------------------------------------------------------------
#define BITMAP_MAX 1024
static uint8_t g_seen[BITMAP_MAX / 8];

static bool isBijection(CtOrderPolicy pol, uint32_t n, uint32_t seed,
                        uint32_t *badIdx, const char **why) {
  if (n > BITMAP_MAX) { *why = "n above bitmap"; return false; }
  for (uint32_t i = 0; i < sizeof(g_seen); i++) g_seen[i] = 0;

  for (uint32_t v = 0; v < n; v++) {
    uint32_t idx = ctVisitIndex(pol, n, v, seed);
    if (idx >= n) { *badIdx = idx; *why = "index out of range"; return false; }
    uint32_t byte = idx >> 3, bit = 1u << (idx & 7u);
    if (g_seen[byte] & bit) { *badIdx = idx; *why = "index repeated"; return false; }
    g_seen[byte] |= bit;
  }
  return true;
}

static void testOrdering(void) {
  Serial.println(F("# ordering: bijection over many n, every policy"));

  static const uint32_t kN[] = { 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32,
                                 33, 51, 63, 64, 65, 100, 127, 128, 129, 1000 };
  static const CtOrderPolicy kPol[] = { ORD_SEQUENTIAL, ORD_REVERSE, ORD_ENDS,
                                        ORD_INTERLEAVED, ORD_RANDOM };

  for (uint8_t p = 0; p < sizeof(kPol) / sizeof(kPol[0]); p++) {
    uint32_t failures = 0;
    uint32_t firstBadN = 0, badIdx = 0;
    const char *why = "";
    for (uint8_t i = 0; i < sizeof(kN) / sizeof(kN[0]); i++) {
      // Several seeds, because ORD_RANDOM's stride depends on one and a seed
      // that happened to be coprime would hide a policy that is not.
      for (uint32_t s = 0; s < 5; s++) {
        uint32_t seed = (s == 0) ? 0 : (s * 7919u + 13u);
        if (!isBijection(kPol[p], kN[i], seed, &badIdx, &why)) {
          if (!failures) firstBadN = kN[i];
          failures++;
        }
      }
    }
    Serial.print(F("  policy ")); Serial.print(ctOrderName(kPol[p]));
    if (failures) {
      Serial.print(F(" : ")); Serial.print(failures);
      Serial.print(F(" failures, first at n=")); Serial.print(firstBadN);
      Serial.print(F(" ")); Serial.print(why);
      Serial.print(F(" idx=")); Serial.println(badIdx);
    } else {
      Serial.println(F(" : bijection for all n and seeds"));
    }
    ok(failures == 0, "policy is a bijection everywhere tested");
  }

  // Spot-check the shapes, so a policy that is a bijection but the WRONG
  // bijection is still caught.
  ok(ctVisitIndex(ORD_SEQUENTIAL, 8, 3, 0) == 3, "sequential: visit 3 -> 3");
  ok(ctVisitIndex(ORD_REVERSE, 8, 0, 0) == 7, "reverse: visit 0 -> 7");
  ok(ctVisitIndex(ORD_ENDS, 8, 0, 0) == 0, "ends: visit 0 -> 0");
  ok(ctVisitIndex(ORD_ENDS, 8, 1, 0) == 7, "ends: visit 1 -> 7");
  ok(ctVisitIndex(ORD_ENDS, 8, 2, 0) == 1, "ends: visit 2 -> 1");
  // Bit-reversal on 8 points: 0,4,2,6,1,5,3,7
  ok(ctVisitIndex(ORD_INTERLEAVED, 8, 0, 0) == 0, "interleaved n=8: step0 -> 0");
  ok(ctVisitIndex(ORD_INTERLEAVED, 8, 1, 0) == 4, "interleaved n=8: step1 -> 4");
  ok(ctVisitIndex(ORD_INTERLEAVED, 8, 2, 0) == 2, "interleaved n=8: step2 -> 2");
  ok(ctVisitIndex(ORD_INTERLEAVED, 8, 3, 0) == 6, "interleaved n=8: step3 -> 6");

  // The coarse-sweep property: the first few steps of an interleaved sweep
  // should already span the axis, which is what makes a truncated run useful.
  // On 64 points the first 4 steps are 0,32,16,48 - a spread of at least half
  // the axis.
  uint32_t lo = 64, hi = 0;
  for (uint32_t v = 0; v < 4; v++) {
    uint32_t idx = ctVisitIndex(ORD_INTERLEAVED, 64, v, 0);
    if (idx < lo) lo = idx;
    if (idx > hi) hi = idx;
  }
  ok((hi - lo) >= 32, "interleaved: first 4 of 64 already span half the axis");
}

// ---------------------------------------------------------------------------
// Calibration: the self-check relations, the transforms, the EEPROM unpack.
// ---------------------------------------------------------------------------
static void testCalDefaults(void) {
  Serial.println(F("# calibration: defaults and self-check"));
  SmuCal c;
  smuCalDefaults(&c);

  ok(!smuCalIsCalibrated(&c),
     "defaults are NOT a calibration (cal_key is not the magic)");
  ok(smuCalSelfCheck(&c) == 0, "all four consistency relations pass");

  okf(near_rel(smuSourceStepV(&c), 685.3e-6, 0.01),
      "source step ~685.3 uV", smuSourceStepV(&c) * 1e6, 685.3);
  okf(near_rel(smuMeasVResV(&c), 2.158354e-6, 0.001),
      "measure V resolution ~2.1584 uV", smuMeasVResV(&c) * 1e6, 2.158354);
  okf(near_rel(smuMeasIResA(&c), 6.538718e-9, 0.001),
      "measure I resolution ~6.5387 nA", smuMeasIResA(&c) * 1e9, 6.538718);

  // The composite source steps, which are what the vernier buys.
  okf(near_rel(smuVernierStepV(&c, 256), 2.665e-6, 0.01),
      "1/256 vernier step ~2.665 uV", smuVernierStepV(&c, 256) * 1e6, 2.665);
  okf(near_rel(smuVernierStepV(&c, 2048), 334.5e-9, 0.01),
      "1/2048 vernier step ~334.5 nV", smuVernierStepV(&c, 2048) * 1e9, 334.5);
  ok(smuVernierStepV(&c, 2048) < smuMeasVResV(&c) / 4.0f,
     "1/2048 step subdivides an ADC LSB at least 4x");
  ok(smuVernierStepV(&c, 256) > smuMeasVResV(&c),
     "1/256 step is COARSER than an ADC LSB, so it cannot walk ADC codes");
}

static void testSelfCheckFires(void) {
  Serial.println(F("# calibration: NEGATIVE cases - the relations must reject"));
  SmuCal c;

  smuCalDefaults(&c); c.v_src_lsb *= 1.5f;
  ok((smuCalSelfCheck(&c) & SMU_CHK_V_SRC_LSB) != 0,
     "a 50% wrong source LSB is rejected, by name");

  smuCalDefaults(&c); c.i_meas_lsb *= 10.0f;
  ok((smuCalSelfCheck(&c) & SMU_CHK_I_MEAS_LSB) != 0,
     "a 10x wrong current LSB is rejected, by name");

  smuCalDefaults(&c); c.v_meas_offset = -100000;
  ok((smuCalSelfCheck(&c) & SMU_CHK_V_ZERO) != 0,
     "a zero point 15x off is rejected, by name");

  smuCalDefaults(&c); c.i_src_pullup_lsb *= 100.0f;
  ok((smuCalSelfCheck(&c) & SMU_CHK_I_LIMIT_FS) != 0,
     "a 100x wrong compliance LSB is rejected, by name");

  // One wrong field must not be reported as several.
  smuCalDefaults(&c); c.v_src_lsb *= 1.5f;
  ok(smuCalSelfCheck(&c) == SMU_CHK_V_SRC_LSB,
     "one wrong field reports exactly one failed relation");

  // All zeros is the shape of a wiped record read as a struct.
  SmuCal z;
  for (uint8_t *p = (uint8_t *)&z; p < (uint8_t *)&z + sizeof(z); p++) *p = 0;
  ok(smuCalSelfCheck(&z) != 0, "an all-zero record is rejected");
}

static void testTransforms(void) {
  Serial.println(F("# calibration: transforms"));
  SmuCal c;
  smuCalDefaults(&c);

  // Measured-voltage round trip at the known disabled-output reading.  The
  // probe measured code -244826 on slot 0; it must reduce to ~2.765 V.
  float v = smuVoltsFromCode(&c, -244826);
  okf(near_rel(v, 2.76518, 0.001), "code -244826 -> ~2.76518 V (measured)",
      v, 2.76518);

  // Source round trip across the usable range, including negative.
  for (int mv = -12000; mv <= 12000; mv += 1500) {
    float want = mv / 1000.0f;
    int32_t code = smuCodeFromVolts(&c, want);
    if (!smuCodeInRange(code)) {
      ok(false, "source round trip: code out of range inside +/-12 V");
      continue;
    }
    float back = smuVoltsFromSrcCode(&c, code);
    // One source step is 685 uV, so a round trip must land inside a half
    // step plus float slop.
    ok(fabsf(back - want) < 0.0004f, "source round trip within a half step");
  }

  ok(smuCodeFromVolts(&c, 0.0f) == 29801,
     "0 V maps to the stored zero code exactly");
  ok(smuCodeFromVolts(&c, 1.0f) > smuCodeFromVolts(&c, 0.0f),
     "a higher voltage gives a higher code (sign convention holds)");

  // The DAC overflows near 25 V and a negative voltage would wrap to a
  // plausible-LOOKING code rather than an obviously wrong one, so the range
  // test has to be explicit.
  ok(!smuCodeInRange(smuCodeFromVolts(&c, 30.0f)),
     "30 V is detected as out of code range, not wrapped");
  ok(!smuCodeInRange(smuCodeFromVolts(&c, -25.0f)),
     "-25 V is detected as out of code range, not wrapped");

  // Compliance codes over the usable 1..40 mA.
  int32_t c1 = smuCodeFromAmpsHi(&c, 0.001f);
  int32_t c40 = smuCodeFromAmpsHi(&c, 0.040f);
  ok(smuCodeInRange(c1) && smuCodeInRange(c40),
     "1 mA and 40 mA compliance codes are both in range");
  ok(c40 > c1, "more current means a higher compliance code");

  // The cross-coupling: the SAME current code with a different voltage code
  // must give a different current.  If this ever stops being true, the
  // compensation has been dropped.
  float ia = smuAmpsFromCode(&c, -70, -244826);
  float ib = smuAmpsFromCode(&c, -70, 0);
  ok(fabsf(ia - ib) > 1e-9f,
     "current depends on the voltage code (cross-coupling is live)");
  // -2.3495 uA for THIS code pair, derived independently:
  //   -244826 * 0.008131025          = -1990.69
  //   -70 + -1990.69 + 2420          =   359.31
  //   359.31 * -6.538718e-9          =  -2.3495e-6 A
  //
  // NOT the -2.4043 uA that docs/phase0-2026-11-21.md reports for slot 0.
  // That figure is correct too - it is reduced from the MEANS of the measured
  // series (vmean -244830.4, imean -61.571), not from this single synthetic
  // pair, and the current term is sensitive to icode. The first version of
  // this test asserted the mean-derived number against the synthetic pair and
  // failed by 2.3%, which looked like a transform bug and was not. Do not
  // "fix" either number to match the other.
  okf(near_rel(ia * 1e6, -2.3495, 0.001),
      "code pair (-70, -244826) reduces to -2.3495 uA", ia * 1e6, -2.3495);
}

static void testEepromUnpack(void) {
  Serial.println(F("# calibration: EEPROM unpack against the AVR layout"));

  // A synthetic 48-byte AVR-layout blob carrying the reference typicals plus
  // the cal key.  Built byte-wise here so the test does not depend on this
  // chip's struct layout - which is the whole point.
  uint8_t b[SMU_CAL_AVR_SIZE];
  for (uint8_t i = 0; i < sizeof(b); i++) b[i] = 0;

  SmuCal ref;
  smuCalDefaults(&ref);
  ref.cal_key = SMU_CAL_KEY;

  // Write little-endian at the AVR offsets.
  struct { uint16_t off; const void *src; uint8_t len; } f[] = {
    { 0,  &ref.cal_key, 2 },               { 2,  &ref.v_src_offset, 2 },
    { 4,  &ref.v_src_lsb, 4 },             { 8,  &ref.i_src_pullup_offset, 2 },
    { 10, &ref.i_src_pullup_lsb, 4 },      { 14, &ref.i_src_pulldown_offset, 2 },
    { 16, &ref.i_src_pulldown_lsb, 4 },    { 20, &ref.v_meas_offset, 4 },
    { 24, &ref.v_meas_lsb, 4 },            { 28, &ref.i_meas_lsb, 4 },
    { 32, &ref.i_meas_rout, 4 },           { 36, &ref.i_meas_offset, 4 },
    { 40, &ref.tdie_vadc_code, 4 },        { 44, &ref.tdie_iadc_code, 4 },
  };
  for (uint8_t i = 0; i < sizeof(f) / sizeof(f[0]); i++) {
    const uint8_t *s = (const uint8_t *)f[i].src;
    for (uint8_t k = 0; k < f[i].len; k++) b[f[i].off + k] = s[k];
  }

  SmuCal got;
  smuCalFromAvrBlob(b, &got);

  ok(got.cal_key == SMU_CAL_KEY, "cal key recovered");
  ok(smuCalIsCalibrated(&got), "record reports itself calibrated");
  ok(got.v_src_offset == ref.v_src_offset, "v_src_offset recovered");
  ok(got.v_src_lsb == ref.v_src_lsb, "v_src_lsb recovered bit-exactly");
  ok(got.i_src_pullup_offset == ref.i_src_pullup_offset, "i_src_pullup_offset recovered");
  ok(got.i_src_pullup_lsb == ref.i_src_pullup_lsb, "i_src_pullup_lsb recovered");
  ok(got.i_src_pulldown_offset == ref.i_src_pulldown_offset, "i_src_pulldown_offset recovered");
  ok(got.i_src_pulldown_lsb == ref.i_src_pulldown_lsb, "i_src_pulldown_lsb recovered");
  ok(got.v_meas_offset == ref.v_meas_offset, "v_meas_offset recovered");
  ok(got.v_meas_lsb == ref.v_meas_lsb, "v_meas_lsb recovered");
  ok(got.i_meas_lsb == ref.i_meas_lsb, "i_meas_lsb recovered");
  ok(got.i_meas_rout == ref.i_meas_rout, "i_meas_rout recovered");
  ok(got.i_meas_offset == ref.i_meas_offset, "i_meas_offset recovered");
  ok(got.tdie_vadc_code == ref.tdie_vadc_code, "tdie_vadc_code recovered");
  ok(got.tdie_iadc_code == ref.tdie_iadc_code, "tdie_iadc_code recovered");
  ok(smuCalSelfCheck(&got) == 0, "the unpacked record passes self-check");

  // THE LAYOUT TRAP ITSELF.  Shifting the tail by the 2 bytes of padding that
  // this chip's compiler would insert after cal_key must be caught.  If this
  // case ever passes, a struct read would look fine and would not be.
  uint8_t shifted[SMU_CAL_AVR_SIZE];
  shifted[0] = b[0]; shifted[1] = b[1];
  for (uint8_t i = 2; i < SMU_CAL_AVR_SIZE - 2; i++) shifted[i + 2] = b[i];
  shifted[2] = 0; shifted[3] = 0;
  SmuCal bad;
  smuCalFromAvrBlob(shifted, &bad);
  ok(smuCalSelfCheck(&bad) != 0,
     "a 2-byte field shift (ARM padding) fails self-check");

  // A blank EEPROM - which is what BOTH boards on this bench actually hold.
  uint8_t blank[SMU_CAL_AVR_SIZE];
  for (uint8_t i = 0; i < sizeof(blank); i++) blank[i] = 0xFF;
  SmuCal nil;
  smuCalFromAvrBlob(blank, &nil);
  ok(!smuCalIsCalibrated(&nil),
     "a blank EEPROM reports no calibration, not a calibration of 0xFFFF");

  ok(SMU_CAL_FACTORY_ADDR == 0x70,
     "the factory region sits at 0x70 = 0x40 + 48");
}

static void testLimitConstants(void) {
  Serial.println(F("# constants: ranges that gates will depend on"));
  SmuCal c;
  smuCalDefaults(&c);

  // Usable fraction of the DAC over the bipolar range.
  int32_t lo = smuCodeFromVolts(&c, -SMU_V_ABS_MAX_V);
  int32_t hi = smuCodeFromVolts(&c, SMU_V_ABS_MAX_V);
  ok(smuCodeInRange(lo) && smuCodeInRange(hi),
     "+/-12 V both land inside the DAC's code range");
  uint32_t span = (uint32_t)(hi - lo);
  Serial.print(F("  codes used for +/-12 V = ")); Serial.print(span);
  Serial.print(F(" of 65536 = "));
  Serial.print(100.0 * span / 65536.0, 1); Serial.println(F("%"));
  ok(span > 30000 && span < 40000,
     "+/-12 V uses roughly half the DAC range, as derived");

  // The measurement window, which gates check endpoints against.
  float wlo = smuVoltsFromCode(&c, -8388608L);
  float whi = smuVoltsFromCode(&c, 8388607L);
  Serial.print(F("  measure V window = ")); Serial.print(wlo, 2);
  Serial.print(F(" .. ")); Serial.print(whi, 2); Serial.println(F(" V"));
  ok(wlo < -SMU_V_ABS_MAX_V && whi > SMU_V_ABS_MAX_V,
     "the measurement window contains the whole +/-12 V output range");

  float iwin = 8388608.0f * smuMeasIResA(&c);
  Serial.print(F("  measure I window = +/-")); Serial.print(iwin * 1e3, 1);
  Serial.println(F(" mA"));
  ok(iwin > SMU_I_LIMIT_MAX_A,
     "the current window reaches beyond the 40 mA compliance ceiling");
}

// ---------------------------------------------------------------------------
// The float-over-the-link encoding.
//
// This is on the calibration path and both chips depend on it, so it gets
// checked here rather than trusted.  The cases that matter are the small
// constants - they are the ones decimal text could not carry, which is why
// this encoding exists at all - plus the negative-case half, because an
// encoder is only as good as its decoder's refusal to accept rubbish.
// ---------------------------------------------------------------------------
// The v2 calibration record: round trip, sign extension, tamper detection.
//
// RUN HERE RATHER THAN ON THE WORKSTATION because this bench has no native C
// compiler - only the Xtensa cross-toolchain, which type-checks the header but
// cannot execute it.  The record is byte-exact by design, so the properties
// worth asserting are byte-level, and the target is the only place they can
// actually be observed.
static void testCalRecord(void) {
  Serial.println(F("- v2 calibration record"));

  uint8_t b[SMU_CALREC_SIZE];
  SmuCalRec in, out;

  smuCalRecTypical(&in);
  ok(in.provenance == 0, "a blank record claims no measured field");
  ok(smuCalRecTypicalCount(&in) == 13, "all 13 transform fields are typicals");

  // NEGATIVE VALUES IN EVERY SIGNED FIELD.  Three of the five are the real
  // ones this bench measured, and all of them are negative - so a sign
  // extension slip would have produced plausible-looking garbage rather than
  // an obvious failure.
  in.cal.v_src_offset          = -12345;
  in.cal.i_src_pulldown_offset = -262;
  in.cal.i_src_pullup_offset   = 324;
  in.cal.v_meas_offset         = -1525982;
  in.cal.i_meas_offset         = -2420;
  in.cal.i_meas_rout           = 0.005236f;
  in.cal.v_src_lsb             = -6.852983e-4f;
  in.provenance     = SMU_PROV_V_SRC_OFF | SMU_PROV_I_MEAS_ROUT |
                      SMU_PROV_GAIN_LUMPED;
  in.cal_date       = 1795000000UL;
  in.cal_temp_c100  = -1234;
  in.ref_uncert_ppm = 25;
  in.unit_id        = 7;
  in.method_ver     = 3;

  smuCalRecToBlob(&in, b);
  ok(smuCalRecFromBlob(b, &out) == 1, "a written record reads back");
  ok(out.cal.v_src_offset == -12345, "negative v_src_offset survives");
  ok(out.cal.i_src_pulldown_offset == -262, "negative pulldown offset survives");
  ok(out.cal.i_src_pullup_offset == 324, "positive pullup offset survives");
  ok(out.cal.v_meas_offset == -1525982, "negative i32 v_meas_offset survives");
  ok(out.cal.i_meas_offset == -2420, "negative i32 i_meas_offset survives");
  ok(out.cal.i_meas_rout == 0.005236f, "float rout is bit-exact");
  ok(out.cal.v_src_lsb == -6.852983e-4f, "negative float lsb is bit-exact");
  ok(out.cal_date == 1795000000UL, "cal_date survives");
  ok(out.cal_temp_c100 == -1234, "negative temperature survives");
  ok(out.ref_uncert_ppm == 25, "reference uncertainty survives");
  ok(out.unit_id == 7, "unit_id survives");
  ok(out.method_ver == 3, "method_ver survives");
  ok(out.provenance == in.provenance, "provenance survives");
  ok(out.from_v1 == 0, "a v2 record is not flagged as v1");
  ok(smuCalRecTypicalCount(&out) == 11, "two measured, eleven typical");

  // EVERY BYTE BEFORE THE CRC MUST AFFECT THE CRC.  A record whose trailing
  // fields fell outside the checksummed span would validate after being
  // tampered with, and the fields most likely to fall off the end are the
  // traceability ones added last.
  bool allCaught = true;
  for (uint8_t i = 0; i < SMU_CR_CRC32; i++) {
    uint8_t t[SMU_CALREC_SIZE];
    memcpy(t, b, sizeof(t));
    t[i] = (uint8_t)(t[i] ^ 0x01);
    SmuCalRec junk;
    if (smuCalRecFromBlob(t, &junk) != 0) allCaught = false;
  }
  ok(allCaught, "a flipped bit anywhere before the CRC is refused");

  // A blank 24LC025 reads as all ones; an erased one as all zeros.  Neither
  // may be mistaken for a record, and the all-zeros case is the dangerous one
  // because a zeroed cal converts every reading to zero without complaint.
  SmuCalRec junk;
  memset(b, 0xFF, sizeof(b));
  ok(smuCalRecFromBlob(b, &junk) == 0, "an all-ones blob is refused");
  memset(b, 0x00, sizeof(b));
  ok(smuCalRecFromBlob(b, &junk) == 0, "an all-zeros blob is refused");

  // A refused read must not disturb what the caller already had, so typicals
  // stay in place instead of being half-overwritten by a bad record.
  smuCalRecTypical(&out);
  out.unit_id = 99;
  smuCalRecFromBlob(b, &out);
  ok(out.unit_id == 99, "a refused read leaves the record untouched");

  // AND THE WORDING IS A TEST.  An uncalibrated board produces perfectly
  // usable readings with a known gain error; a note calling them unusable
  // would stop work worth doing.  Missing traceability never condemns data.
  char note[160];
  smuCalRecTypical(&in);
  smuCalRecProvenanceNote(&in, note, sizeof(note));
  ok(strstr(note, "unusable") == NULL && strstr(note, "invalid") == NULL,
     "a typical record is not described as unusable");
  Serial.print(F("    note: "));
  Serial.println(note);
}

static void testF32Hex(void) {
  Serial.println(F("- float-over-link hex encoding"));

  // Every float in a real cal record, round-tripped EXACTLY.  Exactly, not
  // nearly: the whole point of a bit pattern is that it is not approximate,
  // so these compare with == and a near-miss is a failure.
  SmuCal c;
  smuCalDefaults(&c);
  const float vals[] = {
    c.v_src_lsb, c.v_meas_lsb, c.i_meas_lsb, c.i_meas_rout,
    c.i_src_pullup_lsb, c.i_src_pulldown_lsb,
    0.0f, -0.0f, 1.0f, -1.0f, 1e-30f, -3.4e38f,
  };
  bool allExact = true;
  for (uint8_t i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
    char h[9];
    smuF32ToHex(vals[i], h);
    float back = 123.456f;
    if (!smuF32FromHex(h, &back) || back != vals[i]) allExact = false;
  }
  ok(allExact, "every cal float round-trips bit-exactly");

  // The specific value that motivated this.  Printed as fixed-point decimal
  // with 12 places it collapsed to about four significant digits; here it
  // must come back identical.
  char h[9];
  smuF32ToHex(-6.538718e-09f, h);
  float back = 0.0f;
  const bool got = smuF32FromHex(h, &back);
  okf(got && back == -6.538718e-09f, "i_meas_lsb survives the link",
      (double)back, (double)-6.538718e-09f);

  // Eight digits always, zero-padded.  A short field would be read as a
  // different float by any decoder that tolerated it.
  smuF32ToHex(0.0f, h);
  ok(strlen(h) == 8, "encoder always emits exactly eight digits");

  // Lower case accepted on input, because an encoder elsewhere may differ.
  float lc = 0.0f;
  ok(smuF32FromHex("3f800000", &lc) && lc == 1.0f,
     "decoder accepts lower-case hex");

  // NEGATIVE CASES.  These exist to show the decoder still refuses, which is
  // the half that silently stops working when someone 'simplifies' it.
  float junk = 42.0f;
  ok(!smuF32FromHex("3F80000", &junk),    "refuses seven digits");
  ok(!smuF32FromHex("3F8000000", &junk),  "refuses nine digits");
  ok(!smuF32FromHex("3F80000G", &junk),   "refuses a non-hex digit");
  ok(!smuF32FromHex("", &junk),           "refuses an empty field");
  ok(!smuF32FromHex("3F80 000", &junk),   "refuses an embedded space");
  ok(junk == 42.0f, "a refused field leaves the output untouched");
}

static void runAll(void) {
  g_cases = 0;
  g_fails = 0;

  Serial.println();
  Serial.println(F("# CurveTracer self-test - pure logic, NO hardware touched"));
  Serial.print(F("# uptime_ms=")); Serial.println(millis());

  testOrdering();
  testCalDefaults();
  testSelfCheckFires();
  testTransforms();
  testEepromUnpack();
  testLimitConstants();
  testF32Hex();
  testCalRecord();

  Serial.println();
  Serial.print(F("# "));
  Serial.print(g_cases);
  Serial.print(F(" case(s), "));
  Serial.print(g_fails);
  Serial.println(F(" failure(s)"));
  Serial.println(g_fails ? F("# RESULT fail") : F("# RESULT pass"));
}

void setup(void) {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && (millis() - t0) < 3000) { /* brief wait for the host */ }
  runAll();
}

void loop(void) {
  if (Serial.available()) {
    while (Serial.available()) Serial.read();
    runAll();
  }
}
