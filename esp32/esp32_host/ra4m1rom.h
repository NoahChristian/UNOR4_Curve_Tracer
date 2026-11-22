/**************************************************************************
RA4M1 ROM boot firmware - the door that answers
SPDX-License-Identifier: MIT

slaveota.h talks SAM-BA to the RA4M1's RESIDENT bootloader, reached by a
BOOT-high double reset. That door does not open: measured 2026-10-11 and
again on production 2026-10-31, the double tap boots the application every
time and N# goes unanswered at every baud. The GPIO sequence is not the
problem - it is byte-identical to the bridge's own 1200-baud handler in
ESP_UNO_R4 (esp_uno_r4.cpp:111-119), which bossac drives successfully.

This is the OTHER door, and it answers. BOOT low plus a single reset selects
the standard boot firmware in silicon - the same entry the bridge's 2400-baud
handler uses (esp_uno_r4.cpp:120-126), and what Arduino's own bootloader
README means by "set the port to 2400 baud, then flash with rfp-cli".

WHY IT IS THE BETTER DOOR, and not merely the one that works:

  * It is in ROM. It cannot be corrupted, so it cannot be lost by a failed
    update - which makes a failed update retryable over the air instead of a
    bench visit.
  * It is specified (Renesas R01AN5372 / R01AN6347) rather than reverse
    engineered from a packet capture.
  * It is the recovery layer anyway, so primary and fallback become one code
    path instead of two.

THE ERASE IS RANGED, WHICH IS THE WHOLE REASON THIS IS SAFE. Command 0x12
carries a start and an inclusive end address. An earlier design note left that
as the blocking unknown - "a mandatory full-chip erase would take the resident
bootloader with it and break USB uploads until reinstalled". It does not have
to be full-chip. We erase from FLASH_IMAGE_START upward and Arduino's
resident bootloader at 0x0000-0x3FFF is never touched.

That is load-bearing enough to be enforced rather than intended:
romErase() REFUSES a start address below ROM_APP_START. It does not clamp.
A clamp turns a caller's arithmetic bug into a silent partial erase; a
refusal turns it into an error message naming the address.

ADDRESSES ARE ABSOLUTE HERE. SAM-BA took app-relative addresses and applied
the 0x4000 offset itself - a captured bossac trace on a sibling project's
bench erases at 0 and writes from 0. The ROM protocol does not. The image
goes at 0x4000 and the erase starts at 0x4000.

HANDSHAKE, and the detail that made the earlier probe look like a dead end:
the sync runs at 9600 with ODD PARITY, and only switches to 8N1 once synced.
sotaProbe() sent 0x00 at 8N1, got 0x00 back, and recorded "rom_9600":"00 " -
which reads as a half-open door but is actually step 3 of 5. The remaining
steps are 0x55 -> 0xC3 and the parity change.

    1. host 9600 8O1
    2. send 0x00                 no reply; this edge starts SCI init
    3. send 0x00                 device replies 0x00
    4. send 0x55                 device replies 0xC3
    5. host switches to 8N1      framed packets from here on

FRAMING
    command  01 | LNH LNL | COM | info... | SUM | 03
    data     81 | LNH LNL | RES | data... | SUM | 03
    length counts COM/RES plus payload, big-endian, excludes SUM
    SUM is the two's complement: low byte of (LNH..SUM) is 00
    a reply carries RES = COM on success, RES = 0x80|COM on failure + STS
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include <stdarg.h>
#include <string.h>
#include <esp_uno_r4.h>

// Serial0, GPIO 44/43 - the bridge wire, which is also where the bootloader
// lives. NOT SERIAL_AT (Serial1, GPIO 6/5), which is the control link. Those
// two were conflated once and it cost a morning; see docs/slave-ota.md.
#define ROM_PORT        Serial
#define ROM_RX_PIN      44
#define ROM_TX_PIN      43

// variants/UNOWIFIR4/memory_regions.ld. Everything below this is Arduino's
// resident bootloader and is never erased by this file.
#define ROM_APP_START   0x4000UL
#define ROM_FLASH_END   0x3FFFFUL

#define ROM_SYNC_BAUD   9600UL
#define ROM_FAST_BAUD   500000UL   // conservative; the part advertises more
#define ROM_CHUNK       1024       // protocol maximum for one data packet

// Commands
#define ROM_CMD_INQUIRY 0x00
#define ROM_CMD_ERASE   0x12
#define ROM_CMD_WRITE   0x13
#define ROM_CMD_BAUD    0x34
#define ROM_CMD_SIGNATURE 0x3A
#define ROM_CMD_AREAINFO  0x3B

struct RomArea {
  uint8_t  kind;      // 00 code flash, 01 data flash, 02 config
  uint32_t start, endIncl, eraseUnit, writeUnit;
};

static char rom_err[96] = {0};

static inline void romSetErr(const char *fmt, ...) {
  va_list ap; va_start(ap, fmt);
  vsnprintf(rom_err, sizeof(rom_err), fmt, ap);
  va_end(ap);
}

static inline void romPortBegin(uint32_t baud, uint32_t cfg) {
  ROM_PORT.end();
  ROM_PORT.begin(baud, cfg, ROM_RX_PIN, ROM_TX_PIN);
  delay(5);
  while (ROM_PORT.available()) ROM_PORT.read();
}

static inline bool romReadByte(uint8_t *b, uint32_t timeoutMs) {
  const uint32_t deadline = millis() + timeoutMs;
  while ((int32_t)(millis() - deadline) < 0) {
    if (ROM_PORT.available()) { *b = (uint8_t)ROM_PORT.read(); return true; }
    delay(1);
  }
  return false;
}

/* ------------------------------------------------------------- entry --- */

