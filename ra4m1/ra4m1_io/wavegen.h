// wavegen.h - a repeating waveform on one card's voltage DAC, no readback.
//
// Included from ra4m1_io.ino after the globals, applySlot() and note() it
// uses; an .ino is one translation unit, so the order is the declaration.
//
// WHAT IT IS.  Each loop pass computes the DAC code for the current instant
// and writes it to the voltage channel, and nothing else.  The phase comes
// from elapsed time, not from a count of writes, so the frequency is right
// whatever the write rate turns out to be: a slow bus drops points, it does
// not slow the wave.
//
// EVERY POINT IS COMPUTED, NOT LOOKED UP.  A table of 256 points capped the
// wave at about 7 effective bits however slow it ran, because there were only
// 256 distinct values to send.  Computed per write, a slow wave steps one DAC
// code at a time and keeps the converter's full resolution; a fast one is
// limited by the bus instead, about 10,000 writes a second.  The cost is one
// cosf() or expf() per write, a few microseconds beside a write of about
// 100 us.
//
// WHY NO READBACK.  A converter read takes about 160 ms and holds the bus, so
// one read per point would cap the wave near 6 Hz.  The cost is that a point
// clipped by the current limit is invisible here.  The limit itself is still
// hardware and still set, so a short is limited; what is lost is knowing.
//
// THE BUS RUNS AT 400 kHz WHILE A WAVE RUNS, and drops back to 100 kHz when
// it stops.  400 kHz is the rated maximum of the LTC2655 and the LTC4316 on
// every card, and one update is a four-byte write: about 100 us at 400 kHz,
// about 400 us at 100 kHz, before the Wire library's own overhead.
//
// EVERYTHING ELSE ON THE BUS IS REFUSED WHILE A WAVE RUNS (see
// waveVerbAllowed()), because a converter read would stall the wave for its
// whole conversion and a setpoint on the driven card would fight it.
//
// SAFETY IS THE SAME AS ANY OTHER ENABLED OUTPUT.  The driven card holds a
// lease from the stream that started it, renewed by that stream's traffic;
// X, the lease expiring, and repeated write failures all stop the wave and
// take the outputs safe.

#define WAVE_PHASE_BITS  40           // phase accumulator: one period = 2^40
#define WAVE_BURST_US    1000UL       // longest a pass stays here
#define WAVE_FAIL_MAX    20           // consecutive failed writes before safe
#define WAVE_GAP_US      300UL        // a pass this late is a stall, not jitter
#define WAVE_I2C_FAST    400000UL
#define WAVE_I2C_NORMAL  100000UL
#define WAVE_SWEEP_N     1            // SCL low-time settings, kWaveBrl[]
#define WAVE_TRIG_PIN    7            // scope trigger: D7, unused by the cards
#define WAVE_LONG_CYC    (200UL * 48UL)  // a write longer than 200 us
#define WAVE_SWEEP_MS    1000UL       // time on each setting

// THE SCL LOW-TIME SWEEP (diagnostic).  Wire.setClock(400000) programs a
// fixed BRL of 16 at PCLKB = 24 MHz, which by the RA4M1 manual's formula is
// an SCL low of roughly 0.85 us; fast mode asks for at least 1.3 us.  These
// step BRL up from that value, about 0.17 us a step, and the failures are
// counted for each.  BRH is left where the core set it.
// Held at the core's own value for now: the sweep over { 16, 20, 24, 28, 31 }
// found no trend (2026-12-20).
static const uint8_t kWaveBrl[WAVE_SWEEP_N] = { 16 };

// A pulse on D7 for the scope: 2 us after a failed write, 10 us at the end
// of a pass that came more than WAVE_GAP_US after the last.  Trigger on pulse
// width to tell them apart, and look back from the edge for the cause.
static void waveTrig(uint32_t us) {
  digitalWrite(WAVE_TRIG_PIN, HIGH);
  delayMicroseconds(us);
  digitalWrite(WAVE_TRIG_PIN, LOW);
}

// Write one BRL setting into the bus's ICBRL; the top three bits read as 1
// and are written as 1.  Called only between bursts, when no transfer runs.
static void waveSetBrl(uint8_t brl) {
  R_IIC1->ICBRL = (uint8_t)(0xE0 | (brl & 0x1F));
}
#define WAVE_SUM_MS      5000UL       // how often a per-setting total goes out

// The CPU's cycle counter: one register read, so timing a write with it does
// not itself add the microseconds being tested.  Enabled in waveStart().
static inline uint32_t waveCyc(void) { return DWT->CYCCNT; }

