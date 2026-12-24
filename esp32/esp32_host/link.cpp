// Inter-processor link implementation.  See link.h for the protocol.
//
// SERIAL_AT is the UART to the RA4M1, already opened by esp_uno_r4_setup();
// there is nothing to begin here.  Diagnostics go to USBSerial and never to
// Serial, because Serial IS this link - a diagnostic printed there is one
// nobody can read, and worse, it is indistinguishable from a protocol line to
// the chip at the other end.

#include "link.h"

#include <esp_uno_r4.h>

static char     gLine[LINK_LINE_MAX];
static uint16_t gLineN   = 0;
static bool     gOverrun = false;

static uint32_t gLastRx  = 0;
static uint32_t gLastPing = 0;
static bool     gEverRx  = false;

static uint8_t  gSlotMask  = 0;
static uint8_t  gSlotCount = 0;
static bool     gInvValid  = false;

static SmuCal   gCal[LINK_MAX_SLOTS];
static bool     gCalOk[LINK_MAX_SLOTS];
static uint16_t gCalChk[LINK_MAX_SLOTS];
static bool     gUnitKnown[LINK_MAX_SLOTS];
static uint8_t  gUnitState[LINK_MAX_SLOTS];
static uint16_t gUnitId[LINK_MAX_SLOTS];
static uint32_t gUnitProv[LINK_MAX_SLOTS];
static bool     gUnitProvOk[LINK_MAX_SLOTS];

static LinkReading gRd[LINK_MAX_SLOTS];
static LinkTemp    gTm[LINK_MAX_SLOTS];
static LinkMcuTemp gMcuTm;
static bool        gGroupIsTemp = false;

static uint16_t gSetVa[LINK_MAX_SLOTS], gSetVb[LINK_MAX_SLOTS], gSetVc[LINK_MAX_SLOTS];
static bool     gSetOk[LINK_MAX_SLOTS];
// SETPOINTS SENT AND NOT YET ECHOED, per slot.  A bare "an echo arrived"
// flag took the echo of an EARLIER setpoint for the latest one: a 0 V rest
// whose echo landed after the next point's `S` was sent made a refused `S`
// read as acknowledged, and the run stored the commanded voltage against an
// output sitting at 0 V (code review, 2026-12-23; replayed by
// tests/host/tests.cpp).  The slave answers commands in order, so an echo
// completes the oldest outstanding `S`, and only zero outstanding is an
// acknowledgment of the latest.  A refused `S` gets no echo and stays
// outstanding until the next `x`, which comes after everything sent before
// the `X` was handled - so `x` is where the count is known to be zero again.
static uint8_t  gSetPend[LINK_MAX_SLOTS];

static uint32_t gGroupSeq    = 0;
static bool     gGroupOpen   = false;

// The slave's last identity report, captured by the pump and served from
// here.  Refreshed on discovery, which runs at host boot and on every
// detected slave reboot - exactly the moments the answer can have changed,
// and now that the RA4M1 can be reflashed over the air, the moments it does.
//
// CACHED RATHER THAN FETCHED ON DEMAND.  A request-time fetch would mean a
// synchronous wait inside an HTTP handler on a board whose sequencer also
// needs the loop, to collect a reply that has no terminator in its format.
// Asking when discovery already asks costs one more line on the wire and no
// new waiting machinery.
static char     gWho[640]    = {0};
static size_t   gWhoLen      = 0;
static bool     gWhoCap      = false;
static uint32_t gGroupSentMs = 0;
static bool     gGroupTmo    = false;

static uint32_t gSlaveMs     = 0;    // the slave's own millis(), from `p`
static bool     gRebootFlag  = false;
static uint8_t  gEnMask      = 0;    // from `e` echoes; see onEnable()
static uint8_t  gSafeBad     = 0;    // last `x`: slots not acknowledged safe
static uint32_t gSafeSeq     = 0;    // counts `x` replies; see linkSafeAllWait()
static uint8_t  gSlaveState  = 0;    // ping state: 0 safe, 1 armed, 2 lease

static char     gNote[96];

/* ------------------------------------------------------------- helpers --- */

// strtok_r over a mutable buffer.  No String anywhere in the receive path:
// this runs on every line the slave emits, and a heap allocation per line in
// a parser that also runs during a sweep is how a long run turns into a
// fragmentation problem hours in.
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

static bool tokI32(char **cur, int32_t *out) {
  char *t = nextTok(cur);
  if (!t) return false;
  char *end = nullptr;
  long v = strtol(t, &end, 10);
  if (end == t || (end && *end)) return false;
  *out = (int32_t)v;
  return true;
}

