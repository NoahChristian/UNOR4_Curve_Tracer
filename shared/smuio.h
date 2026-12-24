// smuio.h - the EasySMU I2C primitives.  ONE definition of the DAC write and
// the ADC read, shared by every sketch that touches a board.
//
// DO NOT COPY OUT OF THIS FILE.  Nearly every comment below records something
// that was measured the hard way, and all of the failures produced plausible
// numbers rather than errors.
//
// Needs Arduino.h for Wire, unlike smucal.h and orderpolicy.h which are pure.

#ifndef SMUIO_H
#define SMUIO_H

#include <Arduino.h>
#include <Wire.h>
#include <stdint.h>
#include <stdbool.h>

// For SmuCal and the EEPROM unpack, used by smuCalRead() at the foot of this
// file.  smucal.h pulls in no Arduino header of its own, so including it here
// does not make this file any less usable from a plain C compilation unit than
// Wire.h already does.
#include "smucal.h"
#include "smucalrec.h"

// ---------------------------------------------------------------------------
// Address map, CONFIRMED BY OBSERVATION 2026-11-21.
//
// The LTC4316 XORs every address with a mask set by a 3-way DIP switch, read
// only at power-on - a board whose switch moved while powered still answers at
// its old slot.  Slot is the board's identity, never an array index.
//
// Derivation, from the fixed chip addresses: LTC2655 LLL = 0x10,
// LTC2485 LH = 0x14, LTC2485 LF = 0x15, 24LC025 = 0x50, DAC global = 0x73,
// ADC global = 0x77.  The observed DAC address gives the mask directly, and
// every other address then follows.  Boards on this bench are mask 0x01 and
// 0x09, and all five other addresses were observed for mask 0x01 and three of
// five for 0x09 (the two globals fall above the scanned range).
//
// NOTE THE SWAP.  Mask bit 0 is set in every mask, so LF (0x15) appears at an
// EVEN host address and LH (0x14) at an ODD one.  Vout is the LF part, so the
// VOLTAGE converter is the even address and CURRENT is the odd one.  Getting
// this backwards reads current as voltage and still produces plausible curves.
// ---------------------------------------------------------------------------
typedef struct { uint8_t dac, vadc, iadc, eeprom; } SmuSlotAddr;

static const SmuSlotAddr kSmuSlot[8] = {
  { 0x11, 0x14, 0x15, 0x51 },   /* mask 0x01 */
  { 0x19, 0x1C, 0x1D, 0x59 },   /* mask 0x09 */
  { 0x01, 0x04, 0x05, 0x41 },   /* mask 0x11 */
  { 0x09, 0x0C, 0x0D, 0x49 },   /* mask 0x19 */
  { 0x31, 0x34, 0x35, 0x71 },   /* mask 0x21 */
  { 0x39, 0x3C, 0x3D, 0x79 },   /* mask 0x29 */
  { 0x21, 0x24, 0x25, 0x61 },   /* mask 0x31 */
  { 0x29, 0x2C, 0x2D, 0x69 },   /* mask 0x39 */
};

// LTC2655 DAC channels.  Channel D is the LT1970A output enable used as one
// bit - 0xFFFF on, 0x0000 off.
#define SMU_DAC_V        0
#define SMU_DAC_ILIM_HI  1   /* source / pullup current limit */
#define SMU_DAC_ILIM_LO  2   /* sink / pulldown current limit */
#define SMU_DAC_ENABLE   3   /* LT1970A output enable, binary */

// THE DAC COMMAND BYTES, FROM THE LTC2655 DATASHEET TABLE 1.
//
//   0x00  Write to Input Register n            (no update)
//   0x10  Update (Power-Up) DAC Register n
//   0x20  Write to Input Register n, Update ALL
//   0x30  Write to and Update (Power-Up) n
//
// LTC2655.h HAS 0x20 AND 0x30 SWAPPED in its comments: it calls 0x30
// "update all", which is what 0x20 does.  A theory was built on that mistake
// here and used to explain a measurement before being tested.  Read the
// datasheet table, not the library comment.
#define SMU_DAC_CMD_LOAD         0x00
#define SMU_DAC_CMD_WRITE_UPDATE 0x30
#define SMU_DAC_CMD_UPDATE_ALL   0x20

