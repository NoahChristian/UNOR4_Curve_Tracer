/**************************************************************************
CurveTracer - RA4M1 SMU slave
SPDX-License-Identifier: MIT

This half owns the I2C bus, the EasySMU boards, their calibration EEPROMs, and
every conversion between converter codes and SI.  It owns no policy: it holds
no plan, decides no sweep, keeps no history.  The host asks, this answers.

THE PROTOCOL IS IN esp32/esp32_host/link.h AND THAT FILE IS THE SPECIFICATION.
Both sides are kept in step by hand, so a change there is a change here in the
same commit.

  host -> here                   here -> host
  P?                             p <ms> <seq> <state> <mask>
  B?                             b <n> <slotmask>
  C? <slot>                      c <slot> <key> <vsl> <vmo> <vml> <iml> <ir> <io> <chk>
  S <slot> <v> <isrc> <isnk>     s <slot> <va> <vb> <vc>
  E <slot> <0|1>                 e <slot> <0|1>
  R <slotmask>                   r <slot> ... per slot, then
                                 rr <seq> <ms> <n>       GROUP TERMINATOR
  X                              x
                                 ! <text>                log line

Serial2 IS THE LINK.  On this board Serial2 is the UART to the ESP32-S3 - the
same one the stock WiFi library's modem uses - and the host opens its end as
SERIAL_AT at 115200.  Serial, the USB CDC, is a LOCAL console and nothing on
the link is ever printed there; the two must not be confused, because a
protocol line sent to USB is invisible to the host and a diagnostic sent to the
link is a malformed command.

THREE THINGS THIS FILE REFUSES TO DO, each learned the hard way on this bench:

  * IT NEVER READS A CONVERTER ONCE.  The LTC2485 returns the conversion that
    ran under the PREVIOUS configuration, so a reading taken straight after a
    setpoint change straddles the step.  Every read is a group: one discard
    pass across all requested converters, one conversion wait, one collect
    pass.  Reading every converter before waiting is also what makes their
    conversions run in parallel, so a group costs ONE conversion rather than
    one per converter.
  * IT NEVER PINGS A CONVERTER.  A bare address probe ends in a STOP, and per
    the datasheet a STOP restarts the conversion - so pinging a converter
    consumes its result and starts a fresh 160 ms one.  A loop that pinged all
    four kept all four permanently busy and looked exactly like four absent
    parts.  Presence is established from the DAC and the EEPROM, which answer
    always.
  * IT NEVER TREATS A NACK AS ABSENT.  The datasheet is explicit: a converter
    addressed mid-conversion "generates a NAK signal indicating the conversion
    cycle is in progress".  A NACK means BUSY.
 **************************************************************************/

#include <WDT.h>
#include <FspTimer.h>   // the waveform's tick, wavegen.h

#include <smucal.h>
#include <smuio.h>

#define LINK        Serial2
#define LINK_BAUD   115200

// THE WATCHDOG, AND IT IS 10 SECONDS, NOT MINUTES.
//
// A sibling instrument on this bench holds its last output when its host goes
// quiet, deliberately, because for a plant lamp dark is worse than stale.
// HERE THAT IS INVERTED: a stuck bias cooks a device somebody owns.  So host
// silence means go safe, and quickly.  This reads as an oversight against that
// other choice, which is why it is written down - it is deliberate, the
// reasoning is the DUT, and it should not be "fixed".
#define IO_LINK_TIMEOUT_MS   10000UL

// The host pings every 2 s, so this is five missed pings rather than one
// unlucky one.

#define LINE_MAX     96
#define PING_MS      1000UL

// WHERE A REPLY GOES, and why this is a pointer rather than LINK everywhere.
//
// The protocol is accepted on the USB console as well as on the link, and a
// reply follows the question back to whichever side asked it.  That is not a
// debug convenience bolted on: it makes this half a COMPLETE INSTRUMENT ON ITS
// OWN, exercisable from a workstation with no host firmware present at all.
// Without it the only way to test a change here is to flash both chips and
// infer the slave's behavior from the web page - which is two unknowns and one
// observation.
//
// The USB console is also the ONLY place a free-text diagnostic may go.  A
// human-readable line sent to the link is a malformed command to the host; a
// protocol line sent to USB is invisible to it.  Note() therefore writes to
// gOut, which is correct for both callers, while the plain-English messages in
// setup() and the watchdog write to Serial explicitly.
static Print   *gOut = nullptr;

#include "linktx.h"   // every line for the host goes through gLinkTx

static char     gLine[LINE_MAX];
static uint8_t  gLineN   = 0;
static bool     gOver    = false;

static char     gUsbLine[LINE_MAX];
static uint8_t  gUsbN    = 0;
static bool     gUsbOver = false;

static uint32_t gLastHostMs = 0;
static bool     gEverHeard  = false;
static bool     gSafeByLease   = false;
static uint32_t gLoopMaxUs     = 0;

static uint32_t gGroupSeq = 0;
static uint32_t gLastPing = 0;

static uint8_t  gSlotMask  = 0;
static uint8_t  gSlotCount = 0;

static SmuCal   gCal[8];
static bool     gCalReal[8];       /* a real record, not the typicals */
static uint8_t  gCalState[8];      /* SMU_REC_*: blank, real, corrupt, unread */
static uint16_t gUnitId[8];        /* which board answered; 0 = unassigned */
static uint32_t gCalProv[8];       /* SMU_PROV_*: which fields were measured */
static uint8_t  gSafePend = 0;     /* slots whose safe writes are being retried */

// Live commanded state per slot, so a setpoint change can re-apply the whole
// register set atomically instead of poking one channel and leaving a window
// where a new voltage is live against an old limit.
// `by` records WHICH STREAM enabled this slot. `lease` is how long that stream
// said it would keep holding the output, and `expires` is when that promise
// runs out. See the watchdog in loop().
typedef struct {
  uint16_t v, hi, lo;
  bool     en, armed;
  uint8_t  by;
  uint32_t lease;      /* ms the owner asked for */
  uint32_t expires;    /* absolute millis() deadline */
} SlotState;
static SlotState gSt[8];

// A LEASE IS NOT A WATCHDOG, AND THIS FILE USED TO CALL IT ONE.
//
// They answer different questions and fail differently, so the names are worth
// keeping straight:
//
//   WATCHDOG - the supervisor fixes a timeout; the supervised party must keep
//     proving it is alive; SILENCE MEANS FAILURE.  It protects against a
//     process dying or hanging, and it fails closed on any hiccup, including
//     a healthy process that is merely busy.  Liveness flows upward.
//
//   LEASE - the HOLDER states a duration; the grantor enforces expiry;
//     SILENCE IS NORMAL until the term ends.  It protects against a resource
//     being held indefinitely, and it fails closed only at a deadline the
//     holder chose.  Intent flows downward.
//
// What follows is a lease.  The earlier design was a watchdog and was wrong
// for this job twice over: it obliged a silent ten-minute soak - the correct
// use - to emit traffic it did not need, and a process stuck in a loop fed it
// just as well as a working one.
//
// WHAT A LEASE CANNOT DO, and what a real watchdog would still be for: if
// THIS loop stops running, nothing here expires anything.  The lease is
// enforced by the same code that would have failed.  The RA4M1 has a hardware
// watchdog peripheral that would catch exactly that, and it is NOT yet used -
// the one place in this design where the name would be earned.
//
// THE LEASE ITSELF, AND WHY PETTING IS THE WRONG PRIMITIVE.
//
// The previous design inferred "somebody is watching" from "this stream said
// something recently", which obliged every tool to emit traffic it did not
// otherwise need - and a tool stuck in a loop emits that traffic perfectly
// while being just as absent as a dead one. Worse, a legitimate long soak is
// SUPPOSED to be silent: holding one bias for ten minutes is the measurement,
// not a fault, and a scheme that cannot tell those apart punishes the correct
// use.
//
// So the owner DECLARES a duration instead: `E <slot> 1 <hold_ms>`. The slave
// disables the output when that deadline passes, whatever anyone is doing. A
// ten minute study says ten minutes and then stays quiet with a clear
// conscience; a tool that dies takes its output down at a time IT chose rather
// than never.
//
// Any command from the owning stream renews the lease, so the host's ordinary
// chatter keeps its own outputs alive exactly as before and nothing had to
// change on that side.
//
// A CEILING, because a declared duration is only as safe as its largest
// possible typo: an extra zero on ten minutes is not a measurement anyone
// meant to run, and nothing on this bench needs a single uninterrupted hour.
#define IO_LEASE_DEFAULT_MS  IO_LINK_TIMEOUT_MS
#define IO_LEASE_MAX_MS      3600000UL

