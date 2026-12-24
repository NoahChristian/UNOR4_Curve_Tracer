/**************************************************************************
page_temperature.h - GENERATED, DO NOT EDIT
SPDX-License-Identifier: MIT

Source:     web/temperature.html
Regenerate: python tools/mkhtml.py --budget 49152

This page contains template tags, so its body differs per request
and it carries NO ETag. Serve it with Cache-Control: no-store.

Design-time preview bodies have been stripped; the .html source is the
thing to edit, and its text previews in a browser as it stands.
 **************************************************************************/
#pragma once

#include <HtmlTplPort.h>

#define PAGE_TEMPERATURE_BUILD "84634f4a"
#define PAGE_TEMPERATURE_BYTES 4076
#define PAGE_TEMPERATURE_DYNAMIC 1

static const char PAGE_TEMPERATURE[] PROGMEM = R"HTMLTPL(<!DOCTYPE html>
<!--
  CurveTracer Temperature page.  The header and the nav are the same block on
  every page this board serves; change them in all of them together.  The
  directive rules in the control page's header comment apply here too.
-->
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<link rel="icon" type="image/svg+xml" href="/a/favicon.f9baa5.svg">
<title>CurveTracer - Temperature</title>
<link rel="stylesheet" href="/a/style.7e2e7e.css">
</head>
<body>

<header>
  <nav class="nav"><a href="/">Home</a><a href="/control">Complex Curve</a><span class="here">Temperature</span><a href="/dvm">DVM</a><a href="/waveform">Waveform</a><a href="/token">Token Admin</a><a href="/wifi">WiFi</a></nav>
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

<!-- THE NUMBERS AND THE SLOW RING.  The LIVE trace of temperature is a mode
     of the DVM page's trace - thermometer, beside the voltmeter and the
     ammeter - because watching a temperature move while turning a knob is
     the same act as watching a current move, on the same engine and the
     same chart.

     What is here is what that trace is not: the latest absolute numbers with
     their plausibility flags, and the slow background ring that samples about
     once a minute whenever no sweep is running. Two different records on
     purpose - the trace is what is happening now, this is the bench over
     hours.  The trend is open by default because it is what this page is
     for. -->
<section class="panel">
  <div class="panelhead"><h2>Temperature - the numbers and the slow ring</h2></div>

  <p class="hint">For a <strong>live trace</strong> of these, open the
    <a href="/dvm?mode=temp">DVM page in thermometer mode</a>. This page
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

  <details id="t-details" class="fs" open>
    <summary>Trend - absolute, the last two hours</summary>
    <p class="hint" id="t-trendnote">nothing logged yet.</p>
    <div id="t-trend"></div>
    <button type="button" id="btn-temp-refresh">Refresh trend</button>
  </details>
</section>

</main>

<script src="/a/app.77a21d.js"></script>
</body>
</html>
)HTMLTPL";

static_assert(sizeof(PAGE_TEMPERATURE) - 1 == PAGE_TEMPERATURE_BYTES,
              "PAGE_TEMPERATURE length disagrees with its generated size; regenerate");
static_assert(sizeof(PAGE_TEMPERATURE) - 1 <= 49152,
              "PAGE_TEMPERATURE outgrew its budget of 49152 bytes");