// LTC2485 control byte: 0 0 0 0 IM FA FB SPD, top four bits reserved low.
//   IM 0x08 internal temperature input   FA 0x04 60 Hz rejection
//   FB 0x02 50 Hz rejection              SPD 0x01 2x rate
// FA and FB TOGETHER ARE RESERVED - never send 0x06.  Sending neither selects
// simultaneous 50/60 Hz rejection, which is the power-up default.
#define SMU_ADC_CFG          0x04   /* 1x, 60 Hz rejection       */
#define SMU_ADC_CFG_BOTH_REJ 0x00   /* 1x, 50 and 60 Hz          */

// THE BIT MAP IS CONFIRMED BY THE DATASHEET'S OWN PROSE, 2026-11-24: "the
// first 4 bits are reserved and should be low.  The 5th bit (IM)... the 6th
// and 7th bits (FA, FB)... The 8th bit (SPD)".  Counting from the MSB that is
// exactly IM 0x08, FA 0x04, FB 0x02, SPD 0x01 - so a byte with any of the top
// four bits set is an INVALID write, which retires 0x80, 0x88 and 0x8C as
// candidates for anything.
//
// IM IS SAFE TO SET, and the 2026-11-21 note that said otherwise was wrong.
// Every config byte carrying 0x08 appeared to stop the converter, at 400 ms
// and again at 2500 ms.  The converter was fine.  ra4m1_probe's own reader
// tested bit 31 as end-of-conversion, bit 31 is SIG - the SIGN of the input -
// and the on-chip signal this mode selects is a PTAT at +420 mV.  So every
// temperature frame was judged not-ready and polled until the window expired.
// The identical bug is described in smuAdcDecode() below, where it was found
// and fixed MONTHS EARLIER and never back-fixed in the probe.
//
// The split looked clean - every IM=0 byte returned, every IM=1 byte stalled -
// because IM selects the only input on this board that reads POSITIVE.  The
// voltage converters sit against the 3.3 V reference, so every output below
// +3.3 V is a negative differential, and nothing positive had ever been read.
// See docs/die-temperature-2026-11-23.md section 3.6.
#define SMU_ADC_CFG_TEMP     0x0C   /* 1x, 60 Hz rejection, TEMPERATURE input */

// A temperature code is unmistakable, and this window is the check that makes
// a temperature read falsifiable rather than merely successful.
//
// The reading is proportional to ABSOLUTE temperature: nominal slope
// 1.40 mV/degC, so 0..80 degC is roughly 2.08e6..2.69e6 in the units the
// reference firmware's stored 25 degC code of 2272596 is expressed in.  A
// normal output reading on these channels sits near -244800 - wrong by four
// orders of magnitude AND the sign, so the check cannot be ambiguous.
//
// VALIDATE THE VALUE, NEVER THE STATUS.  A mode that silently fails to engage
// returns rc=0 and an ordinary conversion, and no status flag can see that.
#define SMU_ADC_TEMP_CODE_MIN  1800000L
#define SMU_ADC_TEMP_CODE_MAX  3000000L

// tCONV_1 is specified 157.2/160.3/163.5 ms for 50 Hz mode; 131-132 ms was
// measured here with 60 Hz-only.  180 ms covers both with margin.
#define SMU_ADC_CONV_MS      180UL
#define SMU_ADC_TRIES        4

#define SMU_RC_OK        0
#define SMU_RC_TIMEOUT   1
#define SMU_RC_SHORT     2
#define SMU_RC_EOC       3   /* unused: there is no EOC bit in the frame   */
#define SMU_RC_ALLONES   4   /* converter unpowered or absent, NOT a zero  */

typedef struct {
  int32_t  code;
  bool     ovr;        /* overrange sentinel: no reading, not a number */
  int      rc;
  uint32_t t_start, t_end;
} SmuReading;

