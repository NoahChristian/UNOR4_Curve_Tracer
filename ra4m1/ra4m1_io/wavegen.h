// wavegen.h - a repeating waveform on one card's voltage DAC, no readback.
//
// Included from ra4m1_io.ino after the globals, applySlot() and note() it
// uses; an .ino is one translation unit, so the order is the declaration.
//
// WHAT IT IS.  A hardware timer interrupts every tick, a fixed period of at
// least WAVE_TICK_MIN_US.  Each tick advances the phase by a fixed step,
// computes the DAC code for that instant, and starts a write of it to the
// voltage channel - without waiting for the write to finish.  The I2C driver
// sends it from its own interrupts, and the next tick collects the result.
//
// WHY A TIMER, NOT THE MAIN LOOP.  This used to write from loop(), in bursts
// of 1 ms, and between bursts the loop answered the host, checked leases and
// refreshed the watchdog.  Measured 2026-12-20, that held the output flat for
// up to about 390 us at a time, about 0.3 times a second: the 3 to 4 times
// longer step seen on the scope.  Paced by a timer, nothing the loop does
// reaches the output's timing; the loop only reports.
//
// A WHOLE NUMBER OF POINTS PER PERIOD where that is possible.  At or above
// WAVE_LOCK_HZ the tick is stretched, by at most a factor of two, to fit a
// whole number of ticks into one period, so every cycle is drawn from the
// same points and looks the same.  Below it the tick is WAVE_TICK_MIN_US
// and the points fall where they fall, which at that many points per
// period is no longer visible.
//
// EVERY POINT IS COMPUTED, NOT LOOKED UP.  A table of 256 points capped the
// wave at about 7 effective bits however slow it ran, because there were only
// 256 distinct values to send.  Computed per write, a slow wave steps one DAC
// code at a time and keeps the converter's full resolution.  The cost is one
// cosf() or expf() per tick, a few microseconds inside the timer interrupt,
// which runs below the I2C and UART interrupts so it never delays them.
//
// WHY NO READBACK.  A converter read takes about 160 ms and holds the bus, so
// one read per point would cap the wave near 6 Hz.  The cost is that a point
// clipped by the current limit is invisible here.  The limit itself is still
// hardware and still set, so a short is limited; what is lost is knowing.
//
// THE BUS RUNS AT 400 kHz WHILE A WAVE RUNS, and drops back to 100 kHz when
// it stops.  One update is a four-byte write, about 99 us measured.  The
// core's 400 kHz setting is faster than the name (see docs/open-items.md);
// it is left as it is because a sweep of the clock's low time showed no
// effect on the failures.
//
// EVERYTHING ELSE ON THE BUS IS REFUSED WHILE A WAVE RUNS (see
// waveVerbAllowed()), because the timer owns it: a converter read would
// collide with a write in flight, and a setpoint on the driven card would
// fight the wave.
//
// SAFETY IS THE SAME AS ANY OTHER ENABLED OUTPUT.  The driven card holds a
// lease from the stream that started it, renewed by that stream's traffic;
// X, the lease expiring, and WAVE_FAIL_MAX failed writes in a row all stop
// the wave and take the outputs safe.  The interrupt cannot do that itself -
// going safe uses the blocking Wire calls - so it asks, and waveTick() does it
// on the loop's next pass.

#define WAVE_PHASE_BITS   40          // phase accumulator: one period = 2^40
#define WAVE_TICK_MIN_US  130.0       // a write takes about 117 us at WAVE_I2C_BRL
#define WAVE_LOCK_HZ      9.0f        // whole points per period at or above this
#define WAVE_FAIL_MAX     20          // consecutive failed writes before safe
#define WAVE_TIMER_IPL    14          // below I2C (12), so it never delays a transfer
#define WAVE_I2C_FAST     400000UL
#define WAVE_I2C_NORMAL   100000UL

// THE SCL LOW TIME, IN SPEC.  Wire.setClock(400000) programs a bit rate low
// (BRL) of 16 at the 24 MHz PCLKB, with the noise filter on: an SCL low of
// about 0.85 us, where fast mode and the LTC2655 and LTC4316 all ask for at
// least 1.3 us, so the bus ran at roughly 485 to 535 kHz.  BRL 28 gives
// (28 + 3 + 1) / 24 MHz = 1.33 us.  The core's setClock() has only fixed
// presets, so the register is written after it.  The top three bits of
// ICBRL read as 1.  A sweep of BRL 16 to 31 showed no link to the failed
// writes (docs/open-items.md); this is for margin, and costs about 14 % of
// the write rate.
#define WAVE_I2C_BRL      28
#define WAVE_TRIG_PIN     7           // scope trigger: D7, unused by the cards

