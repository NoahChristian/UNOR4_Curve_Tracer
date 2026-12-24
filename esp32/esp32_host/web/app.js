/* CurveTracer control page.
 *
 * THE SERVER OWNS THE TRACE.  This file never accumulates the authoritative
 * copy of a run: it asks for points at or after the last sequence number it
 * holds, and the file on the board is what exists.  So a reload, a sleep or a
 * closed laptop mid-run costs nothing, and - the part that matters - the chart
 * can never join two ends of a gap it did not observe, because it does not
 * hold a gap in the first place.
 *
 * NO CHARTING LIBRARY, deliberately.  Besides the size, a general chart does
 * not know that a compliance-limited point is not a measurement of the device.
 * Drawing those as an ordinary trace turns a current limiter's flat top into
 * what reads as transistor saturation, which is the single most plausible way
 * this page could lie.  Here they are drawn dashed and dimmed, and counted in
 * the note under the chart.
 */
'use strict';

const CURVE_COLORS = ['--t0', '--t1', '--t2', '--t3', '--t4', '--t5', '--t6', '--t7'];
const SVG_NS = 'http://www.w3.org/2000/svg';

const state = {
  runId: 0,          // the run being displayed

  // The plan of the run being displayed, which carries mclass - so the chart
  // knows WHICH MEASUREMENT it is rendering.  Without it every class would
  // draw as a curve family, which is the failure mode where a wrong chart
  // looks like a right one.
  plan: null,
  liveRunId: 0,      // the run the board says is current
  nextSeq: 0,        // the first sequence number we do not hold
  points: [],
  pollMs: 2000,
  timer: null,
  following: true,   // follow the live run, rather than a chosen stored one
  hover: null,

  // Zoom, as an AXIS RANGE OVERRIDE rather than an SVG transform.
  //
  // Transforming the SVG would scale its text and line widths with it, so
  // labels end up the wrong size and the graticule the wrong weight - the same
  // reason the resize handler re-lays out instead of stretching.  Overriding
  // the range instead reuses niceTicks(), so a zoomed axis gets tick values a
  // person would have chosen rather than the previous ones subdivided.
  zoom: null,        // {xlo, xhi, ylo, yhi} in display units (V and mA)
  drag: null,        // {x0, y0, x1, y1} in screen units, while dragging
};

/* ------------------------------------------------------------- plumbing --- */

const $ = (id) => document.getElementById(id);

function cssVar(name) {
  return getComputedStyle(document.documentElement).getPropertyValue(name).trim();
}

function note(el, msg, cls) {
  const n = $(el);
  if (!n) return;
  n.textContent = msg;
  n.className = 'note' + (cls ? ' ' + cls : '');
}

async function getJson(url) {
  const r = await fetch(url, { cache: 'no-store' });
  if (!r.ok) throw new Error(url + ' -> HTTP ' + r.status);
  return r.json();
}

/* A POST whose body carries the arguments, with the token among them.
 *
 * The token goes in the BODY, not the query string.  A query string lands in
 * server logs, browser history and the Referer header of anything the page
 * loads afterwards; a form body does not. */
async function post(path, params) {
  const body = new URLSearchParams(params || {}).toString();
  const r = await fetch(path, {
    method: 'POST',
    headers: { 'Content-Type': 'application/x-www-form-urlencoded' },
    body,
  });
  let data = null;
  try { data = await r.json(); } catch (_) { data = null; }
  return { ok: r.ok, status: r.status, data };
}

/* ---------------------------------------------------------------- token --- */

/* The API token, entered once on the Token Admin page and kept in a cookie.
 *
 * A COOKIE, because every page of this origin reads the same one, so the
 * token is typed once rather than on each page.  It is read here, by the
 * script, and sent in each request's body exactly as before; the board does
 * not authenticate by the cookie, so it adds no way in.  SameSite=Strict
 * keeps another site's page from making this browser send it here at all.
 * There is no Secure flag because the board serves plain HTTP, and a Secure
 * cookie would never be stored.
 *
 * Anyone with access to this browser's profile can read it, which is why the
 * Token Admin page carries Forget and says so.
 *
 * THE OLD localStorage COPY IS MOVED, NOT LEFT BEHIND.  Earlier images kept
 * an opt-in copy under ct.token; a browser that had it gets it as the cookie
 * once, and the old copy is removed so there is one place to forget. */
const TOKEN_COOKIE = 'ct_token';       // wifi.html reads the same name
const TOKEN_MAX_AGE_S = 365 * 24 * 3600;
const TOKEN_OLD_KEY = 'ct.token';

function tokenCookieGet() {
  for (const part of document.cookie.split(';')) {
    const kv = part.trim();
    if (kv.startsWith(TOKEN_COOKIE + '=')) {
      try { return decodeURIComponent(kv.slice(TOKEN_COOKIE.length + 1)); }
      catch (_) { return ''; }
    }
  }
  return '';
}

function tokenCookieSet(v) {
  document.cookie = `${TOKEN_COOKIE}=${encodeURIComponent(v)}; ` +
                    `Max-Age=${TOKEN_MAX_AGE_S}; Path=/; SameSite=Strict`;
  return tokenCookieGet() === v;       // false where cookies are blocked
}

function tokenCookieClear() {
  document.cookie = `${TOKEN_COOKIE}=; Max-Age=0; Path=/; SameSite=Strict`;
}

function tokenMigrate() {
  let old = null;
  try { old = window.localStorage.getItem(TOKEN_OLD_KEY); } catch (_) { return; }
  if (old && !tokenCookieGet()) tokenCookieSet(old);
  try { window.localStorage.removeItem(TOKEN_OLD_KEY); } catch (_) { /* gone */ }
}

// The Token Admin page's field while it holds something, so Check tests what
// was typed before it is saved; the cookie everywhere else.
function token() {
  const f = $('f-token');
  const typed = f ? f.value.trim() : '';
  return typed || tokenCookieGet();
}

// The header's token entry, on every page: whether one is saved, and where
// to set it when it is not.
function tokenSubShow() {
  const s = $('tok-sub');
  if (!s) return;
  s.textContent = '';
  if (tokenCookieGet()) {
    s.textContent = 'token saved';
    return;
  }
  const a = document.createElement('a');
  a.href = '/token';
  a.textContent = 'no token saved';
  a.className = 'bad';
  s.appendChild(a);
}

function tokenStateShow(msg, cls) {
  const el = $('token-state');
  if (!el) return;
  el.textContent = msg || '';
  el.className = 'hint' + (cls ? ' ' + cls : '');
}

function tokenInit() {
  tokenMigrate();
  tokenSubShow();
  if (!$('btn-token-save')) return;   // only the Token Admin page has these

  // The field starts EMPTY even when a token is saved, so the page never
  // puts it back on screen; the state line says whether one is saved.
  tokenStateShow(tokenCookieGet() ? 'a token is saved on this browser'
                                  : 'no token saved');

  $('btn-token-save').addEventListener('click', () => {
    const v = $('f-token').value.trim();
    if (!v) { tokenStateShow('type a token first', 'hint-bad'); return; }
    if (tokenCookieSet(v)) {
      $('f-token').value = '';
      tokenStateShow('saved on this browser');
    } else {
      tokenStateShow('this browser refused to store it', 'hint-bad');
    }
    tokenSubShow();
  });

  $('btn-token-forget').addEventListener('click', () => {
    tokenCookieClear();
    $('f-token').value = '';
    tokenStateShow('forgotten');
    tokenSubShow();
  });

  // A side-effect-free route that answers 200 for the right token and 403
  // for anything else, so a token can be tested without starting anything.
  $('btn-token-check').addEventListener('click', async () => {
    const t = token();
    if (!t) { note('token-note', 'no token typed or saved', 'bad'); return; }
    const r = await post('/api/token/check', { token: t });
    note('token-note', r.ok ? 'the board accepts this token'
         : r.status === 403 ? 'the board REFUSES this token'
         : 'check failed: HTTP ' + r.status, r.ok ? '' : 'bad');
  });
}

/* ---------------------------------------------------------------- clock --- */

// The browser's local time and date, top right of every page, as on a sibling
// project on this bench.  The board keeps no calendar time, so this is the
// viewer's clock and says nothing about when a run was taken.
function clockTick() {
  const t = $('clk-time'), d = $('clk-date');
  if (!t || !d) return;
  const now = new Date();
  t.textContent = now.toLocaleTimeString([],
    { hour: 'numeric', minute: '2-digit', second: '2-digit' });
  d.textContent = now.toLocaleDateString([],
    { weekday: 'long', month: 'long', day: 'numeric', year: 'numeric' });
}

/* --------------------------------------------------------------- scales --- */

/* Tick positions a person would have chosen: 1, 2 or 5 times a power of ten.
 * An axis labeled 0, 1.7, 3.4 is arithmetically fine and unreadable. */
function niceTicks(lo, hi, want) {
  if (!(isFinite(lo) && isFinite(hi)) || hi <= lo) return [lo];
  const raw = (hi - lo) / Math.max(1, want);
  const mag = Math.pow(10, Math.floor(Math.log10(raw)));
  const norm = raw / mag;
  const step = (norm <= 1 ? 1 : norm <= 2 ? 2 : norm <= 5 ? 5 : 10) * mag;
  const first = Math.ceil(lo / step) * step;
  const out = [];
  for (let v = first; v <= hi + step * 1e-6; v += step) {
    out.push(Math.abs(v) < step * 1e-6 ? 0 : v);
  }
  return out;
}

function fmtTick(v, step) {
  const dp = step >= 1 ? 0 : step >= 0.1 ? 1 : step >= 0.01 ? 2 : 3;
  return v.toFixed(dp);
}

/* ------------------------------------------------------------- SI scale --- */
/*
 * THE AXIS UNIT IS CHOSEN FROM THE DATA, NOT WRITTEN INTO THE CLASS.
 *
 * Each class used to carry a multiplier - `p.ic * 1e3` labeled mA - which
 * is a guess about magnitude baked in at authoring time.  It is wrong by
 * five orders of magnitude on this instrument: the same I_C axis has to show
 * 20 mA on a curve family and a 46 nA noise floor, and in milliamps the
 * second one is a column of 0.000 with the measurement invisible inside the
 * rounding.  That is not a cosmetic problem - 6.5 nA is the resolution this
 * whole instrument exists to deliver, and a display that cannot show it
 * silently denies the headline claim.
 *
 * So a class now declares WHAT a quantity is (name and SI unit) and the
 * renderer decides HOW to show it, from the range actually on screen. Same
 * split as everywhere else here: the class is data, the engine is one
 * engine.  It follows a zoom for free, because the scale is recomputed from
 * whatever range is being drawn.
 */
const SI_EXP   = [-12, -9, -6, -3, 0, 3];
const SI_NAME  = ['p', 'n', 'u', 'm', '', 'k'];

function siScale(maxAbs) {
  if (!isFinite(maxAbs) || maxAbs <= 0) return { mul: 1, prefix: '' };
  let i = 0;
  for (let k = 0; k < SI_EXP.length; k++) {
    if (maxAbs >= Math.pow(10, SI_EXP[k])) i = k;
  }
  return { mul: Math.pow(10, -SI_EXP[i]), prefix: SI_NAME[i] };
}

/* One value, scaled on its own - for the readout and the channel table,
 * where there is no axis range to share. */
function fmtSI(v, unit, dp) {
  if (v === null || v === undefined || !isFinite(v)) return '-';
  const s = siScale(Math.abs(v));
  return `${(v * s.mul).toFixed(dp === undefined ? 3 : dp)} ${s.prefix}${unit}`;
}

function axisLabel(name, unit, prefix, note) {
  return `${name}  (${prefix}${unit})${note || ''}`;
}

/* ---------------------------------------------------------------- chart --- */

function el(name, attrs, text) {
  const e = document.createElementNS(SVG_NS, name);
  for (const k in (attrs || {})) e.setAttribute(k, attrs[k]);
  if (text !== undefined) e.textContent = text;
  return e;
}

/* --------------------------------------------------------- the classes --- */
/*
 * ONE TABLE, NOT FOUR CHARTS.  Each measurement class says what its axes are,
 * how to group its rows and how to label a hovered point - and draw() reads
 * those rather than knowing anything about any of them.
 *
 * This mirrors the firmware deliberately: there the class selects the gates
 * and the reduction and NEVER the control flow, because four copies of a
 * state machine is four places for a safety property to be missing from
 * three.  The same argument applies to a renderer.  Four draw() functions
 * would be four places for the zoom, the hover, the clamp marker and the
 * tick logic to drift apart, and the drift would show up as one view being
 * subtly wrong rather than as a failure.
 *
 * X AND Y ARE FUNCTIONS OF A ROW, IN STRICT SI - volts, amps, seconds, the
 * same units the wire carries.  The display prefix is NOT chosen here: see
 * siScale() above for why a per-class multiplier was wrong.  A class says
 * `yunit: 'A'`; whether that reads mA or nA is the renderer's call, made
 * from the data on screen.
 */
/* A ROW IS NOW N CHANNELS, ADDRESSED BY ROLE.
 *
 * Rows arrive as `ch:[{card,vcmd,v,i}, ...]` in the plan's binding order, so
 * nothing here counts columns or knows how many cards a run used. A class
 * asks for "the collector" and gets whichever card was bound to it.
 *
 * THE FALLBACK IS FOR RECORDS WRITTEN BEFORE BINDINGS EXISTED and still on
 * the board. Those have no `bind` table, and in every class that ever ran,
 * channel 0 was slot_base and channel 1 was slot_coll - so the mapping is
 * not a guess, it is what the old engine did by construction.
 */
/* THE BINDING TABLE A PRE-BINDING RECORD WOULD HAVE HAD.
 *
 * Records written before record 3 have no `bind`, but they DO have
 * `slot_base`, `slot_coll` and `mclass` - which is exactly what the firmware
 * derived bindings from. So this reconstructs it rather than guessing, and
 * the readout can name a legacy run's channels by role and by the card they
 * really were.
 *
 * It said `ch0(c0)` before this, on a run whose channel 0 was card 1.
 * Plausible and wrong.
 *
 * THIS IS A MIRROR OF seqBindDerive() AS IT STOOD AT RECORD 2, AND IT MUST
 * NOT FOLLOW FUTURE CHANGES TO IT. It describes files already written, which
 * cannot change; tracking the firmware would make it describe them wrongly.
 */
const LEGACY_ROLES = {
  0: ['base', 'collector'],   // curve family
  1: ['base', 'collector'],   // thermal
  2: ['return', 'drive'],     // noise floor
  3: ['peer', 'peer'],        // cross-channel linearity
  4: ['return', 'drive'],     // diode
};

function effBind() {
  const pl = state.plan;
  if (!pl) return [];
  if (Array.isArray(pl.bind) && pl.bind.length) return pl.bind;
  const roles = LEGACY_ROLES[pl.mclass | 0] || ['base', 'collector'];
  return [
    { card: pl.slot_base, role: roles[0] },
    { card: pl.slot_coll, role: roles[1] },
  ];
}

function roleIx(role) {
  const b = effBind();
  for (let k = 0; k < b.length; k++) if (b[k].role === role) return k;
  return 0;
}

