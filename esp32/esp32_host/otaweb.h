/**************************************************************************
Push OTA with an automatic revert
SPDX-License-Identifier: MIT

Firmware is PUSHED here as a raw .bin by a browser or curl upload, not pulled
from a URL the board has to fetch.  That removes the container format, the
packaging tool and the need to run an HTTP server just to update.

WHY THE REVERT IS NOT OPTIONAL HERE.  This firmware owns the ESP32's USB
through TinyUSB, and the ESP_UNO_R4 support it is built on leaves the DFU
entry point disabled, so reflashing over USB needs the download-mode jumper
shorted on the board.  OTA is therefore the ONLY jumper-free route in, and an
image that boots but cannot reach WiFi would strand the instrument behind a
screwdriver.

Stock Arduino does not enable the bootloader's own rollback, so this does it
in software.  After an OTA the new image must receive POST /api/ota/confirm
within OTA_CONFIRM_MS, or the boot partition is set back to the slot that was
running before the update and the board reboots.  The 8 MB default partition
layout carries two app slots, so the previous image is still there intact.

THE REVERT TARGET IS RECORDED BEFORE THE UPLOAD, NOT DERIVED AFTERWARD.  Which
slot to go back to is known for certain only while the old image is the one
running; working it out from inside the new image means trusting the new image
to reason correctly about a partition table it may have been built against
wrongly, which is exactly the failure the revert exists to survive.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include <WebServer.h>

// Long enough to notice and act on, short enough that a dead image recovers
// on its own without anyone at the bench.
#define OTA_CONFIRM_MS  600000UL

// Call once in setup(), BEFORE the first WiFi attempt, so an unconfirmed
// image that cannot associate still reverts.
void otaBegin(void);

// Call every loop pass.  Reverts and reboots when the confirm window lapses.
void otaService(void);

// Registers /api/ota (upload), /api/ota/verify (dry run) and
// /api/ota/confirm.  Authorization is hwTokenOk() inside each handler.
void otaRoutes(WebServer &server);

bool     otaPendingConfirm(void);
uint32_t otaConfirmRemainingMs(void);
const char *otaRunningLabel(void);
const char *otaLastError(void);
