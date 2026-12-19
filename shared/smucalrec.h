// smucalrec.h - the v2 calibration record: storage layout and traceability.
//
// PLACEHOLDER, AND DELIBERATELY SO.  The transform fields are real and in use;
// the traceability fields are reserved space with a defined meaning, written
// when something is available to write and left zero otherwise.  Nothing here
// is finished, and nothing here needs to be finished for the instrument to
// work.
//
// THE ONE RULE THAT GOVERNS THIS FILE: A MISSING TRACEABILITY FIELD NEVER
// REFUSES ANYTHING.  Not a sweep, not a calibration, not a reading.  Zero in
// cal_date means "nobody recorded a date", and the correct response is to say
// so and carry on - never to withhold a measurement.  These fields exist so a
// record can explain itself later, which is a nice-to-have; the instrument's
// job does not depend on any of them, and a gate built on one would turn a
// convenience into an obstacle.
//
// That is the opposite of how the transform fields work, and the difference is
// the point.  A wrong v_meas_lsb silently scales every reading, so
// smuCalSelfCheck() refuses a record whose internal relations do not hold.  A
// missing cal_date costs nothing but knowledge.
//
// WHY A NEW FORMAT AT ALL.  The v1 record mirrors the reference firmware's
// 48-byte AVR struct because the EEPROM images were written by it.  On this
// bench both EEPROMs are BLANK - cal_key reads 0 and every reading carries
// flag 0x10 - so there is no factory data to stay compatible with, and the
// boards are out of production, so there is no future writer to agree with
// either.  The compatibility was costing a format and buying nothing.
//
// v1 IS STILL READ.  smuCalRecLoad() looks for the v2 magic first and falls
// back to the v1 blob, because a board from elsewhere may carry factory cal in
// the old layout and that is worth having.

#ifndef SMUCALREC_H
#define SMUCALREC_H

#include <stdint.h>
#include <stdio.h>    /* snprintf, for the provenance note only */

#include "smucal.h"

// ---------------------------------------------------------------------------
// Where it lives in the 24LC025's 256 bytes.
//
// v1 occupied 0x40..0x6F (user) and 0x70..0x9F (factory).  The v2 primary
// overlaps only the first 16 bytes of the v1 USER record, and the v2 backup
// sits above the v1 FACTORY record, so **a factory record written elsewhere
// survives both writes**.  That is the copy worth protecting: a v1 user record
// was written by this bench and can be written again, while a factory one
// cannot be recovered at all.
//
// 0xB0 + 80 = 0x100 exactly, so the backup ends on the last byte of the part.
// ---------------------------------------------------------------------------
#define SMU_CALREC_SIZE        80

// What a slot's EEPROM held, as smuCalReadState() in smuio.h classifies it.
// Here rather than there so the host, which never touches I2C, can name them.
#define SMU_REC_BLANK    0
#define SMU_REC_REAL     1
#define SMU_REC_CORRUPT  2
#define SMU_REC_UNREAD   3
#define SMU_CALREC_ADDR        0x00
#define SMU_CALREC_BACKUP_ADDR 0xB0

// The 24LC025's page.  A write may not cross one: the part WRAPS within the
// page instead of spilling into the next, so a 32-byte write at 0x00 would
// leave the first half holding the second half's bytes and report success.
// Lives here rather than in smuio.h because the record's layout is what makes
// the page size matter, and smuio.h's reader needs it before its own write
// section is reached.
#define SMU_EE_PAGE            16
#define SMU_EE_WRITE_MS         6      /* datasheet write cycle, 5 ms max */

#define SMU_CALREC_MAGIC       0x5343u    /* 'S','C' little-endian */
#define SMU_CALREC_VERSION     2

