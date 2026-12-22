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

#define PAGE_CONTROL_BUILD "8a058d2e"
#define PAGE_CONTROL_BYTES 26644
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
<link rel="stylesheet" href="/a/style.3aa8c5.css">
</head>
<body>

<header>
  <!-- /control, not /: while the board is provisioning, / serves the setup
       form, so a link to / from here would not come back to this page. -->
  <nav class="nav"><span class="here">control</span><a href="/wifi">setup</a></nav>
  <h1>CurveTracer</h1>
  <p class="sub">
    <span id="hostname"><!--#v host--></span>
    &middot; build <!--#v build-->
    &middot; up <!--#v uptime_s--> s
    &middot; <!--#if link_up--><span class="ok">SMU link up,
      <!--#v slots--> slot(s), mask
      <!--#v slot_mask--></span><!--#else--><span class="bad">SMU
      link DOWN - no measurement is possible</span><!--#/-->
    &middot; <span id="t-sub">temperature &mdash;</span>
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
    <!-- Filled by showClass() from the loaded run's own class, so it names
         that class's terminals rather than the curve family's. The markup
         value is only what shows before a run is selected. -->
    <h2 id="chart-title">I<sub>C</sub> against V<sub>CE</sub></h2>
    <div class="chartctl">
      <label><input type="checkbox" id="opt-points"> points</label>
      <label><input type="checkbox" id="opt-clamped" checked> show clamped</label>
      <label><input type="checkbox" id="opt-autoscale" checked> autoscale</label>
      <button id="btn-unzoom" type="button" class="link" disabled>Reset
        zoom</button>
      <span class="hint">drag a box to zoom, double-click to reset</span>
      <select id="sel-run"><option value="">(live)</option></select>
      <button id="btn-csv">CSV</button>
      <button id="btn-del" type="button" disabled>Delete</button>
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

  <!-- WHERE THE DATA IS, SAID ON THE PAGE RATHER THAN IN THE README.  Runs
       live in LittleFS on this board's own flash, as /runs/id/meta.json and
       /runs/id/points.csv, and rotate oldest-first once the kept count is
       reached. Somebody looking at a full board wants that here, not in a
       document they would have to know exists.

       Free alone cannot tell a nearly empty board from a nearly full one, so
       the total is shown beside it. -->
  <p class="note" id="storage">
    <span id="storage-txt">storage: &hellip;</span>
    <button id="btn-erase" type="button" class="link">Erase all runs</button>
  </p>
</section>

<!-- =========================== live trace ============================ -->
<!-- NOT A RUN, AND THE PANEL SAYS SO.  Nothing here is stored: the ring is
     in RAM and is overwritten continuously. A trace with no plan behind it
     has no gates, no declared power ceiling, no ordering policy and no
     anchors, so writing it into /runs would put a file there that looks like
     a measurement and is not. This is for looking; a result needs a plan.
     - - -
     FOUR MODES IN ONE PANEL RATHER THAN A SUPPLY PANEL AND A METER PANEL,
     because the difference between them is which cards are enabled and
     nothing else. Two panels would be two copies of the yield-to-the-sweep
     rule and the let-go-on-stop rule, and the day they disagreed the one
     that mattered would be whichever the operator had open. -->
