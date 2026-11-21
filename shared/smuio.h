// smuio.h - the EasySMU I2C primitives.  ONE definition of the DAC write and
// the ADC read, shared by every sketch that touches a board.
//
// DO NOT COPY OUT OF THIS FILE.  The stale-by-one-conversion rule and the
// all-ones trap below are the two things most easily lost to a copy, and both
// fail by producing a plausible number rather than an error.
//
// Needs Arduino.h for Wire, unlike smucal.h and orderpolicy.h which are pure.

#ifndef SMUIO_H
#define SMUIO_H

#include <Arduino.h>
#include <Wire.h>
#include <stdint.h>
#include <stdbool.h>

// ---------------------------------------------------------------------------
// Address map.  The LTC4316 translator XORs every address with a mask set by a
// 3-way DIP switch, READ ONLY AT POWER-ON - a board whose switch moved while
// powered still answers at its old slot.  Slot is the board's identity, never
// an array index.
// ---------------------------------------------------------------------------
typedef struct { uint8_t dac, vadc, iadc, eeprom; } SmuSlotAddr;

static const SmuSlotAddr kSmuSlot[8] = {
  { 0x11, 0x14, 0x15, 0x51 },
  { 0x19, 0x1C, 0x1D, 0x59 },
  { 0x01, 0x04, 0x05, 0x41 },
  { 0x09, 0x0C, 0x0D, 0x49 },
  { 0x31, 0x34, 0x35, 0x71 },
  { 0x39, 0x3C, 0x3D, 0x79 },
  { 0x21, 0x24, 0x25, 0x61 },
  { 0x29, 0x2C, 0x2D, 0x69 },
};

// LTC2655 DAC channels.  Channel D is the LT1970A output enable used as one
// bit - 0xFFFF on, 0x0000 off.
#define SMU_DAC_V        0   /* output voltage                  */
#define SMU_DAC_ILIM_HI  1   /* source / pullup current limit    */
#define SMU_DAC_ILIM_LO  2   /* sink / pulldown current limit    */
#define SMU_DAC_ENABLE   3   /* LT1970A output enable, binary    */

// THE DAC COMMAND BYTES, FROM THE LTC2655 DATASHEET TABLE 1.
//
//   C3 C2 C1 C0
//   0  0  0  0    0x00  Write to Input Register n            (no update)
//   0  0  0  1    0x10  Update (Power-Up) DAC Register n
//   0  0  1  0    0x20  Write to Input Register n, Update ALL
//   0  0  1  1    0x30  Write to and Update (Power-Up) n
//
// THE VENDOR'S OWN HEADER GETS THIS WRONG.  LTC2655.h labels 0x30 as
// "Write to input register n, update (power up) all" - but per the datasheet
// 0x30 updates channel n ONLY, and 0x20 is the update-all variant.  The two
// are swapped in that comment.
//
// This cost real time here: a theory that "0x30 updates all and therefore
// stomps the enable register" was built on the header's labels, used to
// explain a measurement, and was wrong on both counts.  Read the datasheet
// table, not the library comment.
#define SMU_DAC_CMD_LOAD         0x00   /* input register only, no update */
#define SMU_DAC_CMD_WRITE_UPDATE 0x30   /* write and update channel n     */
#define SMU_DAC_CMD_UPDATE_ALL   0x20   /* write n, update every channel  */

// LTC2485 config: 1X speed, 60 Hz rejection.  What the reference firmware
// always uses.
//
// DO NOT SET BIT 3 (the internal-temperature bit).  Measured 2026-11-21 on
// both boards: every config byte carrying 0x08 makes the converter stop
// producing conversions - no result in 400 ms and none in 2500 ms - while 0x04
// and 0x80 both return in ~140 ms.  See docs/phase0-2026-11-21.md.
#define SMU_ADC_CFG      0x04

#define SMU_ADC_TIMEOUT_MS 400UL

