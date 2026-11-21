// smucal.h - THE single definition of EasySMU calibration and every
// code<->SI transform.  Compiled into BOTH chips: the RA4M1 applies it to
// readings, the host uses it only to predict code ranges for its gates.
//
// DO NOT COPY THIS FILE.  Two copies of a transform that must agree is a
// failure mode already paid for on this bench, where a word list and a scanner
// drifted apart silently and a gate went on reporting clean. If you need it
// somewhere else, include it; do not duplicate it.
//
// Header-only and free of Arduino.h on purpose, so it can be compiled by any
// C99 compiler and exercised by the self-test sketch without dragging the
// core in.
//
// Units, stated once: volts, amps, ohms.  Never millivolts, never milliamps.
// Codes are codes and only cross the link.

#ifndef SMUCAL_H
#define SMUCAL_H

#include <stdint.h>
#include <stdbool.h>
#include <math.h>

// ---------------------------------------------------------------------------
// Hardware constants, from the demo manual and the schematic parts list.
// ---------------------------------------------------------------------------
#define SMU_DAC_FS_V        4.096       /* LTC2655-H16 internal reference    */
#define SMU_DAC_CODES       65536.0     /* 16 bit                            */
#define SMU_STAGE_GAIN      11.0        /* LT5400-3, (100k + 10k) / 10k      */
#define SMU_ADC_REF_V       3.3         /* LTC6655-3.3                       */
#define SMU_ADC_FS_CODES    8388608.0   /* 2^23, signed 24-bit result        */
#define SMU_SENSE_DIV       11.0        /* output sense divider              */
#define SMU_SHUNT_OHM       10.0        /* R23, 0.1%                         */
#define SMU_ISENSE_GAIN     3.0         /* LT1991 configured gain, V/V       */

// Programmable compliance range.  Below 1 mA the limit is not trustworthy and
// below 0.6 mA the part limits somewhere in 0.4..0.6 mA regardless.
#define SMU_I_LIMIT_MIN_A   0.001
#define SMU_I_LIMIT_MAX_A   0.040
#define SMU_I_LIMIT_FLOOR_A 0.0006

#define SMU_V_ABS_MAX_V     12.0

// MEASURED 2026-11-21 on both boards, outputs disabled, nothing connected:
// 2.76518 V and 2.77173 V.  The demo manual says "approximately 2.76 V".
// The IMPEDANCE is still unmeasured - the manual's ~50 kohm is inherited, not
// confirmed - so a disabled output must not be called safe and must not be
// used as a voltmeter until it is.
#define SMU_DISABLED_PULL_V 2.77
#define SMU_DISABLED_PULL_OHM_NOMINAL 50000.0   /* [PENDING: measure] */

// ---------------------------------------------------------------------------
// The calibration record.
//
// Field order and types mirror the reference firmware's struct exactly,
// because the EEPROM image was written by it.  But see smuCalFromAvrBlob():
// the EEPROM is NEVER read as a struct.
// ---------------------------------------------------------------------------
typedef struct {
  uint16_t cal_key;
  int16_t  v_src_offset;
  float    v_src_lsb;              /* NEGATIVE; the DAC runs inverted */
  int16_t  i_src_pullup_offset;
  float    i_src_pullup_lsb;
  int16_t  i_src_pulldown_offset;
  float    i_src_pulldown_lsb;
  int32_t  v_meas_offset;
  float    v_meas_lsb;
  float    i_meas_lsb;             /* NEGATIVE; positive current, negative code */
  float    i_meas_rout;            /* the voltage-to-current cross-coupling */
  int32_t  i_meas_offset;
  int32_t  tdie_vadc_code;
  int32_t  tdie_iadc_code;
} SmuCal;

#define SMU_CAL_KEY        0x1234u
#define SMU_CAL_ADDR       0x40
#define SMU_CAL_AVR_SIZE   48        /* packed, 1-byte alignment, on AVR */
#define SMU_CAL_FACTORY_ADDR (SMU_CAL_ADDR + SMU_CAL_AVR_SIZE)   /* 0x70 */