static bool tokU32(char **cur, uint32_t *out) {
  int32_t v;
  if (!tokI32(cur, &v)) return false;
  if (v < 0) return false;
  *out = (uint32_t)v;
  return true;
}

static bool tokFloat(char **cur, float *out) {
  char *t = nextTok(cur);
  if (!t) return false;
  char *end = nullptr;
  double v = strtod(t, &end);
  if (end == t || (end && *end)) return false;
  // NaN and infinity are rejected rather than stored.  A NaN that reaches the
  // JSON writer emits a bare `nan`, which is not valid JSON, and the page
  // then blanks with a parse error that points at the browser instead of at
  // the link.  Refusing it here keeps that failure where it starts.
  if (isnan(v) || isinf(v)) return false;
  *out = (float)v;
  return true;
}

// A calibration constant, as the raw IEEE-754 bit pattern in hex.  The `c`
// line uses this for every float and ordinary decimal for none of them; see
// the explanation on smuF32ToHex() in smucal.h, which is shared by both chips
// so the two sides cannot drift into different encodings.
static bool tokF32Hex(char **cur, float *out) {
  const char *t = nextTok(cur);
  if (!t) return false;
  return smuF32FromHex(t, out);
}

static bool slotOk(int32_t s) { return s >= 0 && s < LINK_MAX_SLOTS; }

/* --------------------------------------------------------------- parse --- */

static void onPing(char *cur) {
  uint32_t ms = 0, seq = 0, state = 0;
  if (!tokU32(&cur, &ms)) return;
  (void)tokU32(&cur, &seq);
  // 0 safe, 1 armed, 2 safe because a lease expired.  Kept so a sweep that
  // finds its outputs off can say the lease is why.
  if (tokU32(&cur, &state) && state <= 2) gSlaveState = (uint8_t)state;

  // A slave millis() that went BACKWARDS is a reboot.  Nothing else can make
  // a monotonic counter decrease, and the slave cannot announce its own boot
  // reliably - the announcement is the one line most likely to be lost, since
  // it is emitted while the host may not yet be listening.
  if (gSlaveMs && ms + 1000UL < gSlaveMs) gRebootFlag = true;
  gSlaveMs = ms;
}

// THE SLAVE'S WORD FOR WHAT IS LIVE, NOT THE HOST'S INTENT.  `e` is the
// slave's echo of a state it has already written to channel D, so tracking it
// here records what the hardware is doing rather than what was asked for -
// which is the whole difference when the question is what the DUT saw.  This
// echo used to be dropped; it is kept now because the slave cannot remember
// its own history across a reset (see ioboot.h in the RA4M1 sketch) and this
// is the half that can.
static void onEnable(char *cur) {
  int32_t slot = 0, on = 0;
  if (!tokI32(&cur, &slot) || !slotOk(slot)) return;
  if (!tokI32(&cur, &on)) return;
  if (on) gEnMask |= (uint8_t)(1u << (uint8_t)slot);
  else    gEnMask &= (uint8_t)~(1u << (uint8_t)slot);
}

static void onInventory(char *cur) {
  int32_t n = 0, mask = 0;
  if (!tokI32(&cur, &n) || !tokI32(&cur, &mask)) return;
  if (n < 0 || n > LINK_MAX_SLOTS || mask < 0 || mask > 0xFF) return;
  gSlotCount = (uint8_t)n;
  gSlotMask  = (uint8_t)mask;
  gInvValid  = true;
}

