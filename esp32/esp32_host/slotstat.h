/**************************************************************************
slotstat.h - how each OTA image slot has behaved, counted across power cycles.
SPDX-License-Identifier: MIT

WRITTEN BECAUSE THE ROLLBACK WINDOW IS A TIMER WITH NO EVIDENCE BEHIND IT.
otaweb.h's revert asks one question - did this image confirm itself within
OTA_CONFIRM_MS - and nothing on the board could answer the question after
that: has the image I flashed been restarting more than the one it replaced?
`reset` says why THIS boot happened and health.h's `previous` says where the
last run was, but both describe one boot, and a slot that panics every forty
minutes looks identical to a healthy one in every report taken between the
panics.

A COUNT PER SLOT IS THE WHOLE IDEA, AND THE SLOT IS WHAT MAKES IT WORTH
KEEPING.  Two app partitions hold two independently built images, and after an
OTA the interesting comparison is between them rather than against an absolute:
"app1 has panicked twice in three boots, app0 never did in forty" is a decision
about whether to confirm, and nothing else here would say it.

WHY NVS AND NOT RTC_NOINIT, which is where health.h keeps its counters.  The
difference is which question is being asked, and both are right for theirs:

  * health.h's slave count is "reboots since the rail came up", and RTC memory
    dying with the rail is what makes that true without any extra code.
  * This one is "how has this image behaved since it was flashed", which
    outlives the rail by construction - an image is flashed once and then runs
    for weeks across however many power cycles the bench imposes.  Kept in RTC
    memory it would read zero every morning, which is a counter wearing a
    constant's clothes.

THE RESET CAUSE IS ATTRIBUTED TO THE SLOT THAT WAS RUNNING BEFORE, NOT TO THE
ONE THAT IS RUNNING NOW, and that is the one subtlety in this file.
esp_reset_reason() describes how the PREVIOUS run ended; on an ordinary reset
the previous run was in this same slot and the distinction does not show.  It
shows on exactly the two boots anyone looks at this for:

  * after an OTA, the new slot boots with ESP_RST_SW because the OLD image
    called ESP.restart();
  * after a revert, the old slot boots with ESP_RST_SW because the NEW image's
    confirm window lapsed.

Attributing by the running slot would therefore credit every freshly flashed
image with its predecessor's last restart, and blame the image that was
reverted TO for the revert.  Both are backwards, and both land on the first
report read after an update.

So two counters per slot, not one:

  boots      - times this slot started executing
  ends[]     - how its runs ENDED, by cause, charged to the slot that was
               running at the time
  reverts    - times it was rolled back off by otaService()

`boots - 1 == sum(ends)` for the slot that is running right now, because its
current run has not ended yet.  That is an internal consistency check with
teeth: if it does not hold, a boot was lost - an NVS write that did not land,
or a cleared namespace - and the numbers should be read as a floor rather than
a count.  Reported, never enforced; see smucalrec.h on why a bookkeeping field
is not allowed to refuse anything.

ONE NVS WRITE PER BOOT IN THE COMMON CASE.  When the previous slot and the
running slot are the same - every boot that is not an update or a revert - the
two increments are merged into one record and one putBytes().  An update or a
revert costs three: two records and the one-byte marker naming which slot ran.

The cost in the pathological case is worth stating rather than discovering: a
board stuck in a panic loop writes one record per loop.  That is precisely the
condition this counter exists to measure, so refusing to write would be the
wrong trade - and NVS wear-levels across its pages, with a budget far beyond
any reset loop a person leaves running.

THE RECORD CARRIES A MAGIC, A SIZE AND A CRC32, the same guard SeqDefRec uses,
plus a layout version the size cannot cover: adding a cause changes
sizeof(SlotStat) and is caught, but REORDERING the existing causes does not,
and a reordered ends[] silently relabels every count already stored.  Bump
SLOTSTAT_LAYOUT when the order below changes.

KEYED BY PARTITION SUBTYPE, NOT BY LABEL.  "app0" is 8 characters and NVS keys
hold 15, so a label would fit today - but a label is a string chosen in a
partition CSV and a subtype is what the bootloader actually selects on, so the
subtype is the identity that cannot drift out from under a stored count.  A
relabeled partition keeps its history, which is right; a REPARTITIONED board
inherits a history that describes different flash, which is not, and nothing
here can detect it.  Clear the counters after repartitioning.
 **************************************************************************/
#pragma once

#include <stddef.h>
#include <stdint.h>

// THE ORDER IS THE STORED LAYOUT.  Append only, and bump SLOTSTAT_LAYOUT if
// that rule is ever broken.  The names these map to are the ones health.h has
// always printed and the README documents, and they are defined once - in
// slotstat.cpp - with healthResetName() delegating here, so the two cannot
// drift into describing the same reset differently.
#define SLOT_CAUSE_POWERON    0
#define SLOT_CAUSE_EXTERNAL   1
#define SLOT_CAUSE_SOFTWARE   2
#define SLOT_CAUSE_PANIC      3
#define SLOT_CAUSE_INT_WDT    4
#define SLOT_CAUSE_TASK_WDT   5
#define SLOT_CAUSE_OTHER_WDT  6
#define SLOT_CAUSE_DEEPSLEEP  7
#define SLOT_CAUSE_BROWNOUT   8
#define SLOT_CAUSE_SDIO       9
#define SLOT_CAUSE_UNKNOWN   10
#define SLOT_CAUSE_N         11

// The 8 MB default layout carries two app slots.  Four costs 768 bytes of
// .bss and means a partition scheme with a factory image needs no edit here.
#define SLOTSTAT_MAX_SLOTS    4

// One cause's name, or "unknown" for an index out of range.  The single
// definition; health.h calls it rather than keeping a second table.
const char *slotStatCauseName(uint8_t cause);

// This boot's cause as an index, from esp_reset_reason().
uint8_t slotStatCauseNow(void);

// Call once in setup(), AFTER healthBegin() and BEFORE whoamiBegin().  It
// reads the partition table and NVS, counts this boot, and builds the report
// lines, so nothing afterwards does I/O to serve them.
void slotStatBegin(void);

// Count a rollback against the slot being abandoned.  Called from otaService()
// immediately before the reboot, because that is the only moment anything
// knows a revert is happening rather than an ordinary restart.
void slotStatCountRevert(void);

// Report lines, one per app slot, built at boot.  Opaque text for the whoami
// special block; see whoami_core.h on why a block's content is not a contract.
uint8_t     slotStatLineCount(void);
const char *slotStatLine(uint8_t i);

// A JSON array, "[{...},...]", of every app slot.  Returns what snprintf would
// so the caller's truncation check still works.
int slotStatJson(char *b, size_t cap);

// Forget everything and start a fresh baseline.  The point of a counter you
// can clear is that "no panics since I fixed it" is a different claim from "no
// panics ever", and only the first one is evidence.
bool slotStatClear(void);
