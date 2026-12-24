// fake_ra4m1.cpp - see fake_ra4m1.h.
#include "fake_ra4m1.h"

#include <Arduino.h>
#include <smucal.h>
#include <smucalrec.h>
#include <link.h>

#include <algorithm>
#include <sstream>

FakeRa4m1::FakeRa4m1() {
  for (int s = 2; s < 8; s++) slot[s].present = false;
}

uint8_t FakeRa4m1::mask(void) const {
  uint8_t m = 0;
  for (int s = 0; s < 8; s++) if (slot[s].present) m |= (uint8_t)(1u << s);
  return m;
}

uint8_t FakeRa4m1::enMask(void) const {
  uint8_t m = 0;
  for (int s = 0; s < 8; s++) if (slot[s].enabled) m |= (uint8_t)(1u << s);
  return m;
}

uint32_t FakeRa4m1::uptime(void) const { return millis() - bootAt_; }

void FakeRa4m1::say(const std::string &s, uint32_t latency) {
  if (silent) return;
  q_.push_back({millis() + latency, s});
}

std::vector<std::string> FakeRa4m1::due(uint32_t now) {
  std::vector<std::string> out;
  // Stable: replies leave in the order they were queued, which is the order
  // a single UART delivers them in, even when an earlier one is slower.
  size_t i = 0;
  while (i < q_.size() && (int32_t)(now - q_[i].at) >= 0) {
    out.push_back(q_[i].line);
    i++;
  }
  q_.erase(q_.begin(), q_.begin() + (long)i);
  return out;
}

// A calibration line from the typicals, with the self-check the host
// validates.  Floats cross as hex bit patterns, as the real one sends them.
void FakeRa4m1::sayCal(int s) {
  SmuCal c;
  smuCalDefaults(&c);
  char vsl[12], vml[12], iml[12], ir[12];
  smuF32ToHex(c.v_src_lsb, vsl);
  smuF32ToHex(c.v_meas_lsb, vml);
  smuF32ToHex(c.i_meas_lsb, iml);
  smuF32ToHex(c.i_meas_rout, ir);
  char b[200];
  snprintf(b, sizeof(b), "c %d %u %s %ld %s %s %s %ld %lu", s,
           (unsigned)c.cal_key, vsl, (long)c.v_meas_offset, vml, iml, ir,
           (long)c.i_meas_offset, (unsigned long)smuCalSelfCheck(&c));
  say(b, replyLatencyMs);
  snprintf(b, sizeof(b), "u %d %d %d 7E03", s, (int)SMU_REC_REAL, 1000 + s);
  say(b, replyLatencyMs);
}

// As ra4m1_io.ino does it: the note, a ping carrying state 2, then the `x`.
void FakeRa4m1::leaseExpire(void) {
  for (auto &s : slot) s.enabled = false;
  state_ = 2;
  say("! host lease expired: outputs disabled and limits zeroed", replyLatencyMs);
  char b[64];
  snprintf(b, sizeof(b), "p %lu %lu 2 %u", (unsigned long)uptime(),
           (unsigned long)++pingSeq_, (unsigned)mask());
  say(b, replyLatencyMs);
  say("x 0", replyLatencyMs);
}

// Everything in flight is lost, uptime starts again, and setup() says so
// with a note and an `x 0` before it answers anything queued.
void FakeRa4m1::reboot(void) {
  for (auto &s : slot) { s.enabled = false; s.v = 0; }
  q_.clear();
  bootAt_ = millis();
  state_ = 0;
  say("! ra4m1 slave up", replyLatencyMs);
  char b[64];
  snprintf(b, sizeof(b), "p %lu %lu 0 %u", (unsigned long)uptime(),
           (unsigned long)++pingSeq_, (unsigned)mask());
  say(b, replyLatencyMs);
  say("x 0", replyLatencyMs);
}