// BOOT low + ONE reset. Verbatim from ESP_UNO_R4's 2400-baud handler, which
// is the sequence Arduino's own tooling uses to reach this bootloader.
static inline void romResetToBoot(void) {
  digitalWrite(GPIO_BOOT, LOW);
  digitalWrite(GPIO_RST, HIGH);  delay(100);
  digitalWrite(GPIO_RST, LOW);   delay(100);
  digitalWrite(GPIO_RST, HIGH);
  delay(150);                    // SCI init; the sync bytes follow
}

// BOOT high + ONE reset: a normal application start.
static inline void romResetToApp(void) {
  digitalWrite(GPIO_BOOT, HIGH);
  digitalWrite(GPIO_RST, LOW);   delay(100);
  digitalWrite(GPIO_RST, HIGH);
  delay(200);
}

static bool romSync(void) {
  romPortBegin(ROM_SYNC_BAUD, SERIAL_8O1);   // ODD PARITY for the sync only

  // The first 0x00 is swallowed: it is the edge the SCI measures, not a
  // message. Several may be needed, so this is a loop rather than two writes.
  uint8_t b = 0;
  bool acked = false;
  for (int i = 0; i < 40 && !acked; i++) {
    ROM_PORT.write((uint8_t)0x00);
    ROM_PORT.flush();
    if (romReadByte(&b, 50) && b == 0x00) acked = true;
  }
  if (!acked) { romSetErr("no 0x00 ack from the ROM bootloader"); return false; }

  ROM_PORT.write((uint8_t)0x55);
  ROM_PORT.flush();
  if (!romReadByte(&b, 500)) { romSetErr("no reply to 0x55"); return false; }
  if (b != 0xC3) { romSetErr("0x55 answered 0x%02X, expected 0xC3", b); return false; }

  romPortBegin(ROM_SYNC_BAUD, SERIAL_8N1);   // framed packets are 8N1
  return true;
}

/* ------------------------------------------------------------ framing --- */

static uint8_t rom_pkt[ROM_CHUNK + 16];

static inline uint8_t romSum(const uint8_t *p, size_t n) {
  uint32_t s = 0;
  for (size_t i = 0; i < n; i++) s += p[i];
  return (uint8_t)((-(int32_t)s) & 0xFF);
}

// Builds and sends 01|LNH LNL|COM|info|SUM|03. `len` counts COM+info.
static bool romSend(uint8_t start, uint8_t com, const uint8_t *info, size_t infoLen) {
  const size_t len = 1 + infoLen;
  size_t n = 0;
  rom_pkt[n++] = start;
  rom_pkt[n++] = (uint8_t)(len >> 8);
  rom_pkt[n++] = (uint8_t)(len & 0xFF);
  rom_pkt[n++] = com;
  if (infoLen) { memcpy(rom_pkt + n, info, infoLen); n += infoLen; }
  rom_pkt[n] = romSum(rom_pkt + 1, n - 1);   // from LNH through the last info
  n++;
  rom_pkt[n++] = 0x03;
  return ROM_PORT.write(rom_pkt, n) == n;
}