// Byte offsets, stated rather than left to the compiler.  The record is NEVER
// read or written as a struct: this is an I2C part shared with other tools and
// built for two different chips, so padding and alignment are not allowed to
// enter into it.  Same reasoning as smuCalFromAvrBlob().
#define SMU_CR_MAGIC        0
#define SMU_CR_VERSION      2
#define SMU_CR_METHOD_VER   3
#define SMU_CR_PROVENANCE   4
#define SMU_CR_V_SRC_OFF    8
#define SMU_CR_V_SRC_LSB    10
#define SMU_CR_I_PU_OFF     14
#define SMU_CR_I_PU_LSB     16
#define SMU_CR_I_PD_OFF     20
#define SMU_CR_I_PD_LSB     22
#define SMU_CR_V_MEAS_OFF   26
#define SMU_CR_V_MEAS_LSB   30
#define SMU_CR_I_MEAS_LSB   34
#define SMU_CR_I_MEAS_ROUT  38
#define SMU_CR_I_MEAS_OFF   42
#define SMU_CR_TDIE_V       46
#define SMU_CR_TDIE_I       50
#define SMU_CR_CAL_DATE     54
#define SMU_CR_CAL_TEMP     58
#define SMU_CR_REF_PPM      60
#define SMU_CR_UNIT_ID      62
#define SMU_CR_RESERVED     64      /* 12 bytes, zero on write */
#define SMU_CR_CRC32        76

// ---------------------------------------------------------------------------
// Provenance - one bit per transform field, set when that field was MEASURED
// on this unit and clear when it is a typical value carried over.
//
// THIS IS THE FIELD TODAY MADE NECESSARY.  After one afternoon this bench has
// measured offsets for one channel, a cross-coupling constant for one channel,
// and a gain error it CANNOT yet apportion between source and measure.  A
// record holding a measured v_src_offset beside a typical v_meas_lsb, with no
// way to tell them apart, is worse than a record of typicals throughout:
// partial calibration is indistinguishable from full calibration, and the
// first person to trust it has no way to know which half to doubt.
//
// Reported, never enforced.  smuCalRecProvenanceNote() exists so a response
// can say which fields are typical, in the same spirit as the pending[] array
// the web API already carries.
// ---------------------------------------------------------------------------
#define SMU_PROV_V_SRC_OFF    (1UL << 0)
#define SMU_PROV_V_SRC_LSB    (1UL << 1)
#define SMU_PROV_I_PU_OFF     (1UL << 2)
#define SMU_PROV_I_PU_LSB     (1UL << 3)
#define SMU_PROV_I_PD_OFF     (1UL << 4)
#define SMU_PROV_I_PD_LSB     (1UL << 5)
#define SMU_PROV_V_MEAS_OFF   (1UL << 6)
#define SMU_PROV_V_MEAS_LSB   (1UL << 7)
#define SMU_PROV_I_MEAS_LSB   (1UL << 8)
#define SMU_PROV_I_MEAS_ROUT  (1UL << 9)
#define SMU_PROV_I_MEAS_OFF   (1UL << 10)
#define SMU_PROV_TDIE_V       (1UL << 11)
#define SMU_PROV_TDIE_I       (1UL << 12)
#define SMU_PROV_CAL_TEMP     (1UL << 13)   /* the temperature is a reading */

// Set when the measured gain error could not be split between source and
// measure and has been loaded entirely into v_src_lsb.  Separating them needs
// a second known voltage - an external source read by this instrument
// calibrates v_meas_lsb alone, after which the other follows by division.
// Until then this bit says where the lump was put.
#define SMU_PROV_GAIN_LUMPED  (1UL << 14)

typedef struct {
  SmuCal   cal;              /* the transform; see smucal.h */
  uint32_t provenance;       /* SMU_PROV_* */
  uint32_t cal_date;         /* seconds since the Unix epoch; 0 = unrecorded */
  int16_t  cal_temp_c100;    /* centi-degrees C; meaningless unless the bit is set */
  uint16_t ref_uncert_ppm;   /* uncertainty of what it was calibrated against */
  uint16_t unit_id;          /* 0 = unassigned; see below */
  uint8_t  method_ver;       /* which procedure produced it */
  uint8_t  version;          /* SMU_CALREC_VERSION as found */
  uint8_t  from_v1;          /* 1 if this came from the old 48-byte blob */
} SmuCalRec;