enum { WAVE_SINE = 0, WAVE_TRIANGLE, WAVE_SQUARE, WAVE_EXP, WAVE_RAMP,
       WAVE__COUNT };

typedef struct {
  bool     on;
  uint8_t  slot, shape;
  float    freq, vlo, vhi, tau;
  float    ea, eb;            // exp: the RC node's steady-state swing
  uint64_t phase, inc;        // inc: phase per microsecond
  uint32_t lastUs;
  uint16_t last;              // the code now on the DAC
  uint32_t writes, errs, fails;
  uint32_t rateT0, rateN;     // for the measured write rate
  float    rate;              // writes per second, last full second
  uint32_t gapMax;            // longest gap between two passes, us, since the last status
  uint32_t gaps;              // passes that came more than WAVE_GAP_US after the last
  uint32_t rxLines;           // lines from the host while running
  // FAILED WRITES, BY WHAT endTransmission() SAID.  The core's write_to()
  // returns 2 for any abort (it cannot tell a NACK on the address from one on
  // data), 4 when the driver refused to start, 5 when no completion arrived
  // in time.  Each failure also sends a note with the details: see waveDiag().
  uint32_t eRc[8];
  uint32_t endCyc;            // cycle count when the last write returned
  uint32_t t0Ms;              // millis() at the start
  // The SCL low-time sweep: gapD indexes kWaveBrl[] and steps every
  // WAVE_SWEEP_MS.  Writes, failures and the shortest gap between writes are
  // kept per setting.
  uint8_t  gapD;
  uint32_t dT0;
  uint32_t dWrites[WAVE_SWEEP_N], dErrs[WAVE_SWEEP_N];
  uint32_t dGapMinCyc[WAVE_SWEEP_N];
  uint32_t lastSumMs;
  uint8_t  sumNext;            // which summary note goes out next, 0..2
  // WHERE THE TIME GOES BETWEEN BURSTS (diagnostic), longest of each since
  // the start, us: the link pump and the verb it was running, the part of
  // waveTick() after its burst, the rest of loop(), and the watchdog refresh.
  // Plus the longest single write and how many took over 200 us, because a
  // long gap can also be a write that stalled inside a burst.
  uint32_t pumpMax, postMax, tailMax, wdtMax;
  char     pumpVerb[8], verbNow[8];
  uint32_t wCycMax, wLong;
} WaveState;

// One line per failed write, for finding out why they fail.  Kept under the
// host's 95-character note buffer.  rc: endTransmission()'s code; c and p: the
// code tried and the code on the DAC; dt: cycles from the last write's return
// to this write's start; cy: cycles this write took; d: the gap setting, us;
// tx: 1 if a reply was still queued for the host; t: milliseconds into the run.
static void waveDiag(uint8_t rc, uint16_t c, uint32_t dt, uint32_t cy,
                     uint32_t tMs);

static WaveState gW;

static bool waveOn(void) { return gW.on; }

// One period, 0..1, starting at its low point so a wave begins where an
// output held at the bottom of its span already is.  The page's preview
// draws from the same formula (waveShapeAt() in esp32/esp32_host/web/app.js);
// change both or neither.
static float waveShape(float x) {
  float y = 0.0f;
  switch (gW.shape) {
    case WAVE_SINE:     y = 0.5f - 0.5f * cosf(6.2831853f * x); break;
    case WAVE_TRIANGLE: y = (x < 0.5f) ? 2.0f * x : 2.0f - 2.0f * x; break;
    case WAVE_SQUARE:   y = (x < 0.5f) ? 0.0f : 1.0f; break;
    case WAVE_RAMP:     y = x; break;
    case WAVE_EXP: {
      // AN RC NODE DRIVEN BY A SQUARE WAVE, in its steady state, stretched
      // to fill the span.  tau is in half-periods.  The node charges for
      // half a period and discharges for the other; in steady state it
      // swings between ea and eb = 1 - ea, never reaching either rail, and
      // those two are what map to vlo and vhi.  Set once in waveStart().
      float n;
      if (x < 0.5f) n = 1.0f - (1.0f - gW.ea) * expf(-(x * 2.0f) / gW.tau);
      else          n = gW.eb * expf(-((x - 0.5f) * 2.0f) / gW.tau);
      y = (n - gW.ea) / (gW.eb - gW.ea);
      break;
    }
  }
  // Float rounding can land a hair outside 0..1, and only the two ends were
  // checked against the code range.
  return y < 0.0f ? 0.0f : (y > 1.0f ? 1.0f : y);
}

