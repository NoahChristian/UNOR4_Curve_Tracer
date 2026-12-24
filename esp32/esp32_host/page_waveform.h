/**************************************************************************
page_waveform.h - GENERATED, DO NOT EDIT
SPDX-License-Identifier: MIT

Source:     web/waveform.html
Regenerate: python tools/mkhtml.py --budget 49152

This page contains template tags, so its body differs per request
and it carries NO ETag. Serve it with Cache-Control: no-store.

Design-time preview bodies have been stripped; the .html source is the
thing to edit, and its text previews in a browser as it stands.
 **************************************************************************/
#pragma once

#include <HtmlTplPort.h>

#define PAGE_WAVEFORM_BUILD "70f58085"
#define PAGE_WAVEFORM_BYTES 4348
#define PAGE_WAVEFORM_DYNAMIC 1

static const char PAGE_WAVEFORM[] PROGMEM = R"HTMLTPL(<!DOCTYPE html>
<!--
  CurveTracer Waveform page.  The header and the nav are the same block on
  every page this board serves; change them in all of them together.  The
  directive rules in the control page's header comment apply here too.
-->
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<link rel="icon" type="image/svg+xml" href="/a/favicon.f9baa5.svg">
<title>CurveTracer - Waveform</title>
<link rel="stylesheet" href="/a/style.055dc3.css">
</head>
<body>

<header>
  <nav class="nav"><a href="/">Home</a><a href="/control">Complex Curve</a><a href="/temperature">Temperature</a><a href="/dvm">DVM</a><span class="here">Waveform</span><a href="/token">Token Admin</a><a href="/wifi">WiFi</a></nav>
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
      <button id="btn-safe" type="button" class="danger">Outputs safe</button>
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

</main>

<script src="/a/app.bf48a0.js"></script>
</body>
</html>
)HTMLTPL";

static_assert(sizeof(PAGE_WAVEFORM) - 1 == PAGE_WAVEFORM_BYTES,
              "PAGE_WAVEFORM length disagrees with its generated size; regenerate");
static_assert(sizeof(PAGE_WAVEFORM) - 1 <= 49152,
              "PAGE_WAVEFORM outgrew its budget of 49152 bytes");
