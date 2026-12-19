// Why does enabling an output stop the CURRENT converter converting?
//
// Measured so far (2026-11-21, both boards): the current converter reads
// normally until an LT1970A output is enabled, and from that moment never
// completes a conversion - the repeated-start read gets no ACK at all and the
// split read returns a frame with end-of-conversion still set.  The voltage
// converter on the same board is unaffected throughout.  Disabling the output
// restores it.
//
// This sketch varies ONE THING AT A TIME across the candidates, because the
// bring-up sketch changes several at once and cannot separate them:
//
//   A. The DAC command byte.  A sibling project on this bench drives these
//      boards reliably using 0x20, where this project has been using 0x30.
//      0x30 is "write register n and update ALL", which pushes every channel's
//      input register out - so writing the voltage channel may be re-asserting
//      a stale limit or enable register as a side effect.
//   B. Whether the channels are initialized the way that project initializes
//      them, including its quirk of never writing channel 1 at all.
//   C. The compliance value, including code 0 which that project runs with.
//   D. Which read form is used.
//
// Nothing here sweeps or biases anything for long: each cell sets up, reads,
// and goes safe.  Output voltage is held at 0 V throughout, so the DUT sees
// nothing but its own base pull.

#include <smuio.h>
#include <smucal.h>


static SmuCal gCal;

static uint8_t dacWriteCmd(uint8_t dacAddr, uint8_t cmd, uint8_t chan, uint16_t code) {
  Wire.beginTransmission(dacAddr);
  Wire.write((uint8_t)(cmd | (chan & 0x0F)));
  Wire.write((uint8_t)(code >> 8));
  Wire.write((uint8_t)(code & 0xFF));
  return Wire.endTransmission();
}

// Everything off, both command bytes, so no cell inherits another's state.
static void hardSafe(void) {
  for (uint8_t s = 0; s < 2; s++) {
    for (uint8_t k = 0; k < 2; k++) {
      uint8_t cmd = k ? SMU_DAC_CMD_WRITE_UPDATE : SMU_DAC_CMD_UPDATE_ALL;
      dacWriteCmd(kSmuSlot[s].dac, cmd, SMU_DAC_ENABLE,  0x0000);
      dacWriteCmd(kSmuSlot[s].dac, cmd, SMU_DAC_ILIM_HI, 0x0000);
      dacWriteCmd(kSmuSlot[s].dac, cmd, SMU_DAC_ILIM_LO, 0x0000);
    }
  }
  delay(300);
}

// The sibling project's init, reproduced exactly, including that it writes
// channel 0xF, then 0, then 2, then 3 twice - and NEVER channel 1, so the
// source current limit is left at whatever the 0xF write set.
static void siblingInit(uint8_t slot, uint8_t cmd) {
  uint8_t d = kSmuSlot[slot].dac;
  dacWriteCmd(d, cmd, 0xF, 0x0000);
  dacWriteCmd(d, cmd, 0,   0x7458);   /* its board-1 zero-volt code */
  dacWriteCmd(d, cmd, 2,   0x0000);
  dacWriteCmd(d, cmd, 3,   0x0000);
  dacWriteCmd(d, cmd, 3,   0xFFFF);   /* enable */
}

// The SPLIT read form: write the configuration and end with a STOP, which
// starts a conversion; wait one conversion; then read the frame.  It was
// smuAdcReadSplit() in shared/smuio.h until 61d1ec5 rewrote the reads, and
// is rebuilt here from the primitives that replaced it, so this sketch keeps
// testing the read form it was written to compare.  smuAdcSetConfig()
// retries while the part NAKs as busy, which is what the old one did too.
static void readSplit(uint8_t addr, uint8_t cfg, SmuReading *out) {
  if (!smuAdcSetConfig(addr, cfg)) {
    memset(out, 0, sizeof(*out));
    out->rc = SMU_RC_TIMEOUT;
    return;
  }
  delay(SMU_ADC_CONV_MS);
  smuAdcReadNow(addr, out);
}

