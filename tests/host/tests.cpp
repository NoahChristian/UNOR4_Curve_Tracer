// tests.cpp - behavior tests for the host's sequencer, link and run storage.
//
// Each test runs in its own forked process.  link.cpp and sweep.cpp keep
// their state in file-scope statics that no begin() call fully resets, and
// a fresh process is the only reset that is certain to be complete.
//
// The first tests replay the outside reviews' findings: each is a failure
// the firmware once got wrong, set up through the fake RA4M1, with the
// verdict and the stored run checked afterward.
#include "harness.h"

#include <LittleFS.h>

#include <sys/wait.h>
#include <unistd.h>

#include <link.h>
#include <runstore.h>
#include <sweep.h>

using namespace harness;

/* --------------------------------------------------------------- runner --- */

struct Test { const char *name; void (*fn)(void); };
static std::vector<Test> &tests(void) { static std::vector<Test> t; return t; }
struct Reg { Reg(const char *n, void (*f)(void)) { tests().push_back({n, f}); } };
#define TEST(name) static void name(void); static Reg reg_##name(#name, name); \
                   static void name(void)

static int gFails = 0;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "    CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    gFails++; } } while (0)
#define CHECK_CONTAINS(hay, needle) do { std::string h_ = (hay); \
    if (h_.find(needle) == std::string::npos) { \
      fprintf(stderr, "    CHECK failed at %s:%d: \"%s\" does not contain \"%s\"\n", \
              __FILE__, __LINE__, h_.c_str(), needle); gFails++; } } while (0)
#define REQUIRE(cond) do { if (!(cond)) { \
    fprintf(stderr, "    REQUIRE failed at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    _exit(1); } } while (0)

/* -------------------------------------------------------------- helpers --- */

// The compiled defaults: a bipolar curve, 4 base voltages by 17 collector
// voltages, slot 1 the base and slot 0 the collector.
static CtPlan defaultPlan(void) {
  CtPlan p;
  seqPlanDefaults(&p);
  return p;
}

static uint32_t gRunId = 0;

// Start a run and drive the host until it finishes.  Fails the test if the
// gates refuse it or it never ends.
static void runToEnd(const CtPlan &p, uint32_t budgetMs = 600000) {
  REQUIRE(seqGate(&p) == 0);
  REQUIRE(seqStart(&p, &gRunId));
  REQUIRE(runUntil([] { return !seqRunning(); }, budgetMs));
}

static std::string runFile(const char *leaf) {
  char b[64];
  snprintf(b, sizeof(b), "/runs/%lu/%s", (unsigned long)gRunId, leaf);
  return b;
}

static std::string verdict(void) { return seqVerdictName(seqVerdict()); }

// Run hostLoop() until the sequencer has recorded `n` points, then return.
static void untilPoints(uint16_t n) {
  REQUIRE(runUntil([n] { return seqPointsDone() >= n || !seqRunning(); }, 600000));
}

/* ---------------------------------------------------------------- tests --- */

TEST(boots_and_sees_two_cards) {
  CHECK(linkUp());
  CHECK(linkSlotMask() == 0x03);
  CHECK(linkUnitProvKnown(0));
  CHECK(linkUnitProv(1) == 0x7E03);
}

TEST(clean_run_stores_every_point) {
  CtPlan p = defaultPlan();
  const uint32_t want = seqPlanPoints(&p);
  runToEnd(p);
  CHECK(verdict() == "clean");
  CHECK(seqPointsDone() == want);
  CHECK(csvRows(runFile("points.csv")).size() == want);
  const std::string meta = readFile(runFile("meta.json"));
  CHECK_CONTAINS(meta, "\"verdict\":\"clean\"");
  // Every output left safe at the end.
  CHECK(linkEnableMask() == 0);
  CHECK(!ra.slot[0].enabled && !ra.slot[1].enabled);
}

// Review 3: a refused setpoint once let the run go on recording the old
// voltage against the new command.
TEST(refused_setpoint_ends_partial) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(5);
  ra.slot[0].dropSetpointEcho = true;
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "partial");
  CHECK_CONTAINS(seqWhy(), "setpoint not acknowledged");
  CHECK_CONTAINS(readFile(runFile("meta.json")), "\"verdict\":\"partial\"");
}

// Code review, 2026-12-23, finding 1: with a rest shorter than the echo's
// round trip, the 0 V setpoint's echo arrives after the point's setpoint
// was sent, and a bare acknowledged flag took it for the point's own.
TEST(stale_echo_does_not_acknowledge_a_refused_setpoint) {
  CtPlan p = defaultPlan();
  p.cool_ms = 1;
  ra.replyLatencyMs = 8;          // two S lines and the DAC writes at 115200
  REQUIRE(seqGate(&p) == 0);
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(3);
  ra.slot[0].dropNonZeroEcho = true;   // the 0 V rest still echoes
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "partial");
  CHECK_CONTAINS(seqWhy(), "setpoint not acknowledged");
}

