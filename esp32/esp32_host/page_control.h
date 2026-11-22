/**************************************************************************
page_control.h - GENERATED, DO NOT EDIT
SPDX-License-Identifier: MIT

Source:     web/control.html
Regenerate: python tools/mkhtml.py

This page contains template tags, so its body differs per request
and it carries NO ETag. Serve it with Cache-Control: no-store.

Design-time preview bodies have been stripped; the .html source is the
thing to edit, and its text previews in a browser as it stands.
 **************************************************************************/
#pragma once

#include <HtmlTplPort.h>

#define PAGE_CONTROL_BUILD "99e78f3e"
#define PAGE_CONTROL_BYTES 14910
#define PAGE_CONTROL_DYNAMIC 1

static const char PAGE_CONTROL[] PROGMEM = R"HTMLTPL(<!DOCTYPE html>
<!--
  CurveTracer control page.

  The directives in this file are HTML comments, so they are tags to the board
  and invisible to a browser: the file opens from disk and previews with its
  sample values.  What does not survive a preview is state - a browser cannot
  evaluate link_up, so it paints both branches of a condition and the device
  sends one.

  (This very comment may not contain a directive opener, even as an example:
  the generator scans comments for them and would read the illustration as a
  tag with a nonsense name.  It is a build error, which is the right behavior
  and worth knowing about before writing documentation in a template.)

  The chart is hand-rolled inline SVG in app.js, deliberately, with no charting
  library.  A curve family is a few hundred points in a handful of polylines;
  a library would be a hundred kilobytes to draw what fits in a screenful of
  code, and it would not know that a compliance-limited point must not be drawn
  as though it were a measurement.
-->
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>CurveTracer</title>
<link rel="stylesheet" href="/a/style.36f060.css">
</head>
<body>

<header>
  <h1>CurveTracer</h1>
  <p class="sub">
    <span id="hostname"><!--#v host--></span>
    &middot; build <!--#v build-->
    &middot; up <!--#v uptime_s--> s
    &middot; <!--#if link_up--><span class="ok">SMU link up,
      <!--#v slots--> slot(s), mask
      <!--#v slot_mask--></span><!--#else--><span class="bad">SMU
      link DOWN - no measurement is possible</span><!--#/-->
  </p>
  <!--#if ota_pending-->
  <p class="warn">
    This image is <strong>unconfirmed</strong>. Confirm it, or the previous
    firmware is restored automatically.
    <button id="btn-confirm">Confirm firmware</button>
  </p>
  <!--#/-->
  <!--#if !token_ok-->
  <p class="warn">
    No API token is compiled into this image, so every gated route refuses.
    Generate <code>api_token.h</code> and reflash.
  </p>
  <!--#/-->
</header>

<main>

<section class="panel" id="chartpanel">
  <div class="panelhead">
    <h2>I<sub>C</sub> against V<sub>CE</sub></h2>
    <div class="chartctl">
      <label><input type="checkbox" id="opt-points"> points</label>
      <label><input type="checkbox" id="opt-clamped" checked> show clamped</label>
      <label><input type="checkbox" id="opt-autoscale" checked> autoscale</label>
      <button id="btn-unzoom" type="button" class="link" disabled>Reset
        zoom</button>
      <span class="hint">drag a box to zoom, double-click to reset</span>
      <select id="sel-run"><option value="">(live)</option></select>
      <button id="btn-csv">CSV</button>
    </div>
  </div>

  <!-- The chart draws itself into this, sized by CSS, redrawn on resize. -->
  <div id="chart" class="chart" role="img"
       aria-label="Collector current against collector-emitter voltage"></div>

  <p class="readout" id="readout">&nbsp;</p>
  <p class="note" id="chartnote">&nbsp;</p>

  <!-- WHAT THIS CHART IS, AND WHAT IT CANNOT MEAN.  Filled by showClass()
       from the loaded run's own mclass, never from the form - so it describes
       the run on screen rather than the one about to be started. -->
  <p class="note" id="class-note">no run selected</p>
</section>

