/**************************************************************************
slaveota.h - updating the RA4M1 over the air, with no cable and no jumper
SPDX-License-Identifier: MIT

  POST /api/slave-ota?token=..&confirm=yes   multipart upload of ra4m1_io.ino.bin
  GET  /api/slave-ota                        the last result

WHY THIS EXISTS.  The ESP32 half of this board has had OTA since early on,
so the RA4M1 half was the only part of the instrument that still needed
somebody standing at the bench with a cable.  That asymmetry is worse than it
sounds: the two images have to agree about the link protocol, and an update
path that is easy on one side and awkward on the other is how they drift.

IT TAKES THE ROM DOOR, NOT THE RESIDENT BOOTLOADER.  A BOOT-high double tap
is supposed to land in Arduino's resident bootloader and talk SAM-BA; on this
part it boots the application instead, measured repeatedly on a sibling
project's bench over about three weeks.  The ROM boot firmware in silicon
does answer.  ra4m1rom.h speaks it, and its header carries the handshake that
was the hard part - 9600 with ODD PARITY, then 0x55 -> 0xC3, then 8N1.

THAT CHOICE IS WHAT MAKES THIS SAFE TO DO REMOTELY, two layers deep:

  1. The erase is RANGED and starts at 0x4000, so Arduino's resident
     bootloader at 0x0000-0x3FFF is never in scope.  Programming through
     this path cannot destroy the thing that makes programming possible.
  2. The ROM bootloader is in silicon and cannot be erased at all.  So a
     failed update is retryable over the air rather than a bench visit.

A failed attempt before the erase costs nothing: the sequence aborts and the
slave is reset back into whatever it was already running.

THERE ARE TWO UARTS TO THE RA4M1 AND THE BOOTLOADER IS NOT ON THE LINK:

    SERIAL_AT  = Serial1, GPIO 6/5     the control link, this project's verbs
    Serial     = Serial0, GPIO 44/43   the bridge, and the BOOTLOADER

Two consequences, both handled below.  The CDC bridge task forwards `Serial`
to USB in a tight loop and would eat every reply, so it is suspended by name
for the duration.  And this sketch's own console output goes down that same
wire, so nothing may print between opening and closing the session - which is
why the log is deferred into a string and printed afterwards.

linkQuiesce() is still wanted, but NOT for the UART: the link's wire is not
the contended one.  It is because the application that answers the link verbs
is about to stop running, and a `P?` fired into a chip that is mid-erase gets
no reply, which the staleness logic would report as a dead slave rather than
as the scheduled absence it is.

NOT SIGNED, and said here rather than left to be discovered.  This project's
own ESP32 OTA is unsigned too, so this introduces no new exposure and matches
what is already true of the board - but it means the token is the only thing
between the network and a firmware write.  An image accepted here is executed
by the chip that drives the SMU outputs.  If signing is ever added, it
belongs on both paths at once or the weaker one is the real policy.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include <WebServer.h>
#include <esp_uno_r4.h>

#include "hwtoken.h"
#include "link.h"
#include "ra4m1rom.h"
#include "sweep.h"

#define SOTA_BRIDGE_TASK  "CDCBridge"
#define SOTA_LINK_BAUD    115200UL   // what the application link runs at
#define SOTA_PAGE           4096     // buffered before each flush

static bool     sota_busy    = false;
static bool     sota_ok      = false;
static char     sota_err[128] = {0};
static uint32_t sota_written = 0;
static uint32_t sota_pages   = 0;
static uint8_t  sota_page[SOTA_PAGE];
static uint32_t sota_fill    = 0;
static uint32_t sota_dst     = 0;
static uint32_t sota_writeUnit = 4;
static TaskHandle_t sota_bridge = NULL;
static String   sota_log;        // printed AFTER the session, never during

/* --------------------------------------------------------------- session --- */

