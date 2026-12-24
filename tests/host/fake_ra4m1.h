// fake_ra4m1.h - a stand-in for the RA4M1 coprocessor, speaking the link
// protocol documented at the top of esp32/esp32_host/link.h.
//
// It models what the host can observe and nothing more: which cards are
// present, their calibration lines, the setpoint and enable echoes, the
// readings a group read returns, the ping, the safe-all reply, and a lease
// or a reboot taking the outputs down.  Each card drives a resistor to
// ground, so a reading is the setpoint, current-limited at the card's
// limit.  Faults are switches a test sets before or during a run.
#pragma once

#include <stdint.h>
#include <string>
#include <vector>

struct FakeSlot {
  bool     present = true;
  float    loadOhms = 10000.0f;     // the resistor this card drives
  float    v = 0.0f;                // last setpoint
  float    isrc = 0.0f, isnk = 0.0f;
  bool     enabled = false;
  // faults, per card
  bool     dropSetpointEcho = false;  // `S` gets no `s`: a refused DAC write
  bool     dropNonZeroEcho = false;   // the same, for setpoints other than 0 V
  bool     refuseEnable = false;      // `E <s> 1` answered `e <s> 0`
  bool     overrange = false;         // readings carry LINK_FLAG_I_OVR
  int      failCurrentReads = 0;      // this many reads come back iok=0
  bool     safeNotAcked = false;      // `X` reports this card unacknowledged
};

class FakeRa4m1 {
 public:
  FakeRa4m1();

  // Host -> RA4M1, one line without its newline.
  void onLine(const std::string &line);

  // Replies due by `now`, oldest first; removed from the queue.
  std::vector<std::string> due(uint32_t now);

  // Things that happen on the RA4M1's own initiative.
  void leaseExpire(void);       // outputs off, `x`, then pings say state 2
  void reboot(void);            // outputs off, uptime starts again from 0

  FakeSlot slot[8];
  uint32_t readLatencyMs = 160;   // a group read: two passes of conversions
  uint32_t replyLatencyMs = 2;    // anything else
  bool     answerReads = true;    // false: a group read is never answered
  bool     silent = false;        // false: answers nothing at all

  // What the host sent, for tests that check the host's side.
  std::vector<std::string> sent;
  uint32_t groupReads = 0;

 private:
  void say(const std::string &s, uint32_t latency);
  void sayCal(int s);
  uint8_t mask(void) const;
  uint8_t enMask(void) const;
  uint32_t uptime(void) const;

  struct Pending { uint32_t at; std::string line; };
  std::vector<Pending> q_;
  uint32_t bootAt_ = 0;
  uint32_t pingSeq_ = 0;
  uint32_t groupSeq_ = 0;
  uint8_t  state_ = 0;      // 0 safe, 1 armed, 2 lease expired
};