static void readBoth(uint8_t slot, const char *label) {
  SmuReading rv, ri, sv, si;
  smuAdcRead(kSmuSlot[slot].vadc, SMU_ADC_CFG, 400UL, &rv);
  smuAdcRead(kSmuSlot[slot].iadc, SMU_ADC_CFG, 400UL, &ri);
  readSplit(kSmuSlot[slot].vadc, SMU_ADC_CFG_BOTH_REJ, &sv);
  readSplit(kSmuSlot[slot].iadc, SMU_ADC_CFG_BOTH_REJ, &si);

  Serial.print(F("cell ")); Serial.print(label);
  Serial.print(F(" slot")); Serial.print(slot);
  Serial.print(F(" | rstart i_rc=")); Serial.print(ri.rc);
  Serial.print(F(" i_code=")); Serial.print(ri.code);
  Serial.print(F(" | split i_rc=")); Serial.print(si.rc);
  Serial.print(F(" i_code=")); Serial.print(si.code);
  Serial.print(F(" | v_rc=")); Serial.print(rv.rc);
  Serial.print(F(" v=")); Serial.print(smuVoltsFromCode(&gCal, rv.code), 4);
  Serial.println();
}

// One cell: set compliance, optionally enable, hold 0 V, read, go safe.
static void cell(const char *label, uint8_t slot, uint8_t cmd,
                 uint16_t ilimCode, bool enable) {
  hardSafe();

  uint8_t d = kSmuSlot[slot].dac;
  dacWriteCmd(d, cmd, SMU_DAC_ILIM_HI, ilimCode);
  dacWriteCmd(d, cmd, SMU_DAC_ILIM_LO, ilimCode);
  int32_t zero = smuCodeFromVolts(&gCal, 0.0f);
  dacWriteCmd(d, cmd, SMU_DAC_V, (uint16_t)zero);
  if (enable) dacWriteCmd(d, cmd, SMU_DAC_ENABLE, 0xFFFF);
  delay(300);

  readBoth(slot, label);
  hardSafe();
}