static bool sotaBegin(void) {
  sota_err[0] = '\0';
  sota_written = 0;
  sota_pages   = 0;
  sota_fill    = 0;
  sota_dst     = ROM_APP_START;      // ABSOLUTE here; SAM-BA took app-relative
  sota_log     = "";

  // OUTPUTS DOWN FIRST, before the slave stops being able to hear about it.
  // After the reset below nothing can command a channel, so anything still
  // biased would stay biased for the whole erase-and-write with no sequencer
  // watching it.
  linkSafeAll();
  delay(50);

  linkQuiesce();

  // Stop the bridge forwarding `Serial` to USB, or it consumes every reply.
  sota_bridge = xTaskGetHandle(SOTA_BRIDGE_TASK);
  if (sota_bridge) vTaskSuspend(sota_bridge);

  romResetToBoot();
  if (!romSync())    { snprintf(sota_err, sizeof(sota_err), "sync: %s", rom_err);    return false; }
  if (!romInquiry()) { snprintf(sota_err, sizeof(sota_err), "inquiry: %s", rom_err); return false; }

  // ASK THE CHIP FOR ITS OWN GEOMETRY rather than hardcoding it.  The write
  // unit on this part is 8, not the 4 a reasonable default would have used,
  // and every final chunk would have been mis-padded by exactly enough to
  // look like a working update that occasionally was not.
  RomArea code;
  if (!romAreaInfo(0, &code)) {
    snprintf(sota_err, sizeof(sota_err), "area info: %s", rom_err);
    return false;
  }
  if (code.kind != 0 || code.eraseUnit == 0) {
    snprintf(sota_err, sizeof(sota_err), "area 0 is not erasable code flash");
    return false;
  }
  sota_writeUnit = code.writeUnit ? code.writeUnit : 4;

  // ONE erase for the whole application region, because a multipart stream
  // does not reveal the image size until it ends.  Ranged, so the resident
  // bootloader below ROM_APP_START is never in scope - and romErase()
  // REFUSES rather than clamps if that ever stops being true, because a
  // clamp turns an arithmetic bug into a silent partial erase.
  const uint32_t end = (code.endIncl < ROM_FLASH_END) ? code.endIncl
                                                      : ROM_FLASH_END;
  if (!romErase(ROM_APP_START, end)) {
    snprintf(sota_err, sizeof(sota_err), "erase: %s", rom_err);
    return false;
  }
  sota_log += " | erased 0x4000.." + String(end, HEX)
            + " write unit " + String(sota_writeUnit);
  return true;
}

// One page: write it out in protocol-sized chunks.
static bool sotaFlushPage(void) {
  if (sota_fill == 0) return true;

  // Pad to the write unit the chip reported.  Erased flash reads 0xFF, so
  // padding with it leaves the tail identical to a shorter write.
  while (sota_fill % sota_writeUnit) sota_page[sota_fill++] = 0xFF;

  size_t off = 0;
  while (off < sota_fill) {
    const size_t n = (sota_fill - off > ROM_CHUNK) ? ROM_CHUNK
                                                   : (size_t)(sota_fill - off);
    const uint32_t sad = sota_dst + off;
    if (!romWriteBegin(sad, sad + n - 1)) {
      snprintf(sota_err, sizeof(sota_err), "write begin at 0x%lX: %s",
               (unsigned long)sad, rom_err);
      return false;
    }
    if (!romWriteData(sota_page + off, n)) {
      snprintf(sota_err, sizeof(sota_err), "write data at 0x%lX: %s",
               (unsigned long)sad, rom_err);
      return false;
    }
    off += n;
  }

  sota_dst += sota_fill;
  sota_pages++;
  sota_fill = 0;
  return true;
}

// ALWAYS called, success or failure.  The link has to come back either way,
// and the slave must be left running something rather than parked in a
// bootloader nobody is talking to.
static void sotaFinish(void) {
  romResetToApp();
  romPortBegin(SOTA_LINK_BAUD, SERIAL_8N1);
  if (sota_bridge) { vTaskResume(sota_bridge); sota_bridge = NULL; }
  linkResume();

  // NO SETPOINT IS RESTORED, deliberately.  The slave's DAC registers do not
  // survive its reset, and this does not put them back.  That matches the
  // rule the rest of this firmware already follows - the host issues a safe
  // state once the link is up and then waits for a plan, because on reset
  // the slave can be in any state and a restored bias is a bias nobody
  // asked for.  Discovery re-reads the inventory; a sweep must be started
  // again by hand, which is correct after the I/O firmware has changed.
  sota_busy = false;
}