// The code for a point x of the period, 0..1.  smuCodeFromVolts() is linear
// in volts, so every code lies between the codes of the two ends.
static uint16_t waveCode(float x) {
  return (uint16_t)smuCodeFromVolts(&gCal[gW.slot],
                                    gW.vlo + (gW.vhi - gW.vlo) * waveShape(x));
}

// Stop generating.  Leaves the output where it is; the caller decides what
// happens to it next.  Restores the bus speed every other path assumes.
static void waveHalt(void) {
  if (!gW.on) return;
  gW.on = false;
  linkTxQueue(false);   // everything queued goes out before anything else
  Wire.setClock(WAVE_I2C_NORMAL);
}

static void waveStatus(void) {
  gOut->print("a ");
  gOut->print(gW.on ? 1 : 0);   gOut->print(' ');
  gOut->print(gW.slot);         gOut->print(' ');
  gOut->print(gW.shape);        gOut->print(' ');
  gOut->print(gW.writes);       gOut->print(' ');
  gOut->print((long)lrintf(gW.rate)); gOut->print(' ');
  gOut->print(gW.errs);          gOut->print(' ');
  gOut->print(gW.gapMax);        gOut->print(' ');
  gOut->print(gW.gaps);          gOut->print(' ');
  gOut->print(gTxBytes);         gOut->print(' ');
  gOut->println(gW.rxLines);
  gW.gapMax = 0;    // the longest since the last report, so each one is fresh
}

static void waveDiag(uint8_t rc, uint16_t c, uint32_t dt, uint32_t cy,
                     uint32_t tMs) {
  char b[96];
  snprintf(b, sizeof(b),
           "wd rc=%u c=%u p=%u dt=%lu cy=%lu ph=%lu tx=%u t=%lu n=%lu",
           (unsigned)rc, (unsigned)c, (unsigned)gW.last, (unsigned long)dt,
           (unsigned long)cy, (unsigned long)(micros() % 1000UL),
           (unsigned)(!linkTxEmpty() || gTxPend),
           (unsigned long)tMs, (unsigned long)gW.errs);
  note(b);
}

// The per-setting totals, in one of two notes, alternately: failures and the
// shortest gap seen (cycles), or writes in thousands.  Two lines because one
// would pass the host's 95 characters; alternate because the host keeps only
// the latest note, so two sent together would lose the first.
static void waveSweepSummary(uint8_t which) {
  char b[96];
  int n;
  if (which == 2) {
    snprintf(b, sizeof(b),
             "wl pump=%lu v=%s post=%lu tail=%lu wdt=%lu wmax=%lu wlong=%lu g=%lu",
             (unsigned long)gW.pumpMax, gW.pumpVerb, (unsigned long)gW.postMax,
             (unsigned long)gW.tailMax, (unsigned long)gW.wdtMax,
             (unsigned long)(gW.wCycMax / 48UL), (unsigned long)gW.wLong,
             (unsigned long)gW.gaps);
    note(b);
    return;
  }
  const bool writes = which == 1;
  if (!writes) {
    n = snprintf(b, sizeof(b), "ws e=");
    for (uint8_t i = 0; i < WAVE_SWEEP_N; i++)
      n += snprintf(b + n, sizeof(b) - n, "%s%lu", i ? "," : "",
                    (unsigned long)gW.dErrs[i]);
    n += snprintf(b + n, sizeof(b) - n, " g=");
    for (uint8_t i = 0; i < WAVE_SWEEP_N; i++)
      n += snprintf(b + n, sizeof(b) - n, "%s%lu", i ? "," : "",
                    (unsigned long)(gW.dGapMinCyc[i] == 0xFFFFFFFFUL
                                    ? 0 : gW.dGapMinCyc[i]));
  } else {
    n = snprintf(b, sizeof(b), "wk k=");
    for (uint8_t i = 0; i < WAVE_SWEEP_N; i++)
      n += snprintf(b + n, sizeof(b) - n, "%s%lu", i ? "," : "",
                    (unsigned long)(gW.dWrites[i] / 1000UL));
  }
  note(b);
}