// THE DRIVER'S HANDLE AND STATUS, from inside the core's Wire object.  Both
// are private.  An explicit template instantiation may name a private member
// (the access check does not apply there), as linktx.h does for the UART, so
// these yield pointers to them without editing the core.  If the core renames
// either, this stops compiling rather than doing something else.
struct WaveCtrlTag { typedef iic_master_instance_ctrl_t TwoWire::*type; };
struct WaveStatTag { typedef volatile WireStatus_t TwoWire::*type; };
template <typename Tag, typename Tag::type M> struct WaveRob {
  friend typename Tag::type waveMember(Tag) { return M; }
};
typename WaveCtrlTag::type waveMember(WaveCtrlTag);
typename WaveStatTag::type waveMember(WaveStatTag);
template struct WaveRob<WaveCtrlTag, &TwoWire::m_i2c_ctrl>;
template struct WaveRob<WaveStatTag, &TwoWire::bus_status>;

static iic_master_instance_ctrl_t *waveI2c(void) {
  return &(Wire.*waveMember(WaveCtrlTag()));
}
static volatile WireStatus_t *waveBusStatus(void) {
  return &(Wire.*waveMember(WaveStatTag()));
}

// The CPU's cycle counter: one register read.  Enabled in waveStart().
static inline uint32_t waveCyc(void) { return DWT->CYCCNT; }

// A pulse on D7 for a scope: 2 us after a failed write, 10 us at a tick that
// found the previous write still running.  Trigger on pulse width to tell
// them apart.
static void waveTrig(uint32_t us) {
  digitalWrite(WAVE_TRIG_PIN, HIGH);
  delayMicroseconds(us);
  digitalWrite(WAVE_TRIG_PIN, LOW);
}

enum { WAVE_SINE = 0, WAVE_TRIANGLE, WAVE_SQUARE, WAVE_EXP, WAVE_RAMP,
       WAVE__COUNT };

typedef struct {
  volatile bool on;           // the timer is generating
  volatile bool stopReq;      // the interrupt asks the loop to go safe
  uint8_t  slot, shape, dac;
  float    freq, vlo, vhi, tau;
  float    ea, eb;            // exp: the RC node's steady-state swing
  uint64_t phase, inc;        // inc: phase per tick
  double   tickUs;            // the tick actually used
  uint8_t  buf[3];            // the write in flight; the driver reads from here
  volatile bool busy;         // a write is in flight
  uint16_t pend;              // the code being written
  uint16_t last;              // the code now on the DAC
  uint32_t startCyc, tickCyc; // when the write in flight began; the last tick
  volatile uint32_t writes, errs, fails;
  volatile uint32_t rateN;    // writes since rateT0
  uint32_t rateT0;
  float    rate;              // writes per second, last full second
  // gapMax: the longest time between two ticks, us, since the last status -
  // the timer's own jitter.  gaps: ticks that found the previous write still
  // running, so their point was skipped and the output held one tick longer.
  volatile uint32_t gapMax, gaps;
  uint32_t rxLines;           // lines from the host while running
  // The last failed write, for the note the loop sends: the code tried, the
  // code on the DAC, and how long the transfer ran, in cycles.
  volatile bool failNew;
  uint16_t failCode, failPrev;
  uint32_t failCyc;
  uint32_t t0Ms;              // millis() at the start
} WaveState;

static WaveState gW;
static FspTimer  gWaveTimer;
static bool      gWaveTimerOk = false;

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