// ---------------------------------------------------------------------------
// FREE A STUCK BUS BEFORE Wire.begin(), EVERY TIME.
//
// A slave interrupted mid-transfer can hold SDA low forever, and nothing in
// the Wire driver on this core times out - a transaction against a held bus
// blocks the main loop indefinitely.  When that happens the sketch stops
// printing AND stops reading serial, so it cannot be triggered, and the
// upload's 1200-baud bootloader entry fails because that also needs the
// running sketch to cooperate.  The only way out is the physical reset button.
//
// That is exactly what happened here on 2026-11-21, and it cost a bench visit.
//
// The standard escape, and the reason it works: with SDA released and SCL
// driven, nine clock pulses walk the stuck slave through whatever byte it
// thought it was transmitting until it releases SDA, after which a STOP
// condition resynchronizes everyone.  Nine because a byte is eight bits plus
// the acknowledge.
//
// Call this BEFORE Wire.begin().  It is harmless on a healthy bus.
// ---------------------------------------------------------------------------
static inline bool smuBusRecover(void) {
  pinMode(SDA, INPUT_PULLUP);
  pinMode(SCL, INPUT_PULLUP);
  if (digitalRead(SDA) == HIGH) return true;    /* nothing to free */

  pinMode(SCL, OUTPUT);
  for (uint8_t i = 0; i < 9 && digitalRead(SDA) == LOW; i++) {
    digitalWrite(SCL, LOW);
    delayMicroseconds(5);
    digitalWrite(SCL, HIGH);
    delayMicroseconds(5);
  }

  // A manual STOP: SDA rising while SCL is high.
  pinMode(SDA, OUTPUT);
  digitalWrite(SDA, LOW);
  delayMicroseconds(5);
  digitalWrite(SCL, HIGH);
  delayMicroseconds(5);
  digitalWrite(SDA, HIGH);
  delayMicroseconds(5);

  pinMode(SDA, INPUT_PULLUP);
  pinMode(SCL, INPUT_PULLUP);
  return digitalRead(SDA) == HIGH;
}

// ---------------------------------------------------------------------------
// NEVER CALL THIS ON A CONVERTER.
//
// The datasheet: "the following conversion begins after all 32 bits are read
// out of the device OR AFTER THE STOP COMMAND".  A bare address probe ends in
// a STOP, so pinging an LTC2485 consumes whatever result was ready and starts
// a fresh ~160 ms conversion.  Ping it in a loop and it is never readable.
//
// That is not hypothetical: a diagnostic here pinged all four converters at
// every stage and thereby kept them permanently busy, which was then
// misdiagnosed as the output enable breaking them.  Use it on DACs and EEPROMs,
// which are always ready; for a converter, just read it.
// ---------------------------------------------------------------------------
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

// Load a channel's INPUT REGISTER.  Nothing reaches the output until an update.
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
// This is the pattern the command set is built for: load the other three
// channels with 0x00, then one 0x20 write carrying the voltage, which updates
// every channel at the same instant.
//
// All four outputs move together, so there is no window in which a new voltage
// is live against an old compliance limit - "compliance before enable" becomes
// a property of this function rather than a convention a caller must remember.
// And it cannot half-apply, which a sequence of per-channel writes can.
//
// The voltage channel deliberately carries the update, because it is the one
// value that must never lead the limits.
// ---------------------------------------------------------------------------
//
// STOPS AT THE FIRST REFUSED LOAD, before the update.  It used to OR the
// results together and send the update regardless, so a refused limit load
// was followed by a voltage update that pushed the new voltage out against
// whatever limit the register still held (outside review, 2026-12-23).  A
// refused load now leaves every output exactly as it was - the update is the
// only write that moves an output - and the caller is told.
static inline uint8_t smuApply(uint8_t slot, uint16_t vcode,
                               uint16_t ilimHi, uint16_t ilimLo, bool enable) {
  uint8_t d = kSmuSlot[slot].dac;
  uint8_t rc;
  if ((rc = smuDacLoad(d, SMU_DAC_ILIM_HI, ilimHi)) != 0) return rc;
  if ((rc = smuDacLoad(d, SMU_DAC_ILIM_LO, ilimLo)) != 0) return rc;
  if ((rc = smuDacLoad(d, SMU_DAC_ENABLE, enable ? 0xFFFF : 0x0000)) != 0)
    return rc;
  return smuDacRaw(d, SMU_DAC_CMD_UPDATE_ALL, SMU_DAC_V, vcode);
}