// ---------------------------------------------------------------------------
// Reference TYPICAL values.
//
// These are the reference firmware's fallback constants, NOT any particular
// board's calibration.  Both boards on this bench have blank EEPROMs
// (measured 2026-11-21, all 256 bytes 0xFF), so these are what the firmware
// will use until a calibration exists - and anything reduced with them is
// UNCALIBRATED and must say so.
// ---------------------------------------------------------------------------
static inline void smuCalDefaults(SmuCal *c) {
  c->cal_key               = 0;           /* 0, not SMU_CAL_KEY: these are
                                             defaults, not a calibration */
  c->v_src_offset          = 29801;
  c->v_src_lsb             = -0.0006852983f;
  c->i_src_pullup_offset   = 324;
  c->i_src_pullup_lsb      = 6.273333e-07f;
  c->i_src_pulldown_offset = -262;
  c->i_src_pulldown_lsb    = 6.226666e-07f;
  c->v_meas_offset         = -1525982;
  c->v_meas_lsb            = 2.158354e-06f;
  c->i_meas_lsb            = -6.538718e-09f;
  c->i_meas_rout           = 0.008131025f;
  c->i_meas_offset         = -2420;
  c->tdie_vadc_code        = 2272596;
  c->tdie_iadc_code        = 2272596;
}

static inline bool smuCalIsCalibrated(const SmuCal *c) {
  return c->cal_key == SMU_CAL_KEY;
}

// ---------------------------------------------------------------------------
// EEPROM unpack - BYTE-WISE, AGAINST THE AVR LAYOUT.
//
// The EEPROM image was written by ATmega328 code where this record packs to 48
// bytes at 1-byte alignment.  The same declaration on a Cortex-M4 pads to 52
// and shifts seven of the fourteen fields.  Reading it as a struct returns
// plausible garbage - floats assembled from the wrong four bytes are still
// floats, and a wrong LSB produces a curve that is merely the wrong shape
// rather than an obvious error.
//
// So the offsets are spelled out and the bytes are assembled explicitly.
// blob must hold at least SMU_CAL_AVR_SIZE bytes, little-endian as written.
// ---------------------------------------------------------------------------
static inline uint16_t smu_rd_u16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static inline int16_t smu_rd_i16(const uint8_t *p) {
  return (int16_t)smu_rd_u16(p);
}
static inline int32_t smu_rd_i32(const uint8_t *p) {
  return (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                   ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24));
}
static inline float smu_rd_f32(const uint8_t *p) {
  // Via a union-free memcpy-equivalent so no strict-aliasing assumption is
  // made about the target's float representation beyond IEEE-754 little
  // endian, which is what the writer produced and what both chips use.
  uint32_t u = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
               ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
  float f;
  const uint8_t *src = (const uint8_t *)&u;
  uint8_t *dst = (uint8_t *)&f;
  dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = src[3];
  return f;
}

static inline void smuCalFromAvrBlob(const uint8_t *b, SmuCal *c) {
  c->cal_key               = smu_rd_u16(b + 0);
  c->v_src_offset          = smu_rd_i16(b + 2);
  c->v_src_lsb             = smu_rd_f32(b + 4);
  c->i_src_pullup_offset   = smu_rd_i16(b + 8);
  c->i_src_pullup_lsb      = smu_rd_f32(b + 10);
  c->i_src_pulldown_offset = smu_rd_i16(b + 14);
  c->i_src_pulldown_lsb    = smu_rd_f32(b + 16);
  c->v_meas_offset         = smu_rd_i32(b + 20);
  c->v_meas_lsb            = smu_rd_f32(b + 24);
  c->i_meas_lsb            = smu_rd_f32(b + 28);
  c->i_meas_rout           = smu_rd_f32(b + 32);
  c->i_meas_offset         = smu_rd_i32(b + 36);
  c->tdie_vadc_code        = smu_rd_i32(b + 40);
  c->tdie_iadc_code        = smu_rd_i32(b + 44);
}

// ---------------------------------------------------------------------------
// Measurement transforms.
// ---------------------------------------------------------------------------

static inline float smuVoltsFromCode(const SmuCal *c, int32_t vcode) {
  return ((float)vcode - (float)c->v_meas_offset) * c->v_meas_lsb;
}

