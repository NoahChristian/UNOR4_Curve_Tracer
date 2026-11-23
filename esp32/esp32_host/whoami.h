/**************************************************************************
whoami.h - this board's identity report, in the shared whoami format.
SPDX-License-Identifier: MIT

WHAT THIS ANSWERS: "what am I holding", without probing the board to find
out.  A host that has just opened a port or resolved a name gets one report
and knows the application, the unit, the firmware, when it was built and how
this boot started - instead of inferring those from behavior.

Conforms to whoami schema 1.0005 or any later revision of major 1.

WHY THERE IS A VENDORED CORE AND A THIN ADAPTER.  whoami_core.c is a
byte-identical copy of the reference emitter and is not edited here; this
file supplies only what is specific to this board.  The format was written
three times by hand elsewhere before the core existed, and all three copies
independently did I/O on the request path - one of them a 31 KB flash CRC on
every call to an ungated endpoint.  The bug was not in any of the three, it
was in there being three.  So the structure is shared and only the values
are local.

AND THE SAME RULE APPLIES HERE: whoamiBegin() assembles every value once, at
boot.  Nothing in this file reads flash, walks a partition table or hashes
anything when a report is requested.  The report is a format operation over
values already in RAM.

THE REPORT IS UNGATED, deliberately.  Identity is a CLAIM - anything that can
answer on the port can make it - so there is nothing in it to protect, and
requiring a token to find out what a board is defeats the point of asking.
Nothing here may ever carry a secret: not the API token, not its hash, not
the WiFi passphrase, not the seed.  `attest` is `none` on this board and that
is the honest answer; see SPEC.md on why a claim is not evidence.
 **************************************************************************/
#pragma once

#include <stddef.h>
#include <whoami_core.h>

// Assemble the identity once.  Call from setup() AFTER healthBegin() and
// after the OTA layer has resolved the running partition, because both are
// read here and neither is read again.
void whoamiBegin(const char *reset, const char *previous);

// Render a full report - preamble, required fields, this board's extras -
// through the caller's emit callback.  `major` is what the caller asked for;
// pass WHOAMI_CORE_MAJOR for a bare request.
//
// A major this board does not speak produces the preamble alone and nothing
// else, which is a successful read and not an error.
void whoamiReport(whoami_emit_fn emit, void *ctx, int major);

// The appid line on its own, for a one-line "which board is this".  Shares
// its bytes with the report's appid line rather than spelling it twice.
const char *whoamiAppid(void);

// The slave's reboot history, which this half keeps because that half cannot
// (see whoami.cpp).  Settable rather than assembled at begin, being the one
// field here that changes while the image runs.  An empty or unset value
// omits the field rather than reporting an empty one.
void whoamiSetSlave(const char *line);