// ---------------------------------------------------------------------------
// Decode a four-byte LTC2485 frame.
// ---------------------------------------------------------------------------
static inline void smuAdcDecode(uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3,
                                SmuReading *out) {
  out->ovr = false;

  // Overrange is a sentinel in the top byte, not a code.
  if (b0 == 0xC0 || b0 == 0x3F) {
    out->ovr  = true;
    out->code = (b0 == 0xC0) ? 2147483647L : -2147483648L;
    out->rc = SMU_RC_OK;
    return;
  }

  // BIT 31 IS SIG - THE SIGN OF THE INPUT - NOT END-OF-CONVERSION.
  //
  // Datasheet Table 2: bit 31 = SIG, bit 30 = MSB.  SIG is HIGH whenever
  // VIN >= 0.  There is NO end-of-conversion bit in the data frame at all;
  // EOC is signaled by the ADDRESS NACK - "when the device is in the
  // conversion state, it does not accept the request and issues a
  // Not-Acknowledge... if the conversion is complete, it issues an
  // acknowledge".  So four bytes received MEANS the data is fresh.
  //
  // An earlier version of this tested `b0 & 0x80` and called a set bit 31
  // "EOC still set", which REJECTED EVERY POSITIVE READING AS A FAILURE.  It
  // was invisible for a long time because both voltage converters measure
  // Vout against the 3.3 V reference and so always read a negative
  // differential, and the current converters read negative codes too while
  // the outputs were disabled.  It only appeared once current actually
  // flowed - and was then misread as the output stage breaking the converter.
  //
  // THE ALL-ONES TRAP still needs guarding, but on the bytes, not on bit 31.
  // All-ones is not a documented pattern: positive overrange is SIG=MSB=1
  // with the 24 result bits LOW, so 0xFFFFFFFF is neither overrange nor a
  // reading.  And it must be caught explicitly, because 0xFFFFFFFF through
  // the transform below gives exactly ZERO - & 0x7FFFFFFF -> 0x7FFFFFFF,
  // << 1 -> 0xFFFFFFFE, as int32 -2, -2 / 256 truncates to 0 - so an absent
  // or unpowered converter would otherwise report a legitimate-looking zero
  // on the channel meant for small currents.
  if (b0 == 0xFF && b1 == 0xFF && b2 == 0xFF && b3 == 0xFF) {
    out->code = 0;
    out->rc = SMU_RC_ALLONES;
    return;
  }

  uint32_t raw = ((uint32_t)b0 << 24) | ((uint32_t)b1 << 16) |
                 ((uint32_t)b2 << 8)  | (uint32_t)b3;
  uint32_t u = (raw & 0x7FFFFFFFu) << 1;
  int32_t  s = (int32_t)u;
  // THE CONVERTER'S OWN 24-BIT CODE, FOR BOTH SIGNS.  The frame is two's
  // complement, and dropping the low bits of a two's complement value rounds
  // DOWN, toward minus infinity - for a negative value that makes the
  // magnitude larger (-4.375 codes becomes -5).  That is what the datasheet's
  // 24-bit result is.  The old `s /= 256` rounded toward zero instead: right
  // for positive readings, and one code high for every negative reading
  // whose sub-LSB bits were not all zero, which is nearly all of them
  // (accuracy review, 2026-12-23).  So this divides rounding down.  Written
  // as explicit arithmetic rather than `s >> 8`, whose result for a negative
  // value is implementation-defined before C++20.
  //
  // Negative readings therefore come out one code lower than before this
  // change, 2.16 uV or 6.5 nA, against noise of about 21 uV and 50 nA RMS.
  // Calibrations fitted before it absorbed most of that as offset.
  s = (s >= 0) ? (s / 256) : -((-(s + 1)) / 256) - 1;
  out->code = s;
  out->rc = SMU_RC_OK;
}