static void runMatrix(void) {
  smuCalDefaults(&gCal);
  Serial.println();
  Serial.println(F("# CurveTracer enable test - why does enable stop the I converter"));
  Serial.println(F("# rc: 0=ok 1=timeout 2=short 3=eoc-still-set 4=all-ones"));
  Serial.println(F("# output held at 0 V in every cell"));

  // Baselines: nothing enabled.  These must read, or the whole run is moot.
  hardSafe();
  readBoth(0, "baseline-disabled");
  readBoth(1, "baseline-disabled");

  for (uint8_t s = 0; s < 2; s++) {
    // A: command byte, with the enable OFF.  Isolates whether 0x30's
    // "update all" side effect alone is enough to break anything.
    cell("cmd30-noenable", s, SMU_DAC_CMD_UPDATE_ALL, 2864, false);
    cell("cmd20-noenable", s, SMU_DAC_CMD_WRITE_UPDATE,       2864, false);

    // B: command byte, with the enable ON.  The suspected trigger.
    cell("cmd30-enabled",  s, SMU_DAC_CMD_UPDATE_ALL, 2864, true);
    cell("cmd20-enabled",  s, SMU_DAC_CMD_WRITE_UPDATE,       2864, true);

    // C: compliance at code 0, enabled - which is what the sibling project
    // actually runs with, since it never writes channel 1.
    cell("cmd20-ilim0-en", s, SMU_DAC_CMD_WRITE_UPDATE,       0,    true);
    cell("cmd30-ilim0-en", s, SMU_DAC_CMD_UPDATE_ALL, 0,    true);

    // D: a larger compliance, in case a low limit puts the amplifier into a
    // persistent limiting state that the sense amp cannot be read through.
    // 20 mA, mid-range and well inside the trustworthy 1-40 mA band.
    cell("cmd20-ilim20ma-en", s, SMU_DAC_CMD_WRITE_UPDATE,    31560, true);
    cell("cmd30-ilim20ma-en", s, SMU_DAC_CMD_UPDATE_ALL, 31560, true);

    // E: the sibling's exact init sequence, both command bytes.
    hardSafe();
    siblingInit(s, SMU_DAC_CMD_WRITE_UPDATE);
    delay(300);
    readBoth(s, "siblinginit-cmd20");
    hardSafe();

    siblingInit(s, SMU_DAC_CMD_UPDATE_ALL);
    delay(300);
    readBoth(s, "siblinginit-cmd30");
    hardSafe();
  }

  // THE REMAINING VARIABLE: BOTH OUTPUTS ENABLED AT ONCE.
  //
  // Every cell above enables at most one channel, and every one of them reads
  // the current converter successfully - which refutes the first conclusion
  // drawn from the bring-up, that enabling an output stops the converter.  The
  // bring-up differs in exactly one way: it enables BOTH, so both LT1970A
  // stages are active across the DUT at the same time.  That is the only
  // untested condition left, so test it rather than infer it.
  static const struct { const char *label; float vb; float vc; } kBoth[] = {
    { "both-en-0v-0v",   0.0f, 0.0f },
    { "both-en-0v-1v",   0.0f, 1.0f },
    { "both-en-0v-4v",   0.0f, 4.0f },
    { "both-en-0.6v-1v", 0.6f, 1.0f },
  };

  for (uint8_t k = 0; k < sizeof(kBoth) / sizeof(kBoth[0]); k++) {
    hardSafe();
    uint8_t db = kSmuSlot[1].dac;   /* slot 1 = base      */
    uint8_t dc = kSmuSlot[0].dac;   /* slot 0 = collector */

    // Compliance first, both channels, then setpoints, then both enables.
    dacWriteCmd(db, SMU_DAC_CMD_UPDATE_ALL, SMU_DAC_ILIM_HI, 2864);
    dacWriteCmd(db, SMU_DAC_CMD_UPDATE_ALL, SMU_DAC_ILIM_LO, 2864);
    dacWriteCmd(dc, SMU_DAC_CMD_UPDATE_ALL, SMU_DAC_ILIM_HI, 31560);
    dacWriteCmd(dc, SMU_DAC_CMD_UPDATE_ALL, SMU_DAC_ILIM_LO, 31560);

    dacWriteCmd(db, SMU_DAC_CMD_UPDATE_ALL, SMU_DAC_V,
                (uint16_t)smuCodeFromVolts(&gCal, kBoth[k].vb));
    dacWriteCmd(dc, SMU_DAC_CMD_UPDATE_ALL, SMU_DAC_V,
                (uint16_t)smuCodeFromVolts(&gCal, kBoth[k].vc));

    dacWriteCmd(db, SMU_DAC_CMD_UPDATE_ALL, SMU_DAC_ENABLE, 0xFFFF);
    dacWriteCmd(dc, SMU_DAC_CMD_UPDATE_ALL, SMU_DAC_ENABLE, 0xFFFF);
    delay(400);

    readBoth(1, kBoth[k].label);
    readBoth(0, kBoth[k].label);
    hardSafe();
  }

  // And prove recovery: after everything is safe, the converters must read
  // again.  If they do not, the state is latched and needs a power cycle.
  readBoth(0, "final-disabled");
  readBoth(1, "final-disabled");

  Serial.println(F("# done"));
}

void setup(void) {
  Serial.begin(115200);
  uint32_t t0 = millis();
  while (!Serial && (millis() - t0) < 3000) { }
  Wire.begin();
  Wire.setClock(100000);
  hardSafe();
  runMatrix();
}

void loop(void) {
  if (Serial.available()) {
    while (Serial.available()) Serial.read();
    runMatrix();
  }
}
