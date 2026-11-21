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
static int adcRead(uint8_t addr, uint8_t cfg, int32_t *code, bool *ovr,
                   uint32_t *t_start, uint32_t *t_end) {
  *t_start = millis();
  *ovr = false;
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
        if (b0 & 0x80) {
          *code = 0;
          return (b0 == 0xFF && b1 == 0xFF && b2 == 0xFF && b3 == 0xFF) ? 4 : 3;
        }

        uint32_t raw = ((uint32_t)b0 << 24) | ((uint32_t)b1 << 16) |
                       ((uint32_t)b2 << 8)  | (uint32_t)b3;
        // Reference semantics: clear the sign bit, shift left one to restore
        // two's complement, then /256 back down to 24 bits.  Done in unsigned
        // so the shift cannot overflow a signed type; the /256 is a
        // sign-preserving arithmetic shift once reinterpreted.
        uint32_t u = (raw & 0x7FFFFFFFu) << 1;
        int32_t  s = (int32_t)u;
        s /= 256;
        *code = s;
        return 0;
      }
      while (Wire.available()) Wire.read();
      if (millis() - *t_start > ADC_TIMEOUT_MS) { *t_end = millis(); return 2; }
    }
    if (millis() - *t_start > ADC_TIMEOUT_MS) { *t_end = millis(); return 1; }
    delay(1);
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

  Serial.println(F("# bus scan"));
  for (uint8_t a = 0x08; a < 0x78; a++) {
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
    adcRead(kSlot[s].vadc, ADC_CFG_TEMP | ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
    int rc = adcRead(kSlot[s].vadc, ADC_CFG_TEMP | ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
    Serial.print(F("tdie ")); Serial.print(s); Serial.print(F(" v rc=")); Serial.print(rc);
    Serial.print(F(" code=")); Serial.println(code);
    // Restoring flush back to normal mode.  Discarded.
    adcRead(kSlot[s].vadc, ADC_CFG_1X_60HZ, &code, &ovr, &t0, &t1);
  }
}

void setup(void) {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && (millis() - t0) < 3000) { /* wait briefly for the host */ }

  Wire.begin();
  Wire.setClock(100000);        // conservative for a stacked bus

  Serial.println();
  Serial.println(F("# CurveTracer probe - READ ONLY, no DAC writes"));
  Serial.print(F("# adc_cfg=0x")); hex2(ADC_CFG_1X_60HZ);
  Serial.print(F(" timeout_ms=")); Serial.println(ADC_TIMEOUT_MS);

  discover();
  dumpEeprom();
  groupRead();
  staticRepeat(8);
  dieTemp();

  Serial.println(F("# done"));
}

void loop(void) {
  // Nothing.  One pass, then idle - this sketch has no business holding the bus.
}
