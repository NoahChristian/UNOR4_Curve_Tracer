// Full I2C address map, for comparison against the LTC4316 XOR prediction.
//
// READ ONLY apart from going safe first.  No DAC setpoint is written, nothing
// is enabled, and no data byte is ever written to an address this sketch does
// not already know - an unknown device could be configured by a stray write,
// so unknown addresses get an address probe and a plain read, never a write.
//
// WHY MULTIPLE PASSES.  The LTC2485 "generates a NAK signal indicating the
// conversion cycle is in progress" whenever it is addressed mid-conversion,
// and a conversion is 157-163 ms.  So a single-pass scan DROPS converters at
// random - which is exactly what happened to the first scan in this project,
// where the per-slot probe found four converters and the bus scan that ran
// moments later found none of them.
//
// Counting ACKs over many passes separates three cases that a single pass
// cannot:
//
//   always      a device that is always ready: DAC, EEPROM
//   sometimes   a converter, NACKing while it converts
//   never       nothing there
//
// The pass window deliberately spans several conversion periods.

#include <smuio.h>

#define SCAN_LO     0x08
#define SCAN_HI     0x78     /* exclusive; 0x78-0x7F are reserved but the
                                LTC2485 global at 0x77 is inside this range  */
#define PASSES      24
#define PASS_GAP_MS 30UL     /* 24 x 30 = 720 ms, about 4.5 conversions */

static uint8_t gCount[SCAN_HI - SCAN_LO];

static void scan(void) {
  for (uint16_t i = 0; i < sizeof(gCount); i++) gCount[i] = 0;

  for (uint8_t p = 0; p < PASSES; p++) {
    for (uint8_t a = SCAN_LO; a < SCAN_HI; a++) {
      if (smuPing(a)) gCount[a - SCAN_LO]++;
    }
    delay(PASS_GAP_MS);
  }
}

static void hex2(uint8_t v) {
  if (v < 0x10) Serial.print('0');
  Serial.print(v, HEX);
}

// A plain four-byte read, no config write in front of it.  On an LTC2485 this
// is the datasheet's "continuous read" and returns the last conversion; on an
// EEPROM it returns bytes from wherever its internal pointer sits; on a
// write-only DAC it returns whatever the bus floats to.  All three are
// informative and none of them change a device's configuration.
static void readFour(uint8_t a) {
  uint8_t n = Wire.requestFrom(a, (uint8_t)4, (uint8_t)true);
  Serial.print(F(" n=")); Serial.print(n);
  if (n) {
    Serial.print(F(" bytes="));
    for (uint8_t i = 0; i < n && Wire.available(); i++) {
      hex2(Wire.read());
      Serial.print(' ');
    }
  }
  while (Wire.available()) Wire.read();
}

static void report(void) {
  Serial.println();
  Serial.println(F("# CurveTracer I2C map - read only, outputs safe"));
  Serial.print(F("# scan 0x")); hex2(SCAN_LO);
  Serial.print(F("..0x")); hex2(SCAN_HI - 1);
  Serial.print(F(" passes=")); Serial.print(PASSES);
  Serial.print(F(" gap_ms=")); Serial.print(PASS_GAP_MS);
  Serial.print(F(" window_ms=")); Serial.println(PASSES * PASS_GAP_MS);
  Serial.println(F("# base addresses: LTC2655 LLL=0x10 glob=0x73 |"
                   " LTC2485 LH=0x14 LF=0x15 glob=0x77 | 24LC025=0x50"));

  smuSafeAll();
  delay(300);
  scan();

  Serial.println(F("# addr count/passes  then a plain 4-byte read"));
  uint8_t seen = 0;
  for (uint8_t a = SCAN_LO; a < SCAN_HI; a++) {
    uint8_t c = gCount[a - SCAN_LO];
    if (!c) continue;
    seen++;
    Serial.print(F("addr 0x")); hex2(a);
    Serial.print(F(" count=")); Serial.print(c);
    Serial.print('/'); Serial.print(PASSES);
    Serial.print(c == PASSES ? F(" always   ") : F(" sometimes"));
    readFour(a);
    Serial.println();
  }
  Serial.print(F("# responded=")); Serial.println(seen);

  // Report the never-responding addresses compactly, because an address that
  // is absent is evidence too - it rules out masks.
  Serial.print(F("# silent:"));
  uint8_t run = 0;
  for (uint8_t a = SCAN_LO; a < SCAN_HI; a++) {
    if (gCount[a - SCAN_LO] == 0) {
      if (run == 0) { Serial.print(F(" 0x")); hex2(a); }
      run++;
    } else {
      if (run > 1) { Serial.print(F("-0x")); hex2(a - 1); }
      run = 0;
    }
  }
  if (run > 1) { Serial.print(F("-0x")); hex2(SCAN_HI - 1); }
  Serial.println();

  Serial.println(F("# done"));
}

void setup(void) {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && (millis() - t0) < 3000) { }
  Wire.begin();
  Wire.setClock(100000);
  smuSafeAll();
  report();
}

void loop(void) {
  if (Serial.available()) {
    while (Serial.available()) Serial.read();
    report();
  }
}
