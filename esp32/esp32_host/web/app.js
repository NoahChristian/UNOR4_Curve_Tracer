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

function token() { return $('f-token').value.trim(); }

/* ---------------------------------------------------------------- token --- */

/* Remembering the API token, opt-in, with a way back out.
 *
 * WHY THIS IS OFF BY DEFAULT.  localStorage is per-origin and this board is
 * its own origin, so nothing else on the network can read it - but it is
 * plain text on disk, it survives the browser closing, and the instrument is
 * the sort of thing that gets opened from a shared bench workstation.  So the
 * box is unticked until somebody ticks it, and the state is shown rather than
 * implied: a token that silently persisted is one nobody remembers leaving.
 *
 * EVERY ACCESS IS WRAPPED.  localStorage throws rather than returning null in
 * a private window and wherever site data is blocked, and an exception here
 * would take the whole page's wiring down with it - the token field is read
 * by every gated action on the page. */
const TOKEN_KEY = 'ct.token';

function tokenStoreGet() {
  try { return window.localStorage.getItem(TOKEN_KEY); }
  catch (_) { return null; }
}

function tokenStoreSet(v) {
  try { window.localStorage.setItem(TOKEN_KEY, v); return true; }
  catch (_) { return false; }
}

function tokenStoreClear() {
  try { window.localStorage.removeItem(TOKEN_KEY); } catch (_) { /* gone */ }
}

function tokenStateShow(msg, cls) {
  const el = $('token-state');
  if (!el) return;
  el.textContent = msg || '';
  el.className = 'hint' + (cls ? ' ' + cls : '');
}

/* Called whenever the field or the checkbox changes.  Writing on every
 * keystroke is deliberate: the alternative is saving when a request succeeds,
 * which means a mistyped token is never saved and a correct one is only saved
 * after a round trip the person may not make. */
function tokenPersist() {
  if (!$('f-token-remember').checked) {
    tokenStoreClear();
    tokenStateShow('not remembered');
    return;
  }
  const v = token();
  if (!v) {
    tokenStoreClear();
    tokenStateShow('nothing to remember');
    return;
  }
  tokenStateShow(tokenStoreSet(v)
    ? 'remembered on this browser'
    : 'this browser refused to store it', 'hint-bad');
}

function tokenForget() {
  tokenStoreClear();
  $('f-token').value = '';
  $('f-token-remember').checked = false;
  tokenStateShow('forgotten');
}

