// CurveTracer - Phase 0 probe sketch.  RA4M1 (UNO R4 WiFi), standalone.
//
// READ-ONLY BY CONSTRUCTION.  This sketch never writes a DAC register, so it
// cannot enable an output or move a bias.  That is deliberate: it runs before
// anything is known about which boards are present or how they are calibrated,
// and the LT1970A output enable lives in DAC channel D.  Do not add a DAC write
// here - put it in the bring-up sketch that comes after this one.
//
// What it answers, in the order Phase 0 needs the answers:
//
//   1. Which EasySMU boards are on the bus, by address triplet and EEPROM.
//   2. What each board's EEPROM actually holds - dumped RAW, all 256 bytes.
//      See the note on struct layout below for why a raw dump and not a struct
//      read.  This decides whether any calibration work is needed at all.
//   3. Whether the group read works: one flush pass across every converter,
//      then one collect pass, with millis() either side of each transaction so
//      the real conversion time and the inter-converter skew are measured
//      rather than assumed.
//
// Output is plain text on USB serial at 115200.  tools/probe_parse.py turns it
// into JSON.

#include <Wire.h>

// ---------------------------------------------------------------------------
// Board address map.  The LTC4316 translator XORs every address with a mask set
// by the 3-way DIP switch, READ ONLY AT POWER-ON - a board whose switch moved
// while powered still answers at its old slot.  Slot numbering here is the
// LTSketchbook Board0..Board7 convention, not an array index.
// ---------------------------------------------------------------------------
struct SlotAddr { uint8_t dac, vadc, iadc, eeprom; };

static const SlotAddr kSlot[8] = {
  { 0x11, 0x14, 0x15, 0x51 },   // Board0
  { 0x19, 0x1C, 0x1D, 0x59 },   // Board1
  { 0x01, 0x04, 0x05, 0x41 },   // Board2
  { 0x09, 0x0C, 0x0D, 0x49 },   // Board3
  { 0x31, 0x34, 0x35, 0x71 },   // Board4
  { 0x39, 0x3C, 0x3D, 0x79 },   // Board5
  { 0x21, 0x24, 0x25, 0x61 },   // Board6
  { 0x29, 0x2C, 0x2D, 0x69 },   // Board7
};

// LTC2485 config byte: 1X speed, 60 Hz rejection.  What the reference firmware
// always uses; 2X (75 ms) exists but is never exercised by it, so it is
// untested in this hardware context.
#define ADC_CFG_1X_60HZ   0x04
#define ADC_CFG_TEMP      0x08

// Generous: the part NAKs while converting and one conversion is ~150 ms.
#define ADC_TIMEOUT_MS    400

// One conversion, and the spacing between read retries.  Datasheet tCONV_1
// maxima: 136.3 ms at 60 Hz, 149.9 ms simultaneous, 163.5 ms at 50 Hz - so 180
// covers every 1x mode including the temperature modes, which force 1x.  A
// retry must be spaced this far apart and never spun; see adcRead().
#define ADC_CONV_MS       180

#define EEPROM_BYTES      256
#define EEPROM_PAGE       16

// QuikEval convention.  User cal at 0x40; the factory region follows it at
// 0x40 + sizeof(the cal union).
//
// DO NOT compute that offset from a struct on this chip.  The EEPROM was
// written by Linduino (ATmega328) code where the cal struct packs to 48 bytes
// with 1-byte alignment.  The same declaration on this Cortex-M4 pads to 52 and
// shifts seven of the fourteen fields, so a struct read here would return
// plausible garbage - floats assembled from the wrong four bytes still look
// like floats.  Hence: dump raw, unpack explicitly, interpret off-board.
#define EEPROM_CAL_ADDR       0x40
#define EEPROM_CAL_KEY        0x1234
#define EEPROM_CAL_AVR_SIZE   48      /* measured from the AVR field list */

static bool slotPresent[8];
static bool eepromPresent[8];

