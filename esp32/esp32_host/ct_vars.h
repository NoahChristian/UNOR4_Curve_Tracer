/**************************************************************************
Template registry - the names web/*.html may use, tied to real variables
SPDX-License-Identifier: MIT

This is the ONLY join between the pages and the firmware.  A page writes
<!--#v points_done--> and this says which C variable that is.  Nothing else is
shared, and mkhtml.py fails the build if a page names something absent here -
so a misspelling on either side is a build error rather than a tag that
quietly renders blank.

In a header rather than in the .ino because the generator reads this file by
path, and because every name here has to be declared above the list.

ALL ENTRIES ARE READ-ONLY.  See webstate.h: nothing on this page is a form,
and a registry row that is writable by default is writable by anything that
can POST.
 **************************************************************************/
#pragma once

#include <HtmlTpl.h>

#include "webstate.h"

TPL_REGISTRY_BEGIN(gCtVars)
  /* Identity. */
  TPL_STR_RO("host",          gWeb.host)
  TPL_STR_RO("build",         gWeb.build)

  /* Link and inventory. */
  TPL_VAR_RO("link_up",       gWeb.link_up)
  TPL_VAR_RO("slots",         gWeb.slots)
  TPL_VAR_RO("slot_mask",     gWeb.slot_mask)
  TPL_STR_RO("link_note",     gWeb.link_note)

  /* Sweep progress.  The verdict is a STRING rather than a number because
     "clean", "partial" and "faulted" are what a reader needs, and an integer
     verdict in a page is a number somebody has to look up. */
  TPL_VAR_RO("sweep_running", gWeb.sweep_running)
  TPL_VAR_RO("points_done",   gWeb.points_done)
  TPL_VAR_RO("points_total",  gWeb.points_total)
  TPL_VAR_RO("run_id",        gWeb.run_id)
  TPL_STR_RO("verdict",       gWeb.verdict)

  /* Housekeeping. */
  TPL_VAR_RO("uptime_s",      gWeb.uptime_s)
  TPL_VAR_RO("free_bytes",    gWeb.free_bytes)
  TPL_VAR_RO("token_ok",      gWeb.token_ok)
  TPL_VAR_RO("ota_pending",   gWeb.ota_pending)
TPL_REGISTRY_END(gCtVars)