static void onCal(char *cur) {
  int32_t slot = 0;
  if (!tokI32(&cur, &slot) || !slotOk(slot)) return;

  int32_t key = 0, vmo = 0, io = 0, chk = 0;
  float vsl = 0, vml = 0, iml = 0, ir = 0;
  if (!tokI32(&cur, &key))      return;
  if (!tokF32Hex(&cur, &vsl))   return;
  if (!tokI32(&cur, &vmo))      return;
  if (!tokF32Hex(&cur, &vml))   return;
  if (!tokF32Hex(&cur, &iml))   return;
  if (!tokF32Hex(&cur, &ir))    return;
  if (!tokI32(&cur, &io))       return;
  if (!tokI32(&cur, &chk))      return;

  SmuCal *c = &gCal[slot];
  smuCalDefaults(c);
  // Types match smucal.h EXACTLY: cal_key is uint16_t and i_meas_offset is
  // int32_t.  Both were written as (int16_t) here first, which truncated the
  // offset silently - an i_meas_offset outside +-32767 would have wrapped to
  // a small number of the wrong sign and produced a current reading that was
  // merely wrong rather than obviously broken.  The reference typical is
  // -2420 and today's measured fit gives -1494, so nothing would have
  // revealed it on this bench; it would have waited for a board whose offset
  // is larger.
  c->cal_key       = (uint16_t)key;
  c->v_src_lsb     = vsl;
  c->v_meas_offset = vmo;
  c->v_meas_lsb    = vml;
  c->i_meas_lsb    = iml;
  c->i_meas_rout   = ir;
  c->i_meas_offset = (int32_t)io;

  // Each converter's temperature code at 298.000 K, appended after the
  // check.  Optional, so an older RA4M1 image still parses; absent, the
  // typical from smuCalDefaults() stands, and linkTempOwn() says so.
  int32_t tv = 0, ti = 0;
  if (tokI32(&cur, &tv) && tokI32(&cur, &ti) && tv > 0 && ti > 0) {
    c->tdie_vadc_code = tv;
    c->tdie_iadc_code = ti;
  }

  gCalChk[slot] = (uint16_t)chk;
  // VALID MEANS THE SLAVE'S OWN SELF-CHECK PASSED, not merely that the line
  // parsed.  A cal record with a flipped bit parses perfectly and then
  // produces a plausible curve that is wrong by a scale factor, which is the
  // hardest kind of wrong to notice.  smuCalSelfCheck() re-derives four
  // internal consistency relations; a non-zero return names which broke.
  gCalOk[slot] = (chk == 0);
}

// u <slot> <state> <unit_id> [<prov hex>]
//
// The provenance word is optional: an older slave image stops after unit_id,
// and then linkUnitProvKnown() stays false rather than reporting 0, which
// would read as "every field typical".
static void onUnit(char *cur) {
  int32_t slot = 0, state = 0, unit = 0;
  if (!tokI32(&cur, &slot) || !slotOk(slot)) return;
  if (!tokI32(&cur, &state) || state < 0 || state > 255) return;
  if (!tokI32(&cur, &unit)  || unit < 0  || unit > 0xFFFF) return;
  gUnitState[slot] = (uint8_t)state;
  gUnitId[slot]    = (uint16_t)unit;
  gUnitKnown[slot] = true;
  gUnitProvOk[slot] = false;
  char *t = nextTok(&cur);
  if (t) {
    char *end = nullptr;
    const unsigned long v = strtoul(t, &end, 16);
    if (end != t && end && !*end) {
      gUnitProv[slot]   = (uint32_t)v;
      gUnitProvOk[slot] = true;
    }
  }
}

static void onSetpointEcho(char *cur) {
  int32_t slot = 0, va = 0, vb = 0, vc = 0;
  if (!tokI32(&cur, &slot) || !slotOk(slot)) return;
  if (!tokI32(&cur, &va) || !tokI32(&cur, &vb) || !tokI32(&cur, &vc)) return;
  gSetVa[slot] = (uint16_t)va;
  gSetVb[slot] = (uint16_t)vb;
  gSetVc[slot] = (uint16_t)vc;
  if (gSetPend[slot]) gSetPend[slot]--;
  gSetOk[slot] = (gSetPend[slot] == 0);
}

static void onReading(char *cur) {
  int32_t slot = 0;
  if (!tokI32(&cur, &slot) || !slotOk(slot)) return;

  LinkReading r;
  memset(&r, 0, sizeof(r));

  int32_t vok = 0, iok = 0, fl = 0;
  if (!tokI32(&cur, &r.vcode))  return;
  if (!tokI32(&cur, &r.icode))  return;
  if (!tokFloat(&cur, &r.volts))return;
  if (!tokFloat(&cur, &r.amps)) return;
  if (!tokI32(&cur, &vok))      return;
  if (!tokI32(&cur, &iok))      return;
  if (!tokI32(&cur, &fl))       return;
  if (!tokU32(&cur, &r.t0_ms))  return;
  if (!tokU32(&cur, &r.t1_ms))  return;

  r.vok   = (vok != 0);
  r.iok   = (iok != 0);
  r.flags = (uint16_t)fl;
  r.valid = true;

  gRd[slot] = r;
}