// THE TICK.  Runs in the timer interrupt.  First collects the write the last
// tick started, then starts the next one.
static void waveIsr(timer_callback_args_t *) {
  if (!gW.on) return;
  const uint32_t now = waveCyc();
  const uint32_t dt = (now - gW.tickCyc) / 48UL;
  gW.tickCyc = now;
  if (dt > gW.gapMax) gW.gapMax = dt;

  const uint64_t mask = (1ULL << WAVE_PHASE_BITS) - 1ULL;
  gW.phase = (gW.phase + gW.inc) & mask;

  if (gW.busy) {
    const WireStatus_t s = *waveBusStatus();
    if (s == WIRE_STATUS_UNSET) {      // still on the wire: skip this point
      gW.gaps++;
      waveTrig(10);
      return;
    }
    gW.busy = false;
    if (s == WIRE_STATUS_TX_COMPLETED) {
      gW.last = gW.pend;
      gSt[gW.slot].v = gW.pend;
      gW.writes++;
      gW.rateN++;
      gW.fails = 0;
    } else {
      waveTrig(2);
      gW.errs++;
      gW.failCode = gW.pend;
      gW.failPrev = gW.last;
      gW.failCyc  = now - gW.startCyc;
      gW.failNew  = true;
      if (++gW.fails >= WAVE_FAIL_MAX) {
        gW.on = false;
        gW.stopReq = true;
        return;
      }
      // fall through: this tick's point is the retry
    }
  }

  // The top 24 bits of the phase, which is all a float can carry.
  const uint16_t code =
      waveCode((float)(uint32_t)(gW.phase >> (WAVE_PHASE_BITS - 24)) *
               (1.0f / 16777216.0f));
  if (code == gW.last) return;         // a held level costs no bus time

  gW.buf[0] = (uint8_t)(SMU_DAC_CMD_WRITE_UPDATE | (SMU_DAC_V & 0x0F));
  gW.buf[1] = (uint8_t)(code >> 8);
  gW.buf[2] = (uint8_t)(code & 0xFF);
  gW.pend = code;
  *waveBusStatus() = WIRE_STATUS_UNSET;
  gW.startCyc = waveCyc();
  if (R_IIC_MASTER_Write(waveI2c(), gW.buf, 3, false) == FSP_SUCCESS) {
    gW.busy = true;
  } else {
    gW.errs++;
    if (++gW.fails >= WAVE_FAIL_MAX) { gW.on = false; gW.stopReq = true; }
  }
}

// Waits, briefly, for a write the interrupt left in flight.  A transfer is
// about 99 us; 2 ms is the bound so a wedged bus cannot hang the loop here.
static void waveDrain(void) {
  const uint32_t t0 = micros();
  while (gW.busy && *waveBusStatus() == WIRE_STATUS_UNSET &&
         (uint32_t)(micros() - t0) < 2000UL) { }
  gW.busy = false;
}

