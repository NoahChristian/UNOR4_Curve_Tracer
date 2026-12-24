/**************************************************************************
asset_favicon_svg.h - GENERATED, DO NOT EDIT
SPDX-License-Identifier: MIT

Source:     web/favicon.svg
Regenerate: python tools/mkhtml.py --budget 49152

Serve this with htmlTplServeAsset(server, ASSET_FAVICON_SVG_DESC) and
register the route as ASSET_FAVICON_SVG_DESC.url, so the path, the ETag
and the href the page carries all come from the one hash below. The
URL changes when the bytes change, so a browser holding an old copy
never asks about it again - it is looking at a URL nothing references.
That is what retires bumping a cache tag by hand.
 **************************************************************************/
#pragma once

#include <HtmlTplAsset.h>

#define ASSET_FAVICON_SVG_URL       "/a/favicon.f9baa5.svg"
#define ASSET_FAVICON_SVG_ETAG      "f9baa5"
#define ASSET_FAVICON_SVG_BYTES     990
#define ASSET_FAVICON_SVG_RAW_BYTES 990
#define ASSET_FAVICON_SVG_TYPE      "image/svg+xml"
#define ASSET_FAVICON_SVG_GZIP      0

static const char ASSET_FAVICON_SVG[] PROGMEM = R"HTMLTPL(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32">
  <!-- A bipolar transistor's curve family, I_C against V_CE: four base
       drives, each rising steeply through saturation and then running
       nearly flat with a slight upward slope.  Colors are the chart's
       first four trace colors in style.css, t0 to t3.  (No double hyphen
       anywhere in this comment: XML forbids one inside a comment, and the
       browser then rejects the whole file.) -->
  <rect width="32" height="32" rx="6" fill="#10151a"/>
  <path d="M5 4.5V27H28.5" fill="none" stroke="#8a9aab" stroke-width="1.6"
        stroke-linecap="round" stroke-linejoin="round"/>
  <g fill="none" stroke-width="2.3" stroke-linecap="round">
    <path d="M5 27Q7.5 21.5 11 21.5L28 20.2" stroke="#4aa8ff"/>
    <path d="M5 27Q7.5 16.5 11.5 16.5L28 14.6" stroke="#5fd38d"/>
    <path d="M5 27Q7.5 11.5 12 11.5L28 9.1" stroke="#f0b429"/>
    <path d="M5 27Q7.5 6.8 12.5 6.8L28 3.9" stroke="#ff8f5a"/>
  </g>
</svg>
)HTMLTPL";

static_assert(sizeof(ASSET_FAVICON_SVG) - 1 == ASSET_FAVICON_SVG_BYTES,
              "ASSET_FAVICON_SVG length disagrees with its generated size; regenerate");
static_assert(sizeof(ASSET_FAVICON_SVG) - 1 <= 49152,
              "ASSET_FAVICON_SVG outgrew its budget of 49152 bytes");

static const HtmlTplAsset ASSET_FAVICON_SVG_DESC = {
    ASSET_FAVICON_SVG_URL,
    (const char*)ASSET_FAVICON_SVG,
    ASSET_FAVICON_SVG_ETAG,
    ASSET_FAVICON_SVG_TYPE,
    ASSET_FAVICON_SVG_BYTES,
    ASSET_FAVICON_SVG_RAW_BYTES,
    false,
};