// rt <slot> <vcode> <icode> <vrc> <irc> <vok> <iok>
//
// THE ok FLAGS ARE THE SLAVE'S VALUE CHECK, NOT A STATUS.  A converter whose
// temperature mode silently failed to engage returns rc=0 and an ordinary
// conversion; only the magnitude can tell, so the slave compares against the
// plausible window and says so.  A zero here means "that is not a
// temperature", which is a different thing from a failed read, and the rc
// fields are carried alongside so the two can be told apart.
static void onTempReading(char *cur) {
  int32_t slot = 0;
  if (!tokI32(&cur, &slot) || !slotOk(slot)) return;

  LinkTemp t;
  memset(&t, 0, sizeof(t));

  int32_t vrc = 0, irc = 0, vok = 0, iok = 0;
  if (!tokI32(&cur, &t.vcode)) return;
  if (!tokI32(&cur, &t.icode)) return;
  if (!tokI32(&cur, &vrc))     return;
  if (!tokI32(&cur, &irc))     return;
  if (!tokI32(&cur, &vok))     return;
  if (!tokI32(&cur, &iok))     return;

  t.vrc   = (uint8_t)vrc;
  t.irc   = (uint8_t)irc;
  t.vok   = (vok != 0);
  t.iok   = (iok != 0);
  t.valid = true;
  t.at_ms = millis();

  gTm[slot] = t;
}

// rm <tcode> <refcode> <cal125> <ok>  -  see LinkMcuTemp in link.h.
static void onMcuTemp(char *cur) {
  LinkMcuTemp m;
  memset(&m, 0, sizeof(m));
  int32_t ok = 0;
  if (!tokI32(&cur, &m.tcode))   return;
  if (!tokI32(&cur, &m.refcode)) return;
  if (!tokI32(&cur, &m.cal125))  return;
  if (!tokI32(&cur, &ok))        return;
  m.ok    = (ok != 0);
  m.valid = true;
  gMcuTm  = m;
}

static void onGroupEnd(char *cur) {
  uint32_t seq = 0, ms = 0, n = 0;
  (void)tokU32(&cur, &seq);
  (void)tokU32(&cur, &ms);
  (void)tokU32(&cur, &n);
  gGroupOpen = false;
  gGroupTmo  = false;
  gGroupSeq++;          // the ONLY place this advances
}

static void onNote(char *cur) {
  while (*cur == ' ') cur++;
  snprintf(gNote, sizeof(gNote), "%s", cur);
}

// a <on> <slot> <shape> <writes> <rate> <errs>
static LinkWave gWave = {};

// x [<mask>] - every output was taken safe.  mask, from an image that sends
// it, is the slots whose safe writes the DAC did NOT acknowledge: those may
// still be live, so they stay in the enable mask until the slave's retry
// reports each with `e <slot> 0`.  A bare `x`, from an older image, means all
// off, as it always did.
static void onSafe(char *cur) {
  int32_t bad = 0;
  if (!tokI32(&cur, &bad) || bad < 0 || bad > 255) bad = 0;
  gEnMask   = (uint8_t)bad;
  gSafeBad  = (uint8_t)bad;
  gSafeSeq++;
  gWave.on  = false;
  // Every `S` sent before the `X` has been answered or refused by now, and
  // the safe zeroed every setpoint: nothing is outstanding and nothing set.
  memset(gSetPend, 0, sizeof(gSetPend));
  memset(gSetOk, 0, sizeof(gSetOk));
}

static void onWave(char *cur) {
  int32_t on = 0, slot = 0, shape = 0, rate = 0;
  uint32_t writes = 0, errs = 0;
  if (!tokI32(&cur, &on) || !tokI32(&cur, &slot) || !tokI32(&cur, &shape) ||
      !tokU32(&cur, &writes) || !tokI32(&cur, &rate) || !tokU32(&cur, &errs)) {
    return;
  }
  gWave.valid  = true;
  gWave.on     = on != 0;
  gWave.slot   = (uint8_t)slot;
  gWave.shape  = (uint8_t)shape;
  gWave.writes = writes;
  gWave.rate   = rate;
  gWave.errs   = errs;
  uint32_t g = 0, n = 0, tx = 0, rx = 0;
  if (tokU32(&cur, &g) && tokU32(&cur, &n) && tokU32(&cur, &tx) &&
      tokU32(&cur, &rx)) {
    gWave.gap_max_us = g; gWave.gaps = n; gWave.tx_bytes = tx; gWave.rx_lines = rx;
  } else {
    gWave.gap_max_us = gWave.gaps = gWave.tx_bytes = gWave.rx_lines = 0;
  }
  gWave.seq++;
  gWave.t_ms   = millis();
}

