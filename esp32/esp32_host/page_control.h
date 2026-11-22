/**************************************************************************
page_control.h - GENERATED, DO NOT EDIT
SPDX-License-Identifier: MIT

Source:     web/control.html
Regenerate: python tools/mkhtml.py

STORED AS TEXT, NOT GZIPPED, because this page carries
template directives and the engine substitutes into
them at serve time.  A compressed body would have to be
inflated first, which costs more RAM than the flash it
saves.

The <!--#vp name-->sample<!--#/--> forms in the source are
collapsed to <!--#v name--> here.  The sample is what lets
the source file open in a browser and preview with
real-looking values; the board has the real ones.
 **************************************************************************/
#pragma once

#include <HtmlTplPort.h>

#define PAGE_CONTROL_BUILD "ccab46d3"
#define PAGE_CONTROL_BYTES 10056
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
<link rel="stylesheet" href="/a/style.bf3792.css">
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
       result nobody can trace. -->
  <div class="grid">
    <label>Class
      <select id="f-mclass">
        <option value="0" selected>curve family - I_C vs V_CE</option>
        <option value="1">thermal - step and relaxation</option>
        <option value="2">noise floor - the instrument itself</option>
        <option value="3">cross-channel linearity</option>
      </select></label>
  </div>

  <!-- Thermal -->
  <div class="grid cls cls-1" hidden>
    <label>V<sub>BE</sub> (V, held) <input id="f-th-vbe" value="0.650"></label>
    <label>V<sub>CE</sub> on (V) <input id="f-th-vce" value="4.0"></label>
    <label>V<sub>CE</sub> off (V) <input id="f-th-vcelow" value="0.4">
      <small>the approximated zero: above V<sub>CE(sat)</sub> or the
      current stops reporting temperature</small></label>
    <label>Baseline (s) <input id="f-th-base" value="150"></label>
    <label>Stimulus on (s) <input id="f-th-step" value="300"></label>
    <label>Relaxation (s) <input id="f-th-relax" value="300"></label>
    <label>Hold power
      <select id="f-th-hold">
        <option value="1" selected>yes - trim V_CE (a step)</option>
        <option value="0">no - fixed bias (a ramp)</option>
      </select></label>
  </div>

  <!-- Noise -->
  <div class="grid cls cls-2" hidden>
    <label>Samples <input id="f-nz-n" value="256">
      <small>the record length sets the low end of the band at
      1/(n &times; 0.33 s)</small></label>
    <label>Setpoint (V) <input id="f-nz-v" value="0"></label>
  </div>

  <!-- Cross-channel linearity -->
  <div class="grid cls cls-3" hidden>
    <label>V min (V) <input id="f-sl-min" value="-10"></label>
    <label>V max (V) <input id="f-sl-max" value="10"></label>
    <label>Points <input id="f-sl-n" value="41"></label>
    <label>Current limit (A) <input id="f-sl-ilim" value="0.001">
      <small>the outputs are tied together; this bounds how hard two
      amplifiers can fight</small></label>
  </div>

  <div class="grid cls cls-0">
    <label>V<sub>BE</sub> list (V)
      <input id="f-vbe" value="0.600,0.620,0.640,0.655"></label>
    <label>V<sub>CE</sub> min (V) <input id="f-vcemin" value="0"></label>
    <label>V<sub>CE</sub> max (V) <input id="f-vcemax" value="8"></label>
    <label>V<sub>CE</sub> points <input id="f-nvce" value="17"></label>
    <label>I<sub>C</sub> limit (A) <input id="f-ilimc" value="0.020"></label>
    <label>I<sub>B</sub> limit (A) <input id="f-ilimb" value="0.002"></label>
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
    <label>Cool per watt (ms/W) <input id="f-coolw" value="0">
      <span class="hint">added to the rest, scaled by the power the DUT just
        dissipated. A flat rest cleans up the low curves and leaves the high
        ones ragged, because the case heats with average power.</span></label>
    <label>Cool at 0 V (ms) <input id="f-cool" value="0">
      <span class="hint">0 = off. Rests both channels at a real 0 V before
        every point so each starts from the same temperature. Costs this long
        per point.</span></label>
    <label>P<sub>max</sub> (W) <input id="f-pmax" value="0.300"></label>
  </div>

  <!-- SHARED BY EVERY CLASS, so outside the per-class groups.  These were
       inside the curve group until the other three classes existed, which
       would have hidden the token field - and therefore the ability to start
       a run at all - on three of the four views. -->
  <div class="grid">
    <label>Base slot <input id="f-slotb" value="1"></label>
    <label>Collector slot <input id="f-slotc" value="0"></label>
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
      </select></label>
    <label>API token
      <input id="f-token" type="password" autocomplete="off">
      <span class="tokrow">
        <label class="inline"><input id="f-token-remember" type="checkbox">
          remember on this browser</label>
        <button id="btn-token-forget" type="button" class="link">Forget</button>
        <span id="token-state" class="hint"></span>
      </span>
    </label>
  </div>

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