// ---------------------------------------------------------------------------
// unit_id - why a board wants a name of its own.
//
// A slot number comes from the LTC4316's DIP switch and is read ONLY at
// power-on, so it describes where a board is sitting rather than which board
// it is.  Move two boards between slots and every stored run afterward is
// labeled with the wrong unit, silently, with nothing in the data to show it.
// This bench has already spent a conversation untangling which physical board
// was which slot, and that was with the boards undisturbed.
//
// Two bytes in the board's own EEPROM make the question answerable: the slot
// says where, the unit_id says who.  0 means nobody has assigned one, which is
// a perfectly ordinary state and refuses nothing.
// ---------------------------------------------------------------------------

/* ------------------------------------------------------------- byte I/O --- */

static inline uint16_t smu_cr_rd_u16(const uint8_t *p) {
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static inline int16_t smu_cr_rd_i16(const uint8_t *p) {
  return (int16_t)smu_cr_rd_u16(p);
}
static inline uint32_t smu_cr_rd_u32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline int32_t smu_cr_rd_i32(const uint8_t *p) {
  return (int32_t)smu_cr_rd_u32(p);
}
static inline float smu_cr_rd_f32(const uint8_t *p) {
  const uint32_t u = smu_cr_rd_u32(p);
  float f;
  const uint8_t *s = (const uint8_t *)&u;
  uint8_t *d = (uint8_t *)&f;
  d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3];
  return f;
}

static inline void smu_cr_wr_u16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)(v >> 8);
}
static inline void smu_cr_wr_u32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFF);         p[1] = (uint8_t)((v >> 8) & 0xFF);
  p[2] = (uint8_t)((v >> 16) & 0xFF); p[3] = (uint8_t)((v >> 24) & 0xFF);
}
static inline void smu_cr_wr_f32(uint8_t *p, float f) {
  uint32_t u;
  const uint8_t *s = (const uint8_t *)&f;
  uint8_t *d = (uint8_t *)&u;
  d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3];
  smu_cr_wr_u32(p, u);
}

/* ---------------------------------------------------------------- crc32 --- */

// Bitwise, no table.  76 bytes at a few hundred cycles each is nothing next to
// a 150 ms conversion, and a 1 kB table on the RA4M1 would cost more than it
// saves.
//
// IT CATCHES A DIFFERENT FAILURE FROM smuCalSelfCheck(), which is why both
// exist.  The self-check re-derives internal relations and so detects a record
// that is WRONG - a plausible-looking set of constants that cannot all be true
// together.  The CRC detects a record that is CORRUPT - a flipped bit, a short
// read, a write interrupted halfway.  Neither finds the other's failure.
static inline uint32_t smuCalRecCrc32(const uint8_t *b, uint16_t n) {
  uint32_t c = 0xFFFFFFFFUL;
  for (uint16_t i = 0; i < n; i++) {
    c ^= b[i];
    for (uint8_t k = 0; k < 8; k++) {
      c = (c >> 1) ^ (0xEDB88320UL & (uint32_t)(-(int32_t)(c & 1)));
    }
  }
  return c ^ 0xFFFFFFFFUL;
}

/* --------------------------------------------------------------- decode --- */