function chOf(p, role) {
  return (p && Array.isArray(p.ch)) ? p.ch[roleIx(role)] : null;
}
function chV(p, role) { const c = chOf(p, role); return c ? c.v : NaN; }
function chI(p, role) { const c = chOf(p, role); return c ? c.i : NaN; }

const CLASSES = {
  0: {
    key: 'curve', name: 'Curve family',
    x: (p) => chV(p, 'collector'),  xname: 'V_CE', xunit: 'V',
    // What the plan ASKED the x axis to span, so the note can say when the
    // device did not allow it. Omitted by the classes whose axis is time,
    // where there is nothing to fall short of.
    xcmd: (pl) => [pl.vce_min, pl.vce_max],
    y: (p) => chI(p, 'collector'),  yname: 'I_C',  yunit: 'A',
    group: (p) => p.c,
    glabel: (c, plan) => (plan && plan.vbe && plan.vbe[c] != null)
      ? `V_BE ${plan.vbe[c].toFixed(3)} V` : `curve ${c}`,
    blurb: 'I_C against V_CE, one curve per base voltage. Every point is DC '
         + 'and thermally soaked - there is no pulsed mode, so a family is '
         + 'the device as it actually sits, self-heating included.',
  },

  1: {
    key: 'thermal', name: 'Thermal step and relaxation',
    x: (p) => p.t / 1e3,  xname: 'time', xunit: 's',
    y: (p) => chI(p, 'collector'),  yname: 'I_C',  yunit: 'A',
    ynote: '   - the thermometer',
    group: (p) => p.c,
    glabel: (c) => ['baseline', 'stimulus on', 'relaxation'][c] || `phase ${c}`,
    blurb: 'The device is its own thermometer: at fixed V_BE the collector '
         + 'current rises about 7.7%/degC. A power step goes in, the current '
         + 'reports the junction, and the relaxation afterwards carries the '
         + 'same time constants as the response - one system, two drive '
         + 'conditions. The baseline phase exists because a step response '
         + 'measured from a reference taken AFTER the step reads low.',
  },

  2: {
    key: 'noise', name: 'Instrument noise floor',
    x: (p) => p.t / 1e3,  xname: 'time', xunit: 's',
    y: (p) => chV(p, 'drive'),  yname: 'V',    yunit: 'V',
    group: () => 0,
    glabel: () => 'time record',
    blurb: 'Zero axes: one setpoint, N samples. This measures the '
         + 'INSTRUMENT, not a device - and four other results divide by it, '
         + 'so until it exists each of those is pending rather than wrong. '
         + 'The band is set by the record, not chosen: the low end is '
         + '1/record_length and the high end is about 3 Hz, the conversion '
         + 'filter. The conventional 0.1-10 Hz figure is NOT reachable.',
  },

  3: {
    key: 'selflin', name: 'Cross-channel linearity',
    // Both cards are PEERs, so neither can be addressed by role - the
    // difference IS the measurement and it needs both channels by position.
    x: (p) => (p.ch && p.ch[1] ? p.ch[1].v : NaN),
    xname: 'commanded', xunit: 'V',
    xcmd: (pl) => [pl.vce_min, pl.vce_max],
    y: (p) => (p.ch && p.ch[0] && p.ch[1] ? p.ch[0].v - p.ch[1].v : NaN),
    yname: 'channel A - channel B', yunit: 'V',
    group: () => 0,
    glabel: () => 'disagreement',
    blurb: 'Both channels are driven to the same voltage and both measure the '
         + 'node, so this is the SUM of two nonlinearities and never either '
         + 'one. A third channel does not separate them - the three pairwise '
         + 'differences are linearly dependent - so this is reported as '
         + 'consistency and an absolute INL needs a reference the instrument '
         + 'does not have.',
  },

  4: {
    key: 'diode', name: 'Diode characteristic',
    // The MEASURED voltage, not the commanded one. Past the knee the
    // compliance limit takes over and the output sits wherever the device
    // puts it, so plotting what was asked for would draw a vertical wall at
    // the commanded volts and hide the limiting entirely.
    x: (p) => chV(p, 'drive'),  xname: 'V_F',  xunit: 'V',
    y: (p) => chI(p, 'drive'),  yname: 'I_F',  yunit: 'A',
    xcmd: (pl) => [pl.vce_min, pl.vce_max],
    group: () => 0,
    glabel: () => 'forward',
    blurb: 'Current against voltage for a two-terminal device. The cathode '
         + 'returns through the second channel held at 0 V rather than to '
         + 'ground, because a disabled output here is not open - it pulls to '
         + 'about 2.76 V through 50 kOhm. Both channels measure their own '
         + 'current, so the two should be equal and opposite; any difference '
         + 'is current going somewhere neither one accounts for. Past the '
         + 'knee the compliance limit is the only thing setting the current.',
  },
};

/* ---------------------------------------------------------- live trace --- */
/*
 * A SECOND, SMALLER CHART RATHER THAN A FIFTH CLASS IN THE TABLE ABOVE.
 * Everything there is a function of a stored run's rows, fetched from
 * /api/run and keyed by mclass. This is neither: the samples come from a RAM
 * ring over /api/monitor/data, there is no run id, and it has two Y axes
 * where every class has one. Forcing it into CLASSES would have meant giving
 * every entry a second axis that only this one uses.
 *
 * TWO AXES, BECAUSE V AND I SHARE NO SCALE. A volt and a milliamp drawn
 * against one axis means one of them is a flat line at zero.
 */
const monState = {
  seq: 0, pts: [], on: false, period: 0, blocked: false,
  mode: 'force_v', slot: 0, ret: 1,
};

function monDraw() {
  const host = $('monchart');
  host.textContent = '';

  const W = host.clientWidth || 800;
  const H = host.clientHeight || 220;
  const m = { l: 60, r: 60, t: 10, b: 28 };
  const pw = Math.max(10, W - m.l - m.r);
  const ph = Math.max(10, H - m.t - m.b);
  const svg = el('svg', { viewBox: `0 0 ${W} ${H}`, preserveAspectRatio: 'none' });

  const pts = monState.pts;
  if (pts.length < 2) {
    svg.appendChild(el('text', {
      x: W / 2, y: H / 2, fill: cssVar('--ink-dim'),
      'text-anchor': 'middle', 'font-size': 13,
    }, monState.on ? 'waiting for samples' : 'not running'));
    host.appendChild(svg);
    return;
  }

  // Time runs backwards from now, so the newest sample sits at the right edge
  // and the trace scrolls rather than rescaling under the eye on every poll.
  const tNow = pts[pts.length - 1].t;
  const xs = pts.map((p) => (p.t - tNow) / 1000);
  const xlo = Math.min(...xs), xhi = 0;

  // THE THERMOMETER DRAWS ITS OWN CHART AND RETURNS.
  //
  // Four traces sharing ONE axis in millikelvin, where every other mode is
  // two traces on two axes in volts and amps. Branching here rather than
  // threading conditionals through the dual-axis code below keeps the four
  // working modes untouched - the chart that draws a curve family is not the
  // place to discover a mistake about temperature.
  if (monState.mode === 'temp') {
    const SER = [
      { key: 'v',  label: `slot ${monState.slot} V conv` },
      { key: 'i',  label: `slot ${monState.slot} I conv` },
      { key: 'v2', label: `slot ${monState.ret} V conv` },
      { key: 'i2', label: `slot ${monState.ret} I conv` },
    ];
    const all = [];
    for (const s of SER) {
      for (const p of pts) if (Number.isFinite(p[s.key])) all.push(p[s.key]);
    }
    if (!all.length) {
      svg.appendChild(el('text', {
        x: W / 2, y: H / 2, fill: cssVar('--ink-dim'),
        'text-anchor': 'middle', 'font-size': 13,
      }, 'no converter reported a temperature'));
      host.appendChild(svg);
      return;
    }
    let lo = Math.min(...all), hi = Math.max(...all);
    if (!(hi > lo)) { lo -= 1; hi += 1; }
    const pad = (hi - lo) * 0.08;
    lo -= pad; hi += pad;

    const X = (t) => m.l + (xlo === xhi ? pw : (t - xlo) / (xhi - xlo) * pw);
    const Y = (q) => m.t + (hi - q) / (hi - lo) * ph;
    const dim = cssVar('--ink-dim') || '#999';
    const grid = cssVar('--grid') || '#888';

    svg.appendChild(el('rect', { x: m.l, y: m.t, width: pw, height: ph,
                                fill: 'none', stroke: grid }));
    for (const q of niceTicks(lo, hi, 4)) {
      const yy = Y(q);
      if (yy < m.t || yy > m.t + ph) continue;
      svg.appendChild(el('line', { x1: m.l, x2: m.l + pw, y1: yy, y2: yy,
                                   stroke: grid, 'stroke-dasharray': '2 3' }));
      svg.appendChild(el('text', { x: m.l - 6, y: yy + 4, fill: dim,
                                   'text-anchor': 'end', 'font-size': 11 },
                         String(q)));
    }
    svg.appendChild(el('text', { x: m.l - 6, y: m.t - 1, fill: dim,
                                 'text-anchor': 'end', 'font-size': 11 }, 'mK'));
    svg.appendChild(el('text', { x: m.l + pw, y: m.t + ph + 18, fill: dim,
                                 'text-anchor': 'end', 'font-size': 11 },
                       `${(-xlo).toFixed(0)} s ago → now`));

    SER.forEach((s, k) => {
      const col = cssVar(CURVE_COLORS[k % CURVE_COLORS.length]) || '#4aa8ff';
      // Broken into runs at every gap, so a converter whose plausibility
      // check failed leaves a hole rather than a line through zero.
      let run = [];
      const flush = () => {
        if (run.length > 1) {
          svg.appendChild(el('polyline', { points: run.join(' '), fill: 'none',
                                           stroke: col, 'stroke-width': 1.5 }));
        }
        run = [];
      };
      pts.forEach((p, ix) => {
        if (!Number.isFinite(p[s.key])) { flush(); return; }
        run.push(`${X(xs[ix]).toFixed(1)},${Y(p[s.key]).toFixed(1)}`);
      });
      flush();
      const lastFin = [...pts].reverse().find((p) => Number.isFinite(p[s.key]));
      svg.appendChild(el('text', {
        x: m.l + pw - 4, y: m.t + 12 + k * 12, 'text-anchor': 'end',
        fill: col, 'font-size': 11,
      }, `${s.label}  ${lastFin ? lastFin[s.key].toFixed(0) : '—'}`));
    });

    host.appendChild(svg);
    monReadoutShow(pts, xlo);
    return;
  }

  const vs = pts.map((p) => p.v);
  const is = pts.map((p) => p.i);

  // Padded so a dead-flat trace is a line across the middle rather than one
  // sitting exactly on an axis, where it reads as missing.
  const span = (a) => {
    let lo = Math.min(...a), hi = Math.max(...a);
    if (!(hi > lo)) { const d = Math.abs(hi) * 0.05 || 1e-9; lo -= d; hi += d; }
    const pad = (hi - lo) * 0.08;
    return [lo - pad, hi + pad];
  };
  const [vlo, vhi] = span(vs);
  const [ilo, ihi] = span(is);

  const vS = siScale(Math.max(Math.abs(vlo), Math.abs(vhi)));
  const iS = siScale(Math.max(Math.abs(ilo), Math.abs(ihi)));

  const X = (t) => m.l + ((t - xlo) / (xhi - xlo || 1)) * pw;
  const YV = (v) => m.t + ph - ((v - vlo) / (vhi - vlo || 1)) * ph;
  const YI = (i) => m.t + ph - ((i - ilo) / (ihi - ilo || 1)) * ph;

  const rule = cssVar('--rule'), dim = cssVar('--ink-dim');

  niceTicks(xlo, xhi, 6).forEach((t) => {
    svg.appendChild(el('line', {
      x1: X(t), y1: m.t, x2: X(t), y2: m.t + ph, stroke: rule,
    }));
    svg.appendChild(el('text', {
      x: X(t), y: m.t + ph + 16, fill: dim, 'text-anchor': 'middle',
      'font-size': 11,
    }, t.toFixed(0) + 's'));
  });

  const VCOL = cssVar('--accent') || '#6cf';
  const ICOL = cssVar('--warn') || '#f0b429';

  niceTicks(vlo * vS.mul, vhi * vS.mul, 4).forEach((v) => {
    svg.appendChild(el('text', {
      x: m.l - 6, y: YV(v / vS.mul) + 4, fill: VCOL, 'text-anchor': 'end',
      'font-size': 11,
    }, String(v)));
  });
  niceTicks(ilo * iS.mul, ihi * iS.mul, 4).forEach((i) => {
    svg.appendChild(el('text', {
      x: m.l + pw + 6, y: YI(i / iS.mul) + 4, fill: ICOL, 'font-size': 11,
    }, String(i)));
  });

  svg.appendChild(el('text', {
    x: m.l - 6, y: m.t - 1, fill: VCOL, 'text-anchor': 'end', 'font-size': 11,
  }, `V (${vS.prefix}V)`));
  svg.appendChild(el('text', {
    x: m.l + pw + 6, y: m.t - 1, fill: ICOL, 'font-size': 11,
  }, `I (${iS.prefix}A)`));

  const path = (vals, Y, col) => {
    let d = '';
    for (let k = 0; k < pts.length; k++) {
      d += (k ? 'L' : 'M') + X(xs[k]).toFixed(1) + ' ' + Y(vals[k]).toFixed(1);
    }
    svg.appendChild(el('path', {
      d, fill: 'none', stroke: col, 'stroke-width': 1.5,
    }));
  };
  path(vs, YV, VCOL);
  path(is, YI, ICOL);

  host.appendChild(svg);
  monReadoutShow(pts, xlo);
}

