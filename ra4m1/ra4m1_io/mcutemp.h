/**************************************************************************
mcutemp.h - this chip's own die temperature sensor (TSN), as codes
SPDX-License-Identifier: MIT

WHY THIS SENSOR.  The RA4M1 sits beside the cards and owns the bus to them,
so of the two microcontroller sensors it is the one near the instrument.

WHAT IS REPORTED: three numbers, no degrees.

  tcode    the 14-bit conversion of the sensor output, against AVCC0
  refcode  the 14-bit conversion of the internal reference, against AVCC0
  cal125   the factory calibration value from TSCDRH:TSCDRL

  tcode/refcode is the sensor voltage as a fraction of the internal
  reference, with AVCC0 canceled.  That matters on this board: AVCC0 is the
  5 V rail, and a 1 % change in it would otherwise read as about 3 degC.

THE CONVERSION, for whoever turns codes into degrees (RA4M1 hardware manual
R01UH0887EJ0110 section 37.3.1, and table 48.54):

  Vs = Vbgr * tcode / refcode          Vbgr: internal reference, 1.43 V typ
  V1 = 3.3 * cal125 / 4096             cal125 is a 12-bit code taken at
                                       Tj = 125 degC with AVCC0 = 3.3 V
  T  = (Vs - V1) / slope + 125         slope -3.65 mV/degC typ

  Vbgr is specified 1.36 to 1.50 V, which alone is about +-14 degC of
  absolute uncertainty, so an absolute temperature needs one reading against
  an external thermometer to pin the offset.  The ratio tracks change without
  it, which is what a drift log needs.

WHY NOT analogRead().  This sketch never calls it, so ADC unit 0 is unused
here and this file opens it directly through the FSP driver the core links.
If analogRead() is ever added to this sketch, the core's own ADC_Container
for unit 0 and this one would each think they own the converter; read the
sensor through the core then, or not at all.

COST: two single scans of a few tens of microseconds each, done inside Tm,
whose converter reads already cost ~750 ms.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include <string.h>
#include "r_adc.h"

// Plausible windows at 5 V AVCC0 and 14 bits, generous on both sides.  The
// sensor spans 0.685-1.29 V over -40..125 degC (codes ~2245-4227 at 5.0 V);
// the reference is 1.36-1.50 V (codes ~4057-5461 across 4.5-5.5 V).  A value
// outside means the scan did not convert what it was asked for.
#define MT_TCODE_MIN    1500
#define MT_TCODE_MAX    5000
#define MT_REFCODE_MIN  3500
#define MT_REFCODE_MAX  6000

// A scan that has not finished in this long did not start.
#define MT_SCAN_US      2000UL

typedef struct {
  uint16_t tcode, refcode;
  uint32_t cal125;     // 0xFFFFFFFF if the driver reports no calibration
  bool     ok;         // both scans completed and landed in their windows
} McuTemp;

static adc_instance_ctrl_t gMtCtrl;
static adc_cfg_t           gMtCfg;
static adc_extended_cfg_t  gMtExt;
static bool                gMtOpen  = false;
static uint32_t            gMtCal   = 0xFFFFFFFFUL;

static bool mtOpen(void) {
  if (gMtOpen) return true;

  memset(&gMtExt, 0, sizeof(gMtExt));
  gMtExt.add_average_count   = ADC_ADD_OFF;
  gMtExt.clearing            = ADC_CLEAR_AFTER_READ_OFF;
  gMtExt.trigger_group_b     = ADC_TRIGGER_SYNC_ELC;
  gMtExt.double_trigger_mode = ADC_DOUBLE_TRIGGER_DISABLED;
  gMtExt.adc_vref_control    = ADC_VREF_CONTROL_AVCC0_AVSS0;
  gMtExt.enable_adbuf        = 0;
  gMtExt.window_a_irq        = FSP_INVALID_VECTOR;
  gMtExt.window_b_irq        = FSP_INVALID_VECTOR;

  // Polled, not interrupt-driven: no IRQ and no callback, so nothing here
  // runs outside the Tm handler that asked for it.
  memset(&gMtCfg, 0, sizeof(gMtCfg));
  gMtCfg.unit           = 0;
  gMtCfg.mode           = ADC_MODE_SINGLE_SCAN;
  gMtCfg.resolution     = ADC_RESOLUTION_14_BIT;
  gMtCfg.alignment      = ADC_ALIGNMENT_RIGHT;
  gMtCfg.trigger        = ADC_TRIGGER_SOFTWARE;
  gMtCfg.scan_end_irq   = FSP_INVALID_VECTOR;
  gMtCfg.scan_end_b_irq = FSP_INVALID_VECTOR;
  gMtCfg.p_callback     = NULL;
  gMtCfg.p_context      = NULL;
  gMtCfg.p_extend       = &gMtExt;

  if (R_ADC_Open(&gMtCtrl, &gMtCfg) != FSP_SUCCESS) return false;
  gMtOpen = true;
  return true;
}

// One single scan of one sensor channel.  SEPARATE SCANS, because this part
// cannot convert the temperature sensor and the internal reference in one
// (BSP_FEATURE_ADC_SENSORS_EXCLUSIVE).  The driver sets the sensor sampling
// time itself, to the 5 us minimum (BSP_FEATURE_ADC_SENSOR_MIN_SAMPLING_TIME).
static bool mtScan(uint32_t mask, adc_channel_t ch, uint16_t *out) {
  adc_channel_cfg_t cc;
  memset(&cc, 0, sizeof(cc));
  cc.scan_mask          = mask;
  cc.sample_hold_states = 24;
  if (R_ADC_ScanCfg(&gMtCtrl, &cc) != FSP_SUCCESS) return false;
  if (R_ADC_ScanStart(&gMtCtrl) != FSP_SUCCESS)    return false;

  const uint32_t t0 = micros();
  adc_status_t st;
  for (;;) {
    if (R_ADC_StatusGet(&gMtCtrl, &st) != FSP_SUCCESS) return false;
    if (st.state != ADC_STATE_SCAN_IN_PROGRESS) break;
    if ((uint32_t)(micros() - t0) > MT_SCAN_US) {
      (void)R_ADC_ScanStop(&gMtCtrl);
      return false;
    }
  }
  return R_ADC_Read(&gMtCtrl, ch, out) == FSP_SUCCESS;
}

static McuTemp mtRead(void) {
  McuTemp m;
  memset(&m, 0, sizeof(m));
  m.cal125 = gMtCal;
  if (!mtOpen()) return m;

  const bool tOk = mtScan(ADC_MASK_TEMPERATURE, ADC_CHANNEL_TEMPERATURE, &m.tcode);

  // The calibration value, once, after a temperature scan is configured -
  // the driver's info call describes the scan it was last given.
  if (tOk && gMtCal == 0xFFFFFFFFUL) {
    adc_info_t info;
    memset(&info, 0, sizeof(info));
    if (R_ADC_InfoGet(&gMtCtrl, &info) == FSP_SUCCESS) {
      gMtCal = info.calibration_data;
    }
    m.cal125 = gMtCal;
  }

  const bool rOk = mtScan(ADC_MASK_VOLT, ADC_CHANNEL_VOLT, &m.refcode);

  // THE VALUE IS THE CHECK, as it is for the converter sensors: a scan that
  // returned success and converted the wrong thing is only visible in the
  // magnitude.
  m.ok = tOk && rOk &&
         m.tcode   > MT_TCODE_MIN   && m.tcode   < MT_TCODE_MAX &&
         m.refcode > MT_REFCODE_MIN && m.refcode < MT_REFCODE_MAX &&
         m.cal125 != 0xFFFFFFFFUL;
  return m;
}

// rm <tcode> <refcode> <cal125> <ok>     cal125 is -1 when the driver has none
//
// Sent inside a Tm group, before its terminator, so the host gets it with
// the converter temperatures and the group stays one request and one reply.
// A host that does not know the verb drops it: unknown lines are ignored on
// both sides of this link.
static void mtReport(Print *out) {
  const McuTemp m = mtRead();
  out->print("rm ");
  out->print(m.tcode);   out->print(' ');
  out->print(m.refcode); out->print(' ');
  out->print((int32_t)m.cal125); out->print(' ');   // -1: none
  out->println(m.ok ? 1 : 0);
}