// Returns 1 if the blob holds a valid v2 record, 0 otherwise.  Does NOT touch
// *out unless it succeeds, so a caller can leave typicals in place on failure.
static inline int smuCalRecFromBlob(const uint8_t *b, SmuCalRec *out) {
  if (!b || !out) return 0;
  if (smu_cr_rd_u16(b + SMU_CR_MAGIC) != SMU_CALREC_MAGIC) return 0;
  if (b[SMU_CR_VERSION] != SMU_CALREC_VERSION) return 0;

  const uint32_t want = smu_cr_rd_u32(b + SMU_CR_CRC32);
  if (smuCalRecCrc32(b, SMU_CR_CRC32) != want) return 0;

  SmuCalRec r;
  r.cal.cal_key               = SMU_CAL_KEY;
  r.cal.v_src_offset          = smu_cr_rd_i16(b + SMU_CR_V_SRC_OFF);
  r.cal.v_src_lsb             = smu_cr_rd_f32(b + SMU_CR_V_SRC_LSB);
  r.cal.i_src_pullup_offset   = smu_cr_rd_i16(b + SMU_CR_I_PU_OFF);
  r.cal.i_src_pullup_lsb      = smu_cr_rd_f32(b + SMU_CR_I_PU_LSB);
  r.cal.i_src_pulldown_offset = smu_cr_rd_i16(b + SMU_CR_I_PD_OFF);
  r.cal.i_src_pulldown_lsb    = smu_cr_rd_f32(b + SMU_CR_I_PD_LSB);
  r.cal.v_meas_offset         = smu_cr_rd_i32(b + SMU_CR_V_MEAS_OFF);
  r.cal.v_meas_lsb            = smu_cr_rd_f32(b + SMU_CR_V_MEAS_LSB);
  r.cal.i_meas_lsb            = smu_cr_rd_f32(b + SMU_CR_I_MEAS_LSB);
  r.cal.i_meas_rout           = smu_cr_rd_f32(b + SMU_CR_I_MEAS_ROUT);
  r.cal.i_meas_offset         = smu_cr_rd_i32(b + SMU_CR_I_MEAS_OFF);
  r.cal.tdie_vadc_code        = smu_cr_rd_i32(b + SMU_CR_TDIE_V);
  r.cal.tdie_iadc_code        = smu_cr_rd_i32(b + SMU_CR_TDIE_I);

  r.provenance     = smu_cr_rd_u32(b + SMU_CR_PROVENANCE);
  r.cal_date       = smu_cr_rd_u32(b + SMU_CR_CAL_DATE);
  r.cal_temp_c100  = smu_cr_rd_i16(b + SMU_CR_CAL_TEMP);
  r.ref_uncert_ppm = smu_cr_rd_u16(b + SMU_CR_REF_PPM);
  r.unit_id        = smu_cr_rd_u16(b + SMU_CR_UNIT_ID);
  r.method_ver     = b[SMU_CR_METHOD_VER];
  r.version        = b[SMU_CR_VERSION];
  r.from_v1        = 0;

  *out = r;
  return 1;
}

// Build a blob from a record.  The caller supplies at least SMU_CALREC_SIZE
// bytes; reserved space is zeroed so a later version can define it without
// having to wonder what an older writer left there.
static inline void smuCalRecToBlob(const SmuCalRec *r, uint8_t *b) {
  if (!r || !b) return;
  for (uint16_t i = 0; i < SMU_CALREC_SIZE; i++) b[i] = 0;

  smu_cr_wr_u16(b + SMU_CR_MAGIC, SMU_CALREC_MAGIC);
  b[SMU_CR_VERSION]    = SMU_CALREC_VERSION;
  b[SMU_CR_METHOD_VER] = r->method_ver;
  smu_cr_wr_u32(b + SMU_CR_PROVENANCE, r->provenance);

  smu_cr_wr_u16(b + SMU_CR_V_SRC_OFF, (uint16_t)r->cal.v_src_offset);
  smu_cr_wr_f32(b + SMU_CR_V_SRC_LSB, r->cal.v_src_lsb);
  smu_cr_wr_u16(b + SMU_CR_I_PU_OFF, (uint16_t)r->cal.i_src_pullup_offset);
  smu_cr_wr_f32(b + SMU_CR_I_PU_LSB, r->cal.i_src_pullup_lsb);
  smu_cr_wr_u16(b + SMU_CR_I_PD_OFF, (uint16_t)r->cal.i_src_pulldown_offset);
  smu_cr_wr_f32(b + SMU_CR_I_PD_LSB, r->cal.i_src_pulldown_lsb);
  smu_cr_wr_u32(b + SMU_CR_V_MEAS_OFF, (uint32_t)r->cal.v_meas_offset);
  smu_cr_wr_f32(b + SMU_CR_V_MEAS_LSB, r->cal.v_meas_lsb);
  smu_cr_wr_f32(b + SMU_CR_I_MEAS_LSB, r->cal.i_meas_lsb);
  smu_cr_wr_f32(b + SMU_CR_I_MEAS_ROUT, r->cal.i_meas_rout);
  smu_cr_wr_u32(b + SMU_CR_I_MEAS_OFF, (uint32_t)r->cal.i_meas_offset);
  smu_cr_wr_u32(b + SMU_CR_TDIE_V, (uint32_t)r->cal.tdie_vadc_code);
  smu_cr_wr_u32(b + SMU_CR_TDIE_I, (uint32_t)r->cal.tdie_iadc_code);

  smu_cr_wr_u32(b + SMU_CR_CAL_DATE, r->cal_date);
  smu_cr_wr_u16(b + SMU_CR_CAL_TEMP, (uint16_t)r->cal_temp_c100);
  smu_cr_wr_u16(b + SMU_CR_REF_PPM, r->ref_uncert_ppm);
  smu_cr_wr_u16(b + SMU_CR_UNIT_ID, r->unit_id);

  smu_cr_wr_u32(b + SMU_CR_CRC32, smuCalRecCrc32(b, SMU_CR_CRC32));
}

