// Push OTA with an automatic revert.  See otaweb.h for why the revert is the
// load-bearing part rather than a nicety.

#include "otaweb.h"

#include <Preferences.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>

#include "hwtoken.h"
#include "link.h"
#include "slotstat.h"
#include "sweep.h"

static Preferences gPrefs;

static bool     gPending   = false;
static uint32_t gPendingAt = 0;
static char     gRevertTo[20];
static char     gErr[96];
// Set only when Update.end() succeeds, cleared at every upload's START and
// after every completion, so a reboot needs a finished image from the
// request being answered.
static bool     gImageOk   = false;
static char     gRunning[20];

#define NVS_NS       "ctrace"
#define NVS_REVERT   "ota_revert"

/* --------------------------------------------------------------- begin --- */

void otaBegin(void) {
  gErr[0] = '\0';

  const esp_partition_t *run = esp_ota_get_running_partition();
  snprintf(gRunning, sizeof(gRunning), "%s", run ? run->label : "?");

  gPrefs.begin(NVS_NS, false);
  String rev = gPrefs.getString(NVS_REVERT, "");
  gPrefs.end();

  if (rev.length()) {
    snprintf(gRevertTo, sizeof(gRevertTo), "%s", rev.c_str());
    gPending   = true;
    gPendingAt = millis();
  } else {
    gRevertTo[0] = '\0';
    gPending = false;
  }
}

bool otaPendingConfirm(void) { return gPending; }

uint32_t otaConfirmRemainingMs(void) {
  if (!gPending) return 0;
  const uint32_t gone = millis() - gPendingAt;
  return (gone >= OTA_CONFIRM_MS) ? 0 : (OTA_CONFIRM_MS - gone);
}

const char *otaRunningLabel(void) { return gRunning; }
const char *otaLastError(void)    { return gErr; }

static void clearPending(void) {
  gPrefs.begin(NVS_NS, false);
  gPrefs.remove(NVS_REVERT);
  gPrefs.end();
  gPending = false;
}

/* ------------------------------------------------------------- service --- */

void otaService(void) {
  if (!gPending) return;
  if (otaConfirmRemainingMs() > 0) return;

  // The window lapsed.  Put the previous slot back and reboot.
  //
  // THE OUTPUTS COME DOWN FIRST.  A reboot with a bias still applied leaves
  // the DUT driven across the whole reset and re-association, which on this
  // instrument can be a transistor held in conduction for seconds with
  // nothing watching it.  The slave's own watchdog would eventually catch it,
  // but relying on that here would mean choosing the slower of two safeties
  // that are both available.
  linkSafeAll();

  // COUNTED HERE BECAUSE THIS IS THE ONLY PLACE THAT KNOWS.  The reboot two
  // statements below is an ESP.restart() like any other, so the next boot can
  // only see `software` and could never tell a rollback from a deliberate
  // reset.  The count is charged to the slot being abandoned - the image that
  // failed to confirm - which is the one a reader is judging.
  slotStatCountRevert();

  const esp_partition_t *target = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, gRevertTo);

  clearPending();

  if (target) esp_ota_set_boot_partition(target);
  delay(100);
  ESP.restart();
}

/* -------------------------------------------------------------- routes --- */

static bool tokenOk(WebServer &s) {
  if (!s.hasArg("token") || !hwTokenOk(s.arg("token"))) return false;
  return true;
}