// linkRelay()'s capture.  Static and bounded: an EEPROM page read is one
// line of about 50 characters, and `?` is under a kilobyte.
static bool     gRelayCap = false;
static char     gRelayBuf[1536];
static uint16_t gRelayLen = 0;

static bool relayIsTraffic(const char *s) {
  static const char *const kTraffic[] = { "p ", "r ", "rt ", "rm ", "rr " };
  for (const char *t : kTraffic) {
    if (!strncmp(s, t, strlen(t))) return true;
  }
  return false;
}

static void handleLine(char *s) {
  // Strip a trailing CR, so a slave that sends CRLF is not a different
  // protocol from one that sends LF.
  size_t n = strlen(s);
  while (n && (s[n - 1] == '\r' || s[n - 1] == ' ')) s[--n] = '\0';
  if (!n) return;

  gLastRx = millis();
  gEverRx = true;

  // A RELAY IN PROGRESS takes a copy of the line whole, before anything
  // below splits it.  The link's own traffic is left out, so the caller
  // sees the reply to what it sent and not the pings that crossed it.
  if (gRelayCap && !relayIsTraffic(s)) {
    if (gRelayLen + n + 2 < sizeof(gRelayBuf)) {
      memcpy(gRelayBuf + gRelayLen, s, n);
      gRelayLen += (uint16_t)n;
      gRelayBuf[gRelayLen++] = '\n';
      gRelayBuf[gRelayLen]   = '\0';
    }
  }

  // THE SLAVE'S IDENTITY REPORT, captured whole before nextTok() gets to it -
  // that call writes NULs into the line to split it, and a whoami line's
  // value is a single field that must survive intact.
  //
  // Telling a report line from a reply is by the FIRST SPACE, which is not a
  // heuristic so much as a property of the two grammars: every verb this link
  // speaks is one or two characters ("p", "rr", "!"), and every whoami label
  // is at least five ("appid", "built", "slots").  Nothing lands in between.
  //
  // BOUNDED, because the spec says a reader decides how far it is willing to
  // read and a device that never stops talking must not be able to grow a
  // buffer.  Overflow ends the capture and keeps what fit; it does not wrap
  // and it does not keep appending.
  {
    const char *sp = strchr(s, ' ');
    const size_t firstSpace = sp ? (size_t)(sp - s) : (size_t)n;

    if (!strncmp(s, "schema ", 7)) {
      gWhoLen = 0;                 // a new report replaces the old one whole
      gWhoCap = true;
    } else if (gWhoCap && firstSpace < 4) {
      gWhoCap = false;             // a reply arrived; the report is over
    }

    if (gWhoCap) {
      if (gWhoLen + n + 2 < sizeof(gWho)) {
        memcpy(gWho + gWhoLen, s, n);
        gWhoLen += n;
        gWho[gWhoLen++] = '\n';
        gWho[gWhoLen]   = '\0';
      } else {
        gWhoCap = false;           // kept what fit, stopped reading
      }
      return;
    }
  }

  char *cur = s;
  char *verb = nextTok(&cur);
  if (!verb) return;

  if (!strcmp(verb, "p"))       onPing(cur);
  else if (!strcmp(verb, "b"))  onInventory(cur);
  else if (!strcmp(verb, "c"))  onCal(cur);
  else if (!strcmp(verb, "u"))  onUnit(cur);
  else if (!strcmp(verb, "s"))  onSetpointEcho(cur);
  else if (!strcmp(verb, "r"))  onReading(cur);
  else if (!strcmp(verb, "rt")) onTempReading(cur);
  else if (!strcmp(verb, "rm")) onMcuTemp(cur);
  else if (!strcmp(verb, "rr")) onGroupEnd(cur);
  else if (!strcmp(verb, "!"))  onNote(cur);
  else if (!strcmp(verb, "e"))  onEnable(cur);
  else if (!strcmp(verb, "a"))  onWave(cur);
  else if (!strcmp(verb, "x"))  onSafe(cur);
  // Anything else is dropped in silence.  Answering an unrecognized line
  // would have the two sides generating traffic at each other.
}

/* ----------------------------------------------------------------- api --- */

void linkBegin(void) {
  gLineN = 0;
  gOverrun = false;
  memset(gRd, 0, sizeof(gRd));
  memset(gCalOk, 0, sizeof(gCalOk));
  memset(gUnitKnown, 0, sizeof(gUnitKnown));
  memset(gSetOk, 0, sizeof(gSetOk));
  memset(gSetPend, 0, sizeof(gSetPend));
  gNote[0] = '\0';
}

