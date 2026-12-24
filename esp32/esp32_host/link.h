/**************************************************************************
Inter-processor link: ESP32-S3 host -> RA4M1 SMU slave
SPDX-License-Identifier: MIT

Line-oriented ASCII over the UART between the two chips on this board, '\n'
terminated.  A malformed line is dropped rather than answered, so either side
resynchronizes at the next newline instead of generating chatter.

SI CROSSES THIS LINK, NOT ONLY RAW CODES, and that is the one place this
project departs from the pattern it inherited.  The reason is where the
calibration lives: each EasySMU board carries its own cal in a 24LC025 on the
I2C bus the RA4M1 owns, so converting on the RA4M1 uses cal where it is read
instead of shipping it across the link to be applied on the far side.

  * setpoints cross as SI, and the slave echoes back the CODES it derived, so
    the host can assert they match what smucal.h predicts.  A mismatch means
    the two chips disagree about calibration - the one failure this split
    introduces - and it surfaces on every setpoint instead of inside a curve.
  * readings cross as code AND SI together.  The extra bytes buy back the only
    real advantage of a codes-only link: a recorded run stays RECALIBRATABLE,
    because the codes it was derived from are in the CSV beside the volts.

EVERY FLOAT IN THE `c` LINE IS EIGHT HEX DIGITS OF ITS IEEE-754 BIT PATTERN,
not decimal.  Arduino's print(f, n) is fixed-point with no exponent, so
i_meas_lsb at -6.538718e-09 printed as -0.000000006539 - four significant
digits, a 76 ppm error on a current scale factor.  Readings still cross as
decimal, because there the absolute precision sits below the converter LSB and
the exact integer codes travel alongside.  smucal.h carries the encoder and
decoder, so both chips share one definition.

  host -> slave                  slave -> host
  P?                             p <ms> <seq> <state> <mask>
  B?                             b <n> <slotmask>
  C? <slot>                      c <slot> <key> <VSL> <vmo> <VML> <IML> <IR> <io> <chk>
                                     (CAPITALS are hex bit patterns)
  S <slot> <v> <isrc> <isnk>     s <slot> <va> <vb> <vc>
  E <slot> <0|1>                 e <slot> <0|1>
  R <slotmask>                   r <slot> <vc> <ic> <volts> <amps> <vok> <iok> <fl> <t0> <t1>
                                 rr <seq> <ms> <n>          GROUP TERMINATOR
  X                              x
  (any)                          ! <text>                   log line

FOUR PROPERTIES ENFORCED BY THE PROTOCOL'S SHAPE RATHER THAN BY COMMENT:

  * THERE IS NO SINGLE-READ VERB.  R performs a discard pass across every
    requested converter and then a collect pass, and replies only with collect
    values.  A caller cannot ask for one read, because the protocol cannot
    express one.  The stale-by-one-conversion rule is therefore impossible to
    forget rather than merely documented.
  * `rr` IS THE GROUP TERMINATOR and the only thing that advances the group
    sequence.  Watching a reading counter change is right for a one-line
    reply; a multi-line group needs a terminator or a half-arrived group
    looks complete.
  * S CARRIES ALL THREE DAC CHANNELS, so a point's voltage and its two
    compliance limits cannot be split across loop passes or interleaved with
    another caller.  There is no window where a new voltage is live against an
    old limit.
  * X IS UNCONDITIONAL and is never gated behind a running sweep.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include <smucal.h>
#include <smucalrec.h>   // SMU_REC_*, the slot record states

// Keep this well inside the slave's own watchdog, which goes safe on host
// silence.  A heartbeat costs three bytes.
#define LINK_PING_MS        2000UL

// No reply of any kind for this long and the link is down.  Must exceed the
// longest window in which the slave is legitimately deaf - a group read with
// its discard pass, one conversion and its collect pass, about 470 ms - by
// enough that normal operation never trips it.  3x, not 1.1x.
#define LINK_STALE_MS       4000UL

// A group read that has not terminated in this long has failed.  One
// conversion is ~160 ms and a group costs about two of them plus I2C, so this
// is several times the worst case and still fast enough to report.
#define LINK_GROUP_TMO_MS   1200UL

#define LINK_MAX_SLOTS      8
#define LINK_LINE_MAX       192

// The `flags` bits of an `r` line, as ra4m1_io.ino builds them.
#define LINK_FLAG_V_OVR      0x0001   // voltage converter overrange
#define LINK_FLAG_I_OVR      0x0002   // current converter overrange
#define LINK_FLAG_V_ALLONES  0x0004   // voltage read came back all ones
#define LINK_FLAG_I_ALLONES  0x0008   // current read came back all ones
#define LINK_FLAG_TYPICALS   0x0010   // no calibration record; typicals used

// One channel's settled reading.  Codes AND SI, for the reason in the header.
typedef struct {
  int32_t  vcode, icode;
  float    volts, amps;
  bool     vok, iok;
  uint16_t flags;
  uint32_t t0_ms, t1_ms;      // slave-stamped, both reads of the collect pass
  bool     valid;
} LinkReading;

// A Tm group takes FOUR conversion windows where R takes two - it changes the
// converter's input, reads it, puts the old one back and flushes.  Measured
// 550 ms for two slots on 2026-11-24, so the ordinary 1200 ms group timeout
// has little headroom and none at all at eight slots.  Its own bound, rather
// than raising the one every normal read lives under.
#define LINK_TEMP_TMO_MS    2500UL

// One slot's pair of converter die temperatures, AS CODES.
//
// NO DEGREES CROSS THIS LINK, and that is not an omission.  The conversion
// needs R0 - one code per converter taken at a known temperature - and both
// boards' EEPROMs are blank, so there is no R0 to use.  A degree computed
// without it carries another unit's PTAT initial-value variation, which is
// the error the datasheet says the one-time calibration exists to remove; the
// four sensors here read 3.7 degC apart for exactly that reason while sitting
// side by side.  A code is the measurement.  See
// docs/converter-die-temp-2026-11-24.md.
//
// The ratio of two codes is already a temperature ratio, so trends - which is
// what these are for - need no calibration whatever.
typedef struct {
  int32_t  vcode, icode;      // PTAT codes from the V and I converters
  bool     vok, iok;          // VALUE-validated against the plausible window
  uint8_t  vrc, irc;
  bool     valid;
  uint32_t at_ms;             // host millis() when the group terminated
} LinkTemp;

// The coprocessor's own die sensor, AS CODES, from the `rm` line of a Tm
// group.  tcode/refcode is the sensor voltage over the RA4M1's internal
// reference, with its 5 V supply canceled; cal125 is the factory value.
// The conversion to degrees is described in ra4m1/ra4m1_io/mcutemp.h and done
// on the host by linkMcuTempC().  An older coprocessor image sends no `rm`,
// and then valid stays false.
typedef struct {
  int32_t  tcode, refcode;
  int32_t  cal125;             // -1 when the coprocessor has none
  bool     ok;                // the coprocessor's own value check
  bool     valid;             // an `rm` arrived for the latest Tm
} LinkMcuTemp;

const LinkMcuTemp *linkMcuTemp(void);

// THE RA4M1'S DIE IN DEGREES C, NAN when the inputs cannot give one.
//   Vs = LINK_MCU_VREF x tcode / refcode
//   T  = 125 + (Vs - 3.3 x cal125 / 4096) / LINK_MCU_SLOPE
// LINK_MCU_VREF is THIS BOARD's internal reference, set by one cold start
// against a thermometer (docs/bench-2026-12-18.md, section 1): the part is
// specified anywhere in 1.36 to 1.50 V, about +-14 degC of offset, so the
// manual's typical 1.43 V would not do.  Another UNO R4 needs its own.  The
// slope is the manual's typical, not measured, so a temperature far from
// the cold start carries that slope's error.
#define LINK_MCU_VREF   1.4930f      // volts, measured 2026-12-18
#define LINK_MCU_SLOPE  (-0.00365f)  // volts per degC, typical
float linkMcuTempC(int32_t tcode, int32_t refcode, int32_t cal125);

void     linkBegin(void);
void     linkPump(void);               // call every loop pass; never blocks

bool     linkUp(void);
uint32_t linkLastRxMs(void);
uint32_t linkGroupSeq(void);           // advanced only by `rr`

// Stop and restart this side's traffic for a slave firmware update, during
// which the application that answers these verbs is not running.  Quiescing
// does not touch the UART - the bootloader is on a different wire - it stops
// the pump pinging a chip that is mid-erase and reading the silence as a
// fault.  linkQuiet() is what a route checks before refusing work.
void     linkQuiesce(void);
void     linkResume(void);
bool     linkQuiet(void);

// The slave's last whoami report, as it arrived, or NULL if none has been
// captured yet.  Refreshed by discovery; see link.cpp on why it is cached
// rather than fetched when asked for.
const char *linkSlaveWhoami(void);

// Discovery, once at startup and on every detected slave reboot.  The slave
// reads its address translator at power-on only, so a board added mid-run is
// invisible to it and must not renumber the others.
void     linkRequestInventory(void);
uint8_t  linkSlotMask(void);
uint8_t  linkSlotCount(void);

// The cal record for one slot, as the slave read it from that board's EEPROM.
// The host uses it ONLY to predict code ranges for its gates - it never
// converts a voltage or current reading - so there is one definition of the transform and two
// users of it, not two copies.
const SmuCal *linkCal(uint8_t slot);
bool     linkCalValid(uint8_t slot);
uint16_t linkCalSelfCheck(uint8_t slot);

// CONVERTER TEMPERATURE, from each converter's own code at 298.000 K (its R0,
// in the record as tdie_vadc_code / tdie_iadc_code).  The converters' sensor
// is proportional to absolute temperature, so T = 298 K x code / R0.
// current: false for the voltage converter, true for the current one.
// linkTempOwn() is false while the record carries the typical,
// SMU_TDIE_TYPICAL, which reads these converters 14 to 17 degC low
// (docs/bench-2026-12-18.md, section 1); the provenance bits are not sent
// to the host, so the typical value itself is the test.
#define SMU_TDIE_TYPICAL 2272596L
int32_t  linkTempR0(uint8_t slot, bool current);
bool     linkTempOwn(uint8_t slot, bool current);
float    linkTempC(uint8_t slot, bool current, int32_t code);
float    linkTempMkPerCode(uint8_t slot, bool current);

// Which board is at a slot, from the slave's `u` line: the record state
// (SMU_REC_* in shared/smuio.h - 0 blank, 1 real, 2 corrupt, 3 unread) and
// the unit_id stored in it.  Corrupt is how two boards on one DIP setting
// read, and the slave refuses to enable that slot.  linkUnitKnown() is false
// until a `u` arrives, which an older slave image never sends.
bool     linkUnitKnown(uint8_t slot);
uint8_t  linkUnitState(uint8_t slot);
uint16_t linkUnitId(uint8_t slot);
// The record's provenance word (SMU_PROV_* in shared/smucalrec.h): one bit
// per field measured on this unit, clear where the field is a typical value.
// 0xFFFFFFFF for a v1 record, which carries none.  Known only from a slave
// image that sends it as the `u` line's fourth field.
bool     linkUnitProvKnown(uint8_t slot);
uint32_t linkUnitProv(uint8_t slot);

// Commands.  Each returns false if the line could not be queued, which on
// this link means the slave is not up rather than that the write failed.
bool     linkSetpoint(uint8_t slot, float volts, float iSrcA, float iSnkA);
bool     linkEnable(uint8_t slot, bool on);
bool     linkReadGroup(uint8_t slotMask);

// The converters' own die temperature.  Same group shape as linkReadGroup():
// several `rt` lines then the `rr` terminator, so linkGroupPending() and
// linkGroupTimedOut() apply unchanged and a half-arrived group cannot look
// complete.  Touches no DAC register - a temperature read cannot move an
// output.
bool     linkReadTemp(uint8_t slotMask);
const LinkTemp *linkTemp(uint8_t slot);
bool     linkTempPending(void);     // a Tm group is open, not an R group
bool     linkSafeAll(void);
// Safe-all and wait for the slave's `x` reply: true if it came, with *bad
// the slots whose safe writes were not acknowledged (0 = all off).
bool     linkSafeAllWait(uint32_t waitMs, uint8_t *bad);
// The slave's ping state: 0 safe, 1 armed, 2 safe because a lease expired.
uint8_t  linkSlaveState(void);

// ONE LINE TO THE RA4M1, AND ITS REPLY LINES BACK, for calibration only.
// Sends `line`, pumps the link for waitMs, and copies every line that
// arrived in that window into `out`, newline-separated, leaving out the
// link's own traffic (pings, readings, temperatures).  BLOCKS for waitMs;
// the caller decides when that is acceptable and which verbs may pass.
// Returns the number of bytes in `out`, or -1 if the link is quiesced.
int      linkRelay(const char *line, uint32_t waitMs, char *out, size_t cap);

// The outcome of the most recent R.  linkGroupPending() is true from the
// moment R goes out until `rr` arrives or the timeout lapses.
bool     linkGroupPending(void);
bool     linkGroupTimedOut(void);
const LinkReading *linkReading(uint8_t slot);

// Echoed setpoint codes, for the host-side assertion described in the header.
bool     linkLastSetpointCodes(uint8_t slot, uint16_t *va, uint16_t *vb, uint16_t *vc);

// True once, when a slave reboot has been detected and not yet acted on.  The
// slave is reflashed far more often than the host, so re-seeding on its boot
// rather than on a schedule is what keeps the two in step.
bool     linkTakeSlaveReboot(void);
// The same flag, looked at and left set, for the sequencer: it must fault a
// run on a reboot before it judges that run's outputs, and the main loop
// still needs to take the flag afterward.
bool     linkSlaveRebootPending(void);

// The slave's last log line, for the diagnostics page.  Not parsed.
const char *linkLastNote(void);

// THE WAVEFORM GENERATOR on the RA4M1 (ra4m1/ra4m1_io/wavegen.h).  The host
// sends start, stop and status; the RA4M1 writes the points.  `a` lines carry
// its state back: running or not, the driven slot, the shape, writes so far,
// the write rate over the last second, and failed writes.
typedef struct {
  bool     valid;          // an `a` line has arrived since boot
  bool     on;
  uint8_t  slot, shape;
  uint32_t writes;
  int32_t  rate;           // writes per second
  uint32_t errs;
  // Added 2026-12-19, and 0 from an RA4M1 image older than that: the
  // longest gap between two writing passes since the last `a` line (us),
  // passes more than 300 us late, characters sent to the host and lines
  // received from it while the wave ran.
  uint32_t gap_max_us, gaps, tx_bytes, rx_lines;
  uint32_t seq;            // bumps on every `a` line
  uint32_t t_ms;           // host millis() when it arrived
} LinkWave;

bool            linkWaveStart(uint8_t slot, uint8_t shape, float freq,
                              float vlo, float vhi, float ilim, float tau);
bool            linkWaveStop(void);
bool            linkWaveQuery(void);
const LinkWave *linkWave(void);

// WHAT THE SLAVE SAYS IS LIVE, AND HOW LONG IT HAS BEEN UP.  Both come from
// the slave's own lines - the `e` echo and `p`'s millis() - rather than from
// what this side commanded, and both exist because THE SLAVE CANNOT KEEP ITS
// OWN HISTORY.  Every reset on that chip runs the resident bootloader at
// 0x0000 first, which owns the low SRAM any retained record would live in, so
// the RA4M1 can report why it restarted but never how its last run ended.
// This half survives those resets and therefore answers it instead; see
// health.h for where the record is kept.
uint8_t  linkEnableMask(void);
// Slots the last `x` reported NOT acknowledged safe; they may still be live.
// Cleared by the next `x` that acknowledges them, and by a reboot.
uint8_t  linkSafeUnacked(void);
uint32_t linkSlaveUptimeMs(void);   // the slave's millis() at its last ping