// Review 3: an enable the RA4M1 refused once let a run record outputs that
// were off as if they were driving.
TEST(refused_enable_ends_partial_at_the_first_point) {
  ra.slot[1].refuseEnable = true;
  CtPlan p = defaultPlan();
  runToEnd(p);
  CHECK(verdict() == "partial");
  CHECK_CONTAINS(seqWhy(), "slot 1 output not enabled at point 0");
  CHECK(csvRows(runFile("points.csv")).empty());
}

// Review 3: a lease expiry mid-sweep once ended clean, with rows stored at
// the off-state voltage.
TEST(lease_expiry_mid_run_ends_partial_and_says_why) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(10);
  const uint16_t before = seqPointsDone();
  ra.leaseExpire();
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "partial");
  CHECK_CONTAINS(seqWhy(), "lease expired");
  CHECK(seqPointsDone() <= before + 1);
}

// Review 2: an RA4M1 reboot mid-run must fault it, not let it carry on
// against outputs the reboot turned off.
TEST(ra4m1_reboot_mid_run_faults_it) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(10);
  ra.reboot();
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "faulted");
  CHECK_CONTAINS(seqWhy(), "rebooted");
}

// Code review, 2026-12-23, finding 6: after a reboot, no row may be stored
// with the outputs off, even before the first ping reveals the reboot.
TEST(no_row_is_stored_after_an_ra4m1_reboot) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(10);
  REQUIRE(runUntil([] { return seqPhase() == SQ_SETTLE; }, 60000));
  const uint16_t before = seqPointsDone();
  ra.reboot();
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() != "clean");
  CHECK(seqPointsDone() == before);
  CHECK(csvRows(runFile("points.csv")).size() == before);
}

// Code review, 2026-12-23, finding 3: the run's last safe-all is waited
// for, and an output it could not confirm safe is the first thing the
// run's reason says.
TEST(an_unconfirmed_final_safe_is_recorded_with_the_run) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(60);
  ra.slot[0].safeNotAcked = true;
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "clean");          // the data stands
  CHECK_CONTAINS(seqWhy(), "OUTPUTS NOT CONFIRMED SAFE: slot mask 0x01");
  CHECK_CONTAINS(readFile(runFile("meta.json")), "OUTPUTS NOT CONFIRMED SAFE");
  CHECK(linkSafeUnacked() == 0x01);
}

TEST(a_final_safe_with_no_reply_is_recorded_with_the_run) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(seqPlanPoints(&p));
  ra.silent = true;
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK_CONTAINS(seqWhy(), "no reply to the final safe");
}

// A setpoint echo that completes the oldest outstanding setpoint, not the
// latest: two in flight, one echo, still not acknowledged.
TEST(one_echo_for_two_setpoints_is_not_an_acknowledgment) {
  ra.slot[0].dropNonZeroEcho = true;
  linkSetpoint(0, 0.0f, 0.001f, 0.001f);
  linkSetpoint(0, 1.0f, 0.001f, 0.001f);
  runUntil([] { return false; }, 50);
  CHECK(!linkLastSetpointCodes(0, nullptr, nullptr, nullptr));
  // The next safe-all resynchronizes: nothing outstanding, nothing set.
  uint8_t bad = 0;
  CHECK(linkSafeAllWait(1500, &bad));
  linkSetpoint(0, 0.0f, 0.001f, 0.001f);
  runUntil([] { return false; }, 50);
  CHECK(linkLastSetpointCodes(0, nullptr, nullptr, nullptr));
}

// Review 2: a current overrange means the limiter is not holding, and the
// outputs go off at once rather than after retries.
TEST(current_overrange_panics_at_once) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(4);
  const uint32_t reads = ra.groupReads;
  ra.slot[0].overrange = true;
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "faulted");
  CHECK_CONTAINS(seqWhy(), "current overrange");
  CHECK(ra.groupReads - reads <= 2);     // no retry loop on an overrange
}

// Review 1: one failed conversion is retried, not stored as a reading.
TEST(one_failed_current_read_is_retried_and_the_run_stays_clean) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(6);
  ra.slot[0].failCurrentReads = 1;
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "clean");
  CHECK(csvRows(runFile("points.csv")).size() == seqPlanPoints(&p));
}

TEST(repeated_failed_current_reads_end_partial) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(6);
  ra.slot[0].failCurrentReads = 100;
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "partial");
  CHECK_CONTAINS(seqWhy(), "slot 0 current read failed");
}

TEST(unanswered_group_read_times_out_partial) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(3);
  ra.answerReads = false;
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "partial");
  CHECK_CONTAINS(seqWhy(), "timed out");
}

// Silence while a read is outstanding is the read's timeout (1.2 s), which
// comes before the link's (4 s): the run ends partial, not faulted.
TEST(silent_ra4m1_during_a_read_ends_partial) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(3);
  ra.silent = true;
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "partial");
  CHECK_CONTAINS(seqWhy(), "timed out");
}