// ---------------------------------------------------------------------------
// CONTINUOUS READ: four bytes, no configuration write in front of them.
//
// This is the datasheet's "continuous read", and it is the primitive that
// actually works.  Proved on all four converters by the address map run: every
// one returned a frame with EOC clear whose decode matched readings taken by
// other paths.
//
// Retries are spaced a FULL CONVERSION APART, never spun.  A failed attempt
// ends in a STOP, which restarts the conversion - so a tight retry loop
// restarts it faster than it can finish and livelocks forever.  That is what
// produced reads that timed out at 400 ms and again at 3000 ms and never
// recovered, on converters that were perfectly healthy.
// ---------------------------------------------------------------------------
static inline void smuAdcReadNow(uint8_t addr, SmuReading *out) {
  out->t_start = millis();
  out->ovr = false;
  out->code = 0;
  out->rc = SMU_RC_TIMEOUT;

  for (uint8_t t = 0; t < SMU_ADC_TRIES; t++) {
    uint8_t n = Wire.requestFrom(addr, (uint8_t)4, (uint8_t)true);
    if (n == 4) {
      uint8_t b0 = Wire.read(), b1 = Wire.read();
      uint8_t b2 = Wire.read(), b3 = Wire.read();
      out->t_end = millis();
      smuAdcDecode(b0, b1, b2, b3, out);
      // Four bytes received means the part ACKed, which per the datasheet
      // means the conversion was complete.  There is nothing further to wait
      // for, including on an overrange - that IS the answer.
      return;
    } else {
      while (Wire.available()) Wire.read();
      out->rc = (n == 0) ? SMU_RC_TIMEOUT : SMU_RC_SHORT;
    }
    delay(SMU_ADC_CONV_MS);
  }
  out->t_end = millis();
}

// Write the configuration byte.  Retried a conversion apart for the same
// reason as above: a NACK here means the part is mid-conversion, and the
// datasheet says it "generates a NAK signal indicating the conversion cycle is
// in progress" whenever addressed before a result is ready.  Busy, not absent.
static inline bool smuAdcSetConfig(uint8_t addr, uint8_t cfg) {
  for (uint8_t t = 0; t < SMU_ADC_TRIES; t++) {
    Wire.beginTransmission(addr);
    Wire.write(cfg);
    if (Wire.endTransmission() == 0) return true;
    delay(SMU_ADC_CONV_MS);
  }
  return false;
}

// Configure, wait out the conversion, read.
//
// REMEMBER WHAT THE RETURNED SAMPLE IS.  The config byte configures the NEXT
// conversion and the data returned is from the conversion that ran under the
// PREVIOUS one.  So a reading taken straight after a setpoint change straddles
// the step: set, wait, read, DISCARD, read, keep.  There is no way to express
// that in one call, which is why callers do a flush pass and a collect pass.
static inline void smuAdcRead(uint8_t addr, uint8_t cfg, uint32_t timeoutMs,
                              SmuReading *out) {
  (void)timeoutMs;   /* retained for call compatibility; pacing is internal */
  uint32_t t0 = millis();
  if (!smuAdcSetConfig(addr, cfg)) {
    out->t_start = t0;
    out->t_end = millis();
    out->code = 0;
    out->ovr = false;
    out->rc = SMU_RC_TIMEOUT;
    return;
  }
  delay(SMU_ADC_CONV_MS);
  smuAdcReadNow(addr, out);
  out->t_start = t0;
}

// Recovery from a partial readout.  Since a conversion only begins once all 32
// bits are out or a STOP has been seen, a transfer that started and did not
// finish leaves the part with nothing running, NACKing indefinitely.  A plain
// four-byte read completes it and starts a fresh conversion.
static inline bool smuAdcRecover(uint8_t addr) {
  uint8_t n = Wire.requestFrom(addr, (uint8_t)4, (uint8_t)true);
  while (Wire.available()) Wire.read();
  return n == 4;
}