// THE READOUT IS ITS OWN FUNCTION so that every chart path reaches it.
//
// It used to be the tail of monDraw(), which worked while there was exactly
// one way out. The thermometer draws a different chart and returns early, so
// it silently skipped the line that names its numbers - the chart was right
// and the text under it was blank. A second exit from a function with work
// after it is the bug; making that work a call is the fix.
function monReadoutShow(pts, xlo) {
  const last = pts[pts.length - 1];
  const tail = `   ${pts.length} samples over ${Math.abs(xlo).toFixed(0)} s`;

  // `null` FROM THE BOARD MEANS THAT CHANNEL WAS NOT READ, and it has to
  // read as that rather than as a measured zero - which is the whole reason
  // the board stopped sending zeros for it.
  const n2 = (x) => x !== null && x !== undefined;
  const f2 = (x, u, d) => (n2(x) ? fmtSI(x, u, d) : 'not read');

  // THE SAME FOUR NUMBERS MEAN FOUR DIFFERENT THINGS, so the readout names
  // them per mode rather than printing V and I and leaving the reader to
  // work out which card was driving. The pair that is a CHECK rather than a
  // result - the two currents of an ammeter, which must be equal and
  // opposite - is shown as the residual, because nobody subtracts two
  // nine-digit numbers by eye.
  if (monState.mode === 'temp') {
    // mK, NOT VOLTS AND AMPS, and said in the text rather than left to the
    // unit suffix - these are the same four fields carrying a different
    // quantity, and "+412" with no unit beside a voltmeter's "412 mV" is
    // exactly the confusion to avoid.
    const mk = (x) => (Number.isFinite(x) ? `${x >= 0 ? '+' : ''}${x.toFixed(0)} mK`
                                          : 'not a temperature');
    $('mon-read').textContent =
      `since the trace started — ` +
      `slot ${monState.slot} V ${mk(last.v)}, I ${mk(last.i)}   ` +
      `slot ${monState.ret} V ${mk(last.v2)}, I ${mk(last.i2)}` + tail;
  } else if (monState.mode === 'meter_v') {
    $('mon-read').textContent =
      `slot ${monState.slot} ${fmtSI(last.v, 'V', 6)}` +
      `   slot ${monState.ret} ${f2(last.v2, 'V', 6)}` +
      (n2(last.v2) ? `   difference ${fmtSI(last.v - last.v2, 'V', 6)}` : '') +
      `   loading ${fmtSI(last.i, 'A', 3)} / ${f2(last.i2, 'A', 3)}` +
      tail;
  } else if (monState.mode === 'probe') {
    $('mon-read').textContent =
      `drive ${fmtSI(last.v, 'V', 4)} at ${fmtSI(last.i, 'A', 4)}` +
      `   watch slot ${monState.ret} ${f2(last.v2, 'V', 6)}` +
      `, its own pull ${f2(last.i2, 'A', 3)}` + tail;
  } else if (monState.mode === 'meter_i') {
    $('mon-read').textContent =
      `I ${fmtSI(last.i, 'A', 6)}   other end ${f2(last.i2, 'A', 6)}` +
      (n2(last.i2) ? `   residual ${fmtSI(last.i + last.i2, 'A', 3)}` : '') +
      `   burden ${fmtSI(last.v, 'V', 4)} / ${f2(last.v2, 'V', 4)}` +
      tail;
  } else {
    $('mon-read').textContent =
      `V ${fmtSI(last.v, 'V', 4)}   I ${fmtSI(last.i, 'A', 4)}` +
      `   return ${f2(last.i2, 'A', 4)}` + tail;
  }
}

async function monPoll() {
  try {
    const st = await getJson('/api/monitor');
    monState.on = !!st.on;
    monState.period = st.period_ms || 0;
    monState.blocked = !!st.blocked;
    monState.mode = st.mode || 'force_v';
    monState.slot = st.slot | 0;
    monState.ret = st.ret | 0;

    $('btn-mon').textContent = st.on ? 'Stop' : 'Start';

    // WHICH LOOP IS IN CONTROL, which is the whole statement for both modes.
    // Force V and force I are the same circuit with the roles swapped: one
    // loop regulates, the other sits at its limit. The same reading is the
    // good case in one mode and the failure in the other, so the judgment is
    // made here rather than baked into the field name.
    let s = st.on ? `${st.mode} on slot ${st.slot}, return ${st.ret}` : 'off';
    if (st.on) {
      const iReg = st.limited_by === 'current';
      if (st.arming) {
        s += ' - reading the open terminals before closing the burden';
      } else if (st.mode === 'meter_v') {
        // NOT "idle" AND NOT "regulating". A voltmeter is working hard and
        // driving nothing, and there is no third word for that, so the line
        // says what is true of the hardware instead of naming a loop.
        s += ' - nothing driven, reading what is there';
      } else if (st.mode === 'meter_i') {
        s += iReg
          ? ' - AT THE LIMIT, so this is the limit and not the source'
          : ', burden closed at 0 V';
      } else if (st.mode === 'probe') {
        s += iReg
          ? ' - drive AT THE CURRENT LIMIT, so V is NOT what was asked for'
          : ', driving; the watch card only reads';
      } else if (st.mode === 'force_i') {
        s += iReg
          ? ', regulating current'
          : ' - sitting at the rail, the set current was never reached';
      } else {
        s += iReg
          ? ' - at the current limit, so V is NOT what was asked for'
          : ', regulating voltage';
      }
    } else if (st.why) {
      // A REFUSAL OUTLIVES THE REQUEST THAT CAUSED IT. The ammeter's
      // admission test runs a sample after the button was pressed, so by the
      // time it refuses, the response that said "accepted" is long gone.
      s = 'refused';
    }
    if (st.why) note('mon-note', st.why, st.on ? '' : 'bad');
    if (st.period_ms) {
      s += `, ${(st.period_ms / 1000).toFixed(2)} s/sample`;
      $('m-winhint').textContent =
        `the ring holds ${st.held_s.toFixed(0)} s at this rate` +
        (st.window_n < st.cap ? `; showing ${st.window_n} samples` : '');
    }
    if (st.blocked) s = `held off - run ${state.liveRunId || ''} owns the outputs`;
    $('mon-state').textContent = s;

    if (!st.on) {
      // A REFUSED ARM LEAVES ITS EVIDENCE ON SCREEN. The open-terminal sample
      // that caused the refusal is the one worth looking at, and it is still
      // in the board's ring - clearing the chart here would throw away the
      // only picture of why the mode would not start.
      if (!st.why) { monState.pts = []; monState.seq = 0; }
      monDraw();
      return;
    }

    const d = await getJson(`/api/monitor/data?from=${monState.seq}`);
    const rows = d.s || [];

    // THE RING RESTARTED UNDER US, which the board says by reporting a
    // sequence number lower than one we have already seen. It happens on a
    // slot change and on a mode change, and both mean the samples in hand
    // are of a different circuit than the ones arriving. Detected from the
    // sequence rather than from whichever edit we think caused it, so a new
    // reason to reset the ring needs no matching change here.
    if (d.seq < monState.seq) {
      monState.pts = [];
      monState.seq = 0;
      monDraw();
      return;
    }
    if (d.from > monState.seq && monState.pts.length) {
      // We fell behind past a wrap; what is in hand no longer joins what is
      // arriving. Drop it rather than draw a line across the gap.
      monState.pts = [];
    }
    for (const r of rows) {
      monState.pts.push({ t: r[0], v: r[1], i: r[2], v2: r[3], i2: r[4] });
    }
    monState.seq = d.seq;

    const keep = Math.max(2, (st.window_n | 0) || 2);
    if (monState.pts.length > keep) monState.pts.splice(0, monState.pts.length - keep);
    monDraw();
  } catch (_) {
    // A failed poll is not worth a banner; the next one either works or the
    // state line stops updating, which is visible on its own.
  }
}

/* ------------------------------------------------------------- waveform --- */

/* The waveform panel.  See wave.h on the host and wavegen.h on the RA4M1.
 *
 * NOTHING HERE IS MEASURED.  The RA4M1 makes no converter reads while a wave
 * runs, so the panel shows two things and labels both: the shape that was
 * asked for, drawn from the same formula the RA4M1 tabulates, and the
 * generator's own count of writes. */
const waveState = { on: false, dirty: false };

// The RA4M1 writes one point per timer tick of at least WAVE_TICK_US
// (WAVE_TICK_MIN_US in ra4m1/ra4m1_io/wavegen.h), and from WAVE_LOCK_HZ up
// stretches the tick so a cycle holds a whole number of points.  It
// computes every point, so there is no table; WAVE_N is only how finely the
// preview is drawn.
const WAVE_TICK_US = 130;
const WAVE_LOCK_HZ = 9;
const WAVE_RATE = 1e6 / WAVE_TICK_US;
const WAVE_N = 256;
// One DAC step at the output, nominal (Details.md, the calibration record).
const WAVE_LSB_V = 0.000686;

// One period, 0..1, starting at its low point.  THE SAME FORMULA AS
// waveShape() in ra4m1/ra4m1_io/wavegen.h; change both or neither.
function waveShapeAt(shape, x, tau) {
  switch (shape) {
    case 'sine':     return 0.5 - 0.5 * Math.cos(2 * Math.PI * x);
    case 'triangle': return x < 0.5 ? 2 * x : 2 - 2 * x;
    case 'square':   return x < 0.5 ? 0 : 1;
    case 'ramp':     return x;
    case 'exp': {
      const k = Math.exp(-1 / tau);
      const b = 1 / (1 + k), a = 1 - b;
      const y = x < 0.5 ? 1 - (1 - a) * Math.exp(-(x * 2) / tau)
                        : b * Math.exp(-((x - 0.5) * 2) / tau);
      return (y - a) / (b - a);
    }
  }
  return 0;
}

function waveParams() {
  const amp = parseFloat($('w-amp').value);
  const bi = $('w-mode').value === 'bi';
  return {
    shape: $('w-shape').value,
    freq: parseFloat($('w-freq').value),
    amp,
    bi,
    lo: bi ? -amp : 0,
    hi: amp,
    tau: parseFloat($('w-tau').value),
  };
}

// Two periods of the requested wave, with the 0 V line and the two limits
// labeled.  Drawn as 2 x 256 points.
function waveDraw() {
  const p = waveParams();
  const W = 600, H = 220, L = 56, R = 12, T = 14, B = 22;
  const ok = isFinite(p.amp) && p.amp > 0;
  const lo = ok ? p.lo : -1, hi = ok ? p.hi : 1;
  const span = hi - lo || 1;
  const vmin = Math.min(lo, 0), vmax = Math.max(hi, 0);
  const y = (v) => T + (H - T - B) * (1 - (v - vmin) / ((vmax - vmin) || 1));
  const x = (t) => L + (W - L - R) * t;
  const tau = isFinite(p.tau) && p.tau > 0 ? p.tau : 0.2;
  let pts = '';
  for (let k = 0; k <= 2 * WAVE_N; k++) {
    const t = k / (2 * WAVE_N);
    const v = lo + span * waveShapeAt(p.shape, (k % WAVE_N) / WAVE_N, tau);
    pts += `${x(t).toFixed(1)},${y(v).toFixed(1)} `;
  }
  const lab = (v) => `<text x="${L - 6}" y="${y(v) + 4}" text-anchor="end"` +
    ` style="fill:var(--ink-dim);font-size:11px">${v.toFixed(2)} V</text>`;
  const per = isFinite(p.freq) && p.freq > 0
    ? `two periods, ${fmtPeriod(2 / p.freq)}` : 'two periods';
  $('w-preview').innerHTML =
    `<svg viewBox="0 0 ${W} ${H}" preserveAspectRatio="none">` +
    `<line x1="${L}" x2="${W - R}" y1="${y(0)}" y2="${y(0)}"` +
    ` style="stroke:var(--grid-axis);stroke-width:1"/>` +
    `<line x1="${L}" x2="${W - R}" y1="${y(hi)}" y2="${y(hi)}"` +
    ` style="stroke:var(--grid);stroke-dasharray:3 3"/>` +
    `<line x1="${L}" x2="${W - R}" y1="${y(lo)}" y2="${y(lo)}"` +
    ` style="stroke:var(--grid);stroke-dasharray:3 3"/>` +
    `<polyline points="${pts}" style="fill:none;stroke:var(--accent);` +
    `stroke-width:1.6"/>` + lab(hi) + (lo !== 0 ? lab(lo) : '') + lab(0) +
    `<text x="${W - R}" y="${H - 6}" text-anchor="end"` +
    ` style="fill:var(--ink-dim);font-size:11px">${per}, requested,` +
    ` not measured</text></svg>`;
}

function fmtPeriod(s) {
  if (s >= 1) return `${s.toPrecision(3)} s`;
  if (s >= 1e-3) return `${(s * 1e3).toPrecision(3)} ms`;
  return `${(s * 1e6).toPrecision(3)} us`;
}

// What a frequency costs in resolution.  The largest step between two
// writes is the shape's steepest slope times the time between them.  At one
// DAC code or less the output walks through every code and keeps the
// converter's resolution.  A held level costs no bus time, so a square wave
// needs only its edges.
function waveHint() {
  const p = waveParams();
  // style.display, not .hidden: the grid's label rule overrides [hidden].
  $('w-taurow').style.display = p.shape === 'exp' ? '' : 'none';
  let h = '0.01 to 3800';
  if (isFinite(p.freq) && p.freq > 0 && isFinite(p.amp) && p.amp > 0) {
    if (p.shape === 'square') {
      h = 2 * p.freq <= WAVE_RATE ? 'both edges every period'
                                  : 'faster than the bus can switch';
    } else {
      // Steepest slope, in spans per period, found by sampling the formula
      // the preview draws (the jump at the end of a ramp excluded).
      const tau = isFinite(p.tau) && p.tau > 0 ? p.tau : 0.2;
      let slope = 0;
      for (let k = 0; k < 4096; k++) {
        const x0 = k / 4096, x1 = (k + 1) / 4096;
        const d = Math.abs(waveShapeAt(p.shape, x1 % 1, tau) -
                           waveShapeAt(p.shape, x0, tau)) * 4096;
        if (k < 4095 || p.shape !== 'ramp') slope = Math.max(slope, d);
      }
      // Points per cycle as the RA4M1 plans them: whole from WAVE_LOCK_HZ up.
      const ppp = WAVE_RATE / p.freq;
      const n = p.freq >= WAVE_LOCK_HZ ? Math.floor(ppp) : ppp;
      const codes = (p.hi - p.lo) / WAVE_LSB_V;
      const step = codes * slope / n;
      h = step <= 1
        ? 'every DAC code: full resolution'
        : `${p.freq >= WAVE_LOCK_HZ ? '' : 'about '}${Math.floor(n)} points ` +
          `a cycle, steps of up to ${Math.ceil(step)} codes; at most ` +
          `${Math.round(WAVE_RATE)} writes/s`;
    }
  }
  $('w-freqhint').textContent = h;
}

function waveShow() {
  waveHint();
  waveDraw();
  if (waveState.on) {
    waveState.dirty = true;
    note('w-note', 'changes apply at the next Start; the running wave is unchanged', '');
  }
}

async function wavePoll() {
  try {
    const st = await getJson('/api/wave');
    waveState.on = !!st.on;
    $('btn-wave').textContent = st.on ? 'Stop' : 'Start';
    const g = st.gen || {};
    if (st.on) {
      $('w-state').textContent =
        `${st.shape} ${st.freq} Hz, ${st.v_lo} to ${st.v_hi} V on slot ` +
        `${st.slot}, return ${st.ret}`;
      $('w-read').textContent =
        `generator: ${g.rate} writes/s, ${g.writes} written, ` +
        `${g.errs} failed` +
        // The tick interval is the hardware timer's jitter, since the
        // RA4M1's last report, about a second.  A skipped tick found the
        // previous write still running, so its point was dropped; counted
        // since Start.
        (g.gaps !== undefined
          ? `; longest tick ${g.gap_max_us} us, ${g.gaps} skipped`
          : '');
    } else {
      $('w-state').textContent = 'off';
      $('w-read').textContent = st.why ? `last: ${st.why}` : '\u00a0';
    }
  } catch (_) {
    // As monPoll(): a failed poll shows as a state line that stops moving.
  }
}