// Silence while nothing is outstanding - a long settle - is the link
// going down, and faults the run.
TEST(silent_ra4m1_during_a_settle_faults_as_link_down) {
  CtPlan p = defaultPlan();
  p.settle_ms = 6000;
  REQUIRE(seqGate(&p) == 0);
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(2);
  REQUIRE(runUntil([] { return seqPhase() == SQ_SETTLE; }, 60000));
  ra.silent = true;
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "faulted");
  CHECK_CONTAINS(seqWhy(), "link went down");
}

// Review 3: the safe-all reply names the cards whose safe writes were not
// acknowledged, and those stay in the enable mask.
TEST(safe_all_reports_unacknowledged_cards) {
  linkEnable(0, true);
  linkEnable(1, true);
  runUntil([] { return linkEnableMask() == 3; }, 100);
  ra.slot[1].safeNotAcked = true;
  uint8_t bad = 0;
  CHECK(linkSafeAllWait(1500, &bad));
  CHECK(bad == 0x02);
  CHECK(linkEnableMask() == 0x02);
}

TEST(safe_all_with_no_reply_says_so) {
  ra.silent = true;
  uint8_t bad = 0;
  CHECK(!linkSafeAllWait(1500, &bad));
  CHECK(bad == 0xFF);
}

// Outside review, 2026-12-23: a row the flash did not take was dropped and
// the run ended clean - 4 rows saved, 9 points reported.
TEST(a_row_the_flash_did_not_take_ends_the_run_partial) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(4);
  fsFailWritesTo() = "points.csv";
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "partial");
  CHECK_CONTAINS(seqWhy(), "not stored: the flash write failed");
  // What the run reports is what the file holds.
  CHECK(csvRows(runFile("points.csv")).size() == seqPointsDone());
}

// The same review: a meta.json that could not be closed kept `verdict:
// null` on the flash while the status reported the run clean.
TEST(a_record_that_cannot_be_closed_is_not_reported_clean) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(seqPlanPoints(&p));
  fsFailWritesTo() = "meta.json";
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "partial");
  CHECK_CONTAINS(seqWhy(), "RUN RECORD NOT CLOSED");
  // The record that was there is still there: plan, run id, verdict null.
  const std::string meta = readFile(runFile("meta.json"));
  CHECK_CONTAINS(meta, "\"verdict\":null");
  CHECK_CONTAINS(meta, "\"plan\":");
  CHECK(!fileExists(runFile("meta.json.tmp")));
}

// A run whose close failed can still be deleted: nothing it leaves behind
// keeps its directory.
TEST(a_run_whose_close_failed_can_still_be_deleted) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(seqPlanPoints(&p));
  fsFailWritesTo() = "meta.json";
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  fsFailWritesTo() = "";
  CHECK(runstoreRemove(gRunId));
  char dir[32];
  snprintf(dir, sizeof(dir), "/runs/%lu", (unsigned long)gRunId);
  CHECK(!fileExists(dir));
}

// A run whose record cannot be written does not start, and moves nothing.
TEST(a_run_that_cannot_write_its_record_does_not_start) {
  fsFailWritesTo() = "/runs/";
  CtPlan p = defaultPlan();
  CHECK(!seqStart(&p, &gRunId));
  CHECK(verdict() == "faulted");
  CHECK_CONTAINS(seqWhy(), "could not open");
  CHECK(!ra.slot[0].enabled && !ra.slot[1].enabled);
}

// A temperature anchor the flash did not take costs that sample, is said,
// and does not stop the run.
TEST(a_temperature_row_the_flash_did_not_take_is_said_and_the_run_goes_on) {
  CtPlan p = defaultPlan();
  REQUIRE(seqStart(&p, &gRunId));
  untilPoints(2);
  fsFailWritesTo() = "temp.csv";
  REQUIRE(runUntil([] { return !seqRunning(); }, 600000));
  CHECK(verdict() == "clean");
  CHECK(seqPointsDone() == seqPlanPoints(&p));
  CHECK_CONTAINS(seqWhy(), "temperature anchor not stored");
}

// The gate refuses a plan the flash cannot hold, before any output moves.
TEST(gate_refuses_a_run_the_flash_cannot_hold) {
  fsTotalBytes() = 8 * 1024;
  CtPlan p = defaultPlan();
  CHECK(seqGate(&p) != 0);
  CHECK_CONTAINS(seqGateWhy(), "headroom");
  CHECK(!seqStart(&p, &gRunId));
  CHECK(ra.slot[0].v == 0.0f && !ra.slot[0].enabled);
}

/* ----------------------------------------------------------------- main --- */

int main(int argc, char **argv) {
  const char *only = nullptr;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "-k") && i + 1 < argc) only = argv[++i];
  }
  int ran = 0, failed = 0;
  for (const Test &t : tests()) {
    if (only && !strstr(t.name, only)) continue;
    ran++;
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
      if (!boot()) {
        fprintf(stderr, "    boot failed: the link never came up\n");
        _exit(1);
      }
      t.fn();
      _exit(gFails ? 1 : 0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    const bool ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    printf("%s  %s\n", ok ? "ok  " : "FAIL", t.name);
    if (!ok) failed++;
  }
  printf("\n%d test(s), %d failed\n", ran, failed);
  return failed ? 1 : 0;
}