#define IO_STREAM_LINK 0
#define IO_STREAM_USB  1

// Last activity on each stream, kept separately.
//
// THEY USED TO BE ONE TIMER, AND THAT WAS THE BUG.  Any line from either side
// refreshed it, which read as "somebody is attended to this".  But the host
// heartbeats once a second forever, so a DUT biased from the USB console
// stayed biased after the tool driving it died - the timer was fresh, the
// operator was gone, and the watchdog's whole premise had quietly inverted.
// It measured "the host is alive" while claiming to measure "somebody is
// watching".  Found by an interrupted tool leaving a transistor at 0.26 W.
static uint32_t gLastRxMs[2] = { 0, 0 };
static bool     gEverRx[2]   = { false, false };

// AFTER the globals above, not with the other includes at the top: this
// header reads gSlotCount, gSlotMask, gSafeByLease and gSt to report what
// this half is actually doing, and an .ino is one translation unit so the
// declarations have to precede it.
#include "iowhoami.h"
#include "mcutemp.h"
#include "iomem.h"

/* ----------------------------------------------------------------- note --- */

static void note(const char *s) {
  // setup() runs discover() BEFORE it sets gOut, and discover() notes a
  // converter that refuses its configuration.  Without this, that note was a
  // null dereference at boot, waiting for the first converter to refuse.
  if (!gOut) return;
  gOut->print("! ");
  gOut->println(s);
}

/* ------------------------------------------------- converters that died --- */

// A CONVERTER THAT HAS STOPPED ANSWERING IS TRIED ONCE, NOT FOUR TIMES.
//
// Every converter call retries a full conversion apart, SMU_ADC_TRIES times:
// about 720 ms for one that never answers.  The temperature read makes four
// such calls per converter, so one dead converter held the loop for 3.24 s
// against the 2 s watchdog (outside review, measured by running smuio.h
// against a converter that never answers, 2026-12-23), and a whole dead
// card would hold even the ordinary group read for about 2.9 s.
//
// The watchdog contract in loop() - one refresh per pass, never inside work
// - is kept.  Instead, a converter that fails a whole retry series is marked
// dead here, and from then on gets ONE attempt per call, under a millisecond
// when it does not answer.  The first attempt that succeeds clears the mark.
// discover() runs before the watchdog starts, so a converter dead at power-on
// is marked before any verb can reach it; only one that dies while running
// pays the 720 ms, once.
//
// A dead converter's reading still goes out, with its rc set, so the host
// sees vok/iok false rather than a missing line.
static uint16_t gAdcDead = 0;        // bit 2*slot = voltage, 2*slot+1 = current

static inline uint16_t adcBit(uint8_t s, bool isI) {
  return (uint16_t)(1u << (2 * s + (isI ? 1 : 0)));
}
static inline uint8_t adcAddr(uint8_t s, bool isI) {
  return isI ? kSmuSlot[s].iadc : kSmuSlot[s].vadc;
}

static void adcMark(uint8_t s, bool isI, bool dead) {
  const uint16_t b = adcBit(s, isI);
  if (dead == ((gAdcDead & b) != 0)) return;
  if (dead) gAdcDead |= b; else gAdcDead &= (uint16_t)~b;
  char m[80];
  snprintf(m, sizeof(m), dead
           ? "slot %u %s converter not answering; trying it once per call"
           : "slot %u %s converter answering again",
           s, isI ? "current" : "voltage");
  note(m);
}

static void adcRead(uint8_t s, bool isI, SmuReading *out) {
  const uint8_t a = adcAddr(s, isI);
  if (!(gAdcDead & adcBit(s, isI))) {
    smuAdcReadNow(a, out);
    if (out->rc != SMU_RC_OK) adcMark(s, isI, true);
    return;
  }
  out->t_start = millis();
  out->ovr = false;
  out->code = 0;
  const uint8_t n = Wire.requestFrom(a, (uint8_t)4, (uint8_t)true);
  if (n == 4) {
    const uint8_t b0 = Wire.read(), b1 = Wire.read();
    const uint8_t b2 = Wire.read(), b3 = Wire.read();
    smuAdcDecode(b0, b1, b2, b3, out);
    adcMark(s, isI, false);
  } else {
    while (Wire.available()) Wire.read();
    out->rc = (n == 0) ? SMU_RC_TIMEOUT : SMU_RC_SHORT;
  }
  out->t_end = millis();
}

static bool adcConfig(uint8_t s, bool isI, uint8_t cfg) {
  const uint8_t a = adcAddr(s, isI);
  if (!(gAdcDead & adcBit(s, isI))) {
    const bool ok = smuAdcSetConfig(a, cfg);
    if (!ok) adcMark(s, isI, true);
    return ok;
  }
  Wire.beginTransmission(a);
  Wire.write(cfg);
  const bool ok = (Wire.endTransmission() == 0);
  if (ok) adcMark(s, isI, false);
  return ok;
}

/* ------------------------------------------------------------ discovery --- */

// Presence from the DAC and the EEPROM only.  See the file header for why a
// converter must not be probed.
static void discover(void) {
  gSlotMask = 0;
  gSlotCount = 0;

  for (uint8_t s = 0; s < 8; s++) {
    const bool dac = smuPing(kSmuSlot[s].dac);
    const bool eep = smuPing(kSmuSlot[s].eeprom);
    if (dac || eep) {
      gSlotMask |= (uint8_t)(1u << s);
      gSlotCount++;
    }
    gCalReal[s]  = false;
    gCalState[s] = SMU_REC_UNREAD;
    gUnitId[s]   = 0;
    gCalProv[s]  = 0;
    smuCalDefaults(&gCal[s]);
  }

  // Cal, and the converter configuration, for the slots that are there.
  for (uint8_t s = 0; s < 8; s++) {
    if (!(gSlotMask & (1u << s))) continue;

    gCalState[s] = smuCalReadState(s, &gCal[s], &gUnitId[s], &gCalProv[s]);
    gCalReal[s]  = (gCalState[s] == SMU_REC_REAL);

    // Configure each converter ONCE.  Every read afterwards is a continuous
    // read with no config byte, so there is no config write in the
    // measurement path and no NACK to retry around there.
    // Both, not ||: a short-circuit left the current converter unconfigured
    // whenever the voltage one refused.  adcConfig() marks a refuser dead,
    // before the watchdog starts.
    const bool vcfg = adcConfig(s, false, SMU_ADC_CFG);
    const bool icfg = adcConfig(s, true,  SMU_ADC_CFG);
    if (!vcfg || !icfg) {
      note("a converter would not take its configuration");
    }
  }
  delay(SMU_ADC_CONV_MS);
}

/* ---------------------------------------------------------------- apply --- */

static bool applySlot(uint8_t slot) {
  const SlotState *s = &gSt[slot];
  if (smuApply(slot, s->v, s->hi, s->lo, s->en) != 0) {
    note("DAC write failed");
    return false;
  }
  return true;
}

/* --------------------------------------------------------------- verbs  --- */

static void emitPing(void) {
  gOut->print("p ");
  gOut->print(millis());
  gOut->print(' ');
  gOut->print(gGroupSeq);
  gOut->print(' ');
  // state: 0 safe, 1 armed, 2 safe because the host went quiet.  The third is
  // distinct from the first on purpose - a slave that went safe on its own and
  // one that was never asked for anything look identical otherwise, and the
  // host needs to know which it is looking at.
  // Armed if ANY slot is enabled.  This looked at slots 0 and 1 only, so a
  // third card left on read as safe (outside review, 2026-12-23).
  bool anyEn = false;
  for (uint8_t s = 0; s < 8; s++) if (gSt[s].en) anyEn = true;
  gOut->print(gSafeByLease ? 2 : (anyEn ? 1 : 0));
  gOut->print(' ');
  gOut->println(gSlotMask);
}

static void emitInventory(void) {
  gOut->print("b ");
  gOut->print(gSlotCount);
  gOut->print(' ');
  gOut->println(gSlotMask);
}

