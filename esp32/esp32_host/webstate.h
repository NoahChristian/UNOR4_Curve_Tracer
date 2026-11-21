/**************************************************************************
The variables the page renders, and the one place they are refreshed
SPDX-License-Identifier: MIT

The template registry needs real variables to point at, so they live here
rather than scattered through the sketch.  webStateRefresh() is called once
before a page is served, so every tag on one page describes the same instant -
a page whose header says the link is up while its body says no readings are
available is a page that was assembled from two different moments.

EVERYTHING HERE IS READ-ONLY TO THE TEMPLATE (TPL_*_RO).  Nothing on this page
is a form field; the sweep is started through the JSON API with a token.  A
registry entry that is writable by default is writable by anything that can
POST, and the registry is the only place that intent is recorded.
 **************************************************************************/
#pragma once

#include <Arduino.h>

typedef struct {
  char     host[24];
  char     build[20];
  char     verdict[12];
  char     link_note[64];

  uint32_t uptime_s;
  uint32_t free_bytes;
  uint8_t  slots;
  uint8_t  slot_mask;
  bool     link_up;
  bool     sweep_running;
  bool     token_ok;
  bool     ota_pending;
  uint16_t points_done;
  uint16_t points_total;
  uint32_t run_id;
} WebState;

extern WebState gWeb;

void webStateRefresh(void);