/* ------------------------------------------------------------ reporting --- */

// Fill a record with typical constants and NO provenance bits, which is the
// honest starting state for a blank EEPROM: every field is a carried-over
// typical and the record says so.
static inline void smuCalRecTypical(SmuCalRec *r) {
  if (!r) return;
  smuCalDefaults(&r->cal);
  r->provenance     = 0;
  r->cal_date       = 0;
  r->cal_temp_c100  = 0;
  r->ref_uncert_ppm = 0;
  r->unit_id        = 0;
  r->method_ver     = 0;
  r->version        = SMU_CALREC_VERSION;
  r->from_v1        = 0;
}

// Adopt a v1 blob.  Provenance is left at zero even though the values may well
// have been measured by whoever wrote them, because **the old format carries no
// way to say which fields were measured** and guessing would manufacture the
// confidence this bitmap exists to avoid.
static inline int smuCalRecFromV1(const uint8_t *b, SmuCalRec *out) {
  if (!b || !out) return 0;
  SmuCal c;
  smuCalFromAvrBlob(b, &c);
  if (c.cal_key != SMU_CAL_KEY) return 0;
  smuCalRecTypical(out);
  out->cal      = c;
  out->from_v1  = 1;
  out->version  = 1;
  return 1;
}

// How many transform fields are still typicals.  For reporting - callers say
// so in a response and continue; nothing here is a reason to refuse work.
static inline uint8_t smuCalRecTypicalCount(const SmuCalRec *r) {
  static const uint32_t kAll[] = {
    SMU_PROV_V_SRC_OFF, SMU_PROV_V_SRC_LSB,
    SMU_PROV_I_PU_OFF,  SMU_PROV_I_PU_LSB,
    SMU_PROV_I_PD_OFF,  SMU_PROV_I_PD_LSB,
    SMU_PROV_V_MEAS_OFF, SMU_PROV_V_MEAS_LSB,
    SMU_PROV_I_MEAS_LSB, SMU_PROV_I_MEAS_ROUT, SMU_PROV_I_MEAS_OFF,
    SMU_PROV_TDIE_V, SMU_PROV_TDIE_I,
  };
  uint8_t n = 0;
  if (!r) return (uint8_t)(sizeof(kAll) / sizeof(kAll[0]));
  for (uint8_t i = 0; i < sizeof(kAll) / sizeof(kAll[0]); i++) {
    if (!(r->provenance & kAll[i])) n++;
  }
  return n;
}

// A short human note naming what is not measured.  Returns the number of
// characters written.  Deliberately says "typical" and never "invalid":
// typicals produce usable readings with a known gain error, and a tool that
// called them unusable would stop work that is perfectly worth doing.
static inline int smuCalRecProvenanceNote(const SmuCalRec *r,
                                          char *out, int cap) {
  if (!out || cap < 2) return 0;
  if (!r) { out[0] = '\0'; return 0; }
  const uint8_t n = smuCalRecTypicalCount(r);
  int k = 0;
  if (n == 0) {
    k = snprintf(out, (size_t)cap, "all transform fields measured on this unit");
  } else if (r->from_v1) {
    k = snprintf(out, (size_t)cap,
                 "v1 record: values present but provenance unrecorded");
  } else {
    k = snprintf(out, (size_t)cap,
                 "%u of 13 transform fields are typicals, not measured", n);
  }
  if (k > 0 && (r->provenance & SMU_PROV_GAIN_LUMPED)) {
    const int left = cap - k;
    if (left > 1) {
      k += snprintf(out + k, (size_t)left,
                    "; gain error unapportioned, all of it in v_src_lsb");
    }
  }
  return k > 0 ? k : 0;
}

#endif /* SMUCALREC_H */