async function waveApply(on) {
  const p = waveParams();
  const r = await post('/api/wave', {
    token: token(),
    on: on ? '1' : '0',
    slot: $('w-slot').value.trim(),
    ret: $('w-ret').value.trim(),
    shape: p.shape,
    freq: $('w-freq').value.trim(),
    amp: $('w-amp').value.trim(),
    mode: $('w-mode').value,
    ilim: $('w-ilim').value.trim(),
    tau: $('w-tau').value.trim(),
  });
  if (!r.ok) {
    note('w-note', `waveform refused: HTTP ${r.status}` +
         (r.data && r.data.err ? ' - ' + r.data.err : ''), 'bad');
  } else {
    waveState.dirty = false;
    note('w-note', on
      ? 'running; nothing is measured while a wave runs'
      : 'stopped; outputs released', '');
  }
  wavePoll();
}

async function monApply(on) {
  const r = await post('/api/monitor', {
    token: token(),
    on: on ? '1' : '0',
    slot: $('m-slot').value.trim(),
    ret: $('m-ret').value.trim(),
    mode: $('m-mode').value,
    v: $('m-v').value.trim(),
    ilim: $('m-ilim').value.trim(),
    window_s: $('m-win').value.trim(),
  });
  if (!r.ok) {
    note('mon-note',
         `monitor refused: HTTP ${r.status}` +
         (r.data && r.data.err ? ' - ' + r.data.err : ''), 'bad');
  } else {
    // "DRIVING" IS THE WRONG WORD FOR HALF OF THESE MODES and the panel has
    // to be the one place that never gets it wrong: the whole claim a meter
    // makes is that this instrument is not the thing moving the node.
    const m = $('m-mode').value;
    note('mon-note',
         !on ? 'outputs released'
         : m === 'meter_v' ? 'reading; nothing is driven'
         : m === 'meter_i' ? 'reading the open terminals before closing'
         : 'driving', '');
  }
  monPoll();
}

// WHAT EACH FIELD MEANS IN THIS MODE, AND WHICH FIELDS THIS MODE DOES NOT
// HAVE. A form that offers a setpoint to a meter invites a number the
// instrument never reads, which is the shape of a wrong result nobody can
// trace - the same reason the measurement form hides the fields a class does
// not use.
const MON_MODES = {
  v: {
    vshow: true,
    vlabel: 'V set (V)',
    vhint: 'what the drive channel holds',
    slot: 'Drive slot',
    ret: 'held at 0 V, enabled',
    ilim: 'I limit (A)',
    ilimhint: 'reaching this means the voltage is no longer what you asked',
  },
  i: {
    vshow: true,
    vlabel: 'V rail (V)',
    vhint: 'parked here so the current loop takes control and regulates at '
         + 'the limit below. Set it past where the DUT will sit; if the '
         + 'output stays here, the limit was never reached',
    slot: 'Drive slot',
    ret: 'held at 0 V, enabled',
    ilim: 'I set (A)',
    ilimhint: 'the current the limit loop regulates at, set to about '
            + '0.6 uA per code and measured to about 6.5 nA - believe the '
            + 'reading, not this',
  },
  meter_v: {
    vshow: false,
    slot: 'Probe slot',
    ret: 'second probe; both only listen, neither is enabled',
    ilim: 'I limit (A)',
    ilimhint: 'unused while nothing is driven; it is what the cards would '
            + 'come up on',
  },
  probe: {
    vshow: true,
    vlabel: 'V set (V)',
    vhint: 'what the drive channel holds; nothing returns through the other '
         + 'card',
    slot: 'Drive slot',
    ret: 'watch slot: disabled, only reads. It is not high impedance: it '
       + 'pulls toward 2.77 V through about 48 kohm, about 58 uA at 0 V',
    ilim: 'I limit (A)',
    ilimhint: 'the drive card only; the watching card passes no current of '
            + 'its own beyond its pull',
  },
  meter_i: {
    vshow: false,
    slot: 'Burden slot',
    ret: 'the other end of the burden; both close at 0 V',
    ilim: 'I limit (A)',
    ilimhint: 'set it above the current you expect: a card at its limit is '
            + 'reporting the limit, not the source',
  },
  temp: {
    vshow: false,
    slot: 'Slot to watch',
    ret: 'the second slot; both converters of each are traced, neither is '
       + 'enabled',
    ilim: 'I limit (A)',
    ilimhint: 'unused in this mode - nothing is enabled, so there is no '
            + 'current to limit',
    // The axis changes with the mode, so the chart is told rather than
    // guessing: four traces in millikelvin, zeroed at the start of the trace.
    unit: 'mK',
    tempTrace: true,
  },
};

function monModeShow() {
  const M = MON_MODES[$('m-mode').value] || MON_MODES.v;
  $('m-vrow').style.display = M.vshow ? '' : 'none';
  if (M.vshow) {
    $('m-vlabel').textContent = M.vlabel;
    $('m-vhint').textContent = M.vhint;
  }
  $('m-slotlabel').textContent = M.slot;
  $('m-rethint').textContent = M.ret;
  $('m-ilimlabel').textContent = M.ilim;
  $('m-ilimhint').textContent = M.ilimhint;
}

function classOf() {
  const mc = (state.plan && state.plan.mclass) | 0;
  return CLASSES[mc] || CLASSES[0];
}

function curveGroups(points) {
  const by = new Map();
  for (const p of points) {
    if (!by.has(p.c)) by.set(p.c, []);
    by.get(p.c).push(p);
  }
  // Sort each curve along the X axis before drawing.  THE VISIT ORDER IS NOT
  // THE AXIS ORDER: the default sweep policy is bit-reversal, so points
  // arrive scattered across Vce on purpose, and drawing them in arrival order
  // would produce a zigzag that is an artifact of the ordering policy and
  // nothing else.
  // Sorted along THE CLASS'S OWN X AXIS, not along V_CE.  A thermal or noise
  // record's axis is time, and sorting those by voltage would scramble a
  // record whose whole content is its order.
  const CL = classOf();
  for (const [, arr] of by) arr.sort((a, b) => CL.x(a) - CL.x(b));
  return [...by.entries()].sort((a, b) => a[0] - b[0]);
}

// What a 409 from /api/sweep means.  Two things answer it: a run in progress,
// which names its run_id, and a waveform holding the outputs, which names no
// run and says so in err.  Reading run_id alone printed "run undefined" for
// the second (outside review, 2026-12-23).
function busyWhy(d, runMsg) {
  if (d && d.run_id) return `${runMsg} (run ${d.run_id})`;
  return 'refused: ' + ((d && d.err) || 'the outputs are busy');
}

// A chart option's state, or the given default on a page that has no such
// checkbox.  The home page draws with this same function and carries none of
// them: there the chart shows every point, clamped included, autoscaled.
function optOn(id, dflt) {
  const e = $(id);
  return e ? e.checked : dflt;
}

function draw() {
  const CL = classOf();
  const host = $('chart');
  host.textContent = '';

  const W = host.clientWidth || 800;
  const H = host.clientHeight || 420;
  const m = { l: 62, r: 14, t: 12, b: 38 };
  const pw = Math.max(10, W - m.l - m.r);
  const ph = Math.max(10, H - m.t - m.b);

  const svg = el('svg', { viewBox: `0 0 ${W} ${H}`, preserveAspectRatio: 'none' });

  const pts = state.points;
  const showClamped = optOn('opt-clamped', true);
  const shown = showClamped ? pts : pts.filter((p) => !p.clamp);

  if (!shown.length) {
    svg.appendChild(el('text', {
      x: W / 2, y: H / 2, fill: cssVar('--ink-dim'),
      'text-anchor': 'middle', 'font-size': 13,
    }, pts.length ? 'every point is compliance-limited' : 'no points yet'));
    host.appendChild(svg);
    return;
  }

  // Axis ranges.  Y is in mA for display; the data is amps throughout.
  let xlo = 0, xhi = 1, ylo = 0, yhi = 1;
  const zoomed = !!state.zoom;
  if (zoomed) {
    ({ xlo, xhi, ylo, yhi } = state.zoom);
  } else if (optOn('opt-autoscale', true)) {
    xlo = Math.min(...shown.map((p) => CL.x(p)));
    xhi = Math.max(...shown.map((p) => CL.x(p)));
    ylo = Math.min(...shown.map((p) => CL.y(p)));
    yhi = Math.max(...shown.map((p) => CL.y(p)));
  } else {
    xlo = parseFloat($('f-vcemin').value) || 0;
    xhi = parseFloat($('f-vcemax').value) || 8;
    ylo = 0;
    yhi = (parseFloat($('f-ilimc').value) || 0.02);   // SI: amps, not mA
  }
  // Include zero on both axes when the data straddles it or comes near it.
  // A current axis that does not show zero hides the sign of a small current,
  // and the sign is the whole content of an off-state measurement.
  //
  // SKIPPED WHEN ZOOMED, along with the padding: both rules exist to keep an
  // automatically chosen axis honest, and someone who has just drawn a box
  // around a region has chosen the axis themselves.  Snapping back to include
  // zero would undo the zoom they asked for.
  if (!zoomed) {
    if (ylo > 0 && ylo < yhi * 0.35) ylo = 0;
    if (yhi < 0) yhi = 0;
    if (xlo > 0 && xlo < xhi * 0.35) xlo = 0;
  }
  if (yhi - ylo < 1e-9) { yhi = ylo + 1e-9; }
  if (xhi - xlo < 1e-9) { xhi = xlo + 1e-9; }
  if (!zoomed) {
    const padY = (yhi - ylo) * 0.06;
    ylo -= padY; yhi += padY;
  }

  const X = (v) => m.l + ((v - xlo) / (xhi - xlo)) * pw;
  const Y = (v) => m.t + ph - ((v - ylo) / (yhi - ylo)) * ph;

  const gridCol = cssVar('--grid');
  const axisCol = cssVar('--grid-axis');
  const dimCol  = cssVar('--ink-dim');

  // THE DISPLAY PREFIX COMES FROM THE RANGE BEING DRAWN, so a zoom into a
  // nanoamp corner relabels the axis instead of showing eight rows of 0.000.
  // Ticks are computed in DISPLAY units so niceTicks() lands on round
  // numbers a reader recognizes, then mapped back through X()/Y(), which
  // stay in SI along with the zoom state and every accessor.
  const xs = siScale(Math.max(Math.abs(xlo), Math.abs(xhi)));
  const ys = siScale(Math.max(Math.abs(ylo), Math.abs(yhi)));

  // Graticule.
  const xt = niceTicks(xlo * xs.mul, xhi * xs.mul, 8);
  const yt = niceTicks(ylo * ys.mul, yhi * ys.mul, 6);
  const xstep = xt.length > 1 ? xt[1] - xt[0] : 1;
  const ystep = yt.length > 1 ? yt[1] - yt[0] : 1;

  for (const v of xt) {
    svg.appendChild(el('line', {
      x1: X(v / xs.mul), y1: m.t, x2: X(v / xs.mul), y2: m.t + ph,
      stroke: gridCol, 'stroke-width': 1,
    }));
    svg.appendChild(el('text', {
      x: X(v / xs.mul), y: m.t + ph + 16, fill: dimCol,
      'text-anchor': 'middle', 'font-size': 11,
    }, fmtTick(v, xstep)));
  }
  for (const v of yt) {
    svg.appendChild(el('line', {
      x1: m.l, y1: Y(v / ys.mul), x2: m.l + pw, y2: Y(v / ys.mul),
      stroke: gridCol, 'stroke-width': 1,
    }));
    svg.appendChild(el('text', {
      x: m.l - 8, y: Y(v / ys.mul) + 4, fill: dimCol,
      'text-anchor': 'end', 'font-size': 11,
    }, fmtTick(v, ystep)));
  }

  // The zero lines, drawn brighter than the graticule, because on this
  // instrument a sign change is a physical statement.
  if (ylo < 0 && yhi > 0) {
    svg.appendChild(el('line', {
      x1: m.l, y1: Y(0), x2: m.l + pw, y2: Y(0),
      stroke: axisCol, 'stroke-width': 1.5,
    }));
  }
  if (xlo < 0 && xhi > 0) {
    svg.appendChild(el('line', {
      x1: X(0), y1: m.t, x2: X(0), y2: m.t + ph,
      stroke: axisCol, 'stroke-width': 1.5,
    }));
  }

  // Frame.
  svg.appendChild(el('rect', {
    x: m.l, y: m.t, width: pw, height: ph,
    fill: 'none', stroke: axisCol, 'stroke-width': 1,
  }));

  // Axis titles.
  svg.appendChild(el('text', {
    x: m.l + pw / 2, y: H - 6, fill: dimCol,
    'text-anchor': 'middle', 'font-size': 11,
  }, axisLabel(CL.xname, CL.xunit, xs.prefix, CL.xnote)));
  svg.appendChild(el('text', {
    x: 14, y: m.t + ph / 2, fill: dimCol,
    'text-anchor': 'middle', 'font-size': 11,
    transform: `rotate(-90 14 ${m.t + ph / 2})`,
  }, axisLabel(CL.yname, CL.yunit, ys.prefix, CL.ynote)));

  // Traces.  A curve is split into runs of same-clamp points so a clamped
  // stretch can be drawn differently from a clean one WITHOUT breaking the
  // line: the points are still consecutive measurements and a gap would imply
  // missing data rather than a different kind of data.
  const groups = curveGroups(shown);
  const showPoints = optOn('opt-points', false);
  let clampedCount = 0;

  groups.forEach(([cidx, arr], i) => {
    const col = cssVar(CURVE_COLORS[i % CURVE_COLORS.length]) || '#4aa8ff';

    let seg = [];
    let segClamp = arr.length ? arr[0].clamp : 0;
    const flush = () => {
      if (seg.length < 2) { seg = []; return; }
      svg.appendChild(el('polyline', {
        points: seg.map((p) => `${X(CL.x(p))},${Y(CL.y(p))}`).join(' '),
        fill: 'none',
        stroke: col,
        'stroke-width': segClamp ? 1.2 : 1.8,
        'stroke-dasharray': segClamp ? '4 3' : '',
        opacity: segClamp ? 0.45 : 1,
        'stroke-linejoin': 'round',
      }));
      seg = [];
    };

    for (const p of arr) {
      if (p.clamp) clampedCount++;
      if (p.clamp !== segClamp) {
        // Carry the boundary point into both segments so the line stays
        // continuous across the change.
        seg.push(p);
        flush();
        segClamp = p.clamp;
        seg.push(p);
      } else {
        seg.push(p);
      }
    }
    flush();

    if (showPoints) {
      for (const p of arr) {
        svg.appendChild(el('circle', {
          cx: X(CL.x(p)), cy: Y(CL.y(p)), r: p.clamp ? 1.6 : 2.2,
          fill: p.clamp ? 'none' : col,
          stroke: col,
          'stroke-width': 1,
          opacity: p.clamp ? 0.5 : 1,
        }));
      }
    }

    // Curve label at its right-hand end, which is where a curve tracer puts
    // it: the family fans out there, so labels do not collide.
    const last = arr[arr.length - 1];
    if (last) {
      svg.appendChild(el('text', {
        x: Math.min(X(CL.x(last)) + 5, m.l + pw - 2),
        y: Y(CL.y(last)) - 4,
        fill: col, 'font-size': 10, 'text-anchor': 'end',
      // THE CLASS NAMES ITS OWN TRACE.  This said "Vbe <n>" for every class,
      // which is the family's label worn by three measurements that do not
      // have a per-curve base voltage - and on a noise run it asserted a bias
      // the firmware had never applied.
      }, CL.glabel(cidx, state.plan)));
    }
  });

  // Crosshair at the hovered point.
  if (state.hover) {
    const p = state.hover;
    svg.appendChild(el('line', {
      x1: X(CL.x(p)), y1: m.t, x2: X(CL.x(p)), y2: m.t + ph,
      stroke: axisCol, 'stroke-width': 1, 'stroke-dasharray': '2 3',
    }));
    svg.appendChild(el('line', {
      x1: m.l, y1: Y(CL.y(p)), x2: m.l + pw, y2: Y(CL.y(p)),
      stroke: axisCol, 'stroke-width': 1, 'stroke-dasharray': '2 3',
    }));
    svg.appendChild(el('circle', {
      cx: X(CL.x(p)), cy: Y(CL.y(p)), r: 3.5,
      fill: 'none', stroke: cssVar('--ink'), 'stroke-width': 1.5,
    }));
  }

  // Hit area for the readout, last so it is on top of everything.
  const hit = el('rect', {
    x: m.l, y: m.t, width: pw, height: ph, fill: 'transparent',
    // Says the plot is draggable without a label having to.
    style: 'cursor: crosshair',
  });
  // Screen to data, the inverse of X() and Y().  Needed because a zoom is
  // specified by two corners the person picked on screen.
  const invX = (sx) => xlo + ((sx - m.l) / pw) * (xhi - xlo);
  const invY = (sy) => ylo + ((m.t + ph - sy) / ph) * (yhi - ylo);
  const toSvg = (ev) => {
    const r = svg.getBoundingClientRect();
    return [((ev.clientX - r.left) / r.width) * W,
            ((ev.clientY - r.top) / r.height) * H];
  };

  // The selection rectangle lives in the SVG from the start, hidden, and is
  // moved by setting its attributes.
  //
  // IT IS NOT REDRAWN THROUGH draw(), and that is a fix rather than an
  // optimization.  Calling draw() on every mousemove REPLACES the whole SVG,
  // so the next mousemove arrives at a DETACHED element whose
  // getBoundingClientRect() is 0x0 - and the conversion divides by r.width,
  // turning both drag corners into Infinity.  The zoom then computed an
  // infinite range and the chart came back blank with a -Infinity tick label.
  // Touching only this one rect keeps the SVG, and the geometry, alive for
  // the whole gesture.
  const sel = el('rect', {
    x: 0, y: 0, width: 0, height: 0, visibility: 'hidden',
    fill: cssVar('--accent'), 'fill-opacity': 0.12,
    stroke: cssVar('--accent'), 'stroke-width': 1, 'stroke-dasharray': '3 2',
    'pointer-events': 'none',
  });

  const showSel = () => {
    const d = state.drag;
    if (!d) { sel.setAttribute('visibility', 'hidden'); return; }
    sel.setAttribute('x', Math.min(d.x0, d.x1));
    sel.setAttribute('y', Math.min(d.y0, d.y1));
    sel.setAttribute('width', Math.abs(d.x1 - d.x0));
    sel.setAttribute('height', Math.abs(d.y1 - d.y0));
    sel.setAttribute('visibility', 'visible');
  };

  hit.addEventListener('mousedown', (ev) => {
    const [sx, sy] = toSvg(ev);
    if (!isFinite(sx) || !isFinite(sy)) return;
    state.drag = { x0: sx, y0: sy, x1: sx, y1: sy };
    showSel();
    ev.preventDefault();          // or the browser starts a text selection
  });

  // mouseup on the WINDOW, not on the hit rect: a drag that ends outside the
  // plot area would otherwise never finish, leaving the selection rectangle
  // stuck on screen and the next click interpreted as the end of the old drag.
  hit.addEventListener('mousemove', (ev) => {
    const r = svg.getBoundingClientRect();
    if (!r.width || !r.height) return;    // detached; nothing meaningful to do
    const sx = ((ev.clientX - r.left) / r.width) * W;
    const sy = ((ev.clientY - r.top) / r.height) * H;
    if (state.drag) {
      state.drag.x1 = sx;
      state.drag.y1 = sy;
      showSel();                  // move the box; do NOT rebuild the SVG
      return;                     // no crosshair while framing a zoom
    }
    let best = null, bestD = Infinity;
    for (const p of shown) {
      const dx = X(CL.x(p)) - sx, dy = Y(CL.y(p)) - sy;
      const d = dx * dx + dy * dy;
      if (d < bestD) { bestD = d; best = p; }
    }
    state.hover = best;
    showReadout(best);
    draw();
  });
  hit.addEventListener('mouseleave', () => {
    if (state.drag) return;       // keep framing; the window handler finishes it
    state.hover = null;
    showReadout(null);
    draw();
  });

  // Double-click anywhere on the plot resets, so there is always a way out
  // that needs no aiming.
  hit.addEventListener('dblclick', () => {
    state.zoom = null;
    state.drag = null;
    $('btn-unzoom').disabled = true;
    draw();
  });
  svg.appendChild(hit);
  svg.appendChild(sel);           // over the traces and the hit area

  // Remember the inverses for the window-level mouseup, which cannot close
  // over the SVG that was current when the drag began.
  state.invX = invX;
  state.invY = invY;

  host.appendChild(svg);

  const total = pts.length;
  let msg = `${groups.length} curve(s), ${total} point(s)`;
  if (clampedCount) {
    msg += ` - ${clampedCount} compliance-limited, drawn dashed and dimmed;` +
           ' those are the current limiter holding, not the device';
  }

  // COMMANDED AGAINST REACHED, WHENEVER THEY DIFFER.
  //
  // X is the MEASURED voltage for every class that has one, which is right -
  // plotting the commanded value would draw a vertical wall at the setpoint
  // and hide the limiting completely. But it has a failure of its own: when
  // the limiter holds, the clamped points all stack at one x and the axis
  // simply stops there, which reads as "the sweep started at -0.6 V" rather
  // than "you asked for -2 V and the device would not go".
  //
  // Both framings are honest about the points and silent about the gap. Only
  // naming both ranges says what actually happened. Found from a diode scan
  // commanded -2..2 V whose axis ran -0.65..2 and looked like a drawing bug.
  const cmd = (CL.xcmd && state.plan) ? CL.xcmd(state.plan) : null;
  if (cmd && shown.length && isFinite(cmd[0]) && isFinite(cmd[1])) {
    const lo = Math.min(...shown.map((p) => CL.x(p)));
    const hi = Math.max(...shown.map((p) => CL.x(p)));

    // Generous enough that converter noise and the 0.685 mV source step never
    // trip it; small enough that a real clamp always does.
    const slack = Math.max(0.02, 0.01 * Math.abs(cmd[1] - cmd[0]));
    if (lo - cmd[0] > slack || cmd[1] - hi > slack) {
      msg += ` - commanded ${cmd[0].toFixed(3)} to ${cmd[1].toFixed(3)} ` +
             `${CL.xunit}, reached ${lo.toFixed(3)} to ${hi.toFixed(3)}` +
             `; the axis is what the device allowed, not what was asked`;
    }
  }
  if (!showClamped && pts.length !== shown.length) {
    msg += ` - ${pts.length - shown.length} clamped point(s) hidden`;
  }
  note('chartnote', msg);
}