function tokenInit() {
  const saved = tokenStoreGet();
  if (saved) {
    $('f-token').value = saved;
    $('f-token-remember').checked = true;
    tokenStateShow('remembered on this browser');
  } else {
    tokenStateShow('not remembered');
  }
  $('f-token').addEventListener('input', tokenPersist);
  $('f-token-remember').addEventListener('change', tokenPersist);
  $('btn-token-forget').addEventListener('click', tokenForget);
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

/* ---------------------------------------------------------------- chart --- */

function el(name, attrs, text) {
  const e = document.createElementNS(SVG_NS, name);
  for (const k in (attrs || {})) e.setAttribute(k, attrs[k]);
  if (text !== undefined) e.textContent = text;
  return e;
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
  for (const [, arr] of by) arr.sort((a, b) => a.vce - b.vce);
  return [...by.entries()].sort((a, b) => a[0] - b[0]);
}

function draw() {
  const host = $('chart');
  host.textContent = '';

  const W = host.clientWidth || 800;
  const H = host.clientHeight || 420;
  const m = { l: 62, r: 14, t: 12, b: 38 };
  const pw = Math.max(10, W - m.l - m.r);
  const ph = Math.max(10, H - m.t - m.b);

  const svg = el('svg', { viewBox: `0 0 ${W} ${H}`, preserveAspectRatio: 'none' });

  const pts = state.points;
  const showClamped = $('opt-clamped').checked;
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
  } else if ($('opt-autoscale').checked) {
    xlo = Math.min(...shown.map((p) => p.vce));
    xhi = Math.max(...shown.map((p) => p.vce));
    ylo = Math.min(...shown.map((p) => p.ic * 1e3));
    yhi = Math.max(...shown.map((p) => p.ic * 1e3));
  } else {
    xlo = parseFloat($('f-vcemin').value) || 0;
    xhi = parseFloat($('f-vcemax').value) || 8;
    ylo = 0;
    yhi = (parseFloat($('f-ilimc').value) || 0.02) * 1e3;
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

  // Graticule.
  const xt = niceTicks(xlo, xhi, 8);
  const yt = niceTicks(ylo, yhi, 6);
  const xstep = xt.length > 1 ? xt[1] - xt[0] : 1;
  const ystep = yt.length > 1 ? yt[1] - yt[0] : 1;

  for (const v of xt) {
    svg.appendChild(el('line', {
      x1: X(v), y1: m.t, x2: X(v), y2: m.t + ph,
      stroke: gridCol, 'stroke-width': 1,
    }));
    svg.appendChild(el('text', {
      x: X(v), y: m.t + ph + 16, fill: dimCol,
      'text-anchor': 'middle', 'font-size': 11,
    }, fmtTick(v, xstep)));
  }
  for (const v of yt) {
    svg.appendChild(el('line', {
      x1: m.l, y1: Y(v), x2: m.l + pw, y2: Y(v),
      stroke: gridCol, 'stroke-width': 1,
    }));
    svg.appendChild(el('text', {
      x: m.l - 8, y: Y(v) + 4, fill: dimCol,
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
  }, 'Vce (V)'));
  svg.appendChild(el('text', {
    x: 14, y: m.t + ph / 2, fill: dimCol,
    'text-anchor': 'middle', 'font-size': 11,
    transform: `rotate(-90 14 ${m.t + ph / 2})`,
  }, 'Ic (mA)'));

  // Traces.  A curve is split into runs of same-clamp points so a clamped
  // stretch can be drawn differently from a clean one WITHOUT breaking the
  // line: the points are still consecutive measurements and a gap would imply
  // missing data rather than a different kind of data.
  const groups = curveGroups(shown);
  const showPoints = $('opt-points').checked;
  let clampedCount = 0;

  groups.forEach(([cidx, arr], i) => {
    const col = cssVar(CURVE_COLORS[i % CURVE_COLORS.length]) || '#4aa8ff';

    let seg = [];
    let segClamp = arr.length ? arr[0].clamp : 0;
    const flush = () => {
      if (seg.length < 2) { seg = []; return; }
      svg.appendChild(el('polyline', {
        points: seg.map((p) => `${X(p.vce)},${Y(p.ic * 1e3)}`).join(' '),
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
          cx: X(p.vce), cy: Y(p.ic * 1e3), r: p.clamp ? 1.6 : 2.2,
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
        x: Math.min(X(last.vce) + 5, m.l + pw - 2),
        y: Y(last.ic * 1e3) - 4,
        fill: col, 'font-size': 10, 'text-anchor': 'end',
      }, 'Vbe ' + last.vbe_cmd.toFixed(3)));
    }
  });

  // Crosshair at the hovered point.
  if (state.hover) {
    const p = state.hover;
    svg.appendChild(el('line', {
      x1: X(p.vce), y1: m.t, x2: X(p.vce), y2: m.t + ph,
      stroke: axisCol, 'stroke-width': 1, 'stroke-dasharray': '2 3',
    }));
    svg.appendChild(el('line', {
      x1: m.l, y1: Y(p.ic * 1e3), x2: m.l + pw, y2: Y(p.ic * 1e3),
      stroke: axisCol, 'stroke-width': 1, 'stroke-dasharray': '2 3',
    }));
    svg.appendChild(el('circle', {
      cx: X(p.vce), cy: Y(p.ic * 1e3), r: 3.5,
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
      const dx = X(p.vce) - sx, dy = Y(p.ic * 1e3) - sy;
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
  if (!showClamped && pts.length !== shown.length) {
    msg += ` - ${pts.length - shown.length} clamped point(s) hidden`;
  }
  note('chartnote', msg);
}

function showReadout(p) {
  const r = $('readout');
  if (!p) { r.innerHTML = '&nbsp;'; return; }
  const beta = (p.ib !== 0) ? (p.ic / p.ib) : NaN;
  r.textContent =
    `seq ${p.seq}  curve ${p.c}  Vbe_cmd ${p.vbe_cmd.toFixed(4)} V` +
    `   Vbe ${p.vbe.toFixed(5)} V   Ib ${(p.ib * 1e6).toFixed(3)} uA` +
    `   Vce ${p.vce.toFixed(5)} V   Ic ${(p.ic * 1e3).toFixed(5)} mA` +
    (isFinite(beta) ? `   Ic/Ib ${beta.toFixed(1)}` : '   Ic/Ib n/a') +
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
  draw();
  extendPoints();
}

async function refreshRunList() {
  try {
    const d = await getJson('/api/runs');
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

async function poll() {
  try {
    const s = await getJson('/api/status');
    state.pollMs = s.poll_ms || state.pollMs;
    state.liveRunId = s.sweep.run_id || 0;

    const p = s.sweep;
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

    // Follow the live run while following, so starting a sweep draws itself
    // without anyone touching the selector.
    if (state.following && state.liveRunId && state.liveRunId !== state.runId) {
      selectRun(state.liveRunId);
      refreshRunList();
    } else if (p.running) {
      extendPoints();
    }

    const o = s.ota;
    if (o && o.pending_confirm) {
      const btn = $('btn-confirm');
      if (btn) {
        btn.textContent =
          `Confirm firmware (${Math.round(o.confirm_remaining_ms / 1000)} s left)`;
      }
    }

    await refreshSlots(s);
  } catch (e) {
    $('progress').textContent = 'status unavailable: ' + e.message;
  } finally {
    clearTimeout(state.timer);
    state.timer = setTimeout(poll, Math.max(1000, state.pollMs));
  }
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
        s.cal_ok ? 'ok' : 'FAIL 0x' + (s.selfcheck || 0).toString(16),
        s.valid ? s.v.toFixed(5) : '-',
        s.valid ? (s.i * 1e6).toFixed(3) + ' uA' : '-',
        s.valid ? String(s.vcode) : '-',
        s.valid ? String(s.icode) : '-',
        s.owned ? 'sweep' : 'free',
      ];
      cells.forEach((c, i) => {
        const td = document.createElement('td');
        td.textContent = c;
        if (i >= 2) td.className = 'mono';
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

function planParams() {
  return {
    token: token(),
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
    slot_base: $('f-slotb').value.trim(),
    slot_coll: $('f-slotc').value.trim(),
    order: $('f-order').value,
  };
}

function wire() {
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
      note('sweepnote', `a sweep is already running (run ${r.data.run_id})`, 'bad');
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

  $('btn-safe').addEventListener('click', async () => {
    const r = await post('/api/smu/safe', { token: token() });
    note('sweepnote', r.ok ? 'outputs safe' : 'safe failed: HTTP ' + r.status,
         r.ok ? '' : 'bad');
  });

  const confirmBtn = $('btn-confirm');
  if (confirmBtn) {
    confirmBtn.addEventListener('click', async () => {
      const r = await post('/api/ota/confirm', { token: token() });
      confirmBtn.textContent = (r.ok && r.data && r.data.confirmed)
        ? 'Firmware confirmed' : 'Confirm failed - check the token';
    });
  }

  $('btn-csv').addEventListener('click', () => {
    if (!state.runId) return;
    window.location = `/api/run?id=${state.runId}&fmt=csv`;
  });

  $('sel-run').addEventListener('change', (ev) => {
    const v = ev.target.value;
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
}

wire();
tokenInit();
draw();
refreshRunList();
poll();