<section class="panel" id="monpanel">
  <div class="panelhead">
    <h2>Live trace</h2>
    <div class="chartctl">
      <span class="hint" id="mon-state">off</span>
      <button id="btn-mon" type="button">Start</button>
    </div>
  </div>

  <div class="grid">
    <label>Mode
      <select id="m-mode">
        <option value="v" selected>supply, constant voltage - the voltage loop regulates</option>
        <option value="i">supply, constant current - the current loop regulates at the limit</option>
        <option value="meter_v">voltmeter - read an external source, nothing driven</option>
        <option value="meter_i">ammeter - read an external current across a 0 V burden</option>
        <option value="probe">probe - drive one card, the other only reads</option>
        <option value="temp">thermometer - trace the converters' own die temperature, nothing driven</option>
      </select></label>
    <label><span id="m-slotlabel">Drive slot</span> <input id="m-slot" value="0"></label>
    <label>Return slot <input id="m-ret" value="1">
      <span class="hint" id="m-rethint">held at 0 V, enabled</span></label>
  </div>

  <div class="grid">
    <label id="m-vrow"><span id="m-vlabel">V set (V)</span> <input id="m-v" value="1.000">
      <span class="hint" id="m-vhint">what the drive channel holds</span></label>
    <label><span id="m-ilimlabel">I limit (A)</span> <input id="m-ilim" value="0.005">
      <span class="hint" id="m-ilimhint">&nbsp;</span></label>
    <label>Buffer (s) <input id="m-win" value="60">
      <span class="hint" id="m-winhint">clamped to what the ring holds at the
        measured sample rate</span></label>
  </div>

  <div id="monchart" class="chart chart-small" role="img"
       aria-label="Voltage and current against time"></div>
  <p class="readout" id="mon-read">&nbsp;</p>
  <!-- THE TEMPERATURES BESIDE THE VOLTS AND AMPS, because driving an output
       is what warms the cards and this is the panel that drives one.  Fed by
       the background ring rather than by this trace - the link has one owner
       and the trace is using it - so it updates every 15 s while this panel
       is running, and says so rather than pretending to be live. -->
  <p class="readout" id="mon-temp">&nbsp;</p>
  <p class="note" id="mon-note">&nbsp;</p>
</section>

<!-- ============================ waveform ============================= -->
<!-- THE PICTURE IS THE REQUEST, NOT A MEASUREMENT, and the panel says so.
     The RA4M1 writes the points with no converter reads at all - a read
     holds the bus for its whole conversion and would stall the wave - so
     the only thing coming back is the generator's own count of writes.
     The preview is drawn here from the same formula the RA4M1 uses
     (ra4m1/ra4m1_io/wavegen.h), so a change to one wants the other. -->
<section class="panel" id="wavepanel">
  <div class="panelhead">
    <h2>Waveform</h2>
    <div class="chartctl">
      <span class="hint" id="w-state">off</span>
      <button id="btn-wave" type="button">Start</button>
    </div>
  </div>

  <div class="grid">
    <label>Shape
      <select id="w-shape">
        <option value="sine" selected>sine</option>
        <option value="triangle">triangle</option>
        <option value="square">square</option>
        <option value="exp">exponential - an RC node driven by a square wave</option>
        <option value="ramp">ramp - rising sawtooth</option>
      </select></label>
    <label>Frequency (Hz) <input id="w-freq" value="10">
      <span class="hint" id="w-freqhint">0.01 to 3800</span></label>
    <label>Range
      <select id="w-mode">
        <option value="uni" selected>0 to +amplitude</option>
        <option value="bi">-amplitude to +amplitude</option>
      </select></label>
  </div>

  <div class="grid">
    <label>Amplitude (V) <input id="w-amp" value="1.000">
      <span class="hint">peak, at most 12.5</span></label>
    <label>I limit (A) <input id="w-ilim" value="0.005">
      <span class="hint">both cards; still enforced, but a clipped point
        is not seen</span></label>
    <label id="w-taurow" style="display:none">Time constant <input id="w-tau" value="0.2">
      <span class="hint">in half-periods, 0.01 to 10</span></label>
  </div>

  <div class="grid">
    <label>Drive slot <input id="w-slot" value="0"></label>
    <label>Return slot <input id="w-ret" value="1">
      <span class="hint">held at 0 V, enabled</span></label>
  </div>

  <div id="w-preview" class="chart chart-small"
       role="img" aria-label="One period of the requested waveform"></div>
  <p class="readout" id="w-read">&nbsp;</p>
  <p class="note" id="w-note">Two periods of what was asked for, drawn here.
    Nothing is measured while a wave runs.</p>
</section>

<!-- THE NUMBERS AND THE SLOW RING.  The LIVE trace of temperature is a mode
     of the panel above - `temp` in its mode list, beside the voltmeter and
     the ammeter - because watching a temperature move while turning a knob
     is the same act as watching a current move, on the same engine and the
     same chart.

     What is left here is what that trace is not: the latest absolute numbers
     with their plausibility flags, and the slow background ring that samples
     about once a minute whenever no sweep is running. Two different records
     on purpose - the trace is what is happening now, this is the bench over
     hours. -->