// THE VOLTAGE CODE IS NOT OPTIONAL.
//
// Current is cross-coupled to voltage by design: the feedback and sense
// dividers push current through the 10 ohm shunt even at zero load, and
// i_meas_rout compensates for it as a function of the measured voltage.  So a
// current reading requires the voltage code from THE SAME settled conversion
// window.
//
// Making vcode a required argument means the wrong call does not compile.  Do
// not add a convenience wrapper that defaults it.
static inline float smuAmpsFromCode(const SmuCal *c, int32_t icode, int32_t vcode) {
  return ((float)icode + ((float)vcode * c->i_meas_rout)
          - (float)c->i_meas_offset) * c->i_meas_lsb;
}

// ---------------------------------------------------------------------------
// Source transforms.  These return the code; range checking is the caller's
// job and the gates do it in SI before ever reaching here.
// ---------------------------------------------------------------------------

static inline int32_t smuCodeFromVolts(const SmuCal *c, float v) {
  // round(), not trunc().  The reference firmware truncates, which biases
  // every setpoint by up to a half LSB toward zero code - 343 uV at the
  // output.  Nothing depends on bit-compatibility with it here, so this
  // rounds.  If a future comparison against the reference needs the identical
  // transform, add a separate function rather than changing this one.
  return (int32_t)c->v_src_offset - (int32_t)lrintf(v / c->v_src_lsb);
}

static inline float smuVoltsFromSrcCode(const SmuCal *c, int32_t code) {
  return -((float)code - (float)c->v_src_offset) * c->v_src_lsb;
}

static inline int32_t smuCodeFromAmpsHi(const SmuCal *c, float a) {
  return (int32_t)lrintf(a / c->i_src_pullup_lsb) - (int32_t)c->i_src_pullup_offset;
}

static inline int32_t smuCodeFromAmpsLo(const SmuCal *c, float a) {
  return (int32_t)lrintf(a / c->i_src_pulldown_lsb) - (int32_t)c->i_src_pulldown_offset;
}

static inline bool smuCodeInRange(int32_t code) {
  return code >= 0 && code <= 65535;
}

// ---------------------------------------------------------------------------
// Derived figures.  Positive magnitudes, SI.
// ---------------------------------------------------------------------------
static inline float smuSourceStepV(const SmuCal *c) { return fabsf(c->v_src_lsb); }
static inline float smuMeasVResV(const SmuCal *c)   { return fabsf(c->v_meas_lsb); }
static inline float smuMeasIResA(const SmuCal *c)   { return fabsf(c->i_meas_lsb); }

// The two-channel MSB/LSB composite.  With R_L = ratio * R_M the weights are
// ratio/(ratio+1) and 1/(ratio+1), so one MSB step is exactly (ratio+1) fine
// codes and the fine step is the source step over (ratio+1).
static inline float smuVernierStepV(const SmuCal *c, uint32_t ratio) {
  return smuSourceStepV(c) / (float)(ratio + 1u);
}

// ---------------------------------------------------------------------------
// Self-check: four relations the hardware topology forces.
//
// A record that fails one has been scrambled, and the point is to name which
// rather than to let a wrong LSB become a curve that is merely the wrong
// shape.  Returns a bitmask of FAILURES, so 0 means all passed.
// ---------------------------------------------------------------------------
#define SMU_CHK_V_SRC_LSB   0x01u
#define SMU_CHK_I_MEAS_LSB  0x02u
#define SMU_CHK_V_ZERO      0x04u
#define SMU_CHK_I_LIMIT_FS  0x08u

static inline bool smu_near(double got, double want, double tol) {
  if (want == 0.0) return false;
  double e = (got - want) / want;
  if (e < 0) e = -e;
  return e <= tol;
}