// ---------------------------------------------------------------------------
// I2C primitives
// ---------------------------------------------------------------------------

// Does anything answer at this 7-bit address?
static bool i2cPing(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

// LTC2485 read.  Mirrors LT_I2C's i2c_read_block_data(): write the config byte,
// repeated start, read four bytes, in ONE transaction.  The part NAKs until
// end-of-conversion, so the retry loop IS the EOC poll - that is what makes a
// read block for up to one conversion time.
//
// Returns 0 on success, 1 on timeout, 2 on a short read, 3 on a frame whose
// end-of-conversion flag is still set, 4 on an all-ones frame.
// On success *code is the signed 24-bit result and *ovr flags an overrange
// sentinel, which the caller must treat as "no reading" rather than a number.
// g_adcTimeout lets one caller widen the window without changing it for
// everyone.  Temperature mode needs far longer than a normal conversion and a
// single global constant made that look like a dead converter.
static uint32_t g_adcTimeout = ADC_TIMEOUT_MS;

static int adcRead(uint8_t addr, uint8_t cfg, int32_t *code, bool *ovr,
                   uint32_t *t_start, uint32_t *t_end) {
  *t_start = millis();
  *ovr = false;
  // Failure must not leave the caller's previous reading in place looking like
  // a fresh one.  The first version of this returned early without touching
  // *code, so a timed-out read reported the LAST GOOD VALUE - which is the
  // frozen-plausible-reading failure this project exists to avoid.
  *code = 0;
  for (;;) {
    Wire.beginTransmission(addr);
    Wire.write(cfg);
    if (Wire.endTransmission(false) == 0) {          // repeated start, bus held
      uint8_t n = Wire.requestFrom(addr, (uint8_t)4, (uint8_t)true);
      if (n == 4) {
        uint8_t b0 = Wire.read(), b1 = Wire.read();
        uint8_t b2 = Wire.read(), b3 = Wire.read();
        *t_end = millis();

        // Overrange is signaled as a sentinel in the top byte, not as a code.
        if (b0 == 0xC0 || b0 == 0x3F) {
          *ovr  = true;
          *code = (b0 == 0xC0) ? 2147483647L : -2147483648L;
          return 0;
        }

        // THE ALL-ONES TRAP, and why this check is not redundant.
        //
        // Bit 31 of the frame is the LTC2485's end-of-conversion flag, clear
        // when a result is ready.  The NAK-poll above is supposed to guarantee
        // that, which is why the reference driver never tests it.  But a
        // converter whose analog supply is dead, or a bus held high by pull-ups
        // with nothing driving it, returns all-ones - and all-ones does NOT hit
        // either overrange sentinel above.  Work 0xFFFFFFFF through the
        // transform below: & 0x7FFFFFFF gives 0x7FFFFFFF, << 1 gives
        // 0xFFFFFFFE, which as int32 is -2, and -2 / 256 truncates to ZERO.
        //
        // So an unpowered converter reports code 0 - indistinguishable from a
        // legitimate zero reading, on the channel whose whole purpose is
        // measuring small currents.  A sibling project on this bench has the
        // same hazard recorded against a different bit layout, where it
        // surfaced instead as a believable 39.58 V.
        //
        // Checking EOC is free, is what the datasheet bit is for, and turns a
        // silent false zero into a named failure.  Do not remove it on the
        // grounds that the poll already covers it.
        // EOC set means "not ready", which is a reason to keep polling, not to
        // fail - the first version of this returned a hard error and made the
        // temperature read look broken when it was merely early.  All-ones is
        // also retried, because a core whose requestFrom() does not surface a
        // NAK may hand back 0xFF bytes transiently; it only becomes a verdict
        // if the window expires while still stuck there.
        // FIXED 2026-11-24.  THIS TESTED `b0 & 0x80` AS END-OF-CONVERSION AND
        // SO REJECTED EVERY POSITIVE READING AS A FAILURE.
        //
        // Datasheet Table 2: bit 31 is SIG, the SIGN of the input, and bit 30
        // is MSB.  There is no end-of-conversion bit in the frame at all -
        // completion is signaled by the ADDRESS NACK, so four bytes received
        // already means the data is fresh.
        //
        // What it cost: three sessions concluding that the LTC2485's internal
        // temperature sensor was unavailable, and a line in
        // shared/smuio.h telling the next reader not to set the IM bit.  The
        // temperature signal is a PTAT at +420 mV, so SIG is set on every
        // temperature frame and this branch polled it to death - "no result in
        // 400 ms and none in 2500 ms", on a converter doing exactly its job.
        //
        // It was invisible because every reading taken here until then was
        // NEGATIVE: the voltage converters measure against the 3.3 V
        // reference, so any output below +3.3 V is a negative differential.
        //
        // The same bug was found and fixed in shared/smuio.h's smuAdcDecode()
        // months earlier, and was never back-fixed here.  A fix applied to one
        // copy of a transform is not applied to the other, which is the lesson
        // this bench keeps re-learning.  See
        // docs/die-temperature-2026-11-23.md section 3.6.
        //
        // The all-ones trap still needs guarding - but on the BYTES, not on
        // bit 31.  Positive overrange is SIG=MSB=1 with the 24 result bits
        // low, so 0xFFFFFFFF is neither overrange nor a reading, and it
        // decodes to exactly ZERO through the transform below.
        if (b0 == 0xFF && b1 == 0xFF && b2 == 0xFF && b3 == 0xFF) {
          *code = 0;
          return 4;
        }

        uint32_t raw = ((uint32_t)b0 << 24) | ((uint32_t)b1 << 16) |
                       ((uint32_t)b2 << 8)  | (uint32_t)b3;
        // Clear the sign bit, shift left one to restore two's complement,
        // then drop the low eight bits down to the 24-bit code.  Done in
        // unsigned so the shift cannot overflow a signed type.
        //
        // ROUNDED DOWN, NOT TOWARD ZERO.  Dropping the low bits of a two's
        // complement value rounds toward minus infinity, and that is the
        // converter's own 24-bit code.  This used `s /= 256`, which rounds
        // toward zero and so read one code high for nearly every negative
        // reading.  Same expression as smuAdcDecode() in shared/smuio.h, so
        // this sketch and the firmware report the same code.
        uint32_t u = (raw & 0x7FFFFFFFu) << 1;
        int32_t  s = (int32_t)u;
        s = (s >= 0) ? (s / 256) : -((-(s + 1)) / 256) - 1;
        *code = s;
        return 0;
      }
      while (Wire.available()) Wire.read();
      if (millis() - *t_start > g_adcTimeout) { *t_end = millis(); return 2; }
    }
    if (millis() - *t_start > g_adcTimeout) { *t_end = millis(); return 1; }

    // SPACE RETRIES A FULL CONVERSION APART, NEVER delay(1).
    //
    // A failed attempt ends in a STOP, and per the datasheet "a new conversion
    // is initiated by a STOP condition following a valid write operation or at
    // the conclusion of a data read operation".  So a tight retry loop
    // restarts the conversion faster than it can finish and livelocks for
    // ever - reads that time out at 400 ms and again at 3000 ms on a
    // perfectly healthy converter.  shared/smuio.h's smuAdcReadNow() carries
    // the same warning in the same words; this copy was written before it and
    // never updated.  Was delay(1) until 2026-11-24.
    delay(ADC_CONV_MS);
  }
}

static bool eepromReadBlock(uint8_t addr, uint8_t off, uint8_t *buf, uint8_t n) {
  Wire.beginTransmission(addr);
  Wire.write(off);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(addr, n, (uint8_t)true) != n) {
    while (Wire.available()) Wire.read();
    return false;
  }
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

// ---------------------------------------------------------------------------
// Reporting
// ---------------------------------------------------------------------------

static void hex2(uint8_t v) {
  if (v < 0x10) Serial.print('0');
  Serial.print(v, HEX);
}

static void discover(void) {
  Serial.println(F("# discovery"));
  for (uint8_t s = 0; s < 8; s++) {
    bool d = i2cPing(kSlot[s].dac);
    bool v = i2cPing(kSlot[s].vadc);
    bool i = i2cPing(kSlot[s].iadc);
    bool e = i2cPing(kSlot[s].eeprom);

    // A converter mid-conversion NAKs, so one absent ping is not proof of an
    // absent part.  The EEPROM always answers, which makes it the reliable
    // presence test - the reference firmware uses it the same way.
    slotPresent[s]   = e || d;
    eepromPresent[s] = e;

    if (!(d || v || i || e)) continue;
    Serial.print(F("slot ")); Serial.print(s);
    Serial.print(F(" dac=")); Serial.print(d ? 1 : 0);
    Serial.print(F(" vadc=")); Serial.print(v ? 1 : 0);
    Serial.print(F(" iadc=")); Serial.print(i ? 1 : 0);
    Serial.print(F(" eeprom=")); Serial.print(e ? 1 : 0);
    Serial.print(F("  addr=0x")); hex2(kSlot[s].dac);
    Serial.print(F("/0x")); hex2(kSlot[s].vadc);
    Serial.print(F("/0x")); hex2(kSlot[s].iadc);
    Serial.print(F("/0x")); hex2(kSlot[s].eeprom);
    Serial.println();
  }

  // Up to 0x7F, not 0x77: the LTC2655 and LTC2485 global-sync addresses for
  // slots 1, 3, 5 and 7 land at 0x7A/0x7E and would fall outside a scan that
  // stops at the usual 0x77 - which is how the first run reported slot 0's
  // global 0x72 and silently omitted slot 1's.
  Serial.println(F("# bus scan"));
  for (uint8_t a = 0x08; a < 0x80; a++) {
    if (!i2cPing(a)) continue;
    Serial.print(F("found 0x")); hex2(a); Serial.println();
  }
}

static void dumpEeprom(void) {
  Serial.println(F("# eeprom"));
  uint8_t buf[EEPROM_PAGE];
  for (uint8_t s = 0; s < 8; s++) {
    if (!eepromPresent[s]) continue;
    bool ok = true;
    for (uint16_t off = 0; off < EEPROM_BYTES; off += EEPROM_PAGE) {
      if (!eepromReadBlock(kSlot[s].eeprom, (uint8_t)off, buf, EEPROM_PAGE)) {
        Serial.print(F("eeprom ")); Serial.print(s);
        Serial.print(F(" FAIL at 0x")); hex2((uint8_t)off); Serial.println();
        ok = false;
        break;
      }
      Serial.print(F("eeprom ")); Serial.print(s);
      Serial.print(F(" 0x")); hex2((uint8_t)off); Serial.print(' ');
      for (uint8_t i = 0; i < EEPROM_PAGE; i++) { hex2(buf[i]); Serial.print(' '); }
      Serial.println();
    }
    if (!ok) continue;

    // Say out loud whether each cal region carries the key.  Little-endian
    // int16 at the region base, as the AVR writer stored it.
    for (uint8_t r = 0; r < 2; r++) {
      uint8_t base = EEPROM_CAL_ADDR + r * EEPROM_CAL_AVR_SIZE;
      uint8_t k[2];
      if (!eepromReadBlock(kSlot[s].eeprom, base, k, 2)) continue;
      uint16_t key = (uint16_t)k[0] | ((uint16_t)k[1] << 8);
      Serial.print(F("calkey ")); Serial.print(s);
      Serial.print(r == 0 ? F(" user  0x") : F(" factory 0x"));
      hex2(k[1]); hex2(k[0]);
      Serial.print(F(" at 0x")); hex2(base);
      Serial.println(key == EEPROM_CAL_KEY ? F("  PRESENT") : F("  absent"));
    }
  }
}

// One flush pass across every present converter, then one collect pass.  The
// flush results are discarded: the LTC2485 returns the conversion that just
// finished and starts a new one with the config byte just sent, so only the
// second read's window is known to lie entirely after the flush.
//
// Nothing here moves a setpoint, so both passes are valid readings of the same
// static state.  The point of running it is to measure the group's timing and
// the inter-converter skew, which is what decides whether the sequencer can use
// a group read at all.
static void groupRead(void) {
  Serial.println(F("# group read"));
  uint32_t t0, t1;
  int32_t code;
  bool ovr;

  uint32_t gstart = millis();
  for (uint8_t s = 0; s < 8; s++) {
    if (!slotPresent[s]) continue;
    int rc;
    rc = adcRead(kSlot[s].vadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
    Serial.print(F("flush ")); Serial.print(s); Serial.print(F(" v rc=")); Serial.print(rc);
    Serial.print(F(" t=")); Serial.print(t0 - gstart);
    Serial.print(F("..")); Serial.println(t1 - gstart);
    rc = adcRead(kSlot[s].iadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
    Serial.print(F("flush ")); Serial.print(s); Serial.print(F(" i rc=")); Serial.print(rc);
    Serial.print(F(" t=")); Serial.print(t0 - gstart);
    Serial.print(F("..")); Serial.println(t1 - gstart);
  }
  uint32_t fdone = millis();

  for (uint8_t s = 0; s < 8; s++) {
    if (!slotPresent[s]) continue;
    int rc;
    rc = adcRead(kSlot[s].vadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
    Serial.print(F("read ")); Serial.print(s); Serial.print(F(" v rc=")); Serial.print(rc);
    Serial.print(F(" ovr=")); Serial.print(ovr ? 1 : 0);
    Serial.print(F(" code=")); Serial.print(code);
    Serial.print(F(" t=")); Serial.print(t0 - gstart);
    Serial.print(F("..")); Serial.println(t1 - gstart);
    rc = adcRead(kSlot[s].iadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
    Serial.print(F("read ")); Serial.print(s); Serial.print(F(" i rc=")); Serial.print(rc);
    Serial.print(F(" ovr=")); Serial.print(ovr ? 1 : 0);
    Serial.print(F(" code=")); Serial.print(code);
    Serial.print(F(" t=")); Serial.print(t0 - gstart);
    Serial.print(F("..")); Serial.println(t1 - gstart);
  }

  Serial.print(F("group flush_ms=")); Serial.print(fdone - gstart);
  Serial.print(F(" total_ms=")); Serial.println(millis() - gstart);
}

// Repeated collect passes at an unchanged setpoint.  Every one of these is an
// independent valid sample, because the stale-by-one rule only bites when the
// input moved.  This is the mechanism the sequencer uses for averaging, for
// per-point standard deviation and for the whole noise record, so it is worth
// proving here: if the spread is implausibly small, something is holding a
// value rather than reconverting.
static void staticRepeat(uint8_t reps) {
  Serial.println(F("# static repeat"));
  uint32_t t0, t1;
  int32_t code;
  bool ovr;
  for (uint8_t s = 0; s < 8; s++) {
    if (!slotPresent[s]) continue;
    for (uint8_t r = 0; r < reps; r++) {
      int rc = adcRead(kSlot[s].vadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
      Serial.print(F("rep ")); Serial.print(s); Serial.print(F(" v "));
      Serial.print(r); Serial.print(F(" rc=")); Serial.print(rc);
      Serial.print(F(" code=")); Serial.print(code);
      Serial.print(F(" dt=")); Serial.println(t1 - t0);
    }
    for (uint8_t r = 0; r < reps; r++) {
      int rc = adcRead(kSlot[s].iadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
      Serial.print(F("rep ")); Serial.print(s); Serial.print(F(" i "));
      Serial.print(r); Serial.print(F(" rc=")); Serial.print(rc);
      Serial.print(F(" code=")); Serial.print(code);
      Serial.print(F(" dt=")); Serial.println(t1 - t0);
    }
  }
}

// Die temperature, via the LTC2485's internal temperature mode.  The mode
// switch needs a restoring read afterwards or the next normal reading comes
// back in temperature mode - the reference firmware does exactly this dance and
// leaving it to a caller is how it gets forgotten.
static void dieTemp(void) {
  Serial.println(F("# die temp"));
  uint32_t t0, t1;
  int32_t code;
  bool ovr;
  for (uint8_t s = 0; s < 8; s++) {
    if (!slotPresent[s]) continue;
    // The config byte configures the NEXT conversion; the data returned is from
    // the conversion that ran under the PREVIOUS config.  So the temperature
    // arrives on the read that restores normal mode, not on the one that asks
    // for temperature.  Getting this backwards reads a normal sample and calls
    // it a temperature - which is the shape of every failure in this project.
    // THE 2026-11-21 FINDING HERE WAS THIS FILE'S OWN BUG, fixed 2026-11-24.
    // It read: "setting the IM bit makes the converter stop producing
    // conversions".  It does not.  adcRead() tested bit 31 as
    // end-of-conversion, bit 31 is SIG - the sign of the input - and the PTAT
    // signal this mode selects is +420 mV, so every temperature frame was
    // judged not-ready and polled until the window expired.  The reasoning
    // built on that finding is in docs/die-temperature-2026-11-23.md 3.6.
    //
    // So the ARMING read is checked, and a failure is reported as unavailable.
    // Without this check the restoring read below returns a perfectly ordinary
    // voltage sample and it gets printed under the name "tdie" - a plausible
    // number standing in for a measurement that did not happen, which is the
    // exact failure this project is organized against.
    delay(1);
    int rca_i; int rca_v; (void)rca_i; (void)rca_v;
    rca_i = adcRead(kSlot[s].iadc, ADC_CFG_TEMP | ADC_CFG_1X_60HZ,
                        &code, &ovr, &t0, &t1);
    rca_v = adcRead(kSlot[s].vadc, ADC_CFG_TEMP | ADC_CFG_1X_60HZ,
                        &code, &ovr, &t0, &t1);

    int rci = adcRead(kSlot[s].iadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
    int32_t codei = code;
    int rcv = adcRead(kSlot[s].vadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);

    // VALIDATE THE VALUE, NOT THE STATUS.  A mode that silently fails to
    // engage returns rc=0 and a perfectly ordinary voltage sample, and no
    // status flag can see that; the magnitude can.  This check was right even
    // while the conclusion drawn from it was wrong - which is the argument for
    // writing it this way.
    //
    // The code is proportional to absolute temperature, and the reference
    // firmware's stored 25 C code is 2272596.  So 0..80 C is roughly
    // 2.08e6..2.69e6, and anything outside 1.8e6..3.0e6 is not a temperature.
    // A normal output reading sits near -244800, which fails this by four
    // orders of magnitude and the sign.
    bool plausible = (code > 1800000L && code < 3000000L) &&
                     (codei > 1800000L && codei < 3000000L);

    Serial.print(F("tdie ")); Serial.print(s);
    if (!plausible) {
      Serial.print(F(" UNAVAILABLE vrc=")); Serial.print(rcv);
      Serial.print(F(" vcode=")); Serial.print(code);
      Serial.print(F(" irc=")); Serial.print(rci);
      Serial.print(F(" icode=")); Serial.print(codei);
      Serial.println(F("  [PENDING: temperature mode does not engage]"));
    } else {
      Serial.print(F(" vrc=")); Serial.print(rcv);
      Serial.print(F(" vcode=")); Serial.print(code);
      Serial.print(F(" irc=")); Serial.print(rci);
      Serial.print(F(" icode=")); Serial.println(codei);
    }
    // Both converters are back in normal mode, but the conversion now in
    // flight was started under the temperature config - so the next read of
    // either is still a temperature sample.  Flush both, discarded.
    adcRead(kSlot[s].iadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
    adcRead(kSlot[s].vadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
  }
}

// Which config byte actually selects temperature mode?  ANSWERED 2026-11-24,
// and not by this probe: the datasheet says "the first 4 bits are reserved and
// should be low.  The 5th bit (IM)... the 6th and 7th bits (FA, FB)... The 8th
// bit (SPD)", which is exactly IM 0x08, FA 0x04, FB 0x02, SPD 0x01.  The byte
// was never in doubt; adcRead() was.
//
// This is kept anyway, because it is still the right shape of experiment and
// it is now the thing that CONFIRMS the fix: with the SIG-as-EOC bug gone,
// 0x08 and 0x0C should return codes near 2.27e6 and the invalid bytes with a
// reserved bit set - 0x80, 0x88, 0x8C - should return ordinary readings in
// simultaneous mode, which 0x80's measured ~147 ms already matched.
//
// A temperature conversion is unmistakable: the reference firmware's stored
// 25 C code is ~2272596 against a normal reading near -244800.  Two reads per
// candidate, because the config byte configures the NEXT conversion.
static void configProbe(void) {
  Serial.println(F("# config probe"));
  static const uint8_t kTry[] = { 0x04, 0x0C, 0x8C, 0x88, 0x08, 0x80 };
  uint32_t t0, t1;
  int32_t code;
  bool ovr;

  for (uint8_t s = 0; s < 8; s++) {
    if (!slotPresent[s]) continue;
    // 2.5 s, not 400 ms.  Every IM candidate timed out at 400, which proves
    // only that the window was too small - not that the mode does not work.
    g_adcTimeout = 2500;
    for (uint8_t k = 0; k < sizeof(kTry); k++) {
      // Arm the candidate, discard what comes back.
      adcRead(kSlot[s].vadc, kTry[k], &code, &ovr, &t0, &t1);
      // Read the conversion that ran under it, re-arming the same candidate.
      int rc = adcRead(kSlot[s].vadc, kTry[k], &code, &ovr, &t0, &t1);
      Serial.print(F("cfgtry ")); Serial.print(s);
      Serial.print(F(" cfg=0x")); hex2(kTry[k]);
      Serial.print(F(" rc=")); Serial.print(rc);
      Serial.print(F(" code=")); Serial.print(code);
      Serial.print(F(" dt=")); Serial.println(t1 - t0);
    }
    // Leave the converter in normal mode, and flush the in-flight conversion
    // that was started under whatever the last candidate was.
    adcRead(kSlot[s].vadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
    adcRead(kSlot[s].vadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
    g_adcTimeout = ADC_TIMEOUT_MS;
  }
}

void setup(void) {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && (millis() - t0) < 3000) { /* wait briefly for the host */ }

  Wire.begin();
  Wire.setClock(100000);        // conservative for a stacked bus

  runReport();
}

// The whole report.  Re-runnable, because a report that only ever happens in
// setup() has to be caught in the window between the upload's reset and the
// host attaching - and losing that race means re-flashing to look again, which
// is the opposite of what a bench tool should cost.  Send any byte to repeat.
static void runReport(void) {
  Serial.println();
  Serial.println(F("# CurveTracer probe - READ ONLY, no DAC writes"));
  Serial.print(F("# adc_cfg=0x")); hex2(ADC_CFG_1X_60HZ);
  Serial.print(F(" timeout_ms=")); Serial.println(ADC_TIMEOUT_MS);
  Serial.print(F("# uptime_ms=")); Serial.println(millis());

  discover();
  dumpEeprom();
  groupRead();
  staticRepeat(8);
  configProbe();
  dieTemp();

  Serial.println(F("# done"));
}

void loop(void) {
  // Idle.  This sketch has no business holding the bus between reports.
  if (Serial.available()) {
    while (Serial.available()) Serial.read();
    runReport();
  }
}