static void emitCal(uint8_t slot) {
  if (slot >= 8) return;
  const SmuCal *c = &gCal[slot];

  // EVERY FLOAT AS ITS RAW BIT PATTERN IN HEX, via the shared helper.  Decimal
  // text cannot carry these: Arduino's print(f, n) is fixed-point, so
  // i_meas_lsb at -6.538718e-09 came out as -0.000000006539 - four significant
  // digits, a 76 ppm error on a current scale factor.  See smucal.h.
  char h[4][9];
  smuF32ToHex(c->v_src_lsb,   h[0]);
  smuF32ToHex(c->v_meas_lsb,  h[1]);
  smuF32ToHex(c->i_meas_lsb,  h[2]);
  smuF32ToHex(c->i_meas_rout, h[3]);

  gOut->print("c ");
  gOut->print(slot);                      gOut->print(' ');
  gOut->print(c->cal_key);                gOut->print(' ');
  gOut->print(h[0]);                      gOut->print(' ');
  gOut->print(c->v_meas_offset);          gOut->print(' ');
  gOut->print(h[1]);                      gOut->print(' ');
  gOut->print(h[2]);                      gOut->print(' ');
  gOut->print(h[3]);                      gOut->print(' ');
  gOut->print(c->i_meas_offset);          gOut->print(' ');
  gOut->print(smuCalSelfCheck(c));       gOut->print(' ');
  // Appended, so a host that stops after the check still parses the line.
  gOut->print(c->tdie_vadc_code);         gOut->print(' ');
  gOut->println(c->tdie_iadc_code);

  // u <slot> <state> <unit_id> <prov> - which board is at this slot, what
  // its record looked like (SMU_REC_* in shared/smuio.h), and which of its
  // fields were measured on this unit (SMU_PROV_* in smucalrec.h, in hex).
  // Its own line so the `c` line's shape is unchanged; a host that does not
  // know `u` drops it, and one that stops after unit_id still parses it.
  gOut->print("u ");
  gOut->print(slot);            gOut->print(' ');
  gOut->print(gCalState[slot]); gOut->print(' ');
  gOut->print(gUnitId[slot]);   gOut->print(' ');
  gOut->println(gCalProv[slot], HEX);
}

static void doSetpoint(uint8_t slot, float volts, float iSrc, float iSnk) {
  if (slot >= 8 || !(gSlotMask & (1u << slot))) {
    note("setpoint for a slot that is not present");
    return;
  }

  const SmuCal *c = &gCal[slot];
  const int32_t v  = smuCodeFromVolts(c, volts);
  const int32_t hi = smuCodeFromAmpsHi(c, iSrc);
  const int32_t lo = smuCodeFromAmpsLo(c, iSnk);

  // REFUSED, NOT CLAMPED.  A clamped setpoint is a different measurement
  // silently substituted for the one that was asked for, and the row it
  // produces carries the requested value in its command column.  The host
  // gets no echo and treats that as the failure it is.
  if (!smuCodeInRange(v) || !smuCodeInRange(hi) || !smuCodeInRange(lo)) {
    note("setpoint outside the DAC code range - refused, not clamped");
    return;
  }

  // NOT WHILE THIS SLOT'S SHUTDOWN IS BEING RETRIED.  Its `en` stays true to
  // mean "may still be live", and applySlot() writes `en` as commanded: an
  // `S` here re-enabled a card whose `E 0` had just been refused, as a stiff
  // source at its limit, until retrySafe() landed (code review, 2026-12-23).
  // Refused with no echo, which the host already treats as a failure.
  if (gSafePend & (1u << slot)) {
    note("setpoint refused: this slot's shutdown is still being retried");
    return;
  }

  gSt[slot].v  = (uint16_t)v;
  gSt[slot].hi = (uint16_t)hi;
  gSt[slot].lo = (uint16_t)lo;
  gSt[slot].armed = true;
  if (!applySlot(slot)) return;

  // Echo the CODES, so the host can assert they match what its own copy of
  // smucal.h predicts from the same SI value.  A mismatch means the two chips
  // disagree about calibration - the one failure this split introduces - and
  // it shows up on every setpoint rather than being discovered inside a curve.
  gOut->print("s ");
  gOut->print(slot);        gOut->print(' ');
  gOut->print(gSt[slot].v); gOut->print(' ');
  gOut->print(gSt[slot].hi); gOut->print(' ');
  gOut->println(gSt[slot].lo);
}

static void doEnable(uint8_t slot, bool on, uint32_t holdMs) {
  if (slot >= 8 || !(gSlotMask & (1u << slot))) return;

  // ENABLING WITHOUT A SETPOINT IS REFUSED.  The voltage register's reset
  // value is code 0x0000, which is not 0 V - it is a large negative output.
  // An enable that arrived before any S would push that into the DUT.
  if (on && !gSt[slot].armed) {
    note("enable refused: no setpoint has been applied to that slot yet");
    return;
  }

  // NOT WHILE THIS SLOT'S SHUTDOWN IS BEING RETRIED.  `S` was refused there
  // and `E 1` was not, so a card that had been driving 12 V at 40 mA, whose
  // disable was refused, came back on at 12 V and 40 mA when the bus
  // recovered: its new setpoint was refused, the enable applied the old one,
  // and the successful apply cleared the retry (outside review, 2026-12-23).
  // A disable is still allowed - it is one more attempt at the same thing.
  if (on && (gSafePend & (1u << slot))) {
    note("enable refused: this slot's shutdown is still being retried");
    return;
  }

  // A RECORD THAT IS THERE AND DOES NOT CHECK IS REFUSED.  Two boards set to
  // the same DIP position read that way, and so would be driven by one set of
  // DAC writes while one pair of converters fought over the bus.  Blank is
  // not refused: that is a board nobody calibrated, and it runs on typicals
  // with flag 0x0010 on every reading, as it always has.  See
  // smuCalReadState() in shared/smuio.h.
  if (on && gCalState[slot] == SMU_REC_CORRUPT) {
    note("enable refused: that slot's calibration record fails its check - "
         "two boards on one DIP setting read this way");
    return;
  }

  const bool was = gSt[slot].en;
  gSt[slot].en = on;
  // Remember who turned it on and until when.  The deadline is absolute, so
  // nothing has to keep track of elapsed time afterwards.
  if (on) {
    gSt[slot].by      = (gOut == (Print *)&gLinkTx) ? IO_STREAM_LINK : IO_STREAM_USB;
    gSt[slot].lease   = holdMs ? holdMs : IO_LEASE_DEFAULT_MS;
    gSt[slot].expires = millis() + gSt[slot].lease;
  } else {
    gSt[slot].lease = 0;
  }
  if (!applySlot(slot)) {
    // smuApply() stops before its update when a load is refused, so the
    // output is as it was.  For an enable that means still off.  For a
    // DISABLE it means possibly still on, so the safe writes are tried as
    // well, and the slot stays marked enabled unless they are acknowledged.
    if (on) {
      gSt[slot].en = was;
    } else if (smuSafeSlot(slot)) {
      gSt[slot].en = false;
      note("disable: the apply was refused; the safe writes were acknowledged");
    } else {
      gSt[slot].en = true;
      gSafePend |= (uint8_t)(1u << slot);    // retrySafe() keeps at it
      note("DISABLE NOT ACKNOWLEDGED: that output may still be live; retrying");
    }
    return;
  }
  // An apply that landed supersedes any safe still being retried on this
  // slot: an enable is a deliberate new state, and a disable just succeeded.
  gSafePend &= (uint8_t)~(1u << slot);

  gOut->print("e ");
  gOut->print(slot); gOut->print(' ');
  gOut->println(on ? 1 : 0);
}

static void emitReading(uint8_t slot, const SmuReading *v, const SmuReading *i,
                        uint32_t t0, uint32_t t1) {
  const SmuCal *c = &gCal[slot];
  const bool vok = (v->rc == SMU_RC_OK) && !v->ovr;
  const bool iok = (i->rc == SMU_RC_OK) && !i->ovr;

  // THE CROSS-COUPLING IS NOT OPTIONAL AND CANNOT BE FORGOTTEN:
  // smuAmpsFromCode() takes the paired voltage code as a required argument, so
  // there is no way to convert a current code without it.  The current channel
  // reads the shunt plus whatever the feedback and sense dividers push through
  // it, which is a function of the output voltage.
  const float volts = smuVoltsFromCode(c, v->code);
  const float amps  = smuAmpsFromCode(c, i->code, v->code);

  // Overrange is reported as a FLAG, never as a clipped number.  A saturating
  // transistor produces the sentinel routinely and clipping it to full scale
  // would draw a plausible flat top that is pure fiction.
  uint16_t flags = 0;
  if (v->ovr)                  flags |= 0x0001;
  if (i->ovr)                  flags |= 0x0002;
  if (v->rc == SMU_RC_ALLONES) flags |= 0x0004;
  if (i->rc == SMU_RC_ALLONES) flags |= 0x0008;
  if (!gCalReal[slot])         flags |= 0x0010;   /* typicals, not this board */

  gOut->print("r ");
  gOut->print(slot);        gOut->print(' ');
  gOut->print(v->code);     gOut->print(' ');
  gOut->print(i->code);     gOut->print(' ');
  gOut->print(volts, 7);    gOut->print(' ');
  gOut->print(amps, 10);    gOut->print(' ');
  gOut->print(vok ? 1 : 0); gOut->print(' ');
  gOut->print(iok ? 1 : 0); gOut->print(' ');
  gOut->print(flags);       gOut->print(' ');
  gOut->print(t0);          gOut->print(' ');
  gOut->println(t1);
}