static inline uint32_t smuCalSelfCheck(const SmuCal *c) {
  uint32_t bad = 0;

  // 1. The source LSB is the DAC's own LSB times the output stage gain.
  if (!smu_near(c->v_src_lsb,
                -(SMU_DAC_FS_V / SMU_DAC_CODES) * SMU_STAGE_GAIN, 0.02))
    bad |= SMU_CHK_V_SRC_LSB;

  // 2. Both converters share one reference, so the current LSB follows from
  //    the voltage LSB through the sense divider and the shunt chain alone.
  if (!smu_near(fabs((double)c->i_meas_lsb),
                (double)fabsf(c->v_meas_lsb) / SMU_SENSE_DIV
                  / (SMU_SHUNT_OHM * SMU_ISENSE_GAIN), 0.02))
    bad |= SMU_CHK_I_MEAS_LSB;

  // 3. Code zero sits at the ADC reference, i.e. Vout = +3.3 V.
  if (!smu_near((double)c->v_meas_offset * (double)c->v_meas_lsb,
                -SMU_ADC_REF_V, 0.05))
    bad |= SMU_CHK_V_ZERO;

  // 4. Full-scale programmable compliance, from the compliance DAC's LSB.
  if (!smu_near((double)c->i_src_pullup_lsb * SMU_DAC_CODES, 0.0411, 0.10))
    bad |= SMU_CHK_I_LIMIT_FS;

  return bad;
}

// ---------------------------------------------------------------------------
// FLOATS CROSS THE INTER-PROCESSOR LINK AS THEIR RAW BIT PATTERN, IN HEX.
//
// Not as decimal text, and the reason is specific: Arduino's Print::print(f, n)
// is FIXED-POINT, with n digits after the point and no exponent.  These
// calibration constants are tiny - i_meas_lsb is -6.538718e-09 - so
// print(i_meas_lsb, 12) emits -0.000000006539, which is about FOUR significant
// digits.  On a multiplier that is a 76 ppm scale error, roughly 1.5 uA at
// 20 mA, or 230 LSB of a converter whose whole claim is 6.5 nA resolution.
//
// Decimal text would need an exponent form on both sides and a parser to go
// with it.  Eight hex digits of the IEEE-754 bit pattern is shorter than the
// decimal was, exactly lossless, and has no rounding behavior to reason about
// at all.
//
// Both chips are little-endian IEEE-754 single precision - the same assumption
// smuCalFromAvrBlob() above already makes about the EEPROM image, and it holds
// for the AVR that wrote it, this Cortex-M4 and the ESP32 that reads it.
//
// MEASURED VALUES still cross as decimal, deliberately, and that is not an
// inconsistency: a reading is printed to an ABSOLUTE precision below its own
// converter LSB (1e-7 V against a 2.16 uV LSB, 1e-10 A against a 6.5 nA LSB),
// and the raw integer codes travel beside it exactly.  A constant is a
// multiplier, so what matters there is RELATIVE precision, which is the thing
// fixed-point notation destroys for a small number.
// ---------------------------------------------------------------------------
static inline uint32_t smuF32Bits(float f) {
  uint32_t u = 0;
  const uint8_t *src = (const uint8_t *)&f;
  uint8_t *dst = (uint8_t *)&u;
  dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = src[3];
  return u;
}

static inline float smuF32FromBits(uint32_t u) {
  float f = 0.0f;
  const uint8_t *src = (const uint8_t *)&u;
  uint8_t *dst = (uint8_t *)&f;
  dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2]; dst[3] = src[3];
  return f;
}

// Eight hex digits, upper case, always padded.  out must hold 9 bytes.
static inline void smuF32ToHex(float f, char *out) {
  static const char kHex[] = "0123456789ABCDEF";
  const uint32_t u = smuF32Bits(f);
  for (int i = 0; i < 8; i++) {
    out[i] = kHex[(u >> (28 - 4 * i)) & 0xFu];
  }
  out[8] = '\0';
}

// Strict: exactly eight hex digits and nothing else, or false.  A short or
// dirty field is REFUSED rather than parsed as far as it goes, because a
// truncated bit pattern is a different float entirely and an entirely
// plausible one.
static inline bool smuF32FromHex(const char *s, float *out) {
  if (!s || !out) return false;
  uint32_t u = 0;
  int i = 0;
  for (; i < 8; i++) {
    const char ch = s[i];
    uint32_t d;
    if (ch >= '0' && ch <= '9')      d = (uint32_t)(ch - '0');
    else if (ch >= 'A' && ch <= 'F') d = (uint32_t)(ch - 'A' + 10);
    else if (ch >= 'a' && ch <= 'f') d = (uint32_t)(ch - 'a' + 10);
    else return false;
    u = (u << 4) | d;
  }
  if (s[i] != '\0') return false;
  *out = smuF32FromBits(u);
  return true;
}

#endif  // SMUCAL_H