<section class="panel">
  <div class="panelhead"><h2>Measurement</h2></div>

  <!-- ONE ENGINE, FOUR MEASUREMENTS.  Selecting a class shows only the
       fields that class uses, because a form offering a thermal baseline on a
       noise run invites a value that is silently ignored - and a parameter
       the caller set but the instrument never read is the shape of a wrong
       result nobody can trace.
       - - -
       GROUPED BY WHAT A PARAMETER IS ABOUT, not by which struct field it
       lands in, and the grouping is the same four questions in every class:
       what is applied to the DUT, how the axis is sampled or how long it
       runs, what protects the DUT, and what controls its temperature.  Flat,
       the curve class was twelve unrelated boxes in one grid - a stimulus, a
       grid shape, a power ceiling and a thermal rest all looking alike and
       all equally easy to set by accident.  A fieldset with a legend is the
       element that actually carries the grouping to a screen reader, rather
       than a styled div that only looks grouped.  (Written without the angle
       brackets on purpose - the file header explains why a directive opener
       may not appear in a comment here, and a bare tag name in prose is the
       same hazard one step down: it is counted by anything that counts
       tags.)
       - - -
       showClassForm() hides every .cls that does not also carry .cls-<n>, so
       a class can own as many fieldsets as it has ideas in it and the
       toggling needs no JS change. -->
  <div class="grid">
    <label>Class
      <select id="f-mclass">
        <option value="0" selected>curve family - I_C vs V_CE</option>
        <option value="1">thermal - step and relaxation</option>
        <option value="2">noise floor - the instrument itself</option>
        <option value="3">cross-channel linearity</option>
      </select></label>
  </div>

  <!-- ============================ curve family ======================== -->
  <fieldset class="fs cls cls-0">
    <legend>Bias - what is applied to the DUT</legend>
    <div class="grid">
      <label>V<sub>BE</sub> list (V)
        <input id="f-vbe" value="0.600,0.620,0.640,0.655">
        <span class="hint">one curve per value, outer axis</span></label>
      <label>V<sub>CE</sub> min (V) <input id="f-vcemin" value="0"></label>
      <label>V<sub>CE</sub> max (V) <input id="f-vcemax" value="8"></label>
      <label>V<sub>CE</sub> points <input id="f-nvce" value="17"></label>
    </div>
  </fieldset>

  <fieldset class="fs cls cls-0">
    <legend>Grid shape - where the points go</legend>
    <div class="grid">
      <label>V<sub>CE</sub> sweep
        <select id="f-sweep">
          <option value="0" selected>linear</option>
          <option value="1">logarithmic</option>
          <option value="2">piecewise lin / lin</option>
          <option value="3">piecewise lin / log</option>
          <option value="4">piecewise log / lin</option>
          <option value="5">piecewise log / log</option>
        </select>
        <span class="hint">knee granularity: a piecewise sweep spends most of
          its points below the breakpoint, where the curve bends, and the rest
          across the flat part. Logarithmic needs V<sub>CE</sub> min above
          0.</span></label>
      <label>Breakpoint (V) <input id="f-break" value="0.5"></label>
      <label>Points below break <input id="f-nlow" value="0">
        <span class="hint">0 = half of them</span></label>
    </div>
  </fieldset>

  <fieldset class="fs cls cls-0">
    <legend>Limits - what protects the DUT</legend>
    <div class="grid">
      <label>I<sub>C</sub> limit (A) <input id="f-ilimc" value="0.020"></label>
      <label>I<sub>B</sub> limit (A) <input id="f-ilimb" value="0.002"></label>
      <label>P<sub>max</sub> (W) <input id="f-pmax" value="0.300">
        <span class="hint">checked at ARM against max|V| &times; limit, so a
          plan that could cook the part is refused before any output is
          enabled</span></label>
    </div>
  </fieldset>

  <fieldset class="fs cls cls-0">
    <legend>Thermal rests - what controls DUT temperature</legend>
    <div class="grid">
      <label>Cool at 0 V (ms) <input id="f-cool" value="0">
        <span class="hint">0 = off. Rests both channels at a real 0 V before
          every point so each starts from the same temperature. Costs this
          long per point, and the ceiling is 200000 - about 4.3 of the 46 s
          relaxation constant measured on a BD139, which is the first rest
          long enough to be a statement about the device rather than the
          clock.</span></label>
      <label>Cool per watt (ms/W) <input id="f-coolw" value="0">
        <span class="hint">added to the rest, scaled by the power the DUT just
          dissipated. A flat rest cleans up the low curves and leaves the high
          ones ragged, because the case heats with average power.</span></label>
    </div>
  </fieldset>

  <!-- ====================== thermal step and relaxation ================ -->
  <fieldset class="fs cls cls-1" hidden>
    <legend>Stimulus - the step, and the zero it steps from</legend>
    <div class="grid">
      <label>V<sub>BE</sub> (V, held) <input id="f-th-vbe" value="0.650">
        <span class="hint">held, so I<sub>C</sub> is left free as the
          thermometer</span></label>
      <label>V<sub>CE</sub> on (V) <input id="f-th-vce" value="4.0"></label>
      <label>V<sub>CE</sub> off (V) <input id="f-th-vcelow" value="0.4">
        <span class="hint">the approximated zero: above V<sub>CE(sat)</sub> or
          the current stops reporting temperature and starts reporting the
          stimulus. theta comes from a DIFFERENCE, so this need not be zero -
          only known and steady.</span></label>
      <label>Hold power
        <select id="f-th-hold">
          <option value="1" selected>yes - trim V_CE (a step)</option>
          <option value="0">no - fixed bias (a ramp)</option>
        </select>
        <span class="hint">a fixed bias is a power RAMP, because I<sub>C</sub>
          climbs as the junction heats</span></label>
    </div>
  </fieldset>

  <fieldset class="fs cls cls-1" hidden>
    <legend>Phase durations - one system, three phases</legend>
    <div class="grid">
      <label>Baseline (s) <input id="f-th-base" value="150"></label>
      <label>Stimulus on (s) <input id="f-th-step" value="300"></label>
      <label>Relaxation (s) <input id="f-th-relax" value="300">
        <span class="hint">each phase is gated at 5 s minimum; 300 s is ~6.5
          of the 46 s constant</span></label>
    </div>
  </fieldset>

  <!-- ============================= noise floor ========================= -->
  <fieldset class="fs cls cls-2" hidden>
    <legend>Record - the band is set by the record, not chosen</legend>
    <div class="grid">
      <label>Setpoint (V) <input id="f-nz-v" value="0">
        <span class="hint">one setpoint, never advanced</span></label>
      <label>Samples <input id="f-nz-n" value="256">
        <span class="hint">the record length sets the low end of the band at
          1/(n &times; 0.33 s); the high end is ~3 Hz, fixed by the 150 ms
          sinc filter, so the conventional 0.1-10 Hz figure is
          unreachable</span></label>
    </div>
  </fieldset>

  <!-- ======================= cross-channel linearity =================== -->
  <fieldset class="fs cls cls-3" hidden>
    <legend>Commanded ramp - both channels, same setpoint</legend>
    <div class="grid">
      <label>V min (V) <input id="f-sl-min" value="-10"></label>
      <label>V max (V) <input id="f-sl-max" value="10"></label>
      <label>Points <input id="f-sl-n" value="41">
        <span class="hint">the result is A - B disagreement, which is the SUM
          of two unknown nonlinearities - never one channel's
          INL</span></label>
    </div>
  </fieldset>

  <fieldset class="fs cls cls-3" hidden>
    <legend>Limits - the outputs are tied together</legend>
    <div class="grid">
      <label>Current limit (A) <input id="f-sl-ilim" value="0.001">
        <span class="hint">bounds how hard two amplifiers can fight; gated at
          0.005 A. This class needs the DUT disconnected and the two outputs
          wired together - it is a bench change, not just a
          plan.</span></label>
    </div>
  </fieldset>

  <!-- ======================= shared by every class =====================
       OUTSIDE the per-class groups.  These were inside the curve group until
       the other three classes existed, which would have hidden the token
       field - and therefore the ability to start a run at all - on three of
       the four views. -->
  <fieldset class="fs">
    <legend>Channels</legend>
    <div class="grid">
      <label>Base slot <input id="f-slotb" value="1"></label>
      <label>Collector slot <input id="f-slotc" value="0">
        <span class="hint">a slot is the DIP identity read at power-on, not an
          array index: a board added since boot is invisible</span></label>
    </div>
  </fieldset>

  <fieldset class="fs">
    <legend>Timing and point order</legend>
    <div class="grid">
      <label>Settle (ms) <input id="f-settle" value="250">
        <span class="hint">a BOUND, not a measured settling time: nothing
          faster than the 150 ms conversion window can be resolved, so a flat
          step response here is not evidence of fast settling.</span></label>
      <label>Order
        <select id="f-order">
          <option value="0">sequential</option>
          <option value="3" selected>interleaved (bit-reversal)</option>
          <option value="1">reverse</option>
          <option value="2">ends inward</option>
          <option value="4">random</option>
        </select>
        <span class="hint">interleaved turns drift into a high-frequency
          residual instead of an axis-correlated slope, and a truncated run is
          still a valid coarse sweep of the whole axis</span></label>
    </div>
  </fieldset>

  <fieldset class="fs">
    <legend>Access</legend>
    <div class="grid">
      <label>API token
        <input id="f-token" type="password" autocomplete="off">
        <span class="tokrow">
          <label class="inline"><input id="f-token-remember" type="checkbox">
            remember on this browser</label>
          <button id="btn-token-forget" type="button"
                  class="link">Forget</button>
          <span id="token-state" class="hint"></span>
        </span>
      </label>
    </div>
  </fieldset>

  <p class="actions">
    <button id="btn-dry">Dry run</button>
    <button id="btn-start" class="primary">Start sweep</button>
    <button id="btn-abort">Abort</button>
    <button id="btn-safe" class="danger">Outputs safe</button>
  </p>

  <p class="note" id="sweepnote">
    A dry run touches no hardware: it runs the same gates the sweep runs and
    reports what they say.
  </p>

  <p class="status" id="progress">
    <!--#if sweep_running-->run <!--#v run_id-->,
      <!--#v points_done--> of
      <!--#v points_total--> points<!--#else-->idle, last verdict
      <!--#v verdict--><!--#/-->
  </p>
</section>

<section class="panel">
  <div class="panelhead"><h2>Channels</h2></div>
  <table id="slots"><thead>
    <tr><th>slot</th><th>cal</th><th>V</th><th>I</th><th>V code</th>
        <th>I code</th><th>owner</th></tr>
  </thead><tbody></tbody></table>
  <p class="note" id="agenote">&nbsp;</p>
</section>

</main>

<script src="/a/app.9018b2.js"></script>
</body>
</html>
)HTMLTPL";

static_assert(sizeof(PAGE_CONTROL) - 1 == PAGE_CONTROL_BYTES,
              "PAGE_CONTROL length disagrees with its generated size; regenerate");
static_assert(sizeof(PAGE_CONTROL) - 1 <= 32768,
              "PAGE_CONTROL outgrew its budget of 32768 bytes");