// Stop generating.  Leaves the output where it is; the caller decides what
// happens to it next.  Restores the bus speed every other path assumes.
static void waveHalt(void) {
  const bool was = gW.on || gW.stopReq;
  gW.on = false;
  if (gWaveTimerOk) gWaveTimer.stop();
  if (!was) return;
  gW.stopReq = false;
  waveDrain();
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

// One note per failed write, at most one per 50 ms: failures can come a tick
// apart, a note takes about 5 ms to send, and unthrottled they would fill the
// transmit queue.  c and p: the code tried and the code on the DAC; cy: how
// long the transfer ran, cycles at 48 MHz; t: milliseconds into the run;
// n: every failure so far, including the ones not noted.
static void waveFailNote(void) {
  static uint32_t lastMs = 0;
  if (!gW.failNew) return;
  const uint32_t ms = millis();
  if ((uint32_t)(ms - lastMs) < 50UL) return;
  lastMs = ms;
  gW.failNew = false;
  char b[96];
  snprintf(b, sizeof(b), "wd c=%u p=%u cy=%lu t=%lu n=%lu",
           (unsigned)gW.failCode, (unsigned)gW.failPrev,
           (unsigned long)gW.failCyc, (unsigned long)(ms - gW.t0Ms),
           (unsigned long)gW.errs);
  note(b);
}

// The tick, and the phase step that goes with it.  See "A WHOLE NUMBER OF
// POINTS PER PERIOD" above.
static void wavePlan(float f) {
  const double full = (double)(1ULL << WAVE_PHASE_BITS);
  double tick = WAVE_TICK_MIN_US;
  if (f >= WAVE_LOCK_HZ) {
    const double ppp = 1e6 / ((double)f * WAVE_TICK_MIN_US);
    const uint32_t n = (uint32_t)ppp;
    if (n >= 2) {
      tick = 1e6 / ((double)f * (double)n);
      gW.inc = (uint64_t)(full / (double)n + 0.5);
      gW.tickUs = tick;
      return;
    }
  }
  gW.tickUs = tick;
  gW.inc = (uint64_t)((double)f * tick * full / 1e6 + 0.5);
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
  // NOT WHILE A SHUTDOWN IS STILL BEING RETRIED.  Some output did not
  // acknowledge its safe writes and may still be live (see retrySafe()).
  // Starting a wave on top of that would drive the bus at 400 kHz against
  // the fault the retry is waiting out, and re-enable outputs while the
  // host has been told they are going safe (outside review, 2026-12-23).
  if (gSafePend) {
    note("A refused: a shutdown is still being retried; outputs not confirmed safe");
    return;
  }
  if (slot < 0 || slot > 7 || !(gSlotMask & (1u << (uint8_t)slot))) {
    note("A refused: that slot is not present");
    return;
  }
  if (gCalState[slot] == SMU_REC_CORRUPT) {
    note("A refused: that slot's calibration record fails its check");
    return;
  }
  if (shape < 0 || shape >= WAVE__COUNT) { note("A refused: shape 0..4"); return; }
  if (!(f >= 0.01f && f <= 1e6f / (2.0f * (float)WAVE_TICK_MIN_US))) { note("A refused: freq 0.01 Hz to two points a cycle"); return; }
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

  // The timer, once: the first wave claims one and keeps it.
  if (!gWaveTimerOk) {
    uint8_t type = 0;
    const int8_t ch = FspTimer::get_available_timer(type);
    gWaveTimerOk = ch >= 0 &&
        gWaveTimer.begin(TIMER_MODE_PERIODIC, type, (uint8_t)ch,
                         (float)(1e6 / WAVE_TICK_MIN_US), 0.0f, waveIsr) &&
        gWaveTimer.setup_overflow_irq(WAVE_TIMER_IPL) &&
        gWaveTimer.open();
    if (gWaveTimerOk) gWaveTimer.stop();
  }
  if (!gWaveTimerOk) { note("A refused: no timer free for the wave"); return; }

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
    note("A refused: the first write failed; going safe");
    safeAllRecorded();
    return;
  }

  memset((void *)&gW, 0, sizeof(gW));
  gW.slot  = (uint8_t)slot;
  gW.shape = (uint8_t)shape;
  gW.dac   = kSmuSlot[slot].dac;
  gW.freq = f; gW.vlo = vlo; gW.vhi = vhi; gW.tau = tau;
  gW.eb    = 1.0f / (1.0f + expf(-1.0f / tau));
  gW.ea    = 1.0f - gW.eb;
  wavePlan(f);
  gW.last  = (uint16_t)cLo;
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
  gW.rateT0 = millis();
  gW.t0Ms = gW.rateT0;
  pinMode(WAVE_TRIG_PIN, OUTPUT);
  digitalWrite(WAVE_TRIG_PIN, LOW);

  // The bus at 400 kHz, and the DAC's address set once: every write the
  // interrupt starts goes to the same converter.
  Wire.setClock(WAVE_I2C_FAST);
  R_IIC1->ICBRL = (uint8_t)(0xE0 | (WAVE_I2C_BRL & 0x1F));
  R_IIC_MASTER_SlaveAddressSet(waveI2c(), gW.dac, I2C_MASTER_ADDR_MODE_7BIT);

  gTxBytes = 0;
  linkTxQueue(true);
  gW.tickCyc = waveCyc();
  gW.on = true;
  gWaveTimer.set_period_us(gW.tickUs);
  gWaveTimer.start();
  gOut->print("e "); gOut->print(gW.slot); gOut->println(" 1");
  waveStatus();
}

// AX: stop, and bring the output to 0 V, still enabled; the host disables.
static void waveStop(void) {
  if (gW.on || gW.stopReq) {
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

// Every loop pass.  The timer does the writing; this sends to the host, goes
// safe when the interrupt asks, and keeps the rate.
static void waveTick(void) {
  linkTxPump();
  if (gW.stopReq) {
    waveHalt();
    note("wave stopped: DAC writes failing; going safe");
    safeAllRecorded();
    waveStatus();
    return;
  }
  if (!gW.on) return;
  waveFailNote();
  const uint32_t ms = millis();
  if ((uint32_t)(ms - gW.rateT0) >= 1000UL) {
    const uint32_t n = gW.rateN;
    gW.rateN = 0;
    gW.rate = n * 1000.0f / (float)(ms - gW.rateT0);
    gW.rateT0 = ms;
  }
}

// What may run beside a wave: nothing that uses the bus, except stopping.
static bool waveVerbAllowed(const char *verb) {
  static const char *const kOk[] = { "P?", "W?", "?", "C?", "A?", "AX", "X" };
  for (const char *v : kOk) if (!strcmp(verb, v)) return true;
  return false;
}