// adcRead return codes.
#define SMU_RC_OK        0
#define SMU_RC_TIMEOUT   1
#define SMU_RC_SHORT     2
#define SMU_RC_EOC       3   /* frame arrived with end-of-conversion still set */
#define SMU_RC_ALLONES   4   /* converter unpowered or absent - NOT a zero    */

typedef struct {
  int32_t  code;
  bool     ovr;        /* overrange sentinel: no reading, not a number */
  int      rc;
  uint32_t t_start, t_end;
} SmuReading;

static inline bool smuPing(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

static inline uint8_t smuDacRaw(uint8_t dacAddr, uint8_t cmd, uint8_t chan,
                                uint16_t code) {
  Wire.beginTransmission(dacAddr);
  Wire.write((uint8_t)(cmd | (chan & 0x0F)));
  Wire.write((uint8_t)(code >> 8));
  Wire.write((uint8_t)(code & 0xFF));
  return Wire.endTransmission();
}

// Load a channel's INPUT REGISTER.  Nothing reaches the output until an
// update.
static inline uint8_t smuDacLoad(uint8_t dacAddr, uint8_t chan, uint16_t code) {
  return smuDacRaw(dacAddr, SMU_DAC_CMD_LOAD, chan, code);
}

// Write one channel and update THAT channel only.
static inline uint8_t smuDacWrite(uint8_t dacAddr, uint8_t chan, uint16_t code) {
  return smuDacRaw(dacAddr, SMU_DAC_CMD_WRITE_UPDATE, chan, code);
}

// ---------------------------------------------------------------------------
// LOAD EVERY REGISTER, THEN UPDATE ONCE.
//
// This is the pattern the LTC2655's command set is built for: load the three
// other channels' input registers with 0x00 (no update), then issue ONE 0x20
// write which loads the voltage channel and updates every channel at the same
// instant.
//
// Two things it buys:
//
//   All four outputs move together, so there is no window in which a new
//   voltage is live against an old compliance limit.  "Compliance before
//   enable" becomes a property of this function rather than a convention a
//   caller has to remember in the right order.
//
//   It cannot half-apply.  A sequence of per-channel writes can, and did: an
//   enable that is written and then never updated leaves the output off while
//   the code believes it is on.
//
// The voltage channel deliberately carries the update, because it is the one
// value that must never lead the limits.
// ---------------------------------------------------------------------------
static inline uint8_t smuApply(uint8_t slot, uint16_t vcode,
                               uint16_t ilimHi, uint16_t ilimLo, bool enable) {
  uint8_t d = kSmuSlot[slot].dac;
  uint8_t rc = 0;
  rc |= smuDacLoad(d, SMU_DAC_ILIM_HI, ilimHi);
  rc |= smuDacLoad(d, SMU_DAC_ILIM_LO, ilimLo);
  rc |= smuDacLoad(d, SMU_DAC_ENABLE,  enable ? 0xFFFF : 0x0000);
  rc |= smuDacRaw(d, SMU_DAC_CMD_UPDATE_ALL, SMU_DAC_V, vcode);
  return rc;
}

// Read one converter.  Mirrors the reference driver's single transaction:
// write the config byte, repeated start, read four bytes.  The part NAKs until
// end-of-conversion, so the retry loop IS the EOC poll - which is what makes a
// read block for up to one conversion time.
//
// REMEMBER WHAT THE RETURNED SAMPLE IS.  The config byte configures the NEXT
// conversion and the data is from the conversion that ran under the PREVIOUS
// one.  So a read taken straight after a setpoint change straddles the step.
// Use smuGroupFlush() then smuGroupCollect(), never a bare read, after moving
// a setpoint.
static inline void smuAdcRead(uint8_t addr, uint8_t cfg, uint32_t timeoutMs,
                              SmuReading *out) {
  out->t_start = millis();
  out->ovr = false;
  // Failure must not leave a previous reading in place looking fresh.
  out->code = 0;
  for (;;) {
    Wire.beginTransmission(addr);
    Wire.write(cfg);
    if (Wire.endTransmission(false) == 0) {
      uint8_t n = Wire.requestFrom(addr, (uint8_t)4, (uint8_t)true);
      if (n == 4) {
        uint8_t b0 = Wire.read(), b1 = Wire.read();
        uint8_t b2 = Wire.read(), b3 = Wire.read();
        out->t_end = millis();

        if (b0 == 0xC0 || b0 == 0x3F) {
          out->ovr  = true;
          out->code = (b0 == 0xC0) ? 2147483647L : -2147483648L;
          out->rc = SMU_RC_OK;
          return;
        }

        // THE ALL-ONES TRAP.  Bit 31 is end-of-conversion, clear when a result
        // is ready.  All-ones misses BOTH overrange sentinels above, and
        // 0xFFFFFFFF through the transform below gives exactly ZERO:
        // & 0x7FFFFFFF -> 0x7FFFFFFF, << 1 -> 0xFFFFFFFE, as int32 -2,
        // -2 / 256 truncates to 0.  So an unpowered converter would report a
        // legitimate-looking zero on the channel meant for small currents.
        // EOC set is retried, because it only means "not ready yet".
        if (b0 & 0x80) {
          bool allones = (b0 == 0xFF && b1 == 0xFF && b2 == 0xFF && b3 == 0xFF);
          if (millis() - out->t_start > timeoutMs) {
            out->rc = allones ? SMU_RC_ALLONES : SMU_RC_EOC;
            return;
          }
          delay(1);
          continue;
        }

        uint32_t raw = ((uint32_t)b0 << 24) | ((uint32_t)b1 << 16) |
                       ((uint32_t)b2 << 8)  | (uint32_t)b3;
        uint32_t u = (raw & 0x7FFFFFFFu) << 1;
        int32_t  s = (int32_t)u;
        s /= 256;
        out->code = s;
        out->rc = SMU_RC_OK;
        return;
      }
      while (Wire.available()) Wire.read();
      if (millis() - out->t_start > timeoutMs) {
        out->t_end = millis(); out->rc = SMU_RC_SHORT; return;
      }
    }
    if (millis() - out->t_start > timeoutMs) {
      out->t_end = millis(); out->rc = SMU_RC_TIMEOUT; return;
    }
    delay(1);
  }
}

// The OTHER transaction shape, and why it exists.
//
// smuAdcRead() above frames the read the way the vendor's LT_I2C does: config
// byte, REPEATED START, four bytes, all one transaction.  But LT_I2C is a
// hand-rolled bit-banged driver written for an AVR, and its repeated-start
// semantics do not necessarily map onto the Renesas Wire peripheral.
//
// This form instead does what a sibling project on this bench has been doing
// reliably against these same boards from the same MCU: write the config byte
// and STOP, wait out the conversion, then read in a SEPARATE transaction.  It
// also uses config 0x00 - fifty AND sixty hertz rejection - which is what that
// project uses, rather than 0x04 for sixty alone.
//
// Kept beside the other rather than replacing it, because which one a given
// converter will accept is a measured question, not a matter of taste.
#define SMU_ADC_CFG_BOTH_REJ 0x00
#define SMU_ADC_CONV_MS      200UL

static inline void smuAdcReadSplit(uint8_t addr, uint8_t cfg, uint32_t convMs,
                                   SmuReading *out) {
  out->t_start = millis();
  out->ovr = false;
  out->code = 0;

  // THE CONFIG WRITE MUST BE RETRIED, because the datasheet says the part
  // "generates a NAK signal indicating the conversion cycle is in progress"
  // whenever a valid address selects it mid-conversion.  So a NACK here means
  // "busy", not "absent".
  //
  // The first version of this returned immediately on that NACK, with no
  // retry at all - which made the split form fail in EVERY cell of a test
  // matrix and look like a hardware incompatibility.  It was this bug.
  uint32_t deadline = millis() + convMs * 3 + 200UL;
  for (;;) {
    Wire.beginTransmission(addr);
    Wire.write(cfg);
    if (Wire.endTransmission() == 0) break;   // STOP, not a repeated start
    if ((int32_t)(millis() - deadline) >= 0) {
      out->t_end = millis();
      out->rc = SMU_RC_TIMEOUT;
      return;
    }
    delay(1);
  }

  delay(convMs);

  if (Wire.requestFrom(addr, (uint8_t)4) != 4) {
    while (Wire.available()) Wire.read();
    out->t_end = millis();
    out->rc = SMU_RC_SHORT;
    return;
  }
  uint8_t b0 = Wire.read(), b1 = Wire.read();
  uint8_t b2 = Wire.read(), b3 = Wire.read();
  out->t_end = millis();

  if (b0 == 0xC0 || b0 == 0x3F) {
    out->ovr  = true;
    out->code = (b0 == 0xC0) ? 2147483647L : -2147483648L;
    out->rc = SMU_RC_OK;
    return;
  }
  if (b0 & 0x80) {
    bool allones = (b0 == 0xFF && b1 == 0xFF && b2 == 0xFF && b3 == 0xFF);
    out->rc = allones ? SMU_RC_ALLONES : SMU_RC_EOC;
    return;
  }

  uint32_t raw = ((uint32_t)b0 << 24) | ((uint32_t)b1 << 16) |
                 ((uint32_t)b2 << 8)  | (uint32_t)b3;
  uint32_t u = (raw & 0x7FFFFFFFu) << 1;
  int32_t  s = (int32_t)u;
  s /= 256;
  out->code = s;
  out->rc = SMU_RC_OK;
}

// RECOVERY FROM A PARTIAL READOUT.
//
// The datasheet: "The following conversion begins after all 32 bits are read
// out of the device or after the STOP command."  So a readout that was started
// and not finished leaves the part with NO conversion running - and since it
// NACKs whenever it is addressed without a result ready, it then NACKs
// forever.  No amount of waiting fixes that; the readout has to be completed.
//
// This does the one thing that can clear it: a plain four-byte read with no
// configuration write in front of it, which is the datasheet's "continuous
// read" and both finishes any partial transfer and starts a new conversion.
//
// Call it when a read has failed repeatedly.  It is cheap and it cannot make
// a healthy converter worse - on a healthy part it just consumes one sample.
static inline bool smuAdcRecover(uint8_t addr) {
  uint8_t n = Wire.requestFrom(addr, (uint8_t)4, (uint8_t)true);
  while (Wire.available()) Wire.read();
  return n == 4;
}

// ---------------------------------------------------------------------------
// SAFETY
//
// Disable FIRST, then zero.  Channel D is the only write that stops current;
// zeroing the voltage DAC first leaves the output live for three more I2C
// transactions.  Then drop both compliance limits to zero code so a later
// accidental enable cannot deliver current either.
// ---------------------------------------------------------------------------
// Three per-channel writes, each updating only its own channel, and the
// voltage register deliberately LEFT ALONE.
//
// Not smuApply(): that would need a voltage code, and code 0x0000 is not 0 V -
// it is a large negative output.  Loading it would leave that value sitting in
// the input register waiting for the next update to push it out.  With the
// enable off and both limits at zero, no update can deliver current, so the
// voltage register does not need touching and must not be guessed at.
static inline void smuSafeSlot(uint8_t slot) {
  const SmuSlotAddr *a = &kSmuSlot[slot];
  smuDacWrite(a->dac, SMU_DAC_ENABLE,  0x0000);   /* stops current first */
  smuDacWrite(a->dac, SMU_DAC_ILIM_HI, 0x0000);
  smuDacWrite(a->dac, SMU_DAC_ILIM_LO, 0x0000);
}

static inline void smuSafeAll(void) {
  for (uint8_t s = 0; s < 8; s++) smuSafeSlot(s);
}

#endif  // SMUIO_H