function showReadout(p) {
  const r = $('readout');
  if (!p) { r.innerHTML = '&nbsp;'; return; }
  // EVERY MEASURED FIELD, WHATEVER THE CLASS, plus the class's own two axes
  // named.  The readout is where a number gets checked against what the
  // instrument actually recorded, so it does not hide the columns this view
  // happens not to plot - the row is the record, the chart is one reading of
  // it.
  const CL = classOf();

  // EVERY CHANNEL THE ROW HAS, NAMED BY ITS ROLE AND ITS CARD. It used to
  // print four fixed quantities called Vbe/Ib/Vce/Ic whatever the run was,
  // so a diode's return channel appeared as "Vbe" and an eight-card run
  // could not have been shown at all.
  const bind = effBind();
  const chans = (p.ch || []).map((c, k) => {
    const role = bind[k] ? bind[k].role : `ch${k}`;
    const card = (c.card >= 0) ? c.card : (bind[k] ? bind[k].card : k);
    return `${role}(c${card}) ${fmtSI(c.v, 'V', 4)} ${fmtSI(c.i, 'A', 3)}`;
  }).join('   ');

  // beta only where there IS a base and a collector; on anything else the
  // ratio of two channels is a number with no name.
  const bI = chI(p, 'base');
  const cI = chI(p, 'collector');
  const hasPair = bind.some((x) => x.role === 'base') &&
                  bind.some((x) => x.role === 'collector');
  const beta = (hasPair && bI) ? (cI / bI) : NaN;

  const pw = chV(p, 'collector') * cI;

  r.textContent =
    `seq ${p.seq}  ${CL.glabel(p.c, state.plan)}` +
    `   ${CL.xname} ${fmtSI(CL.x(p), CL.xunit, 4)}` +
    `   ${CL.yname} ${fmtSI(CL.y(p), CL.yunit, 4)}` +
    `  |  ${chans}` +
    (isFinite(pw) ? `   P ${fmtSI(pw, 'W', 3)}` : '') +
    (isFinite(beta) ? `   Ic/Ib ${beta.toFixed(1)}` : '') +
    `   skew ${p.skew} ms   t ${(p.t / 1000).toFixed(1)} s` +
    (p.clamp ? '   CLAMPED' : '');
}

/* ----------------------------------------------------------------- data --- */

async function extendPoints() {
  if (!state.runId) return;
  try {
    const d = await getJson(`/api/run?id=${state.runId}&fmt=json&from=${state.nextSeq}`);
    if (!d.points || !d.points.length) return;
    // Append, then advance the watermark past the highest sequence number we
    // actually received, rather than by the count received.  A gap in the
    // file - a row skipped because it was still being written - would
    // otherwise shift the watermark past rows we never saw.
    let maxSeq = state.nextSeq - 1;
    for (const p of d.points) {
      state.points.push(p);
      if (p.seq > maxSeq) maxSeq = p.seq;
    }
    state.nextSeq = maxSeq + 1;
    draw();
  } catch (e) {
    note('chartnote', 'could not fetch points: ' + e.message, 'bad');
  }
}

function selectRun(id) {
  state.runId = id;
  state.nextSeq = 0;
  state.points = [];
  state.hover = null;
  state.plan = null;
  state.zoom = null;     // a zoom from another class's axes means nothing here
  draw();
  loadPlan(id);
  extendPoints();
}

// FETCH THE PLAN BEFORE TRUSTING THE CHART.  meta.json carries mclass, and
// without it every run would render as a curve family - a wrong chart that
// looks like a right one, which is worse than a blank one.  So the class
// legend says "unknown" until this lands rather than defaulting silently.
async function loadPlan(id) {
  if (!id) { state.plan = null; showClass(); draw(); return; }
  try {
    const d = await getJson(`/api/run/meta?id=${id}`);
    state.plan = (d && d.plan) || null;
  } catch (e) {
    state.plan = null;
  }
  showClass();
  draw();
}

// The class banner: what this view IS, and the honest limits that come with
// it.  Carried in the page rather than only in docs/ because the person
// reading a number is the person who needs to know what it cannot mean.
function showClass() {
  const el = $('class-note');
  if (!el) return;
  if (!state.plan) {
    el.textContent = state.runId
      ? 'measurement class unknown - plan not loaded'
      : 'no run selected';
    el.className = 'note';
    return;
  }
  const CL = classOf();
  el.textContent = CL.name + ' - ' + CL.blurb;
  el.className = 'note ok';

  // THE HEADING NAMES THE AXES TOO, OR IT NAMES THE WRONG TERMINALS.  It was
  // static markup reading "I_C against V_CE", which is right for one of five
  // classes: a diode chart was titled with a transistor's terminals while its
  // own axis labels said V_F and I_F. Caught by looking at the rendered page
  // rather than at the API, which had been serving the correct axis names all
  // along - the heading is the one piece of this view no response carries.
  const h = $('chart-title');
  if (h) h.textContent = `${CL.yname} against ${CL.xname}`;
}

/* Bytes as something a person reads at a glance.  kB and MB as powers of two,
 * because the thing being described is a flash partition. */
function fmtBytes(n) {
  if (!isFinite(n) || n < 0) return '?';
  if (n >= 1048576) return (n / 1048576).toFixed(2) + ' MB';
  if (n >= 1024) return Math.round(n / 1024) + ' kB';
  return n + ' B';
}

/* A TWO-STEP CONFIRM RATHER THAN window.confirm().
 *
 * Two reasons, and the second is the one that decided it. A native dialog is
 * modal to the whole browser, so it blocks every timer on the page including
 * the poll that keeps the chart live - and anything driving this page for a
 * test stops dead at it with no way through. The second: an in-page confirm
 * can say WHAT is about to go, and "Erase 13 runs?" is a different question
 * from "Are you sure?".
 *
 * It disarms on a timeout so a half-pressed destructive button does not sit
 * armed indefinitely, waiting for an unrelated click to land on it. */
function armConfirm(btn, label, onYes) {
  if (btn._armed) {
    clearTimeout(btn._armed);
    btn._armed = 0;
    btn.textContent = btn._idle;
    btn.classList.remove('danger');
    onYes();
    return;
  }
  btn._idle = btn._idle || btn.textContent;
  btn.textContent = label;
  btn.classList.add('danger');
  btn._armed = setTimeout(() => {
    btn._armed = 0;
    btn.textContent = btn._idle;
    btn.classList.remove('danger');
  }, 4000);
}

async function refreshRunList() {
  try {
    const d = await getJson('/api/runs');
    if (typeof d.free === 'number') {
      const t = d.total || 0;
      const used = t ? t - d.free : 0;
      $('storage-txt').textContent =
        `storage: ${(d.runs || []).length} run(s) in LittleFS on this board` +
        `, keeping the newest ${d.keep}` +
        (t ? `, ${fmtBytes(used)} of ${fmtBytes(t)} used` : '') +
        ` (${fmtBytes(d.free)} free)`;
    }
    const sel = $('sel-run');
    const want = sel.value;
    sel.textContent = '';
    const live = document.createElement('option');
    live.value = '';
    live.textContent = '(live)';
    sel.appendChild(live);
    (d.runs || []).sort((a, b) => b - a).forEach((id) => {
      const o = document.createElement('option');
      o.value = String(id);
      o.textContent = 'run ' + id;
      sel.appendChild(o);
    });
    sel.value = want;
  } catch (_) { /* the list is cosmetic; a failure here is not worth a banner */ }
}