void FakeRa4m1::onLine(const std::string &line) {
  sent.push_back(line);
  std::istringstream in(line);
  std::string verb;
  in >> verb;
  char b[200];

  if (verb == "P?") {
    snprintf(b, sizeof(b), "p %lu %lu %u %u", (unsigned long)uptime(),
             (unsigned long)++pingSeq_, enMask() ? 1u : (unsigned)state_,
             (unsigned)mask());
    say(b, replyLatencyMs);
  } else if (verb == "W?") {
    say("schema 1", replyLatencyMs);
    say("fw fake-ra4m1", replyLatencyMs);
  } else if (verb == "B?") {
    snprintf(b, sizeof(b), "b %d %u", __builtin_popcount(mask()),
             (unsigned)mask());
    say(b, replyLatencyMs);
  } else if (verb == "C?") {
    int s = -1;
    in >> s;
    if (s >= 0 && s < 8 && slot[s].present) sayCal(s);
  } else if (verb == "S") {
    int s = -1;
    float v = 0, isrc = 0, isnk = 0;
    in >> s >> v >> isrc >> isnk;
    if (s < 0 || s >= 8 || !slot[s].present) return;
    if (slot[s].dropSetpointEcho || (slot[s].dropNonZeroEcho && v != 0.0f)) {
      say("! S refused: DAC write not acknowledged", replyLatencyMs);
      return;
    }
    slot[s].v = v;
    slot[s].isrc = isrc;
    slot[s].isnk = isnk;
    SmuCal c;
    smuCalDefaults(&c);
    snprintf(b, sizeof(b), "s %d %ld %ld %ld", s,
             (long)smuCodeFromVolts(&c, v), (long)smuCodeFromAmpsHi(&c, isrc),
             (long)smuCodeFromAmpsLo(&c, isnk));
    say(b, replyLatencyMs);
  } else if (verb == "E") {
    int s = -1, on = 0;
    in >> s >> on;
    if (s < 0 || s >= 8 || !slot[s].present) return;
    if (on && slot[s].refuseEnable) {
      say("! E refused: enable write not acknowledged", replyLatencyMs);
      on = 0;
    }
    slot[s].enabled = (on != 0);
    if (on) state_ = 1;
    snprintf(b, sizeof(b), "e %d %d", s, on ? 1 : 0);
    say(b, replyLatencyMs);
  } else if (verb == "R") {
    unsigned m = 0;
    in >> m;
    groupReads++;
    if (!answerReads) return;
    SmuCal c;
    smuCalDefaults(&c);
    int n = 0;
    for (int s = 0; s < 8; s++) {
      if (!(m & (1u << s)) || !slot[s].present) continue;
      FakeSlot &k = slot[s];
      // An output that is off pulls to about 2.77 V through about 48 kohm;
      // the host never relies on that, so 0 V and 0 A is enough here.
      float v = k.enabled ? k.v : 0.0f;
      float a = k.enabled ? v / k.loadOhms : 0.0f;
      uint16_t fl = 0;
      if (a > k.isrc && k.isrc > 0) a = k.isrc;
      if (a < -k.isnk && k.isnk > 0) a = -k.isnk;
      if (k.overrange) fl |= LINK_FLAG_I_OVR;
      int iok = 1;
      if (k.failCurrentReads > 0) { k.failCurrentReads--; iok = 0; }
      const int32_t vcode = (int32_t)lrintf(v / c.v_meas_lsb) + c.v_meas_offset;
      const int32_t icode = (int32_t)lrintf(a / c.i_meas_lsb) -
                            (int32_t)lrintf((float)vcode * c.i_meas_rout) +
                            c.i_meas_offset;
      const uint32_t t = uptime() + readLatencyMs;
      snprintf(b, sizeof(b), "r %d %ld %ld %.6f %.9f 1 %d %u %lu %lu", s,
               (long)vcode, (long)icode, (double)v, (double)a, iok,
               (unsigned)fl, (unsigned long)(t - 80), (unsigned long)t);
      say(b, readLatencyMs);
      n++;
    }
    snprintf(b, sizeof(b), "rr %lu %lu %d", (unsigned long)++groupSeq_,
             (unsigned long)(uptime() + readLatencyMs), n);
    say(b, readLatencyMs);
  } else if (verb == "Tm") {
    // Each converter's temperature code at about 25 C, and the RA4M1's own
    // sensor reading about 25 C against its 125 C calibration.  Takes as
    // long as a real one: about 0.75 s for two cards.
    unsigned m = 0;
    in >> m;
    const uint32_t lat = 750;
    int n = 0;
    for (int s = 0; s < 8; s++) {
      if (!(m & (1u << s)) || !slot[s].present) continue;
      const long code = lrint(2272596.0 * 298.15 / 298.0);
      snprintf(b, sizeof(b), "rt %d %ld %ld 0 0 1 1", s, code, code);
      say(b, lat);
      n++;
    }
    say("rm 1000 1000 1500 1", lat);
    snprintf(b, sizeof(b), "rr %lu %lu %d", (unsigned long)++groupSeq_,
             (unsigned long)(uptime() + lat), n);
    say(b, lat);
  } else if (verb == "X") {
    uint8_t bad = 0;
    for (int s = 0; s < 8; s++) {
      if (!slot[s].present) continue;
      if (slot[s].safeNotAcked) bad |= (uint8_t)(1u << s);
      else slot[s].enabled = false;
      slot[s].v = 0;
    }
    snprintf(b, sizeof(b), "x %u", (unsigned)bad);
    say(b, replyLatencyMs);
  }
  // Tm, A, AX, A? and the rest are not modeled; the host tolerates silence.
}