// ---------------------------------------------------------------------------
// SAFETY
//
// Three per-channel writes, each updating only its own channel, and the
// voltage register deliberately LEFT ALONE.
//
// Not smuApply(): that needs a voltage code, and code 0x0000 is not 0 V - it
// is a large negative output.  Loading it would leave that value in the input
// register waiting for the next update to push it out.  With the enable off
// and both limits at zero no update can deliver current, so the voltage
// register does not need touching and must not be guessed at.
// ---------------------------------------------------------------------------
//
// EACH WRITE IS RETRIED AND ITS ACKNOWLEDGMENT REPORTED.  These writes used
// to ignore their results, so a disable the DAC refused left the output live
// while every caller recorded it as off (outside review, 2026-12-23).  The
// DAC has no readback, so an acknowledged write is the most that can be
// verified from here; an unacknowledged one is now reported rather than
// assumed.  Returns true only if all three writes were acknowledged.
#define SMU_SAFE_TRIES 3

static inline bool smuSafeWrite(uint8_t dac, uint8_t chan) {
  for (uint8_t t = 0; t < SMU_SAFE_TRIES; t++) {
    if (smuDacWrite(dac, chan, 0x0000) == 0) return true;
    delayMicroseconds(200);
  }
  return false;
}

static inline bool smuSafeSlot(uint8_t slot) {
  const SmuSlotAddr *a = &kSmuSlot[slot];
  // All three are attempted whatever the first returns: if the enable write
  // is refused, zero limits are the other way to stop current.
  const bool en = smuSafeWrite(a->dac, SMU_DAC_ENABLE);   /* stops current first */
  const bool hi = smuSafeWrite(a->dac, SMU_DAC_ILIM_HI);
  const bool lo = smuSafeWrite(a->dac, SMU_DAC_ILIM_LO);
  return en && hi && lo;
}

// Every slot, present or not, because at power-on nothing is known yet.
// Returns the mask of slots whose writes were NOT all acknowledged; a caller
// that knows which slots are present ANDs it with that mask, since an absent
// slot never acknowledges anything.
static inline uint8_t smuSafeAll(void) {
  uint8_t bad = 0;
  for (uint8_t s = 0; s < 8; s++) {
    if (!smuSafeSlot(s)) bad |= (uint8_t)(1u << s);
  }
  return bad;
}

// ---------------------------------------------------------------------------
// The 24LC025 cal EEPROM.  READ ONLY - there is no write here on purpose.
//
// The calibration record is the one thing on a board that cannot be
// regenerated from anything else on the bench, so a stray write is
// unrecoverable.  Writing it belongs in a deliberate calibration path with its
// own confirmation, not in the primitive every sketch includes.
//
// A one-byte address pointer, then a repeated START for the read: the write
// phase MUST NOT end in a STOP, or the part discards the pointer and the read
// returns bytes from wherever its internal counter happened to sit.  That is
// the endTransmission(false) below, and it is the whole of the protocol.
// ---------------------------------------------------------------------------
static inline bool smuEepromRead(uint8_t addr, uint8_t off,
                                 uint8_t *buf, uint8_t n) {
  Wire.beginTransmission(addr);
  Wire.write(off);
  if (Wire.endTransmission(false) != 0) return false;     /* no STOP */
  if (Wire.requestFrom(addr, n, (uint8_t)true) != n) {
    while (Wire.available()) Wire.read();
    return false;
  }
  for (uint8_t i = 0; i < n; i++) buf[i] = (uint8_t)Wire.read();
  return true;
}