<section class="panel">
  <div class="panelhead"><h2>Temperature - the numbers and the slow ring</h2></div>

  <p class="hint">A <strong>live trace</strong> of these is a mode of the
    panel above: choose <strong>temp</strong> in its mode list. This panel
    carries the latest readings and the background log instead.</p>

  <p class="hint">The four converter dies are what drift attribution wants:
    they sit inside the parts doing the conversion, and repeat to 5-30 mK.
    Each is in degrees from its own code at 298 K, set against a thermometer
    at a cold start and stored in its board's EEPROM. The RA4M1's die is in
    degrees from its reference, set at the same cold start. The host's own
    die is quantized at about 1 &deg;C, on a different board with a radio on
    it.</p>

  <div class="grid">
    <label>RA4M1 die <output id="t-mcu">&mdash;</output></label>
    <label>Host die <output id="t-host">&mdash;</output></label>
    <label>Log <output id="t-meta">&mdash;</output></label>
  </div>

  <table>
    <thead><tr><th>Slot</th><th>V converter</th><th>I converter</th>
      <th>Value check</th></tr></thead>
    <tbody id="t-conv"></tbody>
  </table>

  <details id="t-details" class="fs">
    <summary>Trend - absolute, the last two hours</summary>
    <p class="hint" id="t-trendnote">nothing logged yet.</p>
    <div id="t-trend"></div>
    <button type="button" id="btn-temp-refresh">Refresh trend</button>
  </details>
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
        <option value="4">diode - I against V, two terminals</option>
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

  <!-- ============================== diode ============================ -->
  <!-- Its own bias and limits fieldsets rather than the family's, because the
       family's say V_BE, I_C and I_B - terminals a two-terminal device does
       not have. It SHARES the grid-shape and thermal-rest fieldsets below,
       which are about where points go and how long to rest, and are the same
       question whatever is wired up. A label naming the wrong terminal is a
       wiring instruction, and this class is the one most likely to be run by
       somebody who has just moved the leads. -->
  <fieldset class="fs cls cls-4" hidden>
    <legend>Bias - what is applied across the device</legend>
    <div class="grid">
      <label>V forward min (V) <input id="f-d-vmin" value="0"></label>
      <label>V forward max (V) <input id="f-d-vmax" value="0.9">
        <span class="hint">a silicon junction is past its knee by about
          0.75 V; an LED wants 2-3 V, a Schottky about 0.5</span></label>
      <label>Points <input id="f-d-n" value="61"></label>
    </div>
    <p class="hint">Anode to the forward channel, cathode to the return
      channel - <strong>not</strong> to ground. The return is held at a real
      0 V, because a disabled output pulls to about 2.76 V through 50
      k&#8486;, which across a junction is a bias nobody asked for.</p>
  </fieldset>

  <fieldset class="fs cls cls-4" hidden>
    <legend>Limits - what protects the device</legend>
    <div class="grid">
      <label>Forward current limit (A) <input id="f-d-ilim" value="0.005">
        <span class="hint">past the knee this is the only thing setting the
          current: at 60 mV per decade, 120 mV too far asks for 100 times as
          much</span></label>
      <label>Return limit (A) <input id="f-d-ilimr" value="0.020">
        <span class="hint">must be at or above the forward limit, or the
          return channel limits first and the knee you measure is the
          instrument's</span></label>
      <label>P<sub>max</sub> (W) <input id="f-d-pmax" value="0.050"></label>
    </div>
  </fieldset>

  <fieldset class="fs cls cls-0 cls-4">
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

  <fieldset class="fs cls cls-0 cls-4">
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

  <!-- ONE PLAN IS SAVED, NOT ONE PER CLASS, because the firmware holds one
       CtPlan and the defaults are literally that struct. Saving while the
       diode form is up stores the diode plan; switching class and saving
       again replaces it. The alternative - five stored plans - would be a
       second model of what a plan is, kept only in the browser. -->
  <p class="actions">
    <button id="btn-savedef" type="button">Save as defaults</button>
    <button id="btn-cleardef" type="button" class="link">Restore built-in
      defaults</button>
    <span class="hint" id="defnote">&nbsp;</span>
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

<script src="/a/app.60aaf8.js"></script>
</body>
</html>
)HTMLTPL";

static_assert(sizeof(PAGE_CONTROL) - 1 == PAGE_CONTROL_BYTES,
              "PAGE_CONTROL length disagrees with its generated size; regenerate");
static_assert(sizeof(PAGE_CONTROL) - 1 <= 32768,
              "PAGE_CONTROL outgrew its budget of 32768 bytes");