void otaRoutes(WebServer &server) {
  WebServer *srv = &server;

  // A dry run.  It exists for the same reason the gate dry-run does: a
  // control whose only exercise path is the real destructive operation is a
  // control nobody tests.  This reports everything the real upload would
  // check except the image bytes themselves.
  server.on("/api/ota/verify", HTTP_GET, [srv]() {
    char b[352];
    const esp_partition_t *next = esp_ota_get_next_update_partition(nullptr);
    snprintf(b, sizeof(b),
      "{\"running\":\"%s\",\"next\":\"%s\",\"next_size\":%lu,"
      "\"pending_confirm\":%s,\"confirm_remaining_ms\":%lu,"
      "\"token_configured\":%s,\"image_matches_board\":%s,"
      "\"sweep_running\":%s}",
      gRunning, next ? next->label : "none",
      next ? (unsigned long)next->size : 0UL,
      gPending ? "true" : "false",
      (unsigned long)otaConfirmRemainingMs(),
      hwTokenConfigured() ? "true" : "false",
      hwTokenImageMatchesBoard() ? "true" : "false",
      seqRunning() ? "true" : "false");
    srv->send(200, "application/json", b);
  });

  // PER-SLOT RESET COUNTS.  Ungated on the way out, for the same reason
  // /api/sweep/defaults is: it is a readback of what the board already tells
  // anyone who asks for its identity, and gating a diagnostic is how it stops
  // being consulted.
  //
  // NOT FOLDED INTO /api/status, deliberately.  That response is polled every
  // CTWEB_POLL_MS while a sweep runs and these numbers change only at boot -
  // so it would be the same bytes a thousand times over, in the one response
  // whose size is actually on a budget.
  server.on("/api/ota/slots", HTTP_GET, [srv]() {
    char b[640];
    int n = snprintf(b, sizeof(b), "{\"running\":\"%s\",\"slots\":", gRunning);
    if (n > 0 && (size_t)n < sizeof(b)) n += slotStatJson(b + n, sizeof(b) - n);
    if (n > 0 && (size_t)n < sizeof(b)) n += snprintf(b + n, sizeof(b) - n, "}");
    if (n < 0 || (size_t)n >= sizeof(b)) {
      srv->send(500, "application/json", "{\"err\":\"truncated\"}");
      return;
    }
    srv->send(200, "application/json", b);
  });

  // Clearing IS gated: it destroys evidence, which is the one thing in this
  // pair that is not a read.
  server.on("/api/ota/slots", HTTP_POST, [srv]() {
    if (!tokenOk(*srv)) { srv->send(403, "application/json", "{\"err\":\"token\"}"); return; }
    if (srv->arg("clear") != "yes") {
      srv->send(400, "application/json",
                "{\"err\":\"pass clear=yes; there is nothing else to set\"}");
      return;
    }
    if (!slotStatClear()) {
      srv->send(500, "application/json", "{\"err\":\"nvs write failed\"}");
      return;
    }
    srv->send(200, "application/json",
              "{\"cleared\":true,\"note\":\"the running slot restarts at one "
              "boot, which is this one\"}");
  });

  server.on("/api/ota/confirm", HTTP_POST, [srv]() {
    if (!tokenOk(*srv)) { srv->send(403, "application/json", "{\"err\":\"token\"}"); return; }
    if (!gPending) {
      srv->send(200, "application/json",
                "{\"confirmed\":false,\"note\":\"nothing pending\"}");
      return;
    }
    clearPending();
    srv->send(200, "application/json", "{\"confirmed\":true}");
  });

  server.on("/api/ota", HTTP_POST,
    // Completion handler.
    [srv]() {
      // THE TOKEN AGAIN, AND PROOF AN IMAGE ARRIVED, before any reboot.
      // The token and sweep checks live in the upload handler's START, and
      // a POST that carries no file part never reaches START - so this
      // handler used to see no error and reboot the board, with no token
      // at all (outside review, 2026-12-23, from reading this code).  Now
      // it reboots only for an authorized upload whose Update.end()
      // succeeded in THIS request, and never while a sweep runs.
      //
      // gImageOk, NOT Update.isFinished(): that compares progress with
      // size, and with no update started both are 0, so it reports
      // finished for a POST that sent no image (second review, same day).
      const bool imageOk = gImageOk;
      gImageOk = false;   // one completion per image, whatever happens next
      if (!tokenOk(*srv)) {
        srv->send(403, "application/json", "{\"ok\":false,\"err\":\"token\"}");
        return;
      }
      if (seqRunning()) {
        srv->send(409, "application/json",
                  "{\"ok\":false,\"err\":\"a sweep is running\"}");
        return;
      }
      if (gErr[0] || Update.hasError() || !imageOk) {
        char b[160];
        snprintf(b, sizeof(b), "{\"ok\":false,\"err\":\"%s\"}",
                 gErr[0] ? gErr : "no complete image received");
        srv->send(gErr[0] ? 500 : 400, "application/json", b);
        return;
      }
      srv->sendHeader("Connection", "close");
      srv->send(200, "application/json",
                "{\"ok\":true,\"note\":\"rebooting; POST /api/ota/confirm "
                "within 600 s or the previous image is restored\"}");
      delay(200);
      ESP.restart();
    },
    // Upload handler, called repeatedly with chunks.
    [srv]() {
      HTTPUpload &up = srv->upload();

      if (up.status == UPLOAD_FILE_START) {
        gErr[0] = '\0';
        gImageOk = false;

        if (!tokenOk(*srv)) {
          snprintf(gErr, sizeof(gErr), "token");
          Update.abort();
          return;
        }

        // REFUSE WHILE A SWEEP IS RUNNING.  An OTA ends in a reboot, and a
        // reboot mid-sweep leaves a bias applied with the sequencer gone and
        // a half-written run on flash that claims no verdict.  Stop the sweep
        // first, deliberately, rather than having the update do it silently.
        if (seqRunning()) {
          snprintf(gErr, sizeof(gErr), "a sweep is running");
          Update.abort();
          return;
        }

        // Record the revert target NOW, while the OLD image is the one
        // running and therefore the one that knows for certain which slot it
        // is.  See the header.
        const esp_partition_t *run = esp_ota_get_running_partition();
        gPrefs.begin(NVS_NS, false);
        gPrefs.putString(NVS_REVERT, run ? run->label : "app0");
        gPrefs.end();

        // Outputs down before the flash write starts.  The write is seconds
        // of busy work ending in a reboot; nothing should be biased through
        // it.
        linkSafeAll();

        if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
          snprintf(gErr, sizeof(gErr), "begin: %s", Update.errorString());
        }
        return;
      }

      if (up.status == UPLOAD_FILE_WRITE) {
        if (Update.write(up.buf, up.currentSize) != up.currentSize) {
          snprintf(gErr, sizeof(gErr), "write: %s", Update.errorString());
        }
        return;
      }

      if (up.status == UPLOAD_FILE_END) {
        if (Update.end(true)) {
          gImageOk = true;
        } else {
          snprintf(gErr, sizeof(gErr), "end: %s", Update.errorString());
          // The revert record stays set.  An upload that failed at the end
          // may have left a partially written slot marked bootable, and the
          // pending-confirm path is what recovers from that.
        }
        return;
      }

      if (up.status == UPLOAD_FILE_ABORTED) {
        Update.abort();
        snprintf(gErr, sizeof(gErr), "aborted by client");
      }
    });
}