// THE GROUP READ.  One discard pass across every requested converter, one
// conversion wait, one collect pass.  See the file header.
static void doGroupRead(uint8_t mask) {
  mask &= gSlotMask;
  if (!mask) {
    note("group read for no present slot");
    gOut->print("rr "); gOut->print(gGroupSeq);
    gOut->print(" 0 0"); gOut->println();
    return;
  }

  const uint32_t tStart = millis();

  // Discard pass.  Every converter is read before anything waits, which is
  // what puts their conversions in parallel.
  SmuReading junk;
  for (uint8_t s = 0; s < 8; s++) {
    if (!(mask & (1u << s))) continue;
    adcRead(s, false, &junk);
    adcRead(s, true,  &junk);
  }

  delay(SMU_ADC_CONV_MS);

  // Collect pass.  Both timestamps per slot are reported so the host can
  // publish the real skew instead of assuming the windows coincide.
  uint8_t n = 0;
  for (uint8_t s = 0; s < 8; s++) {
    if (!(mask & (1u << s))) continue;

    SmuReading v, i;
    const uint32_t t0 = millis();
    adcRead(s, false, &v);
    adcRead(s, true,  &i);
    const uint32_t t1 = millis();

    if (v.rc != SMU_RC_OK || i.rc != SMU_RC_OK) {
      // A partial transfer leaves a converter with no conversion running, and
      // it then NACKs for ever because it has no result to give.  Waiting
      // cannot clear that; only a bare continuous read can, which is what
      // smuAdcRecover() is.
      if (v.rc != SMU_RC_OK) smuAdcRecover(kSmuSlot[s].vadc);
      if (i.rc != SMU_RC_OK) smuAdcRecover(kSmuSlot[s].iadc);
    }

    emitReading(s, &v, &i, t0, t1);
    n++;
  }

  // THE TERMINATOR, and the only thing that advances the sequence.  A group is
  // several lines; without a terminator a half-arrived group looks complete.
  gGroupSeq++;
  gOut->print("rr ");
  gOut->print(gGroupSeq);  gOut->print(' ');
  gOut->print(millis() - tStart); gOut->print(' ');
  gOut->println(n);
}

// ---------------------------------------------------------------------------
// Tm - the converters' own die temperature.
//
// FOUR SENSORS, one inside each LTC2485, and they are the ones drift
// attribution actually wants: a temperature taken inside the part doing the
// conversion, not from another chip on another board.
//
// CODES ARE REPORTED, NOT DEGREES, and that is deliberate.  The datasheet's
// conversion is T_K = R_SDA * V_REF / SLOPE with R_SDA the code normalized to
// full scale - and it also gives the ratio form, T_C = (R/R0)*(T0+273) - 273,
// which needs no reference value at all.  Both need R0: one code taken once at
// a known temperature.  THESE BOARDS' EEPROMS ARE BLANK, all 256 bytes 0xFF,
// so there is no R0 for either of them.  Converting anyway would mean
// borrowing another unit's PTAT initial value - the exact error the one-time
// calibration exists to remove - or guessing the full-scale convention, which
// is not established here either.  A code is the measurement; a degree would
// be a plausible-looking figure, and this project does not emit those.
//
// What a code is immediately good for is the trend, which is the whole point:
// T is proportional to the code, so a ratio of two codes is a temperature
// ratio with no calibration whatever.
//
// COST: four conversion windows, about 0.75 s for two slots.  Meant for
// anchors, not for every point.
// ---------------------------------------------------------------------------
static void doTempRead(uint8_t mask) {
  mask &= gSlotMask;
  if (!mask) {
    note("temp read for no present slot");
    mtReport(gOut);     // this chip's own sensor needs no slot
    gOut->print("rr "); gOut->print(gGroupSeq);
    gOut->print(" 0 0"); gOut->println();
    return;
  }

  const uint32_t tStart = millis();
  SmuReading junk;

  // Pass 1: every requested converter into temperature mode.  A valid write
  // ends in a STOP and the datasheet says a STOP after a valid write starts a
  // conversion - so this pass starts them all in parallel, the group read's
  // trick applied to a mode change rather than to a read.
  //
  // `entered` records which converters took the temperature configuration,
  // because pass 3 must put exactly those back.  One that refused it never
  // left normal mode, and a dead one (see adcRead) costs one attempt here
  // rather than a retry series.
  uint16_t entered = 0;
  for (uint8_t s = 0; s < 8; s++) {
    if (!(mask & (1u << s))) continue;
    if (adcConfig(s, false, SMU_ADC_CFG_TEMP)) entered |= adcBit(s, false);
    if (adcConfig(s, true,  SMU_ADC_CFG_TEMP)) entered |= adcBit(s, true);
  }

  delay(SMU_ADC_CONV_MS);

  uint8_t n = 0;
  for (uint8_t s = 0; s < 8; s++) {
    if (!(mask & (1u << s))) continue;

    SmuReading v, i;
    adcRead(s, false, &v);
    adcRead(s, true,  &i);
    if (v.rc != SMU_RC_OK) smuAdcRecover(kSmuSlot[s].vadc);
    if (i.rc != SMU_RC_OK) smuAdcRecover(kSmuSlot[s].iadc);

    // THE VALUE IS THE CHECK, NOT THE STATUS.  A mode that failed to engage
    // returns rc=0 and an ordinary conversion; only the magnitude can tell.
    const bool vok = (v.rc == SMU_RC_OK) && !v.ovr &&
                     v.code > SMU_ADC_TEMP_CODE_MIN &&
                     v.code < SMU_ADC_TEMP_CODE_MAX;
    const bool iok = (i.rc == SMU_RC_OK) && !i.ovr &&
                     i.code > SMU_ADC_TEMP_CODE_MIN &&
                     i.code < SMU_ADC_TEMP_CODE_MAX;

    gOut->print("rt ");
    gOut->print(s);         gOut->print(' ');
    gOut->print(v.code);    gOut->print(' ');
    gOut->print(i.code);    gOut->print(' ');
    gOut->print(v.rc);      gOut->print(' ');
    gOut->print(i.rc);      gOut->print(' ');
    gOut->print(vok ? 1 : 0); gOut->print(' ');
    gOut->println(iok ? 1 : 0);
    n++;
  }

  // Pass 3: restore normal mode.  Reading all 32 bits started ANOTHER
  // temperature conversion, so every converter is busy right now and this
  // write will NACK; smuAdcSetConfig retries a conversion apart until it
  // lands, which is why it must not be a tight loop.
  //
  // EVERY CONVERTER THAT ENTERED TEMPERATURE MODE GETS THE FULL RETRY HERE,
  // even one marked dead since pass 1.  The single attempt adcConfig() gives a
  // dead converter would NACK on one that is merely busy, and a converter
  // left in temperature mode reads as a believable voltage (see pass 4) - so
  // the time saving is not taken where it could leave that behind.  A
  // converter that dies between pass 1 and here can therefore still cost a
  // full series in each pass; only one that is dead before the read starts
  // is cheap.
  for (uint8_t s = 0; s < 8; s++) {
    if (!(mask & (1u << s))) continue;
    for (uint8_t isI = 0; isI < 2; isI++) {
      if (!(entered & adcBit(s, isI))) continue;
      if (!smuAdcSetConfig(adcAddr(s, isI), SMU_ADC_CFG)) {
        adcMark(s, isI, true);
        note("a converter may still be in temperature mode");
      }
    }
  }

  delay(SMU_ADC_CONV_MS);

  // Pass 4: FLUSH, and it is not optional.  Leaving a temperature frame in an
  // output register means the next reader that skips its discard pass decodes
  // ~2.27e6 as a voltage - about +4.9 V, an entirely believable number on a
  // 12 V instrument.  That is the frozen-plausible-reading failure wearing a
  // new hat, so the temperature is consumed here rather than left lying about.
  for (uint8_t s = 0; s < 8; s++) {
    if (!(mask & (1u << s))) continue;
    adcRead(s, false, &junk);
    adcRead(s, true,  &junk);
  }

  // This chip's own die sensor, inside the same group so it arrives with
  // the converter temperatures and before the terminator.  See mcutemp.h.
  mtReport(gOut);

  gGroupSeq++;
  gOut->print("rr ");
  gOut->print(gGroupSeq);  gOut->print(' ');
  gOut->print(millis() - tStart); gOut->print(' ');
  gOut->println(n);
}

