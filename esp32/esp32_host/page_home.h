/**************************************************************************
page_home.h - GENERATED, DO NOT EDIT
SPDX-License-Identifier: MIT

Source:     web/home.html
Regenerate: python tools/mkhtml.py --budget 49152

This page contains template tags, so its body differs per request
and it carries NO ETag. Serve it with Cache-Control: no-store.

Design-time preview bodies have been stripped; the .html source is the
thing to edit, and its text previews in a browser as it stands.
 **************************************************************************/
#pragma once

#include <HtmlTplPort.h>

#define PAGE_HOME_BUILD "3cd7fe75"
#define PAGE_HOME_BYTES 6708
#define PAGE_HOME_DYNAMIC 1

static const char PAGE_HOME[] PROGMEM = R"HTMLTPL(<!DOCTYPE html>
<!--
  CurveTracer home page: what do you want to do?

  The basic jobs, one click each: trace a diode, trace a transistor.  Each
  choice says how to wire the part and asks only for what changes from part
  to part; everything else is a fixed, conservative plan built by app.js
  (basicPlan), sent to the same /api/sweep the Complex Curve page uses, so it
  passes the same gates and is stored as the same kind of run.  Anything past
  that - other classes, grids, ordering, saved defaults - is the Complex Curve
  page, linked below.

  The header and the nav are the same block on every page this board serves;
  change them in all of them together.  The directive rules in the control
  page's header comment apply here too.
-->
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<link rel="icon" type="image/svg+xml" href="/a/favicon.f9baa5.svg">
<title>CurveTracer - Home</title>
<link rel="stylesheet" href="/a/style.055dc3.css">
</head>
<body>

<header>
  <nav class="nav"><span class="here">Home</span><a href="/control">Complex Curve</a><a href="/temperature">Temperature</a><a href="/dvm">DVM</a><a href="/waveform">Waveform</a><a href="/token">Token Admin</a><a href="/wifi">WiFi</a></nav>
  <div class="clock"><div class="clk-t" id="clk-time">&nbsp;</div><div class="clk-d" id="clk-date">&nbsp;</div></div>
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
    &middot; <span id="tok-sub">token &mdash;</span>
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

<section class="panel" id="basicpanel">
  <div class="panelhead"><h2>What do you want to do?</h2></div>

  <div class="choices">

    <!-- The diode class drives the anode from the collector slot and
         returns the cathode through the base slot held at 0 V, never to
         ground: a disabled output pulls to about 2.77 V. -->
    <fieldset class="choice">
      <legend>Trace a diode</legend>
      <p class="hint">Anode to <strong>slot 0 red</strong>, cathode to
        <strong>slot 1 red</strong>. Forward current against forward voltage.
        An LED, a junction or a varistor traces the same way.</p>
      <div class="grid">
        <label>Max forward voltage (V)
          <input id="b-d-vmax" value="0.9" inputmode="decimal">
          <span class="hint">0.9 for silicon, about 3.5 for an LED</span></label>
        <label>Current limit (mA)
          <input id="b-d-ilim" value="5" inputmode="decimal"></label>
      </div>
      <p class="hint" id="b-d-pw">&nbsp;</p>
      <p class="actions"><button id="b-d-go" class="primary">Trace the
        diode</button></p>
    </fieldset>

    <fieldset class="choice">
      <legend>Trace a transistor</legend>
      <p class="hint">Collector to <strong>slot 0 red</strong>, base to
        <strong>slot 1 red</strong>, emitter to <strong>black</strong>.
        One collector-current curve per base voltage. Check the pinout in the
        part's own datasheet: makers ship the same number in different leg
        orders.</p>
      <div class="grid">
        <label>Type
          <select id="b-t-pol">
            <option value="npn" selected>NPN</option>
            <option value="pnp">PNP</option>
          </select></label>
        <label>Max collector voltage (V)
          <input id="b-t-vmax" value="8" inputmode="decimal"></label>
        <label>Base voltages (V)
          <input id="b-t-vbe" value="0.600, 0.620, 0.640, 0.655">
          <span class="hint">one curve each; magnitudes, the sign follows
            the type</span></label>
        <label>Collector current limit (mA)
          <input id="b-t-ilim" value="20" inputmode="decimal"></label>
      </div>
      <p class="hint" id="b-t-pw">&nbsp;</p>
      <p class="actions"><button id="b-t-go" class="primary">Trace the
        transistor</button></p>
    </fieldset>

  </div>

  <p class="actions">
    <button id="btn-abort">Stop</button>
    <button id="btn-safe" class="danger">Outputs safe</button>
  </p>
  <p class="note" id="sweepnote">Wire the part, then press one of the buttons
    above. The result is stored on the board as a run, like any other.</p>
  <p class="status" id="progress">
    <!--#if sweep_running-->run <!--#v run_id-->,
      <!--#v points_done--> of
      <!--#v points_total--> points<!--#else-->idle, last verdict
      <!--#v verdict--><!--#/-->
  </p>
</section>

<section class="panel">
  <div class="panelhead">
    <h2 id="chart-title">Result</h2>
    <div class="chartctl">
      <button id="btn-unzoom" type="button" class="link" disabled>Reset
        zoom</button>
      <span class="hint">drag a box to zoom, double-click to reset</span>
      <button id="btn-csv">CSV</button>
    </div>
  </div>
  <div id="chart" class="chart" role="img"
       aria-label="Current against voltage for the latest run"></div>
  <p class="readout" id="readout">&nbsp;</p>
  <p class="note" id="chartnote">&nbsp;</p>
  <p class="note" id="class-note">no run selected</p>
</section>

<section class="panel">
  <div class="panelhead"><h2>More</h2></div>
  <ul class="more">
    <li><a href="/control">Complex Curve</a> - every measurement class
      (curve family, thermal step, noise floor, cross-channel linearity,
      diode) with the full plan: grids, ordering, cooling, power ceiling,
      saved defaults and the stored runs.</li>
    <li><a href="/dvm">DVM</a> - a live supply, meter, probe or thermometer;
      nothing is stored.</li>
    <li><a href="/waveform">Waveform</a> - a repeating sine, triangle,
      square, exponential or ramp from one output.</li>
    <li><a href="/temperature">Temperature</a> - converter and RA4M1 die
      temperatures over time.</li>
    <li><a href="/token">Token Admin</a> and <a href="/wifi">WiFi</a> - the
      API token this browser sends, and the network.</li>
  </ul>
</section>

</main>

<script src="/a/app.bf48a0.js"></script>
</body>
</html>
)HTMLTPL";

static_assert(sizeof(PAGE_HOME) - 1 == PAGE_HOME_BYTES,
              "PAGE_HOME length disagrees with its generated size; regenerate");
static_assert(sizeof(PAGE_HOME) - 1 <= 49152,
              "PAGE_HOME outgrew its budget of 49152 bytes");