// QUIESCED, for the one operation during which the slave is not a slave: a
// firmware update, where it sits in its ROM bootloader and the application
// that answers these verbs is not running.
//
// This stops the PUMP, not the UART.  The bootloader is on a different wire
// entirely - Serial0 on GPIO 44/43 - so the link's own Serial1 is not the
// contended resource.  What has to stop is this file TALKING: a `P?` sent
// into a chip that is mid-erase gets no reply, the staleness logic reads
// that as a dead slave, and anything watching linkUp() would start
// reporting a fault that is really a scheduled absence.
//
// It also means a sweep cannot be commanded into a chip that is being
// erased.  seqOwns() already refuses an overlapping run, but that guards the
// sequencer against itself; this guards it against the updater.
static bool gQuiet = false;

void linkQuiesce(void) {
  gQuiet = true;
  gGroupOpen = false;     // abandon any half-arrived group rather than wait
  gGroupTmo  = false;     // ...and do not report it as a timeout afterwards
}

void linkResume(void) {
  // The ping deadline is moved to NOW rather than left where it was, so the
  // first thing out after an update is not an immediate `P?` fired into a
  // chip that is still coming up.
  gLastPing = millis();
  gQuiet    = false;
}

bool linkQuiet(void) { return gQuiet; }

void linkPump(void) {
  // Drain quietly: bytes that arrived before the slave went down still
  // deserve to be dropped rather than parsed later as if they were fresh.
  if (gQuiet) {
    while (SERIAL_AT.available()) (void)SERIAL_AT.read();
    gLineN   = 0;
    gOverrun = false;
    return;
  }

  while (SERIAL_AT.available()) {
    int ch = SERIAL_AT.read();
    if (ch < 0) break;

    if (ch == '\n') {
      if (gOverrun) {
        // An overlong line is DISCARDED WHOLE, not truncated and parsed.  A
        // truncated reading line parses as a shorter but still well-formed
        // one in several of these verbs, which would silently substitute
        // fewer fields - a reading with its timestamps missing, say - and
        // every downstream check would pass.
        gOverrun = false;
        gLineN = 0;
        continue;
      }
      gLine[gLineN] = '\0';
      handleLine(gLine);
      gLineN = 0;
      continue;
    }

    if (gLineN + 1 >= (uint16_t)sizeof(gLine)) { gOverrun = true; continue; }
    gLine[gLineN++] = (char)ch;
  }

  const uint32_t now = millis();

  if ((uint32_t)(now - gLastPing) >= LINK_PING_MS) {
    gLastPing = now;
    SERIAL_AT.print("P?\n");
  }

  // A Tm group gets its own bound: it costs four conversion windows where R
  // costs two, so judging it by R's timeout would abandon a group that was
  // still arriving normally.
  const uint32_t tmo = gGroupIsTemp ? LINK_TEMP_TMO_MS : LINK_GROUP_TMO_MS;
  if (gGroupOpen && (uint32_t)(now - gGroupSentMs) >= tmo) {
    gGroupOpen = false;
    gGroupTmo  = true;
  }
}

int linkRelay(const char *line, uint32_t waitMs, char *out, size_t cap) {
  if (gQuiet || !line || !out || !cap) return -1;
  gRelayLen    = 0;
  gRelayBuf[0] = '\0';
  gRelayCap    = true;
  SERIAL_AT.print(line);
  SERIAL_AT.print("\n");
  const uint32_t t0 = millis();
  while ((uint32_t)(millis() - t0) < waitMs) {
    linkPump();
    delay(2);
  }
  gRelayCap = false;
  const size_t n = (gRelayLen < cap - 1) ? gRelayLen : cap - 1;
  memcpy(out, gRelayBuf, n);
  out[n] = '\0';
  return (int)n;
}

bool linkUp(void) {
  if (!gEverRx) return false;
  return (uint32_t)(millis() - gLastRx) < LINK_STALE_MS;
}

uint32_t linkLastRxMs(void) { return gLastRx; }
uint32_t linkGroupSeq(void) { return gGroupSeq; }

const char *linkSlaveWhoami(void) { return gWhoLen ? gWho : NULL; }