static void waveHalt(void);      // wavegen.h, included below the parsers

// SAFE EVERY SLOT AND RECORD WHAT ACTUALLY HAPPENED, for every caller that
// takes the outputs down.  They all used to clear every enable flag after
// smuSafeAll() whatever it achieved, so a disable the DAC refused was
// recorded as off while the output stayed live (outside review,
// 2026-12-23).  A present slot whose writes were not all acknowledged now
// stays marked enabled - so the ping reports it armed - and is named in a
// note.  Absent slots never acknowledge and are masked out.
//
// THE HOST IS TOLD, EVERY TIME, AND THE FAILURE IS RETRIED.  Every caller
// used to report its own outcome, or none: the lease path sent no `x` at all,
// so the host kept believing the outputs were on and a sweep went on
// recording at the disabled-output voltage, and `x` went out whether or not
// the DAC had acknowledged (outside review, 2026-12-23).  So this sends
//
//   x <mask>     mask = present slots whose safe writes were NOT all
//                acknowledged, in decimal; 0 means every output is off
//
// to the host whoever asked, then the warning note LAST, so a caller's own
// note after it cannot be the only one the host keeps.  The unacknowledged
// slots go into gSafePend, which retrySafe() works on from loop() until each
// is acknowledged.

// A note for the host whoever is talking: loop()'s own warnings belong to
// nobody's command, so they go to the link rather than to gOut.
static void noteHost(const char *s) {
  gLinkTx.print("! ");
  gLinkTx.println(s);
}

static void safeWarn(uint8_t bad) {
  char m[112];
  snprintf(m, sizeof(m), "SAFE NOT ACKNOWLEDGED by slot mask 0x%02X: "
           "those outputs may still be live; retrying", bad);
  if (gOut != (Print *)&gLinkTx) { gOut->print("! "); gOut->println(m); }
  gLinkTx.print("! ");
  gLinkTx.println(m);
}

static uint8_t safeAllRecorded(void) {
  const uint8_t bad = smuSafeAll() & gSlotMask;
  for (uint8_t s = 0; s < 8; s++) gSt[s].en = (bad & (1u << s)) != 0;
  gSafePend = bad;
  if (gOut != (Print *)&gLinkTx) { gOut->print("x "); gOut->println(bad); }
  gLinkTx.print("x ");
  gLinkTx.println(bad);
  if (bad) safeWarn(bad);
  return bad;
}

// A REFUSED SHUTDOWN IS RETRIED UNTIL IT IS ACKNOWLEDGED.  Each slot left in
// gSafePend gets its three safe writes again every SAFE_RETRY_MS.  The bus
// fault that refused them is usually transient, and before this an output
// whose disable was refused stayed live indefinitely after the bus recovered
// (outside review, 20 s in simulation).  Each recovery is reported with an
// `e <slot> 0` echo, which clears that slot in the host's enable mask.
#define SAFE_RETRY_MS 50UL

static void retrySafe(uint32_t now) {
  static uint32_t last = 0, lastWarn = 0;
  if (!gSafePend) { lastWarn = 0; return; }
  if ((uint32_t)(now - last) < SAFE_RETRY_MS) return;
  last = now;
  // SAID AGAIN EVERY 60 s while it holds.  The warning was sent once, and the
  // host keeps only the latest note, so any later note made an output that
  // might still be live look settled (code review, 2026-12-23).
  if (lastWarn && (uint32_t)(now - lastWarn) >= 60000UL) {
    char m[80];
    snprintf(m, sizeof(m), "SAFE STILL NOT ACKNOWLEDGED by slot mask 0x%02X; "
             "retrying", (unsigned)gSafePend);
    noteHost(m);
    lastWarn = now;
  }
  if (!lastWarn) lastWarn = now ? now : 1;
  for (uint8_t s = 0; s < 8; s++) {
    const uint8_t bit = (uint8_t)(1u << s);
    if (!(gSafePend & bit)) continue;
    if (!smuSafeSlot(s)) continue;
    gSafePend &= (uint8_t)~bit;
    gSt[s].en = false;
    gLinkTx.print("e "); gLinkTx.print(s); gLinkTx.println(" 0");
    char m[72];
    snprintf(m, sizeof(m), "slot %u safe writes acknowledged on retry", s);
    gLinkTx.print("! ");
    gLinkTx.println(m);
  }
}

static void doSafeAll(const char *why) {
  waveHalt();
  if (why) note(why);
  safeAllRecorded();
}

/* ---------------------------------------------------------------- parse --- */

static char *nextTok(char **cur) {
  char *s = *cur;
  while (*s == ' ') s++;
  if (!*s) { *cur = s; return nullptr; }
  char *start = s;
  while (*s && *s != ' ') s++;
  if (*s) { *s = '\0'; s++; }
  *cur = s;
  return start;
}

static bool tokLong(char **cur, long *out) {
  char *t = nextTok(cur);
  if (!t) return false;
  char *end = nullptr;
  const long v = strtol(t, &end, 10);
  if (end == t || (end && *end)) return false;
  *out = v;
  return true;
}

static bool tokFloat(char **cur, float *out) {
  char *t = nextTok(cur);
  if (!t) return false;
  char *end = nullptr;
  const double v = strtod(t, &end);
  if (end == t || (end && *end)) return false;
  // NaN and infinity refused here rather than carried into a code conversion.
  // smuCodeFromVolts() of a NaN is an undefined int32_t that may well pass a
  // range check, and the DAC would then be written with it.
  if (isnan(v) || isinf(v)) return false;
  *out = (float)v;
  return true;
}

// Bytes as upper-case hex, two digits each, no separator.
//
// UPPER CASE AND ZERO PADDED, both load-bearing: a decoder that split on byte
// boundaries would mis-frame every byte after a single-digit one, so the width
// is fixed rather than minimal.  Same reasoning as smuF32ToHex().
static void emitHex(const uint8_t *b, uint8_t n) {
  static const char kHex[] = "0123456789ABCDEF";
  for (uint8_t i = 0; i < n; i++) {
    gOut->write(kHex[(b[i] >> 4) & 0xF]);
    gOut->write(kHex[b[i] & 0xF]);
  }
}

// Parse upper or lower case hex into bytes.  STRICT: an odd number of digits,
// a non-hex character, or more than `cap` bytes is a refusal, never a partial
// parse.  A partial parse here would write half a calibration record.
static bool parseHex(const char *s, uint8_t *out, uint8_t cap, uint8_t *nOut) {
  uint8_t n = 0;
  while (*s) {
    const char hi = s[0], lo = s[1];
    if (!lo) return false;                      /* odd digit count */
    int8_t h = -1, l = -1;
    for (uint8_t k = 0; k < 16; k++) {
      const char c = "0123456789ABCDEF"[k];
      const char d = "0123456789abcdef"[k];
      if (hi == c || hi == d) h = (int8_t)k;
      if (lo == c || lo == d) l = (int8_t)k;
    }
    if (h < 0 || l < 0) return false;
    if (n >= cap) return false;
    out[n++] = (uint8_t)((h << 4) | l);
    s += 2;
  }
  if (nOut) *nOut = n;
  return n > 0;
}

// After the parsers it calls and before handleLine(), which dispatches to it.
#include "wavegen.h"

