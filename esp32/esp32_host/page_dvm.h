/**************************************************************************
page_dvm.h - GENERATED, DO NOT EDIT
SPDX-License-Identifier: MIT

Source:     web/dvm.html
Regenerate: python tools/mkhtml.py --budget 49152

This page contains template tags, so its body differs per request
and it carries NO ETag. Serve it with Cache-Control: no-store.

Design-time preview bodies have been stripped; the .html source is the
thing to edit, and its text previews in a browser as it stands.
 **************************************************************************/
#pragma once

#include <HtmlTplPort.h>

#define PAGE_DVM_BUILD "5cba8efb"
#define PAGE_DVM_BYTES 5476
#define PAGE_DVM_DYNAMIC 1

static const char PAGE_DVM[] PROGMEM = R"HTMLTPL(<!DOCTYPE html>
<!--
  CurveTracer DVM page: the live trace, as supply, meter, probe or
  thermometer.  The header and the nav are the same block on every page this
  board serves; change them in all of them together.  The directive rules in
  the control page's header comment apply here too.
-->
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<link rel="icon" type="image/svg+xml" href="/a/favicon.f9baa5.svg">
<title>CurveTracer - DVM</title>
<link rel="stylesheet" href="/a/style.7e2e7e.css">
</head>
<body>

<header>
  <nav class="nav"><a href="/">Home</a><a href="/control">Complex Curve</a><a href="/temperature">Temperature</a><span class="here">DVM</span><a href="/waveform">Waveform</a><a href="/token">Token Admin</a><a href="/wifi">WiFi</a></nav>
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

<!-- NOT A RUN, AND THE PANEL SAYS SO.  Nothing here is stored: the ring is
     in RAM and is overwritten continuously. A trace with no plan behind it
     has no gates, no declared power ceiling, no ordering policy and no
     anchors, so writing it into /runs would put a file there that looks like
     a measurement and is not. This is for looking; a result needs a plan.
     - - -
     ALL MODES IN ONE PANEL RATHER THAN A SUPPLY PANEL AND A METER PANEL,
     because the difference between them is which cards are enabled and
     nothing else. Two panels would be two copies of the yield-to-the-sweep
     rule and the let-go-on-stop rule, and the day they disagreed the one
     that mattered would be whichever the operator had open.  The
     Temperature page links here with ?mode=temp to open the thermometer. -->
<section class="panel" id="monpanel">
  <div class="panelhead">
    <h2>Live trace</h2>
    <div class="chartctl">
      <span class="hint" id="mon-state">off</span>
      <button id="btn-mon" type="button">Start</button>
      <button id="btn-safe" type="button" class="danger">Outputs safe</button>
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

<section class="panel">
  <div class="panelhead"><h2>Channels</h2></div>
  <table id="slots"><thead>
    <tr><th>slot</th><th>cal</th><th>V</th><th>I</th><th>V code</th>
        <th>I code</th><th>owner</th></tr>
  </thead><tbody></tbody></table>
  <p class="note" id="agenote">&nbsp;</p>
</section>

</main>

<script src="/a/app.77a21d.js"></script>
</body>
</html>
)HTMLTPL";

static_assert(sizeof(PAGE_DVM) - 1 == PAGE_DVM_BYTES,
              "PAGE_DVM length disagrees with its generated size; regenerate");
static_assert(sizeof(PAGE_DVM) - 1 <= 49152,
              "PAGE_DVM outgrew its budget of 49152 bytes");