void linkRequestInventory(void) {
  gInvValid = false;
  // Identity first: it is one line out and the reply is captured by the pump
  // like any other, so asking here costs nothing and means the host always
  // knows which I/O firmware it is talking to.
  SERIAL_AT.print("W?\n");
  SERIAL_AT.print("B?\n");
  for (uint8_t s = 0; s < LINK_MAX_SLOTS; s++) {
    char b[16];
    snprintf(b, sizeof(b), "C? %u\n", (unsigned)s);
    SERIAL_AT.print(b);
  }
}

uint8_t linkSlotMask(void)  { return gInvValid ? gSlotMask : 0; }
uint8_t linkSlotCount(void) { return gInvValid ? gSlotCount : 0; }

const SmuCal *linkCal(uint8_t slot) {
  if (slot >= LINK_MAX_SLOTS) return nullptr;
  return &gCal[slot];
}
bool linkCalValid(uint8_t slot) {
  return slot < LINK_MAX_SLOTS && gCalOk[slot];
}
uint16_t linkCalSelfCheck(uint8_t slot) {
  return slot < LINK_MAX_SLOTS ? gCalChk[slot] : 0xFFFF;
}

int32_t linkTempR0(uint8_t slot, bool current) {
  if (slot >= LINK_MAX_SLOTS) return SMU_TDIE_TYPICAL;
  const int32_t r0 = current ? gCal[slot].tdie_iadc_code
                             : gCal[slot].tdie_vadc_code;
  return r0 > 0 ? r0 : SMU_TDIE_TYPICAL;
}
bool linkTempOwn(uint8_t slot, bool current) {
  return linkTempR0(slot, current) != SMU_TDIE_TYPICAL;
}
float linkTempC(uint8_t slot, bool current, int32_t code) {
  return (float)((double)code * 298.0 / (double)linkTempR0(slot, current)
                 - 273.15);
}
float linkTempMkPerCode(uint8_t slot, bool current) {
  return (float)(298000.0 / (double)linkTempR0(slot, current));
}
bool linkUnitKnown(uint8_t slot) {
  return slot < LINK_MAX_SLOTS && gUnitKnown[slot];
}
uint8_t linkUnitState(uint8_t slot) {
  return linkUnitKnown(slot) ? gUnitState[slot] : 0xFF;
}
uint16_t linkUnitId(uint8_t slot) {
  return linkUnitKnown(slot) ? gUnitId[slot] : 0;
}
bool linkUnitProvKnown(uint8_t slot) {
  return linkUnitKnown(slot) && gUnitProvOk[slot];
}
uint32_t linkUnitProv(uint8_t slot) {
  return linkUnitProvKnown(slot) ? gUnitProv[slot] : 0;
}

bool linkSetpoint(uint8_t slot, float volts, float iSrcA, float iSnkA) {
  if (slot >= LINK_MAX_SLOTS) return false;
  if (isnan(volts) || isnan(iSrcA) || isnan(iSnkA)) return false;
  gSetOk[slot] = false;
  if (gSetPend[slot] < 255) gSetPend[slot]++;
  char b[80];
  // %.6f on volts: the source step is 0.685 mV and the measure resolution is
  // 2.16 uV, so six places is below anything the hardware can act on and
  // nothing is lost in the text form.  Amps at %.9f for the same reason -
  // the current channel resolves 6.5 nA.
  snprintf(b, sizeof(b), "S %u %.6f %.9f %.9f\n",
           (unsigned)slot, (double)volts, (double)iSrcA, (double)iSnkA);
  SERIAL_AT.print(b);
  return true;
}

bool linkEnable(uint8_t slot, bool on) {
  if (slot >= LINK_MAX_SLOTS) return false;
  char b[24];
  snprintf(b, sizeof(b), "E %u %d\n", (unsigned)slot, on ? 1 : 0);
  SERIAL_AT.print(b);
  return true;
}

bool linkReadGroup(uint8_t slotMask) {
  if (!slotMask) return false;
  for (uint8_t s = 0; s < LINK_MAX_SLOTS; s++) {
    if (slotMask & (1u << s)) gRd[s].valid = false;
  }
  gGroupOpen   = true;
  gGroupTmo    = false;
  gGroupIsTemp = false;
  gGroupSentMs = millis();
  char b[24];
  snprintf(b, sizeof(b), "R %u\n", (unsigned)slotMask);
  SERIAL_AT.print(b);
  return true;
}