static void handleLine(char *s) {
  size_t n = strlen(s);
  while (n && (s[n - 1] == '\r' || s[n - 1] == ' ')) s[--n] = '\0';
  if (!n) return;

  // ANY line from either side is proof of life, including one this slave does
  // not recognize, and including one typed at the USB console.
  //
  // Counting the console deliberately: the watchdog exists so an UNATTENDED
  // DUT is not left biased when the host dies, and somebody driving the
  // protocol by hand is the definition of attended.  Letting it fire under an
  // operator's fingers would disable an output mid-experiment, which is the
  // failure mode this instrument least wants - and it would look like a fault
  // rather than a policy.
  gLastHostMs = millis();
  gEverHeard  = true;

  // Per-stream too.  gOut was set to the asking stream before this call.
  const uint8_t from = (gOut == (Print *)&gLinkTx) ? IO_STREAM_LINK : IO_STREAM_USB;
  gLastRxMs[from] = gLastHostMs;
  gEverRx[from]   = true;

  // ANY command from the owner renews that owner's leases.  This is what lets
  // the host keep its sweeps alive without knowing leases exist, and it is why
  // the change is invisible to every tool written before it.
  for (uint8_t s = 0; s < 8; s++) {
    if (gSt[s].en && gSt[s].by == from && gSt[s].lease) {
      gSt[s].expires = gLastHostMs + gSt[s].lease;
    }
  }

  char *cur = s;
  const char *verb = nextTok(&cur);
  if (!verb) return;

  // A RUNNING WAVE OWNS THE BUS.  Anything that would use it is refused by
  // name rather than queued: a converter read would stall the wave for its
  // whole conversion, and a setpoint on the driven card would fight it.
  if (waveOn() && !waveVerbAllowed(verb)) {
    note("refused: a waveform is running; AX stops it");
    return;
  }
  // A refused start still answers with an `a` line, so the host is told
  // it is not running rather than left to time out.
  if (!strcmp(verb, "A"))  { waveStart(&cur); if (!waveOn()) waveStatus(); return; }
  if (!strcmp(verb, "AX")) { waveStop();      return; }
  if (!strcmp(verb, "A?")) { waveStatus();    return; }

  if (!strcmp(verb, "P?")) { emitPing(); return; }

  // IDENTITY.  `W?` alone answers in this image's major; `W? <n>` negotiates,
  // and a major this image cannot emit gets the preamble and stops - which is
  // a successful read, not an error.  Try `W? 9999`.
  //
  // It answers on whichever stream asked, so the same report reaches the host
  // over the link and a person over USB without a second code path.  Ungated:
  // identity is a claim anything on the wire could make, so there is nothing
  // in it to protect - and this half holds no token to gate it with anyway.
  if (!strcmp(verb, "W?")) {
    const char *m = nextTok(&cur);
    iowhoReport(gOut, m ? atoi(m) : WHOAMI_CORE_MAJOR);
    return;
  }

  if (!strcmp(verb, "B?")) {
    // Re-run discovery rather than answering from cache.  The host asks for
    // this on its own boot and on detecting this slave's reboot, which are
    // exactly the moments when a cached answer could be from before a board
    // was plugged in.
    discover();
    emitInventory();
    return;
  }

  if (!strcmp(verb, "C?")) {
    long slot = 0;
    if (!tokLong(&cur, &slot) || slot < 0 || slot > 7) return;
    if (!(gSlotMask & (1u << (uint8_t)slot))) return;   /* silence, not a lie */
    emitCal((uint8_t)slot);
    return;
  }

  // G <slot> <off> <len>   raw EEPROM read, no interpretation
  //
  // Separate from C? on purpose: C? answers with a DECODED cal record and
  // falls back to typicals when none is found, which is right for the host's
  // conversions and useless for calibration work.  Writing a record requires
  // seeing the actual bytes, including the ones that are not a valid record.
  if (!strcmp(verb, "G")) {
    long slot = 0, off = 0, len = 0;
    if (!tokLong(&cur, &slot) || !tokLong(&cur, &off) || !tokLong(&cur, &len)) {
      note("G: want <slot> <off> <len>");
      return;
    }
    if (slot < 0 || slot > 7 || !(gSlotMask & (1u << (uint8_t)slot))) {
      note("G: no such slot");
      return;
    }
    if (off < 0 || len < 1 || len > SMU_EE_PAGE || off + len > 256) {
      note("G: range; len is at most one page");
      return;
    }
    uint8_t buf[SMU_EE_PAGE];
    if (!smuEepromRead(kSmuSlot[slot].eeprom, (uint8_t)off, buf,
                       (uint8_t)len)) {
      note("G: read failed");
      return;
    }
    gOut->print("g ");
    gOut->print(slot);  gOut->print(' ');
    gOut->print(off);   gOut->print(' ');
    gOut->print(len);   gOut->print(' ');
    emitHex(buf, (uint8_t)len);
    gOut->println();
    return;
  }

  // W <slot> <off> <hex>   write one page, returning what was there before
  //
  // ONE PAGE PER COMMAND, because the 24LC025 wraps a write within its 16-byte
  // page instead of spilling into the next one - a 32-byte write at 0x00 would
  // leave the first half holding the second half's bytes and report success.
  // Refusing anything unaligned or longer makes that unreachable rather than
  // merely documented.  LINE_MAX is 96, which also would not hold more.
  //
  // REFUSED WHILE ANY OUTPUT IS ENABLED.  Calibration is not something to do
  // while a DUT is biased: the write blocks the I2C bus for milliseconds at a
  // time and the record being changed is the one the next conversion will use.
  if (!strcmp(verb, "W")) {
    long slot = 0, off = 0;
    if (!tokLong(&cur, &slot) || !tokLong(&cur, &off)) {
      note("W: want <slot> <off> <hex>");
      return;
    }
    if (slot < 0 || slot > 7 || !(gSlotMask & (1u << (uint8_t)slot))) {
      note("W: no such slot");
      return;
    }
    for (uint8_t s = 0; s < 8; s++) {
      if ((gSlotMask & (1u << s)) && gSt[s].en) {
        note("W refused: an output is enabled");
        return;
      }
    }
    const char *hex = nextTok(&cur);
    uint8_t data[SMU_EE_PAGE];
    uint8_t n = 0;
    if (!hex || !parseHex(hex, data, SMU_EE_PAGE, &n) || !n) {
      note("W: bad hex payload");
      return;
    }
    if (!smuEepromWritable((uint8_t)off, n)) {
      note("W refused: not a writable page (0x50..0xAF is protected)");
      return;
    }

    uint8_t before[SMU_EE_PAGE], after[SMU_EE_PAGE];
    const bool okw = smuEepromWrite(kSmuSlot[slot].eeprom, (uint8_t)off,
                                    data, n, before, after);

    // The PRIOR contents go out first and unconditionally.  If the write
    // succeeded this is the only copy of what it replaced; if it failed this
    // is what is still in there.
    gOut->print("w- ");
    gOut->print(slot); gOut->print(' ');
    gOut->print(off);  gOut->print(' ');
    emitHex(before, n);
    gOut->println();

    gOut->print("w+ ");
    gOut->print(slot); gOut->print(' ');
    gOut->print(off);  gOut->print(' ');
    emitHex(after, n);
    gOut->println();

    gOut->print("w ");
    gOut->print(slot); gOut->print(' ');
    gOut->print(off);  gOut->print(' ');
    gOut->print(n);    gOut->print(' ');
    gOut->println(okw ? 1 : 0);
    return;
  }

  if (!strcmp(verb, "S")) {
    long slot = 0;
    float v = 0, hi = 0, lo = 0;
    if (!tokLong(&cur, &slot))  { note("S: bad slot");  return; }
    if (!tokFloat(&cur, &v))    { note("S: bad volts"); return; }
    if (!tokFloat(&cur, &hi))   { note("S: bad isrc");  return; }
    if (!tokFloat(&cur, &lo))   { note("S: bad isnk");  return; }
    if (slot < 0 || slot > 7)   { note("S: slot range"); return; }
    gSafeByLease = false;
    doSetpoint((uint8_t)slot, v, hi, lo);
    return;
  }

  // E <slot> <0|1> [hold_ms]
  //
  // hold_ms is how long the caller promises to keep this output under
  // supervision. Omitted, it is the old 10 s, so the host and every existing
  // tool behave exactly as before. A long study states its real duration and
  // then does not have to say anything else.
  if (!strcmp(verb, "E")) {
    long slot = 0, on = 0, hold = 0;
    if (!tokLong(&cur, &slot) || !tokLong(&cur, &on)) return;
    if (slot < 0 || slot > 7) return;
    const bool gotHold = tokLong(&cur, &hold);
    if (gotHold && (hold < 0 || (uint32_t)hold > IO_LEASE_MAX_MS)) {
      note("E refused: hold_ms outside 0..3600000");
      return;
    }
    gSafeByLease = false;
    doEnable((uint8_t)slot, on != 0,
             gotHold ? (uint32_t)hold : IO_LEASE_DEFAULT_MS);
    return;
  }

  // WDTEST 48879 - hang this loop on purpose, to watch the watchdog reset it.
  //
  // KEPT PERMANENTLY, not removed after one use.  A watchdog that has never
  // been seen to fire has not been tested, and the only way to see this one
  // fire is to stop the loop - which nothing else in the protocol can do.
  // Without this verb the control would be unfalsifiable forever after.
  //
  // The magic number is there so it cannot be reached by a typo or a garbled
  // line.  Beyond that it needs no guard, and this is the pleasing part: the
  // verb is only dangerous if the watchdog is broken, and if the watchdog is
  // broken that is exactly what everyone needs to find out.  Working, it
  // costs one reset and lands in smuSafeAll().
  if (!strcmp(verb, "WDTEST")) {
    long magic = 0;
    if (!tokLong(&cur, &magic) || magic != 48879L) {
      note("WDTEST: wrong magic; refusing to hang deliberately");
      return;
    }
    Serial.println(F("# WDTEST: hanging on purpose; the watchdog should "
                     "reset this board within its timeout"));
    Serial.flush();
    for (;;) { /* no refresh here: that is the point */ }
  }

  if (!strcmp(verb, "R")) {
    long mask = 0;
    if (!tokLong(&cur, &mask) || mask < 0 || mask > 0xFF) return;
    doGroupRead((uint8_t)mask);
    return;
  }

  // Tm <slotmask> - the converters' own die temperature.  Same group shape as
  // R, same terminator, so a half-arrived reply cannot look complete.  It
  // touches no DAC register and changes no setpoint: a temperature read cannot
  // move an output.
  if (!strcmp(verb, "Tm")) {
    long mask = 0;
    if (!tokLong(&cur, &mask) || mask < 0 || mask > 0xFF) return;
    doTempRead((uint8_t)mask);
    return;
  }

  if (!strcmp(verb, "X")) {
    gSafeByLease = false;
    doSafeAll(nullptr);
    return;
  }

  // A human-readable status block.  NOT part of the protocol the host speaks -
  // it exists so this half can be interrogated from a workstation with no host
  // firmware present, which is the difference between testing one unknown and
  // testing two.  Every line is prefixed '#' so that if it is ever triggered
  // on the link it is a comment there rather than a malformed verb.
  if (!strcmp(verb, "?")) {
    gOut->print(F("# slots=0x"));   gOut->println(gSlotMask, HEX);
    gOut->print(F("# count="));     gOut->println(gSlotCount);
    gOut->print(F("# uptime_ms=")); gOut->println(millis());
    memReport(gOut);
    gOut->print(F("# group_seq=")); gOut->println(gGroupSeq);
    gOut->print(F("# heard_host="));gOut->print(gEverHeard ? 1 : 0);
    gOut->print(F(" ms_since="));   gOut->println(millis() - gLastHostMs);
    gOut->print(F("# quiet_link_ms=")); gOut->print(gEverRx[IO_STREAM_LINK] ? (millis()-gLastRxMs[IO_STREAM_LINK]) : 0UL);
    gOut->print(F(" quiet_usb_ms="));   gOut->println(gEverRx[IO_STREAM_USB] ? (millis()-gLastRxMs[IO_STREAM_USB]) : 0UL);
    // Every enabled output says how long it has left.  An output with no
    // stated expiry is the thing this design does not allow, so there is
    // always a number here.
    for (uint8_t s = 0; s < 8; s++) {
      if (!(gSlotMask & (1u << s)) || !gSt[s].en) continue;
      // "# lease", NOT a second kind of "# slot" line.  Two line types sharing
      // a prefix is how a parser that stops at its first match silently reads
      // the wrong one - which happened to this project's own lease test
      // within minutes of the line being added.
      gOut->print(F("# lease "));        gOut->print(s);
      gOut->print(F(" owner="));         gOut->print(gSt[s].by == IO_STREAM_USB ? "usb" : "link");
      gOut->print(F(" lease_ms="));      gOut->print(gSt[s].lease);
      gOut->print(F(" remaining_ms="));  gOut->println((int32_t)(gSt[s].expires - millis()));
    }
    gOut->print(F("# safe_by_lease=")); gOut->println(gSafeByLease ? 1 : 0);
    gOut->print(F("# loop_max_us=")); gOut->print(gLoopMaxUs);
    gOut->print(F(" wdt_ms=")); gOut->println(WDT.getTimeout());
    for (uint8_t s = 0; s < 8; s++) {
      if (!(gSlotMask & (1u << s))) continue;
      gOut->print(F("# slot ")); gOut->print(s);
      gOut->print(F(" dac=0x"));    gOut->print(kSmuSlot[s].dac, HEX);
      gOut->print(F(" vadc=0x"));   gOut->print(kSmuSlot[s].vadc, HEX);
      gOut->print(F(" iadc=0x"));   gOut->print(kSmuSlot[s].iadc, HEX);
      gOut->print(F(" eeprom=0x")); gOut->print(kSmuSlot[s].eeprom, HEX);
      // cal_real distinguishes a record read off THIS board from the
      // reference typicals.  Typicals give a plausible curve that is wrong by
      // a scale factor, so which one is in use is the first thing to know
      // about any number this slave reports.
      gOut->print(F(" cal_real=")); gOut->print(gCalReal[s] ? 1 : 0);
      gOut->print(F(" rec="));      gOut->print(gCalState[s]);
      gOut->print(F(" unit_id="));  gOut->print(gUnitId[s]);
      gOut->print(F(" cal_key="));  gOut->print(gCal[s].cal_key);
      gOut->print(F(" selfcheck=")); gOut->print(smuCalSelfCheck(&gCal[s]));
      gOut->print(F(" armed="));    gOut->print(gSt[s].armed ? 1 : 0);
      gOut->print(F(" en="));       gOut->println(gSt[s].en ? 1 : 0);
    }
    return;
  }

  // Anything else is dropped in silence.  The host's own startup prints a
  // READY line onto this UART, and answering unrecognized lines would have
  // the two sides generating traffic at each other for ever.
}