/* ----------------------------------------------------- temperature ------- */
/*
 * SIX SENSORS IN TWO UNITS, AND THEY DO NOT SHARE AN AXIS.
 *
 * The four converter dies report CODES - proportional to absolute temperature,
 * repeatable to 5-30 mK, and with no absolute calibration because that needs
 * one code per converter at a known temperature and both EEPROMs are blank.
 * The host's own die reports DEGREES, quantized at about 1 degC, from a
 * different board with a radio on it.
 *
 * Plotting those on one axis would imply they are the same measurement at the
 * same resolution. They are not, so there are two charts.
 *
 * The converter chart plots ABSOLUTE degC. The sensor is proportional to
 * absolute temperature, so T = 298 K x code / R0, where R0 is that
 * converter's own code at 298.000 K from its board's record; /api/temp sends
 * each slot's pair as `r0`. A converter still on the typical R0 reads 14 to
 * 17 degC low and is labeled so.
 */
const TEMP_R0_TYPICAL = 2272596;
const tempC = (code, r0) => code * 298 / r0 - 273.15;

const tempState = { rows: [], slots: [], n: 0, lost: 0, periodMs: 0,
                    open: false, base: {}, r0: {} };

function tempShow(t) {
  // THE HEADER LINE, so the number is readable without scrolling and without
  // opening anything: the hottest converter die, absolute, and how far the
  // hottest has moved since this page was opened, because "has anything
  // warmed while I have been watching" is the question a glance is asking.
  // The change is taken from the degC values, so each converter is on its
  // own scale.
  const sub = $('t-sub');
  if (sub && t && t.conv && t.conv.length) {
    let worst = 0, hot = null, typ = false;
    for (const c of t.conv) {
      for (const [key, ok, own] of [['vc', c.vok, c.vown], ['ic', c.iok, c.iown]]) {
        if (!ok || typeof c[key] !== 'number') continue;
        const id = c.slot + key;
        if (tempState.base[id] === undefined) tempState.base[id] = c[key];
        const d = (c[key] - tempState.base[id]) * 1000;
        if (Math.abs(d) > Math.abs(worst)) worst = d;
        if (hot === null || c[key] > hot) hot = c[key];
        if (own === false) typ = true;
      }
    }
    const hc = (typeof t.host_die_c === 'number')
      ? t.host_die_c.toFixed(1) + ' °C' : '—';
    const hs = (hot === null) ? '—'
      : hot.toFixed(1) + ' °C' + (typ ? ' (typical R0)' : '');
    sub.textContent = (Math.abs(worst) < 50)
      ? `dies to ${hs}, steady, host ${hc}`
      : `dies to ${hs}, ${worst > 0 ? '+' : ''}${worst.toFixed(0)} mK, host ${hc}`;
  }

  // THE SAME NUMBERS ON THE TRACE PANEL, for the mode that causes the
  // warming.  Hidden in the thermometer mode, where the chart already IS
  // this and a duplicate line would be noise; hidden when the trace is not
  // running, because then there is nothing to attribute the warming to.
  const mt = $('mon-temp');
  if (mt) {
    if (!monState.on || monState.mode === 'temp' || !t || !t.conv ||
        !t.conv.length) {
      mt.textContent = ' ';
    } else {
      const parts = [];
      for (const c of t.conv) {
        for (const [key, ok, lbl] of [['vc', c.vok, 'V'], ['ic', c.iok, 'I']]) {
          if (!ok || typeof c[key] !== 'number') { parts.push(`s${c.slot} ${lbl} —`); continue; }
          const id = c.slot + key;
          if (tempState.base[id] === undefined) tempState.base[id] = c[key];
          const d = (c[key] - tempState.base[id]) * 1000;
          parts.push(`s${c.slot} ${lbl} ${d >= 0 ? '+' : ''}${d.toFixed(0)}`);
        }
      }
      const hc = (typeof t.host_die_c === 'number')
        ? t.host_die_c.toFixed(1) + ' °C' : '—';
      const age = (typeof t.age_ms === 'number')
        ? `${(t.age_ms / 1000).toFixed(0)} s ago` : '';
      mt.textContent = `die temp, mK since this page opened: ${parts.join('  ')}` +
                       `   host ${hc}   (sampled ${age}, every 15 s)`;
    }
  }

  const host = $('t-host');
  if (host) {
    host.textContent = (t && typeof t.host_die_c === 'number')
      ? t.host_die_c.toFixed(2) + ' °C' : '—';
  }
  const mcu = $('t-mcu');
  if (mcu) {
    mcu.textContent = (t && typeof t.mcu_c === 'number')
      ? t.mcu_c.toFixed(1) + ' °C' : '—';
  }
  const meta = $('t-meta');
  if (meta && t) {
    const age = (typeof t.age_ms === 'number')
      ? (t.age_ms / 1000).toFixed(0) + ' s ago' : 'no sample yet';
    meta.textContent = `${t.n || 0} logged, ${t.samples || 0} taken, ` +
                       `${t.lost || 0} lost, newest ${age}`;
  }
  const tb = $('t-conv');
  if (!tb) return;
  tb.textContent = '';
  const conv = (t && t.conv) || [];
  if (!conv.length) {
    tb.appendChild(document.createElement('tr'))
      .appendChild(document.createElement('td')).textContent =
      'no converter sample yet';
    return;
  }
  for (const c of conv) {
    const tr = document.createElement('tr');
    const add = (txt, bad) => {
      const td = document.createElement('td');
      td.textContent = txt;
      if (bad) td.className = 'bad';
      return tr.appendChild(td);
    };
    add('slot ' + c.slot);
    // A code whose value check failed is shown WITH the code and marked, not
    // hidden - "the mode did not engage and this came back instead" is
    // evidence. What it must never do is look like a temperature, so it gets
    // no degC.
    const cell = (code, ok, deg, own) => {
      if (code === null) return '—';
      if (!ok || typeof deg !== 'number') return String(code);
      return `${deg.toFixed(2)} °C${own === false ? ' (typical R0)' : ''} · ${code}`;
    };
    add(cell(c.v, c.vok, c.vc, c.vown), !c.vok);
    add(cell(c.i, c.iok, c.ic, c.iown), !c.iok);
    add((c.vok ? '' : 'V not a temperature ') + (c.iok ? '' : 'I not a temperature'));
    tb.appendChild(tr);
  }
}

async function tempFetch() {
  try {
    const d = await getJson('/api/temp');
    tempState.rows = d.rows || [];
    tempState.n = d.n || 0;
    tempState.lost = d.lost || 0;
    tempState.periodMs = d.period_ms || 0;
    tempState.slots = [];
    for (let k = 0; k < 8; k++) if (d.slotmask & (1 << k)) tempState.slots.push(k);
    // [slot, R0 voltage, R0 current, own voltage, own current]. An older
    // host image sends none, and the typical stands, labeled.
    tempState.r0 = {};
    for (const e of (d.r0 || [])) {
      tempState.r0[e[0]] = { V: e[1], I: e[2], ownV: e[3], ownI: e[4] };
    }
    // What turns each row's last two columns, the RA4M1's die and reference
    // codes, into degC. Absent from an older host image, and then no trace.
    tempState.mcu = (d.mcu_vref > 0 && d.mcu_cal125 > 0)
      ? { vref: d.mcu_vref, slope: d.mcu_slope, cal125: d.mcu_cal125 } : null;
    tempDraw();
  } catch (e) {
    const n = $('t-trendnote');
    if (n) n.textContent = 'trend unavailable: ' + e.message;
  }
}

function tempDraw() {
  const wrap = $('t-trend');
  if (!wrap) return;
  wrap.textContent = '';
  const rows = tempState.rows;
  if (rows.length < 2) {
    const n = $('t-trendnote');
    if (n) {
      n.textContent = rows.length
        ? 'one sample so far - a trend needs at least two.'
        : 'nothing logged yet.';
    }
    return;
  }
  const note1 = $('t-trendnote');
  if (note1) {
    note1.textContent =
      `${rows.length} samples, one per ${(tempState.periodMs / 1000).toFixed(0)} s, ` +
      `spanning ${((rows[rows.length - 1][0] - rows[0][0]) / 60000).toFixed(1)} min.`;
  }

  const t0 = rows[0][0];
  const tEnd = rows[rows.length - 1][0];
  const tSpan = Math.max(1, tEnd - t0);

  // Each converter trace is column 2 + 2*slotIndex (V) and +1 (I).
  const series = [];
  tempState.slots.forEach((slot, ix) => {
    [['V', 2 + 2 * ix], ['I', 3 + 2 * ix]].forEach(([which, col]) => {
      const e = tempState.r0[slot];
      const r0 = (e && e[which] > 0) ? e[which] : TEMP_R0_TYPICAL;
      const own = !!(e && e['own' + which]);
      const pts = [];
      for (const r of rows) {
        const v = r[col];
        if (v === null || v === undefined) continue;
        pts.push([r[0], tempC(v, r0)]);
      }
      if (pts.length > 1) {
        series.push({ label: `slot ${slot} ${which}${own ? '' : ' (typical R0)'}`, pts });
      }
    });
  });

  const hostPts = [];
  for (const r of rows) if (typeof r[1] === 'number') hostPts.push([r[0], r[1]]);

  // The RA4M1's die from the row's last two columns, null where its own
  // check failed, by the same formula as the host's linkMcuTempC().
  const mcuPts = [];
  const m = tempState.mcu;
  if (m) {
    const v1 = 3.3 * m.cal125 / 4096;
    for (const r of rows) {
      const tc = r[r.length - 2], rc = r[r.length - 1];
      if (typeof tc !== 'number' || typeof rc !== 'number' || rc <= 0) continue;
      mcuPts.push([r[0], 125 + (m.vref * tc / rc - v1) / m.slope]);
    }
  }

  const panel = (title, ser, unit, dp) => {
    if (!ser.length) return;
    const W = 560, H = 150, L = 58, R = 12, T = 16, B = 26;
    let lo = Infinity, hi = -Infinity;
    for (const s of ser) for (const p of s.pts) {
      if (p[1] < lo) lo = p[1];
      if (p[1] > hi) hi = p[1];
    }
    if (!(hi > lo)) { hi = lo + 1; lo -= 1; }
    const pad = (hi - lo) * 0.1;
    lo -= pad; hi += pad;
    const x = (ms) => L + (ms - t0) / tSpan * (W - L - R);
    const y = (v) => T + (hi - v) / (hi - lo) * (H - T - B);

    const cap = document.createElement('p');
    cap.className = 'hint';
    cap.textContent = title;
    wrap.appendChild(cap);

    const gridCol = cssVar('--grid') || '#888';
    const dimCol  = cssVar('--ink-dim') || '#999';

    const svg = el('svg', { viewBox: `0 0 ${W} ${H}`, width: '100%' });
    svg.appendChild(el('rect', {
      x: L, y: T, width: W - L - R, height: H - T - B,
      fill: 'none', stroke: gridCol
    }));
    for (const v of niceTicks(lo, hi, 4)) {
      const yy = y(v);
      if (yy < T || yy > H - B) continue;
      svg.appendChild(el('line', {
        x1: L, x2: W - R, y1: yy, y2: yy,
        stroke: gridCol, 'stroke-dasharray': '2 3'
      }));
      svg.appendChild(el('text', {
        x: L - 6, y: yy + 4, 'text-anchor': 'end',
        fill: dimCol, 'font-size': 11
      }, fmtTick(v, (hi - lo) / 4)));
    }
    svg.appendChild(el('text', {
      x: L - 6, y: T - 4, 'text-anchor': 'end', fill: dimCol, 'font-size': 11
    }, unit));

    ser.forEach((s, i) => {
      const color = cssVar(CURVE_COLORS[i % CURVE_COLORS.length]) || '#4aa8ff';
      svg.appendChild(el('polyline', {
        points: s.pts.map((p) => `${x(p[0]).toFixed(1)},${y(p[1]).toFixed(1)}`).join(' '),
        fill: 'none', stroke: color, 'stroke-width': 1.5
      }));
      svg.appendChild(el('text', {
        x: W - R - 4, y: T + 12 + i * 12, 'text-anchor': 'end',
        fill: color, 'font-size': 11
      }, s.label + '  ' + s.pts[s.pts.length - 1][1].toFixed(dp)));
    });
    wrap.appendChild(svg);
  };

  panel('Converter dies - absolute, from each converter’s own code at ' +
        '298.000 K, set against a thermometer at a cold start.',
        series, '°C', 2);
  panel('RA4M1 die - absolute, at about 0.09 °C a code, its reference set ' +
        'at a cold start and its slope the typical.',
        mcuPts.length > 1 ? [{ label: 'RA4M1', pts: mcuPts }] : [], '°C', 1);
  panel('Host die - absolute, but quantized at about 1 °C, ' +
        'on a different board.',
        hostPts.length > 1 ? [{ label: 'host', pts: hostPts }] : [], '°C', 2);
}

function tempInit() {
  const d = $('t-details');
  if (!d) return;
  // Fetch the ring only when the section is actually open. A trend of 120
  // samples has no business in the two-second status poll, which is why it is
  // a separate route in the first place.
  d.addEventListener('toggle', () => {
    tempState.open = d.open;
    if (d.open) tempFetch();
  });
  const b = $('btn-temp-refresh');
  if (b) b.addEventListener('click', tempFetch);
  // The Temperature page opens the trend from its markup, and a toggle event
  // for an element parsed open is not something to rely on, so start it here.
  if (d.open) {
    tempState.open = true;
    tempState.lastFetch = Date.now();
    tempFetch();
  }
}

async function poll() {
  try {
    const s = await getJson('/api/status');
    state.pollMs = s.poll_ms || state.pollMs;
    state.liveRunId = s.sweep.run_id || 0;

    // THE SWEEP PART ONLY WHERE THE SWEEP IS: this poll runs on every page
    // for the header's temperature and firmware-confirm countdown, and only
    // the Complex Curve page has a chart, a progress line and sweep buttons.
    const p = s.sweep;
    // ONE MORE FETCH ON THE POLL THAT SEES THE RUN END.  Points were fetched
    // only while running was true, so whatever the run recorded after the
    // last running poll never reached the chart: 60 of 68 points in a
    // sped-up test, the last curve cut short, while the stored run and its
    // CSV were whole (outside review, 2026-12-23).
    state.runEnded = !!state.wasRunning && !p.running;
    state.wasRunning = !!p.running;
    if ($('chartpanel')) {
      $('progress').textContent = p.running
        ? `run ${p.run_id}, ${p.done} of ${p.total} points, ` +
          `${(p.elapsed_ms / 1000).toFixed(0)} s elapsed, phase ${p.phase}`
        : `idle, run ${p.run_id || '-'}, verdict ${p.verdict}` +
          (p.why ? ` (${p.why})` : '');

      $('btn-start').disabled = p.running;
      $('btn-abort').disabled = !p.running;

      if (!s.link.up) {
        note('sweepnote', 'The SMU link is down - no sweep can run. ' +
             (s.link.note || ''), 'bad');
      }

      // Follow the live run while following, so starting a sweep draws
      // itself without anyone touching the selector.
      if (state.following && state.liveRunId && state.liveRunId !== state.runId) {
        selectRun(state.liveRunId);
        refreshRunList();
      } else if (p.running || state.runEnded) {
        extendPoints();
      }
    }

    if ($('basicpanel')) basicPoll(s);

    const o = s.ota;
    if (o && o.pending_confirm) {
      const btn = $('btn-confirm');
      if (btn) {
        btn.textContent =
          `Confirm firmware (${Math.round(o.confirm_remaining_ms / 1000)} s left)`;
      }
    }

    tempShow(s.temp);
    // Refresh the trend only while its section is open, and only about once a
    // minute - the ring gains one sample per THERM_PERIOD_MS, so polling it
    // faster than that re-fetches identical bytes.
    if (tempState.open &&
        (!tempState.lastFetch || Date.now() - tempState.lastFetch > 30000)) {
      tempState.lastFetch = Date.now();
      tempFetch();
    }

    if ($('slots')) await refreshSlots(s);
  } catch (e) {
    const pr = $('progress');
    if (pr) pr.textContent = 'status unavailable: ' + e.message;
  } finally {
    clearTimeout(state.timer);
    state.timer = setTimeout(poll, Math.max(1000, state.pollMs));
  }
}