bool linkReadTemp(uint8_t slotMask) {
  if (!slotMask) return false;
  if (gGroupOpen) return false;      // one group at a time, same as R
  for (uint8_t s = 0; s < LINK_MAX_SLOTS; s++) {
    if (slotMask & (1u << s)) gTm[s].valid = false;
  }
  gMcuTm.valid = false;   // a stale `rm` must not pass for this group's
  gGroupOpen   = true;
  gGroupTmo    = false;
  gGroupIsTemp = true;
  gGroupSentMs = millis();
  char b[24];
  snprintf(b, sizeof(b), "Tm %u\n", (unsigned)slotMask);
  SERIAL_AT.print(b);
  return true;
}

const LinkTemp *linkTemp(uint8_t slot) {
  if (slot >= LINK_MAX_SLOTS) return nullptr;
  return &gTm[slot];
}

bool linkTempPending(void) { return gGroupOpen && gGroupIsTemp; }

const LinkMcuTemp *linkMcuTemp(void) { return &gMcuTm; }

float linkMcuTempC(int32_t tcode, int32_t refcode, int32_t cal125) {
  if (tcode <= 0 || refcode <= 0 || cal125 <= 0 || cal125 > 4095) return NAN;
  const float vs = LINK_MCU_VREF * (float)tcode / (float)refcode;
  const float v1 = 3.3f * (float)cal125 / 4096.0f;
  return 125.0f + (vs - v1) / LINK_MCU_SLOPE;
}

bool linkSafeAll(void) {
  SERIAL_AT.print("X\n");
  return true;
}

// Safe-all, then wait up to waitMs for the slave's `x` reply.  True only if
// the reply came; *bad gets the slots whose safe writes were not acknowledged
// (0 = every output off).  For callers that must answer with the outcome
// rather than the request, such as POST /api/smu/safe.
bool linkSafeAllWait(uint32_t waitMs, uint8_t *bad) {
  if (bad) *bad = 0xFF;
  if (gQuiet) return false;
  // Take in what has already arrived first, so an unsolicited `x` sitting in
  // the receive buffer - a lease expiry's - is not read as this one's reply
  // (code review, 2026-12-23).  One still on the wire can only be ruled out
  // by the slave echoing a token, which it does not.
  linkPump();
  const uint32_t seq0 = gSafeSeq;
  SERIAL_AT.print("X\n");
  const uint32_t t0 = millis();
  while ((uint32_t)(millis() - t0) < waitMs) {
    linkPump();
    if (gSafeSeq != seq0) {
      if (bad) *bad = gSafeBad;
      return true;
    }
    delay(2);
  }
  return false;
}

uint8_t linkSlaveState(void) { return gSlaveState; }

bool linkGroupPending(void)  { return gGroupOpen; }
bool linkGroupTimedOut(void) { return gGroupTmo; }

const LinkReading *linkReading(uint8_t slot) {
  if (slot >= LINK_MAX_SLOTS) return nullptr;
  return &gRd[slot];
}

bool linkLastSetpointCodes(uint8_t slot, uint16_t *va, uint16_t *vb, uint16_t *vc) {
  if (slot >= LINK_MAX_SLOTS || !gSetOk[slot] || gSetPend[slot]) return false;
  if (va) *va = gSetVa[slot];
  if (vb) *vb = gSetVb[slot];
  if (vc) *vc = gSetVc[slot];
  return true;
}

bool linkSlaveRebootPending(void) { return gRebootFlag; }

bool linkTakeSlaveReboot(void) {
  if (!gRebootFlag) return false;
  gRebootFlag = false;
  return true;
}

const char *linkLastNote(void) { return gNote; }

bool linkWaveStart(uint8_t slot, uint8_t shape, float freq,
                   float vlo, float vhi, float ilim, float tau) {
  if (gQuiet || slot >= LINK_MAX_SLOTS) return false;
  char b[112];
  snprintf(b, sizeof(b), "A %u %u %.4f %.5f %.5f %.6f %.4f\n",
           (unsigned)slot, (unsigned)shape, (double)freq, (double)vlo,
           (double)vhi, (double)ilim, (double)tau);
  SERIAL_AT.print(b);
  return true;
}

bool linkWaveStop(void) {
  if (gQuiet) return false;
  SERIAL_AT.print("AX\n");
  return true;
}

bool linkWaveQuery(void) {
  if (gQuiet) return false;
  SERIAL_AT.print("A?\n");
  return true;
}

const LinkWave *linkWave(void) { return &gWave; }

uint8_t  linkEnableMask(void)    { return gEnMask; }
uint8_t  linkSafeUnacked(void)   { return gSafeBad & gEnMask; }
uint32_t linkSlaveUptimeMs(void) { return gSlaveMs; }