// One reader, two sources.  Each keeps its own buffer, because the two streams
// interleave freely and a shared buffer would splice half a console line into
// the middle of a host command - producing a line that may well still parse.
static void pumpOne(Stream &in, Print &out, char *buf, uint8_t cap,
                    uint8_t *n, bool *over) {
  while (in.available()) {
    const int ch = in.read();
    if (ch < 0) break;

    if (ch == '\n' || ch == '\r') {
      if (!*n && !*over) continue;          // bare CR of a CRLF, or a blank
      if (*over) {
        // An overlong line is DISCARDED WHOLE.  Truncating it would often
        // leave a line that still parses - an S with its limits missing, say -
        // and every check downstream would pass on a setpoint nobody sent.
        *over = false;
        *n = 0;
        gOut = &out;
        note("overlong line discarded");
        continue;
      }
      buf[*n] = '\0';
      // The reply follows the question home.  Set for the whole of
      // handleLine(), because a verb may emit several lines - a group read
      // emits one per slot and then its terminator - and they must all land on
      // the same side.
      gOut = &out;
      if (gW.on) gW.rxLines++;     // what the host asked for during a wave
      handleLine(buf);
      *n = 0;
      continue;
    }

    if (*n + 1 >= cap) { *over = true; continue; }
    buf[(*n)++] = (char)ch;
  }
}

static void pumpLink(void) {
  pumpOne(LINK,   gLinkTx, gLine,    (uint8_t)sizeof(gLine),    &gLineN, &gOver);
  pumpOne(Serial, Serial, gUsbLine, (uint8_t)sizeof(gUsbLine), &gUsbN,  &gUsbOver);
}

/* ----------------------------------------------------------------- main --- */