// WHICH CALIBRATION FIELDS WERE MEASURED ON THIS UNIT.  `prov` is the
// record's provenance word, one bit per transform field (SMU_PROV_* in
// shared/smucalrec.h), or 0xFFFFFFFF for a v1 record, which carries none,
// or null from a slave image that does not send it.  A real record can still
// hold typical values in some fields, and "ok" alone cannot say which.
const PROV_FIELDS = [
  'v_src_offset', 'v_src_lsb', 'i_pu_offset', 'i_pu_lsb', 'i_pd_offset',
  'i_pd_lsb', 'v_meas_offset', 'v_meas_lsb', 'i_meas_lsb', 'i_meas_rout',
  'i_meas_offset',
];
const PROV_GAIN_LUMPED = 1 << 14;
function provSummary(prov) {
  if (prov === null || prov === undefined) return { text: '', title: '' };
  if (prov === 0xFFFFFFFF) {
    return { text: ' · v1', title: 'v1 record: no per-field provenance' };
  }
  const typ = PROV_FIELDS.filter((_, k) => !(prov & (1 << k)));
  const n = PROV_FIELDS.length - typ.length;
  let title = typ.length ? 'typical: ' + typ.join(', ') : 'every field measured';
  if (prov & PROV_GAIN_LUMPED) {
    title += '\nsource and measure gain error lumped into v_src_lsb';
  }
  return { text: ` · ${n}/${PROV_FIELDS.length} measured`, title };
}

async function refreshSlots(status) {
  try {
    const d = await getJson('/api/smu');
    const tb = $('slots').querySelector('tbody');
    tb.textContent = '';
    for (const s of (d.slots || [])) {
      const tr = document.createElement('tr');
      const cells = [
        String(s.slot),
        (s.cal_ok ? 'ok' : 'FAIL 0x' + (s.selfcheck || 0).toString(16)) +
          provSummary(s.prov).text,
        // null where that conversion failed, even on a valid line.
        (s.valid && s.v !== null) ? fmtSI(s.v, 'V', 4) : '-',
        (s.valid && s.i !== null) ? fmtSI(s.i, 'A', 3) : '-',
        s.valid ? String(s.vcode) : '-',
        s.valid ? String(s.icode) : '-',
        s.owned ? 'sweep' : 'free',
      ];
      cells.forEach((c, i) => {
        const td = document.createElement('td');
        td.textContent = c;
        if (i >= 2) td.className = 'mono';
        if (i === 1) td.title = provSummary(s.prov).title;
        tr.appendChild(td);
      });
      tb.appendChild(tr);
    }
    // THE AGE IS SHOWN, NOT HIDDEN.  A converter that stopped answering leaves
    // its last value in place, and a stale reading presented as current is the
    // most dangerous thing this table could do.
    note('agenote', `last link traffic ${d.reading_age_ms} ms ago, ` +
                    `group ${d.group_seq}`);
  } catch (_) { /* leave the previous table rather than blanking it */ }
}

/* ------------------------------------------------------------- controls --- */

// Show only the selected class's fields.
//
// A FIELD THE CALLER FILLED IN AND THE INSTRUMENT NEVER READ is the shape of
// a wrong result nobody can trace: the run completes, the number is plausible,
// and the parameter the person thought they set was not in the request. So the
// form offers a class's own fields and nothing else.
function showClassForm() {
  const mc = $('f-mclass').value;
  document.querySelectorAll('.cls').forEach((d) => {
    d.hidden = !d.classList.contains('cls-' + mc);
  });
}

/* ---------------------------------------------------------- defaults --- */
/*
 * THE FORM, LOADED FROM WHAT THE BOARD WILL ACTUALLY USE.
 *
 * The firmware holds ONE CtPlan as its defaults, and every plan that arrives
 * is that struct with the caller's fields laid over it. So this reads it back
 * and fills the form, rather than the markup values being a second opinion
 * about what a sensible plan is.
 *
 * CLASS-SPECIFIC FIELDS ARE APPLIED ONLY FOR THE SAVED CLASS, and that is
 * forced by the struct rather than chosen here: a plan has one vce_min, while
 * the form has three boxes for it - curve, cross-channel and diode. Filling
 * all three from one number would put a diode's 0.9 V into the curve family's
 * V_CE max. So the saved mclass decides which boxes get the stored values and
 * the rest keep their markup defaults.
 */
/* TWO MAPS, BECAUSE ONLY SOME FIELDS ARE AMBIGUOUS.
 *
 * EXCLUSIVE fields have exactly one box on this page, so they can always be
 * filled in whatever class is selected. SHARED ones do not: `vce_max` is the
 * family's V_CE max, the thermal class's V_CE on, the linearity top and the
 * diode's forward max, and those are four different boxes holding one struct
 * field. Only the saved class's reading of them is meaningful.
 *
 * Filling only the active class's fields - what this did first - lost the
 * other classes' settings from view. Saving a thermal plan and then a diode
 * plan leaves base_s=111 in the stored struct, because the diode form never
 * sends base_s and ctPlanFromArgs() overlays rather than replaces; but the
 * thermal box then showed the built-in 150, and starting a thermal sweep
 * would have sent 150 and overwritten the 111 nobody could see.
 */
const PLAN_TO_FORM = {
  // Always applied: one struct field, one box, no class can disagree.
  exclusive: {
    mclass: 'f-mclass', slot_base: 'f-slotb', slot_coll: 'f-slotc',
    settle_ms: 'f-settle', order: 'f-order',
    vce_low: 'f-th-vcelow', base_s: 'f-th-base', step_s: 'f-th-step',
    relax_s: 'f-th-relax', hold_power: 'f-th-hold',
    n_samples: 'f-nz-n', noise_v: 'f-nz-v',
    selflin_ilim_a: 'f-sl-ilim',
    // The grid-shape and thermal-rest boxes are literally shared between the
    // curve family and the diode class, so these are unambiguous too.
    cool_ms: 'f-cool', cool_per_w_ms: 'f-coolw', vce_sweep: 'f-sweep',
    vce_break: 'f-break', vce_n_low: 'f-nlow',
  },
  // Applied only for the saved class: one struct field, several boxes.
  shared: {
    0: {
      vce_min: 'f-vcemin', vce_max: 'f-vcemax', n_vce: 'f-nvce',
      ilim_coll_a: 'f-ilimc', ilim_base_a: 'f-ilimb', p_max_w: 'f-pmax',
    },
    1: { vce_max: 'f-th-vce' },
    2: {},
    3: { vce_min: 'f-sl-min', vce_max: 'f-sl-max', n_vce: 'f-sl-n' },
    4: {
      vce_min: 'f-d-vmin', vce_max: 'f-d-vmax', n_vce: 'f-d-n',
      ilim_coll_a: 'f-d-ilim', ilim_base_a: 'f-d-ilimr',
      p_max_w: 'f-d-pmax',
    },
  },
};

function setField(id, v) {
  const el = $(id);
  if (!el || v === undefined || v === null) return;
  el.value = String(v);
}

function applyPlanToForm(plan) {
  if (!plan) return;
  const mc = String(plan.mclass | 0);

  for (const [k, id] of Object.entries(PLAN_TO_FORM.exclusive)) {
    setField(id, plan[k]);
  }
  for (const [k, id] of Object.entries(PLAN_TO_FORM.shared[mc] || {})) {
    setField(id, plan[k]);
  }

  // vbe is a list in the plan and text in the form, and it feeds two
  // different boxes: the family's whole list, or the thermal class's single
  // held value.
  if (Array.isArray(plan.vbe) && plan.vbe.length) {
    if (mc === '1') {
      setField('f-th-vbe', plan.vbe[0].toFixed(3));
    } else if (mc === '0') {
      setField('f-vbe', plan.vbe.map((v) => v.toFixed(3)).join(','));
    }
  }

  showClassForm();
}

async function loadDefaults() {
  try {
    const d = await getJson('/api/sweep/defaults');
    applyPlanToForm(d.plan);
    note('defnote', d.stored ? 'loaded from flash'
                             : 'built-in defaults (nothing saved yet)');
  } catch (_) {
    note('defnote', 'could not read the saved defaults', 'bad');
  }
}

function planParams() {
  const mc = $('f-mclass').value;

  // Common to every class.  Sent for all of them because the gates check and
  // /api/sweep/plan echoes back what was accepted - a field only sometimes
  // transmitted is a field the dry run only sometimes tested.
  const common = {
    token: token(),
    mclass: mc,
    slot_base: $('f-slotb').value.trim(),
    slot_coll: $('f-slotc').value.trim(),
    settle_ms: $('f-settle').value.trim(),
    order: $('f-order').value,
  };

  if (mc === '1') {
    return Object.assign(common, {
      vbe: $('f-th-vbe').value.trim(),
      vce_max: $('f-th-vce').value.trim(),
      vce_low: $('f-th-vcelow').value.trim(),
      base_s: $('f-th-base').value.trim(),
      step_s: $('f-th-step').value.trim(),
      relax_s: $('f-th-relax').value.trim(),
      hold_power: $('f-th-hold').value,
      n_vce: '2',          // unused by the thermal path; keeps the plan legal
      ilim_c: $('f-ilimc').value.trim(),
      ilim_b: $('f-ilimb').value.trim(),
      p_max_w: $('f-pmax').value.trim(),
    });
  }

  if (mc === '2') {
    return Object.assign(common, {
      n_samples: $('f-nz-n').value.trim(),
      noise_v: $('f-nz-v').value.trim(),
      vbe: '0',
      ilim_c: '0.001',
      ilim_b: '0.001',
    });
  }

  if (mc === '3') {
    return Object.assign(common, {
      vce_min: $('f-sl-min').value.trim(),
      vce_max: $('f-sl-max').value.trim(),
      n_vce: $('f-sl-n').value.trim(),
      selflin_ilim: $('f-sl-ilim').value.trim(),
      vbe: '0',
      vce_sweep: '0',
    });
  }

  // Diode.  It shares the grid-shape and thermal-rest controls with the curve
  // family, so those read from the same inputs - sending them from anywhere
  // else would make two forms for one set of fields.
  //
  // No `vbe` at all, deliberately: the gate skips the V_BE checks for this
  // class, so a value sent here would be recorded in meta.json as a base bias
  // that was never applied to anything.
  if (mc === '4') {
    return Object.assign(common, {
      vce_min: $('f-d-vmin').value.trim(),
      vce_max: $('f-d-vmax').value.trim(),
      n_vce: $('f-d-n').value.trim(),
      ilim_c: $('f-d-ilim').value.trim(),
      ilim_b: $('f-d-ilimr').value.trim(),
      p_max_w: $('f-d-pmax').value.trim(),
      cool_ms: $('f-cool').value.trim(),
      cool_per_w_ms: $('f-coolw').value.trim(),
      vce_sweep: $('f-sweep').value,
      vce_break: $('f-break').value.trim(),
      vce_n_low: $('f-nlow').value.trim(),
    });
  }

  return Object.assign(common, {
    vbe: $('f-vbe').value.trim(),
    vce_min: $('f-vcemin').value.trim(),
    vce_max: $('f-vcemax').value.trim(),
    n_vce: $('f-nvce').value.trim(),
    ilim_c: $('f-ilimc').value.trim(),
    ilim_b: $('f-ilimb').value.trim(),
    settle_ms: $('f-settle').value.trim(),
    cool_ms: $('f-cool').value.trim(),
    cool_per_w_ms: $('f-coolw').value.trim(),
    vce_sweep: $('f-sweep').value,
    vce_break: $('f-break').value.trim(),
    vce_n_low: $('f-nlow').value.trim(),
    p_max_w: $('f-pmax').value.trim(),
  });
}

/* ONE SCRIPT FOR EVERY PAGE, each part wired only where its panel is.
 * The pages share the header, the token, the poll and the drawing helpers,
 * and one file keeps one copy of each; a part whose panel is absent returns
 * before touching an element that is not there. */

// The DVM page: the live trace in all its modes.
function wireDvm() {
  if (!$('monpanel')) return;

  // ?mode=temp from the Temperature page's link opens the thermometer.
  const want = new URLSearchParams(window.location.search).get('mode');
  if (want && MON_MODES[want]) $('m-mode').value = want;

  $('m-mode').addEventListener('change', monModeShow);
  monModeShow();

  $('btn-mon').addEventListener('click', () => monApply(!monState.on));

  // Editing a field while it is running re-applies immediately, because the
  // whole point of a live trace is to turn a knob and watch. Only while it is
  // running: typing into a stopped form should not start driving an output.
  ['m-v', 'm-ilim', 'm-win', 'm-mode'].forEach((id) => {
    $(id).addEventListener('change', () => { if (monState.on) monApply(true); });
  });

  // Its own timer, not the sweep poll. The sweep polls every 2 s by the
  // server's own instruction; a trace at that cadence is not a trace.
  setInterval(monPoll, 1000);
  monPoll();
}

// The Waveform page.  The preview follows every keystroke; the board only
// hears about it on Start.
function wireWave() {
  if (!$('wavepanel')) return;
  ['w-shape', 'w-mode', 'w-amp', 'w-tau', 'w-freq'].forEach((id) => {
    $(id).addEventListener('input', waveShow);
    $(id).addEventListener('change', waveShow);
  });
  $('btn-wave').addEventListener('click', () => waveApply(!waveState.on));
  waveHint();
  waveDraw();
  setInterval(wavePoll, 1000);
  wavePoll();
}