/* ---------------------------------------------------------------- routes --- */

static void sotaRoutes(WebServer &server) {
  WebServer *srv = &server;

  server.on("/api/slave-ota", HTTP_GET, [srv]() {
    char b[256];
    const int n = snprintf(b, sizeof(b),
      "{\"busy\":%s,\"ok\":%s,\"bytes\":%lu,\"pages\":%lu,\"err\":\"%s\"}",
      sota_busy ? "true" : "false", sota_ok ? "true" : "false",
      (unsigned long)sota_written, (unsigned long)sota_pages, sota_err);
    srv->send(n > 0 && n < (int)sizeof(b) ? 200 : 500,
              "application/json", b);
  });

  server.on("/api/slave-ota", HTTP_POST,
    // Completion handler.
    [srv]() {
      char b[256];
      snprintf(b, sizeof(b),
        "{\"ok\":%s,\"bytes\":%lu,\"pages\":%lu,\"err\":\"%s\"}",
        sota_ok ? "true" : "false", (unsigned long)sota_written,
        (unsigned long)sota_pages, sota_err);
      srv->send(sota_ok ? 200 : 502, "application/json", b);

      // Deferred, because printing during the session would have gone down
      // the bootloader's own wire.
      if (sota_log.length()) {
        USBSerial.print("[slave-ota]");
        USBSerial.println(sota_log);
      }
    },
    // Upload handler, called repeatedly with chunks.
    [srv]() {
      HTTPUpload &up = srv->upload();

      if (up.status == UPLOAD_FILE_START) {
        sota_ok = false;
        sota_err[0] = '\0';

        if (!srv->hasArg("token") || !hwTokenOk(srv->arg("token"))) {
          snprintf(sota_err, sizeof(sota_err), "token");
          return;
        }
        // Spelled out rather than implied by the token: this erases the I/O
        // firmware of the chip that drives the outputs.
        if (srv->arg("confirm") != "yes") {
          snprintf(sota_err, sizeof(sota_err), "confirm=yes is required");
          return;
        }
        // REFUSE WHILE A SWEEP IS RUNNING.  Same rule as the ESP32's own
        // OTA, for a sharper reason: this one removes the chip that is
        // holding the DUT's bias, mid-point, with a run half written.
        if (seqRunning()) {
          snprintf(sota_err, sizeof(sota_err), "a sweep is running");
          return;
        }
        if (sota_busy) {
          snprintf(sota_err, sizeof(sota_err), "an update is already running");
          return;
        }

        sota_busy = true;
        if (!sotaBegin()) sotaFinish();   // leaves sota_err set
        return;
      }

      if (up.status == UPLOAD_FILE_WRITE) {
        if (!sota_busy || sota_err[0]) return;   // already failed; drain
        size_t off = 0;
        while (off < up.currentSize) {
          const size_t room = SOTA_PAGE - sota_fill;
          const size_t n = (up.currentSize - off < room) ? (up.currentSize - off)
                                                         : room;
          memcpy(sota_page + sota_fill, up.buf + off, n);
          sota_fill += n;
          off += n;
          sota_written += n;
          if (sota_fill == SOTA_PAGE && !sotaFlushPage()) {
            sotaFinish();
            return;
          }
        }
        return;
      }

      if (up.status == UPLOAD_FILE_END) {
        if (!sota_busy) return;
        if (!sota_err[0] && sotaFlushPage()) {
          sota_ok = true;
          sota_log += " | wrote " + String(sota_written) + " B in "
                    + String(sota_pages) + " page(s)";
        }
        sotaFinish();
        return;
      }

      if (up.status == UPLOAD_FILE_ABORTED) {
        if (sota_busy) {
          snprintf(sota_err, sizeof(sota_err), "upload aborted");
          sotaFinish();
        }
        return;
      }
    });
}