// setup() and loop() are at the end of the file: setup() moves the sketch
// onto its own 4 KB stack and runs these two from there (iomem.h).
static void ioSetup(void) {
  // FIRST, BEFORE ANYTHING ELSE CAN CLEAR WHAT IT READS.  The reset-cause
  // flags are sticky and have to be read before they are cleared.  Nothing
  // here needs a peripheral, so there is no reason for it to be later.
  ioResetBegin();

  // USB console first, so a board that cannot talk to its host can still say
  // why.  Bounded wait: nothing here depends on anyone being attached.
  Serial.begin(115200);
  const uint32_t t0 = millis();
  while (!Serial && (millis() - t0) < 1500UL) { }

  LINK.begin(LINK_BAUD);

  // FREE A BUS A PREVIOUS RUN MAY HAVE LEFT HELD, BEFORE TOUCHING Wire.
  //
  // A slave interrupted mid-transfer can hold SDA low indefinitely, and this
  // core's Wire has no timeout - so one wedged transaction blocks the main
  // loop for ever, which stops the link, stops the watchdog and stops the
  // board accepting a new image.  That happened on 2026-11-21 and took a
  // power cycle to clear, because a RESET does not reach the SMU boards.
  if (!smuBusRecover()) {
    Serial.println(F("# WARNING: SDA still low after bus recovery"));
  }
  Wire.begin();
  Wire.setClock(100000);

  for (uint8_t s = 0; s < 8; s++) {
    gSt[s].v = 0; gSt[s].hi = 0; gSt[s].lo = 0;
    gSt[s].en = false; gSt[s].armed = false;
  }

  // Safe before anything else can ask for an output, and NO RESTORE OF A
  // PREVIOUS SETPOINT.  A reset on this instrument means the DUT is
  // unbiased, not that the last bias comes back with nobody watching.
  smuSafeAll();
  discover();

  gLastHostMs = millis();

  Serial.print(F("# CurveTracer RA4M1 slave, slots=0x"));
  Serial.println(gSlotMask, HEX);
  Serial.println(F("# protocol accepted here too - send ? for status,"
                   " B? for inventory"));

  // Unsolicited output goes to the link: that is who it is for.  Anything
  // addressed to a person goes to Serial above.
  gOut = &gLinkTx;
  note("ra4m1 slave up");
  // AND SAY THE OUTPUTS ARE OFF, before any queued command is answered.  The
  // host learned of a reboot only from the next ping's smaller uptime, and
  // loop() answers queued `S` and `R` before its first ping, so one point
  // taken with the outputs off could pass the host's enable check (code
  // review, 2026-12-23).  An `x` clears the host's enable mask at once, and
  // the ping ahead of it - uptime near zero - is what names it a reboot, so
  // the host faults the run as a reboot rather than as an output found off.
  emitPing();
  gLinkTx.println("x 0");
  emitInventory();

  // Said here, once gOut exists, rather than from inside discover().
  for (uint8_t s = 0; s < 8; s++) {
    if ((gSlotMask & (1u << s)) && gCalState[s] == SMU_REC_CORRUPT) {
      note("a slot's calibration record fails its check; outputs refused "
           "there - two boards on one DIP setting read this way");
    }
  }

  // THE HARDWARE WATCHDOG, AND THIS ONE HAS EARNED THE NAME.
  //
  // The lease above bounds how long an output may be HELD; it cannot help if
  // this loop stops running, because the lease is enforced by the same code
  // that failed.  That is not hypothetical here.  On 2026-11-21 a slave
  // interrupted mid-transfer left SDA held low, and this core's Wire has no
  // timeout, so one wedged transaction blocked loop() for ever - outputs
  // frozen wherever they were, link dead, and the board refusing new firmware.
  // It took a power cycle, by hand.
  //
  // A reset now fixes exactly that, because the path back is already here:
  // the reset vector runs setup(), setup() runs smuBusRecover() to clock a
  // stuck slave off the bus, and then smuSafeAll() BEFORE discovery.  So the
  // DUT is unbiased within the timeout instead of within however long it
  // takes somebody to notice.
  //
  // STARTED LAST, deliberately.  Discovery probes eight slots and is the
  // slowest thing here; arming the counter before it would mean the timeout
  // had to cover setup as well as the loop, which would make it useless for
  // the loop.  Nothing is enabled during setup, so a hang there leaves
  // nothing biased.
  //
  // 2 s, FROM A MEASUREMENT RATHER THAN FROM COMFORT.  It was 5 s while the
  // worst case was a guess; loop_max_us is 429 ms and did not move across a
  // full 175-point sweep, so this is 4.7x the longest pass ever observed.
  //
  // IT IS WORTH TIGHTENING BECAUSE THIS NUMBER IS ALSO HOW LONG A DUT STAYS
  // BIASED AFTER A HANG.  Outputs hold whatever they held until the reset
  // reaches smuSafeAll(), so every second here is a second of unattended
  // bias.  5 s to 2 s is a 60% cut in that exposure.
  //
  // NOT TIGHTER, because the two failures are not symmetric: too loose costs
  // a few extra seconds of bias after a rare hang, while too tight aborts a
  // good run, destroys its data, and presents as an intermittent hardware
  // fault - the worst thing to debug. 4.7x leaves room for a slower bus or an
  // extra converter without revisiting this.
  //
  // THE CONSTRAINT THIS PLACES ON FUTURE WORK: anything added to loop() must
  // finish well inside 2 s. There is no unbounded wait in the read path today
  // - smuAdcRead() is a fixed delay, not a NAK-poll - and that property is
  // what makes the figure safe to rely on.
  if (WDT.begin(2000)) {
    Serial.print(F("# hardware watchdog armed, "));
    Serial.print(WDT.getTimeout());
    Serial.println(F(" ms"));
  } else {
    // SAID OUT LOUD RATHER THAN IGNORED.  A watchdog that silently failed to
    // start is worse than none: the hazard is unchanged and the belief that
    // it is covered is new.
    Serial.println(F("# WARNING: hardware watchdog did NOT start"));
  }
}

static void ioLoop(void) {
  // ONCE PER PASS, AT THE TOP, AND NOWHERE ELSE.
  //
  // Refreshing anywhere inside the work - in the NAK-poll that waits on a
  // converter, say - would keep the counter happy through exactly the hang it
  // exists to catch, and the watchdog would then be decoration that costs a
  // reset vector.  One refresh per completed pass is the whole contract: the
  // loop proves it went round, not that it is somewhere inside itself.
  WDT.refresh();
  const uint32_t loopT0 = micros();

  pumpLink();
  waveTick();
  retrySafe(millis());
  memCheck(millis(), noteHost);

  const uint32_t now = millis();

  // Unsolicited heartbeat, so the host sees this side is alive even when it is
  // not asking for anything.  Its own staleness window is several of these.
  if ((uint32_t)(now - gLastPing) >= PING_MS) {
    gLastPing = now;
    gOut = &gLinkTx;
    emitPing();
  }

  // THE WATCHDOG.  Host silence means go safe - see the constant's comment for
  // why that is the opposite of the choice a sibling instrument makes.
  //
  // It says so over the link and on the console, because a slave that went
  // safe on its own and a slave that died are indistinguishable from the
  // outside, and the difference matters to whoever is holding the DUT.
  // EACH ENABLED OUTPUT IS WATCHED AGAINST THE STREAM THAT ENABLED IT.
  //
  // Not against "any traffic", which is what this did before and which the
  // host's own heartbeat defeated: a DUT biased from the USB console stayed
  // biased after the tool driving it died, because the link kept chattering.
  // Whoever turned an output on is who has to keep proving they are there.
  // EVERY ENABLED OUTPUT HAS A DEADLINE, so this does not have to guess what
  // silence means.  An output is on because somebody said "for this long", and
  // it goes off when that runs out - whether they died, hung, or simply asked
  // for less time than they needed.
  if (!gSafeByLease) {
    uint8_t quiet = 0xFF;
    for (uint8_t s = 0; s < 8; s++) {
      if (!gSt[s].en || !gSt[s].lease) continue;
      // Signed compare, so a millis() rollover during a long lease does not
      // read as an expiry that already happened.
      if ((int32_t)(now - gSt[s].expires) >= 0) {
        quiet = gSt[s].by;
        break;
      }
    }
    if (quiet != 0xFF) {
      gSafeByLease = true;
      waveHalt();
      // The note first and the safe after, so the `x` line and any warning
      // are the last the host hears, not overwritten by this note.
      gOut = &gLinkTx;
      note(quiet == IO_STREAM_USB
             ? "console lease expired: outputs disabled and limits zeroed"
             : "host lease expired: outputs disabled and limits zeroed");
      // A ping now, so the host has state 2 before the `x`.  Without it the
      // lease rode on the next ping, up to 2 s later, and a sweep that found
      // its outputs off first said only "output not enabled" - found by
      // tests/host/tests.cpp, lease_expiry_mid_run_ends_partial_and_says_why.
      emitPing();
      safeAllRecorded();
      Serial.print(F("# lease: "));
      Serial.print(quiet == IO_STREAM_USB ? F("console") : F("host"));
      Serial.println(F(" expired, outputs safe"));
    }
  }

  // Longest completed pass since boot.  This is the number that decides how
  // far the watchdog timeout above can be narrowed, and narrowing it shortens
  // how long a DUT stays biased after a hang - so it is worth watching across
  // a real sweep rather than leaving at a figure chosen for comfort.
  const uint32_t loopUs = micros() - loopT0;
  if (loopUs > gLoopMaxUs) gLoopMaxUs = loopUs;
}

// The core calls setup() once on its own 1 KB stack, then loop() for ever.
// setup() never returns: it moves to the sketch's 4 KB guarded stack and runs
// ioSetup() and ioLoop() from there (iomem.h), so loop() is never reached.
void setup(void) { memStackRun(ioSetup, ioLoop); }
void loop(void)  { }