// A <slot> <shape> <freq_hz> <v_lo> <v_hi> <ilim_a> <tau>
static void waveStart(char **cur) {
  long slot = -1, shape = -1;
  float f = 0, vlo = 0, vhi = 0, ilim = 0, tau = 0.2f;
  if (!tokLong(cur, &slot) || !tokLong(cur, &shape) || !tokFloat(cur, &f) ||
      !tokFloat(cur, &vlo) || !tokFloat(cur, &vhi) || !tokFloat(cur, &ilim)) {
    note("A refused: A <slot> <shape> <freq> <v_lo> <v_hi> <ilim> [tau]");
    return;
  }
  tokFloat(cur, &tau);

  if (gW.on) { note("A refused: a wave is already running; AX first"); return; }
  if (slot < 0 || slot > 7 || !(gSlotMask & (1u << (uint8_t)slot))) {
    note("A refused: that slot is not present");
    return;
  }
  if (gCalState[slot] == SMU_REC_CORRUPT) {
    note("A refused: that slot's calibration record fails its check");
    return;
  }
  if (shape < 0 || shape >= WAVE__COUNT) { note("A refused: shape 0..4"); return; }
  if (!(f >= 0.01f && f <= 20000.0f)) { note("A refused: freq 0.01..20000 Hz"); return; }
  if (!(vhi > vlo)) { note("A refused: v_hi must be above v_lo"); return; }
  if (!(ilim > 0.0f)) { note("A refused: ilim must be above 0"); return; }
  if (!(tau >= 0.01f && tau <= 10.0f)) { note("A refused: tau 0.01..10"); return; }

  // BOTH ENDS ARE CHECKED BEFORE ANYTHING IS WRITTEN, which checks every
  // point: each is v_lo + (v_hi - v_lo) * y with y held to 0..1, and the
  // conversion is linear.  Refused, not clamped, for doSetpoint()'s reason:
  // a clipped wave is a different wave.
  const SmuCal *c = &gCal[slot];
  const int32_t cLo = smuCodeFromVolts(c, vlo);
  const int32_t cHi = smuCodeFromVolts(c, vhi);
  if (!smuCodeInRange(cLo) || !smuCodeInRange(cHi)) {
    note("A refused: a point falls outside the DAC code range");
    return;
  }
  const int32_t hi = smuCodeFromAmpsHi(c, ilim);
  const int32_t lo = smuCodeFromAmpsLo(c, ilim);
  if (!smuCodeInRange(hi) || !smuCodeInRange(lo)) {
    note("A refused: ilim outside the DAC code range");
    return;
  }

  // Limits and the first point together, then enabled: doEnable()'s order.
  SlotState *st = &gSt[slot];
  st->v = (uint16_t)cLo;       // every shape starts at its low point
  st->hi = (uint16_t)hi;
  st->lo = (uint16_t)lo;
  st->armed = true;
  st->en = true;
  st->by      = (gOut == (Print *)&gLinkTx) ? IO_STREAM_LINK : IO_STREAM_USB;
  st->lease   = IO_LEASE_DEFAULT_MS;
  st->expires = millis() + st->lease;
  if (!applySlot((uint8_t)slot)) {
    smuSafeAll();
    for (uint8_t s = 0; s < 8; s++) gSt[s].en = false;
    note("A refused: the first write failed; outputs safe");
    return;
  }

  memset(&gW, 0, sizeof(gW));
  gW.slot  = (uint8_t)slot;
  gW.shape = (uint8_t)shape;
  gW.freq = f; gW.vlo = vlo; gW.vhi = vhi; gW.tau = tau;
  gW.eb    = 1.0f / (1.0f + expf(-1.0f / tau));
  gW.ea    = 1.0f - gW.eb;
  gW.inc   = (uint64_t)((double)f * (double)(1ULL << WAVE_PHASE_BITS) / 1e6 + 0.5);
  gW.last  = (uint16_t)cLo;
  gW.lastUs = micros();
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
  gW.endCyc = waveCyc();
  gW.rateT0 = millis();
  gW.t0Ms = gW.rateT0;
  gW.dT0 = gW.rateT0;
  gW.lastSumMs = gW.rateT0;
  for (uint8_t i = 0; i < WAVE_SWEEP_N; i++) gW.dGapMinCyc[i] = 0xFFFFFFFFUL;
  Wire.setClock(WAVE_I2C_FAST);
  {
    // What the driver actually programmed, so the SCL timing can be worked
    // out from the manual's formula instead of assumed.
    char b[96];
    snprintf(b, sizeof(b),
             "wr icmr1=%02X icmr3=%02X icfer=%02X icbrl=%02X icbrh=%02X",
             R_IIC1->ICMR1, R_IIC1->ICMR3, R_IIC1->ICFER, R_IIC1->ICBRL,
             R_IIC1->ICBRH);
    note(b);
  }
  waveSetBrl(kWaveBrl[0]);
  pinMode(WAVE_TRIG_PIN, OUTPUT);
  digitalWrite(WAVE_TRIG_PIN, LOW);
  gTxBytes = 0;
  linkTxQueue(true);
  gW.on = true;
  gOut->print("e "); gOut->print(gW.slot); gOut->println(" 1");
  waveStatus();
}