// Read a slot's cal record, preferring the user region and falling back to the
// factory region behind it.
//
// RETURNS WHETHER A VALID RECORD WAS FOUND, and leaves *out holding the
// reference typicals when none was.  The caller must pass that distinction on
// rather than absorb it: typicals produce a plausible curve that is wrong by
// a scale factor, and a run recorded against them has to say so.  That is why
// the slave reports cal_key in the `c` line instead of only the self-check.
// What a slot's EEPROM held, as well as whether it gave a calibration.
//
// THE DIFFERENCE BETWEEN BLANK AND CORRUPT IS THE SLOT CHECK.  The LTC4316's
// DIP switch is read only at power-on and nothing compares it with anything,
// so two boards set to the same slot both answer at its addresses.  Their
// EEPROMs then drive the bus together, the bits combine, and two different
// v2 records read as one record that fails its CRC.  Before this, that fell
// back to typicals silently, exactly as a never-calibrated board does.
//
//   SMU_REC_BLANK    every v2 byte is 0xFF and there is no v1 record: a
//                    board nobody calibrated.  Runs on typicals, as before.
//   SMU_REC_REAL     a v2 copy passed its CRC, or a v1 record is present.
//   SMU_REC_CORRUPT  something is there and it does not check: two boards on
//                    one slot, or a damaged record.  The caller refuses it.
//   SMU_REC_UNREAD   the EEPROM did not answer at all.
//
// One case it cannot see: a written board and a BLANK board on one slot.
// 0xFF combined with anything is that thing, so the written record reads
// whole and passes.  unit_id is what catches it - the slot reports one board.

// `prov`, when given, receives the record's provenance word (SMU_PROV_* in
// smucalrec.h): which fields were measured on this unit and which are typical
// values.  SMU_PROV_V1 for a v1 record, which carries no provenance; 0 for a
// blank, corrupt or unread record, which runs on typicals throughout.
#define SMU_PROV_V1 0xFFFFFFFFUL

static inline uint8_t smuCalReadState(uint8_t slot, SmuCal *out,
                                      uint16_t *unitId,
                                      uint32_t *prov = nullptr) {
  smuCalDefaults(out);
  if (unitId) *unitId = 0;
  if (prov) *prov = 0;
  if (slot >= 8) return SMU_REC_UNREAD;

  bool anyRead = false, allFF = true;
  {
    uint8_t rec[SMU_CALREC_SIZE];
    const uint8_t at[2] = { SMU_CALREC_ADDR, SMU_CALREC_BACKUP_ADDR };
    for (uint8_t k = 0; k < 2; k++) {
      bool got = true;
      for (uint8_t p = 0; p < SMU_CALREC_SIZE && got; p += SMU_EE_PAGE) {
        uint8_t n = (uint8_t)(SMU_CALREC_SIZE - p);
        if (n > SMU_EE_PAGE) n = SMU_EE_PAGE;
        got = smuEepromRead(kSmuSlot[slot].eeprom, (uint8_t)(at[k] + p),
                            rec + p, n);
      }
      if (!got) continue;
      anyRead = true;
      SmuCalRec r;
      if (smuCalRecFromBlob(rec, &r)) {
        *out = r.cal;
        if (unitId) *unitId = r.unit_id;
        if (prov) *prov = r.provenance;
        return SMU_REC_REAL;
      }
      for (uint8_t i = 0; i < SMU_CALREC_SIZE; i++) {
        if (rec[i] != 0xFF) { allFF = false; break; }
      }
    }
  }

  uint8_t blob[SMU_CAL_AVR_SIZE];
  const uint8_t addrs[2] = { SMU_CAL_ADDR, SMU_CAL_FACTORY_ADDR };
  for (uint8_t k = 0; k < 2; k++) {
    if (!smuEepromRead(kSmuSlot[slot].eeprom, addrs[k], blob, sizeof(blob))) {
      continue;
    }
    anyRead = true;
    SmuCal c;
    smuCalFromAvrBlob(blob, &c);
    if (smuCalIsCalibrated(&c)) {
      *out = c;
      if (prov) *prov = SMU_PROV_V1;
      return SMU_REC_REAL;
    }
  }

  smuCalDefaults(out);
  if (!anyRead) return SMU_REC_UNREAD;
  return allFF ? SMU_REC_BLANK : SMU_REC_CORRUPT;
}