// What every page has: the clock, the firmware-confirm button in the header,
// and Outputs safe on each page that can drive an output.
function wireCommon() {
  clockTick();
  setInterval(clockTick, 1000);

  const safe = $('btn-safe');
  if (safe) {
    safe.addEventListener('click', async () => {
      const r = await post('/api/smu/safe', { token: token() });
      // 503 is the slave's own answer: no reply, or a disable the DAC did not
      // acknowledge.  Name the slots, since those outputs may still be live
      // and the slave is retrying them.
      const d = r.data || {};
      const live = [];
      for (let k = 0; k < 8; k++) if ((d.unacked | 0) & (1 << k)) live.push(k);
      const msg = r.ok ? 'outputs safe'
        : r.status === 403 ? 'safe refused: the token is missing or wrong'
        : (r.status === 503 && d.replied === false)
          ? 'NOT CONFIRMED SAFE: the RA4M1 did not reply'
        : (r.status === 503 && live.length)
          ? `NOT SAFE: slot ${live.join(', ')} did not acknowledge; ` +
            'it may still be live, and the RA4M1 is retrying'
        : 'safe failed: HTTP ' + r.status;
      // Whichever note line this page has.
      for (const id of ['sweepnote', 'mon-note', 'w-note']) {
        if ($(id)) { note(id, msg, r.ok ? '' : 'bad'); break; }
      }
    });
  }

  const confirmBtn = $('btn-confirm');
  if (confirmBtn) {
    confirmBtn.addEventListener('click', async () => {
      const r = await post('/api/ota/confirm', { token: token() });
      confirmBtn.textContent = (r.ok && r.data && r.data.confirmed)
        ? 'Firmware confirmed' : 'Confirm failed - check the token';
    });
  }
}

// The Complex Curve page: the chart, the run list and the measurement form.
function wireCurve() {
  if (!$('chartpanel')) return;

  // The class selector swaps the visible fields AND is applied once at wire
  // time, so a page reloaded with a non-default class selected does not show
  // another class's form.
  $('f-mclass').addEventListener('change', showClassForm);
  showClassForm();

  // AFTER showClassForm(), because it sets the class itself and then shows
  // that class's fields. Doing it first would leave the previous class's
  // fieldsets on screen holding the new class's numbers.
  loadDefaults();

  $('btn-savedef').addEventListener('click', async () => {
    // planParams() - the SAME object /api/sweep would receive, so what is
    // stored is what would have run rather than a second encoding of it.
    const r = await post('/api/sweep/defaults', planParams());
    if (r.ok) {
      note('defnote', 'saved; this is what the form loads next time');
      note('sweepnote', 'defaults saved to flash', '');
    } else {
      note('defnote', `save failed: HTTP ${r.status}` +
           (r.data && r.data.err ? ' - ' + r.data.err : ''), 'bad');
    }
  });

  $('btn-cleardef').addEventListener('click', () => {
    armConfirm($('btn-cleardef'), 'Discard the saved defaults?', async () => {
      const r = await post('/api/sweep/defaults',
                           { token: token(), clear: 'yes' });
      if (r.ok) {
        await loadDefaults();
        note('sweepnote', 'built-in defaults restored', '');
      } else {
        note('defnote', `restore failed: HTTP ${r.status}`, 'bad');
      }
    });
  });

  $('btn-dry').addEventListener('click', async () => {
    const r = await post('/api/sweep/dryrun', planParams());
    if (!r.data) { note('sweepnote', 'dry run failed: HTTP ' + r.status, 'bad'); return; }
    const d = r.data;
    note('sweepnote', d.pass
      ? `gates pass: ${d.points} points, about ${d.est_s} s`
      : `REFUSED by gate "${d.gate}": ${d.why}`, d.pass ? '' : 'bad');
  });

  $('btn-start').addEventListener('click', async () => {
    const r = await post('/api/sweep', planParams());
    if (r.status === 422 && r.data) {
      note('sweepnote', `REFUSED by gate "${r.data.gate}": ${r.data.why}`, 'bad');
      return;
    }
    if (r.status === 409 && r.data) {
      note('sweepnote', busyWhy(r.data, 'a sweep is already running'), 'bad');
      return;
    }
    if (!r.ok || !r.data) {
      note('sweepnote', 'start failed: HTTP ' + r.status, 'bad');
      return;
    }
    note('sweepnote', `run ${r.data.run_id} accepted: ${r.data.points} points, ` +
                      `about ${r.data.est_s} s. The result is a file on the ` +
                      `board - this page can be closed and reopened.`);
    state.following = true;
    $('sel-run').value = '';
    selectRun(r.data.run_id);
  });

  $('btn-abort').addEventListener('click', async () => {
    const r = await post('/api/sweep/abort', { token: token() });
    note('sweepnote', r.ok ? 'abort requested; it takes effect at the next ' +
         'phase boundary so the outputs come down in order'
                           : 'abort failed: HTTP ' + r.status,
         r.ok ? '' : 'bad');
  });

  /* Delete the run on screen.  Enabled only for a stored run - "(live)" is
   * not a run id, and the one in progress is refused by the server anyway. */
  $('btn-del').addEventListener('click', () => {
    const id = $('sel-run').value;
    if (!id) return;
    armConfirm($('btn-del'), `Delete run ${id}?`, async () => {
      const r = await post('/api/run/delete',
                           { token: token(), id, confirm: 'yes' });
      if (r.ok) {
        note('sweepnote', `run ${id} deleted`, '');
        selectRun(0);
      } else {
        note('sweepnote',
             `delete failed: HTTP ${r.status}` +
             (r.data && r.data.err ? ' - ' + r.data.err : ''), 'bad');
      }
      refreshRunList();
    });
  });

  $('btn-erase').addEventListener('click', () => {
    const n = $('sel-run').options.length - 1;   // less the "(live)" entry
    armConfirm($('btn-erase'),
               `Erase ${n} run(s)? This cannot be undone`, async () => {
      const r = await post('/api/runs/erase',
                           { token: token(), confirm: 'yes' });
      if (r.ok && r.data) {
        note('sweepnote',
             `erased ${r.data.erased} run(s)` +
             (r.data.kept ? `, kept ${r.data.kept} in progress` : '') +
             `, ${fmtBytes(r.data.free)} free`, '');
        selectRun(0);
      } else {
        note('sweepnote',
             `erase failed: HTTP ${r.status}` +
             (r.data && r.data.err ? ' - ' + r.data.err : ''), 'bad');
      }
      refreshRunList();
    });
  });

  $('btn-csv').addEventListener('click', () => {
    if (!state.runId) return;
    window.location = `/api/run?id=${state.runId}&fmt=csv`;
  });

  $('sel-run').addEventListener('change', (ev) => {
    const v = ev.target.value;

    // Delete applies to a STORED run that was explicitly chosen.  "(live)"
    // follows whatever is running, so there the button has no stable subject
    // and the server would refuse a run in progress regardless.
    $('btn-del').disabled = !v;

    if (!v) {
      state.following = true;
      if (state.liveRunId) selectRun(state.liveRunId);
    } else {
      state.following = false;
      selectRun(parseInt(v, 10));
    }
  });

  ['opt-points', 'opt-clamped', 'opt-autoscale'].forEach((id) => {
    $(id).addEventListener('change', draw);
  });

  wireChart();
  refreshRunList();
}

/* The run chart's own handlers, shared by every page that draws one: the
 * Complex Curve page and the home page. */
function wireChart() {
  // Redraw on resize rather than scaling the SVG.  A stretched SVG scales its
  // text and line widths with it, so the labels end up the wrong size and the
  // graticule the wrong weight; re-laying out costs nothing at this point
  // count.
  let rt = null;
  window.addEventListener('resize', () => {
    clearTimeout(rt);
    rt = setTimeout(draw, 120);
  });

  // Finish a zoom drag HERE rather than on the plot, so a drag released off
  // the chart still completes.  Released on the chart it would work either
  // way; released outside, a handler on the rect never fires and the
  // selection would stay on screen with the next click ending the old drag.
  window.addEventListener('mouseup', () => {
    const d = state.drag;
    if (!d) return;
    state.drag = null;
    const w = Math.abs(d.x1 - d.x0), h = Math.abs(d.y1 - d.y0);
    // A CLICK IS NOT A ZOOM.  Under about 6 px in either direction this was
    // a click or a twitch, and zooming to a near-empty box would strand the
    // view somewhere with no data and no obvious way back.
    if (w < 6 || h < 6) { draw(); return; }
    // A non-finite corner means the geometry was unreadable mid-gesture;
    // zooming to it would blank the chart with no obvious way back.
    if (![d.x0, d.x1, d.y0, d.y1].every(isFinite)) { draw(); return; }
    const xa = state.invX(Math.min(d.x0, d.x1));
    const xb = state.invX(Math.max(d.x0, d.x1));
    // Screen y runs downward, so the lower edge of the box is the HIGHER
    // value: invY of the larger y gives ylo.
    const ya = state.invY(Math.max(d.y0, d.y1));
    const yb = state.invY(Math.min(d.y0, d.y1));
    state.zoom = { xlo: xa, xhi: xb, ylo: ya, yhi: yb };
    $('btn-unzoom').disabled = false;
    draw();
  });

  $('btn-unzoom').addEventListener('click', () => {
    state.zoom = null;
    state.drag = null;
    $('btn-unzoom').disabled = true;
    draw();
  });

  draw();
}

/* ------------------------------------------------------------- home page --
 * The basic jobs: trace a diode, trace a transistor.  The page asks only for
 * what changes from part to part; every other field of the plan is SENT,
 * never left to the server, because a field a request omits is filled from
 * the defaults saved on the Complex Curve page - which may be a piecewise
 * grid, a cooling rest or another class's slots.  A one-click trace has to
 * mean the same thing every time it is clicked.
 *
 * THE POWER CEILING IS COMPUTED, AND SHOWN.  The gate refuses a plan whose
 * worst case, |V| max times the result channel's current limit, exceeds the
 * declared p_max_w.  Here that product is the declaration, plus 1% so the
 * float comparison cannot refuse the plan it was computed from; the page
 * prints it beside the button so the person pressing it sees what the
 * limits allow the part to dissipate. */
const basicNum = (id) => parseFloat($(id).value);

function basicPlan(kind) {
  const plan = {
    token: token(),
    slot_base: '1', slot_coll: '0',
    order: '3', settle_ms: '250',
    cool_ms: '0', cool_per_w_ms: '0',
    vce_sweep: '0', vce_break: '0.5', vce_n_low: '0',
  };
  if (kind === 'diode') {
    const v = basicNum('b-d-vmax'), i = basicNum('b-d-ilim') / 1000;
    if (!(v > 0) || !(i > 0)) return { err: 'enter a positive voltage and current' };
    return Object.assign(plan, {
      mclass: '4', vce_min: '0', vce_max: String(v), n_vce: '61',
      ilim_c: String(i),
      // The return carries the same current and must not limit first; the
      // gate refuses a return limit below the forward one.
      ilim_b: String(Math.max(0.020, i)),
      p_max_w: String(Math.max(0.001, v * i * 1.01)),
      vbe: '0',
    });
  }
  const pnp = $('b-t-pol').value === 'pnp';
  const v = basicNum('b-t-vmax'), i = basicNum('b-t-ilim') / 1000;
  const vbe = $('b-t-vbe').value.split(',').map((s) => parseFloat(s))
                                 .filter((x) => isFinite(x));
  if (!(v > 0) || !(i > 0) || !vbe.length) {
    return { err: 'enter a positive voltage, current and at least one base voltage' };
  }
  // Said here before the request; the server refuses the same list too.
  if (vbe.length > 8) {
    return { err: `${vbe.length} base voltages entered; the limit is 8 curves` };
  }
  const sg = pnp ? -1 : 1;
  return Object.assign(plan, {
    mclass: '0',
    // A PNP sweep runs from -V up to 0: the gate wants a rising range.
    vce_min: pnp ? String(-v) : '0', vce_max: pnp ? '0' : String(v),
    n_vce: '17',
    vbe: vbe.map((x) => String(sg * Math.abs(x))).join(','),
    ilim_c: String(i), ilim_b: '0.002',
    p_max_w: String(Math.max(0.001, v * i * 1.01)),
  });
}

function basicPowerShow() {
  for (const [id, vid, iid] of [['b-d-pw', 'b-d-vmax', 'b-d-ilim'],
                                ['b-t-pw', 'b-t-vmax', 'b-t-ilim']]) {
    const w = basicNum(vid) * basicNum(iid) / 1000;
    $(id).textContent = (w > 0)
      ? `The limits allow the part up to ${fmtSI(w, 'W', 1)}.`
      : 'Enter a positive voltage and current.';
  }
}

async function basicStart(kind) {
  const plan = basicPlan(kind);
  if (plan.err) { note('sweepnote', plan.err, 'bad'); return; }
  const r = await post('/api/sweep', plan);
  if (r.status === 422 && r.data) {
    note('sweepnote', `REFUSED by gate "${r.data.gate}": ${r.data.why}`, 'bad');
    return;
  }
  if (r.status === 409 && r.data) {
    note('sweepnote', busyWhy(r.data, 'a run is already going'), 'bad');
    return;
  }
  if (r.status === 403) {
    note('sweepnote', 'refused: the token is missing or wrong - set it on ' +
         'the Token Admin page', 'bad');
    return;
  }
  if (!r.ok || !r.data) {
    note('sweepnote', 'start failed: HTTP ' + r.status, 'bad');
    return;
  }
  note('sweepnote', `run ${r.data.run_id} started: ${r.data.points} points, ` +
       `about ${r.data.est_s} s. The chart below fills in as it goes.`);
  state.following = true;
  selectRun(r.data.run_id);
}

// Called from poll() with each status.  Follows the newest run, so arriving
// at the page shows the last result, and a run started elsewhere shows here.
function basicPoll(s) {
  const p = s.sweep;
  $('progress').textContent = p.running
    ? `run ${p.run_id}: ${p.done} of ${p.total} points, ` +
      `${(p.elapsed_ms / 1000).toFixed(0)} s`
    : (p.run_id ? `idle - run ${p.run_id} ended ${p.verdict}` +
                  (p.why ? ` (${p.why})` : '')
                : 'idle - no run yet');
  $('b-d-go').disabled = p.running || !s.link.up;
  $('b-t-go').disabled = p.running || !s.link.up;
  $('btn-abort').disabled = !p.running;
  if (!s.link.up) {
    note('sweepnote', 'The SMU link is down - nothing can be traced. ' +
         (s.link.note || ''), 'bad');
  }
  if (state.liveRunId && state.liveRunId !== state.runId) {
    selectRun(state.liveRunId);
  } else if (p.running || state.runEnded) {
    extendPoints();
  }
}

function wireBasic() {
  if (!$('basicpanel')) return;
  state.following = true;
  ['b-d-vmax', 'b-d-ilim', 'b-t-vmax', 'b-t-ilim'].forEach((id) => {
    $(id).addEventListener('input', basicPowerShow);
  });
  basicPowerShow();
  $('b-d-go').addEventListener('click', () => basicStart('diode'));
  $('b-t-go').addEventListener('click', () => basicStart('transistor'));
  $('btn-abort').addEventListener('click', async () => {
    const r = await post('/api/sweep/abort', { token: token() });
    note('sweepnote', r.ok ? 'stop requested; the outputs come down in order'
                           : 'stop failed: HTTP ' + r.status,
         r.ok ? '' : 'bad');
  });
  $('btn-csv').addEventListener('click', () => {
    if (state.runId) window.location = `/api/run?id=${state.runId}&fmt=csv`;
  });
  wireChart();
}

tokenInit();
wireCommon();
wireBasic();
wireCurve();
wireDvm();
wireWave();
tempInit();
poll();