// AX: stop, and bring the output to 0 V, still enabled; the host disables.
static void waveStop(void) {
  if (gW.on) {
    const uint8_t s = gW.slot;
    waveHalt();
    const int32_t z = smuCodeFromVolts(&gCal[s], 0.0f);
    if (smuCodeInRange(z)) {
      gSt[s].v = (uint16_t)z;
      applySlot(s);
    }
  }
  waveStatus();
}

// Called every loop pass.  Writes for at most WAVE_BURST_US, then returns
// so the loop can refresh the watchdog, answer the link and check leases.
static void waveTick(void) {
  if (!gW.on) return;
  const uint8_t dac = kSmuSlot[gW.slot].dac;
  const uint64_t mask = (1ULL << WAVE_PHASE_BITS) - 1ULL;
  const uint32_t t0 = micros();
  do {
    // One character to the host, if the UART is free: see linktx.h.
    linkTxPump();
    const uint32_t now = micros();
    // THE GAP SINCE THE LAST PASS, which is what a scope sees as a flat
    // step.  Inside a burst a pass is one DAC write, about 100 us; between
    // bursts it is also the rest of the loop.  Anything past WAVE_GAP_US is
    // the wave stalled.
    const uint32_t gap = now - gW.lastUs;
    if (gap > gW.gapMax) gW.gapMax = gap;
    if (gap > WAVE_GAP_US) { gW.gaps++; waveTrig(10); }
    gW.phase = (gW.phase + (uint64_t)gap * gW.inc) & mask;
    gW.lastUs = now;
    // The top 24 bits of the phase, which is all a float can carry.
    const uint16_t code =
        waveCode((float)(uint32_t)(gW.phase >> (WAVE_PHASE_BITS - 24)) *
                 (1.0f / 16777216.0f));
    if (code == gW.last) continue;     // a held level costs no bus time
    const uint32_t c0 = waveCyc();
    const uint8_t rc = smuDacWrite(dac, SMU_DAC_V, code);
    const uint32_t c1 = waveCyc();
    if (rc != 0) waveTrig(2);
    const uint32_t gapCyc = c0 - gW.endCyc;
    gW.endCyc = c1;
    if (c1 - c0 > gW.wCycMax) gW.wCycMax = c1 - c0;
    if (c1 - c0 > WAVE_LONG_CYC) gW.wLong++;
    const uint8_t d = gW.gapD;
    if (gapCyc < gW.dGapMinCyc[d]) gW.dGapMinCyc[d] = gapCyc;
    if (rc != 0) {
      gW.errs++;
      gW.dErrs[d]++;
      gW.eRc[rc < 8 ? rc : 7]++;
      waveDiag(rc, code, gapCyc, c1 - c0, millis() - gW.t0Ms);
      if (++gW.fails >= WAVE_FAIL_MAX) {
        waveHalt();
        smuSafeAll();
        for (uint8_t s = 0; s < 8; s++) gSt[s].en = false;
        note("wave stopped: DAC writes failing; outputs safe");
        waveStatus();
        return;
      }
      continue;
    }
    gW.fails = 0;
    gW.last = code;
    gSt[gW.slot].v = code;
    gW.writes++;
    gW.dWrites[d]++;
    gW.rateN++;
  } while ((uint32_t)(micros() - t0) < WAVE_BURST_US);

  const uint32_t postT0 = micros();
  const uint32_t ms = millis();
  if ((uint32_t)(ms - gW.dT0) >= WAVE_SWEEP_MS) {
    gW.gapD = (uint8_t)((gW.gapD + 1) % WAVE_SWEEP_N);
    waveSetBrl(kWaveBrl[gW.gapD]);
    gW.dT0 = ms;
  }
  if ((uint32_t)(ms - gW.lastSumMs) >= WAVE_SUM_MS) {
    waveSweepSummary(gW.sumNext);
    gW.sumNext = (uint8_t)((gW.sumNext + 1) % 3);
    gW.lastSumMs = ms;
  }
  if ((uint32_t)(ms - gW.rateT0) >= 1000UL) {
    gW.rate = gW.rateN * 1000.0f / (float)(ms - gW.rateT0);
    gW.rateN = 0;
    gW.rateT0 = ms;
  }
  const uint32_t post = micros() - postT0;
  if (post > gW.postMax) gW.postMax = post;
}

// What may run beside a wave: nothing that uses the bus, except stopping.
static bool waveVerbAllowed(const char *verb) {
  static const char *const kOk[] = { "P?", "W?", "?", "C?", "A?", "AX", "X" };
  for (const char *v : kOk) if (!strcmp(verb, v)) return true;
  return false;
}