// Reads 81|LNH LNL|RES|data|SUM|03. Returns false and sets rom_err on a
// failure reply, a malformed frame, or a timeout.
static bool romRecv(uint8_t expectCom, uint8_t *data, size_t cap, size_t *got,
                    uint32_t timeoutMs) {
  uint8_t b;
  if (!romReadByte(&b, timeoutMs)) { romSetErr("timeout waiting for a reply"); return false; }
  if (b != 0x81) { romSetErr("bad start byte 0x%02X", b); return false; }

  uint8_t lnh, lnl;
  if (!romReadByte(&lnh, 300) || !romReadByte(&lnl, 300)) {
    romSetErr("truncated length"); return false;
  }
  size_t len = ((size_t)lnh << 8) | lnl;
  if (len < 1 || len > cap + 1) { romSetErr("reply length %u out of range", (unsigned)len); return false; }

  uint8_t res;
  if (!romReadByte(&res, 300)) { romSetErr("truncated response byte"); return false; }

  size_t dn = len - 1;
  for (size_t i = 0; i < dn; i++) {
    if (!romReadByte(&data[i], 300)) { romSetErr("truncated payload"); return false; }
  }
  uint8_t sum, end;
  if (!romReadByte(&sum, 300) || !romReadByte(&end, 300)) {
    romSetErr("truncated trailer"); return false;
  }
  if (end != 0x03) { romSetErr("bad end byte 0x%02X", end); return false; }

  if (res == (0x80 | expectCom)) {
    romSetErr("command 0x%02X refused, STS 0x%02X", expectCom, dn ? data[0] : 0xFF);
    return false;
  }
  if (res != expectCom) { romSetErr("reply 0x%02X for command 0x%02X", res, expectCom); return false; }
  if (got) *got = dn;
  return true;
}

static bool romCommand(uint8_t com, const uint8_t *info, size_t infoLen,
                       uint8_t *data, size_t cap, size_t *got, uint32_t timeoutMs) {
  while (ROM_PORT.available()) ROM_PORT.read();
  if (!romSend(0x01, com, info, infoLen)) { romSetErr("write failed"); return false; }
  ROM_PORT.flush();
  return romRecv(com, data, cap, got, timeoutMs);
}

/* ----------------------------------------------------------- commands --- */

static inline void romPut32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}
static inline uint32_t romGet32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static bool romInquiry(void) {
  uint8_t d[8]; size_t n = 0;
  return romCommand(ROM_CMD_INQUIRY, NULL, 0, d, sizeof(d), &n, 1000);
}

// Asks the chip for its own geometry rather than assuming 2 KB pages.
static bool romAreaInfo(uint8_t index, RomArea *out) {
  uint8_t info[1] = { index };
  uint8_t d[24]; size_t n = 0;
  if (!romCommand(ROM_CMD_AREAINFO, info, 1, d, sizeof(d), &n, 1000)) return false;
  if (n < 17) { romSetErr("area info too short (%u)", (unsigned)n); return false; }
  out->kind      = d[0];
  out->start     = romGet32(d + 1);
  out->endIncl   = romGet32(d + 5);
  out->eraseUnit = romGet32(d + 9);
  out->writeUnit = romGet32(d + 13);
  return true;
}

// REFUSES below ROM_APP_START. See the header: a clamp would hide a caller's
// arithmetic error as a silent partial erase.
static bool romErase(uint32_t sad, uint32_t eadIncl) {
  if (sad < ROM_APP_START) {
    romSetErr("refusing to erase 0x%08lX: below the bootloader guard 0x%08lX",
              (unsigned long)sad, (unsigned long)ROM_APP_START);
    return false;
  }
  if (eadIncl > ROM_FLASH_END || eadIncl < sad) {
    romSetErr("erase range 0x%08lX-0x%08lX is not sane",
              (unsigned long)sad, (unsigned long)eadIncl);
    return false;
  }
  uint8_t info[8];
  romPut32(info, sad);
  romPut32(info + 4, eadIncl);
  uint8_t d[8]; size_t n = 0;
  return romCommand(ROM_CMD_ERASE, info, 8, d, sizeof(d), &n, 20000);
}

// Phase 1 of a write. Phase 2 is romWriteData() for each chunk in the range.
static bool romWriteBegin(uint32_t sad, uint32_t eadIncl) {
  if (sad < ROM_APP_START) {
    romSetErr("refusing to write 0x%08lX: below the bootloader guard",
              (unsigned long)sad);
    return false;
  }
  uint8_t info[8];
  romPut32(info, sad);
  romPut32(info + 4, eadIncl);
  uint8_t d[8]; size_t n = 0;
  return romCommand(ROM_CMD_WRITE, info, 8, d, sizeof(d), &n, 5000);
}

static bool romWriteData(const uint8_t *data, size_t len) {
  while (ROM_PORT.available()) ROM_PORT.read();
  if (!romSend(0x81, ROM_CMD_WRITE, data, len)) { romSetErr("write data failed"); return false; }
  ROM_PORT.flush();
  uint8_t d[8]; size_t n = 0;
  return romRecv(ROM_CMD_WRITE, d, sizeof(d), &n, 10000);
}

static bool romSetBaud(uint32_t baud) {
  uint8_t info[4];
  romPut32(info, baud);
  uint8_t d[8]; size_t n = 0;
  if (!romCommand(ROM_CMD_BAUD, info, 4, d, sizeof(d), &n, 2000)) return false;
  romPortBegin(baud, SERIAL_8N1);
  delay(5);                       // spec asks for >= 1 ms before the next one
  return true;
}