// The calibration only, for callers that do not need the slot check.
//
// THE v2 RECORD IS TRIED FIRST, both copies, then v1 (in smuCalReadState()).
// Without that order a v2 record would be written and silently ignored, since
// the v1 addresses hold whatever they held before, so every conversion would
// go on using typicals while the record said otherwise.  That is the worst
// available outcome: a calibration that exists, reads back correctly, and is
// not in use.
//
// Primary then backup, and the backup is not a formality: the primary spans
// five page writes, so an interruption partway leaves it failing its CRC
// while the backup is still whole.
static inline bool smuCalRead(uint8_t slot, SmuCal *out) {
  return smuCalReadState(slot, out, NULL) == SMU_REC_REAL;
}

// ---------------------------------------------------------------------------
// Writing the cal EEPROM.
//
// The read-only note above still stands as the reason this is shaped the way
// it is: the calibration record is the one thing on a board that cannot be
// regenerated from anything else on the bench, so a stray write is
// unrecoverable.  This is the "deliberate calibration path with its own
// confirmation" that note asked for, and it carries three protections the
// primitive deliberately lacked.
//
// 1. A REGION GUARD, structural rather than advisory.  Only the v2 record's
//    two windows are writable.  0x50..0xAF is refused outright, which is
//    where the v1 FACTORY record lives - the copy that cannot be rewritten by
//    this bench even in principle, because nothing here wrote it.  A typo in
//    an address cannot reach it.
//
// 2. THE PRIOR CONTENTS ARE RETURNED, not just overwritten.  The caller gets
//    the bytes that were there, so a mistaken write still leaves the original
//    in the transcript and can be put back.  This is the only backup that
//    exists for a region nothing else holds a copy of.
//
// 3. READ-BACK VERIFY.  The part has a write-protect pin, the write cycle can
//    be interrupted, and a page boundary crossed by accident silently wraps
//    within the page rather than spilling into the next one.  None of those
//    announce themselves, so the write is read back and compared.
// ---------------------------------------------------------------------------

// SMU_EE_PAGE and SMU_EE_WRITE_MS are defined in smucalrec.h, which the
// reader above already needs them from.

// The writable windows, matching smucalrec.h's SMU_CALREC_ADDR (0x00, 80 B)
// and SMU_CALREC_BACKUP_ADDR (0xB0, 80 B).
static inline bool smuEepromWritable(uint8_t off, uint8_t n) {
  if (!n || n > SMU_EE_PAGE) return false;
  if ((uint16_t)off + n > 256u) return false;
  if ((off % SMU_EE_PAGE) != 0) return false;     /* page-aligned only */
  if (off + n <= 0x50) return true;               /* primary record */
  if (off >= 0xB0) return true;                   /* backup record */
  return false;                                   /* 0x50..0xAF is protected */
}

// Write up to one page, page-aligned.  `before` receives the prior contents
// and must hold at least n bytes; it is filled even when the write then fails,
// because that is exactly when the caller needs it.
//
// Returns true only if the read-back matches what was asked for.
static inline bool smuEepromWrite(uint8_t addr, uint8_t off,
                                  const uint8_t *data, uint8_t n,
                                  uint8_t *before, uint8_t *after) {
  if (!smuEepromWritable(off, n) || !data) return false;

  // Read first, always.  A write whose prior contents were never captured is
  // the one case that cannot be undone.
  if (before && !smuEepromRead(addr, off, before, n)) return false;

  Wire.beginTransmission(addr);
  Wire.write(off);
  for (uint8_t i = 0; i < n; i++) Wire.write(data[i]);
  if (Wire.endTransmission() != 0) return false;   /* STOP starts the cycle */

  delay(SMU_EE_WRITE_MS);

  uint8_t tmp[SMU_EE_PAGE];
  uint8_t *rb = after ? after : tmp;
  if (!smuEepromRead(addr, off, rb, n)) return false;
  for (uint8_t i = 0; i < n; i++) {
    if (rb[i] != data[i]) return false;
  }
  return true;
}

#endif  // SMUIO_H
