/**************************************************************************
page_token.h - GENERATED, DO NOT EDIT
SPDX-License-Identifier: MIT

Source:     web/token.html
Regenerate: python tools/mkhtml.py --budget 49152

This page contains template tags, so its body differs per request
and it carries NO ETag. Serve it with Cache-Control: no-store.

Design-time preview bodies have been stripped; the .html source is the
thing to edit, and its text previews in a browser as it stands.
 **************************************************************************/
#pragma once

#include <HtmlTplPort.h>

#define PAGE_TOKEN_BUILD "b677ebb0"
#define PAGE_TOKEN_BYTES 3147
#define PAGE_TOKEN_DYNAMIC 1

static const char PAGE_TOKEN[] PROGMEM = R"HTMLTPL(<!DOCTYPE html>
<!--
  CurveTracer Token Admin page.  The header and the nav are the same block on
  every page this board serves; change them in all of them together.  The
  directive rules in the control page's header comment apply here too.
-->
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<link rel="icon" type="image/svg+xml" href="/a/favicon.f9baa5.svg">
<title>CurveTracer - Token Admin</title>
<link rel="stylesheet" href="/a/style.055dc3.css">
</head>
<body>

<header>
  <nav class="nav"><a href="/">Home</a><a href="/control">Complex Curve</a><a href="/temperature">Temperature</a><a href="/dvm">DVM</a><a href="/waveform">Waveform</a><span class="here">Token Admin</span><a href="/wifi">WiFi</a></nav>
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

<!-- ONE PLACE TO ENTER THE TOKEN, READ BY EVERY PAGE.  It is kept in a
     cookie on this browser, which every page of this origin can read, so it
     is entered once rather than once per page.  The cookie is SameSite=Strict
     so another site's page cannot make this browser send it here, and it is
     read by the page script, which puts it in each request's body as before:
     the board does not authenticate by the cookie. -->
<section class="panel">
  <div class="panelhead"><h2>API token</h2></div>

  <div class="grid">
    <label>Token
      <input id="f-token" type="password" autocomplete="off">
      <span class="hint" id="token-state">&nbsp;</span></label>
  </div>

  <p class="actions">
    <button id="btn-token-save" type="button" class="primary">Save on this
      browser</button>
    <button id="btn-token-check" type="button">Check against the board</button>
    <button id="btn-token-forget" type="button" class="link">Forget</button>
  </p>

  <p class="note" id="token-note">The token is kept in a cookie on this
    browser for a year, and every page here uses it. Forget removes it.
    Anyone with access to this browser's profile can read it, so use Forget
    on a shared workstation.</p>
</section>

</main>

<script src="/a/app.bf48a0.js"></script>
</body>
</html>
)HTMLTPL";

static_assert(sizeof(PAGE_TOKEN) - 1 == PAGE_TOKEN_BYTES,
              "PAGE_TOKEN length disagrees with its generated size; regenerate");
static_assert(sizeof(PAGE_TOKEN) - 1 <= 49152,
              "PAGE_TOKEN outgrew its budget of 49152 bytes");
