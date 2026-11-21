// GENERATED, DO NOT EDIT - produced by tools/mkhtml.py
//
// Types for the JSON your /api/* handlers return, derived from the
// HtmlTpl registry. Ambient, so no import is needed: put
//   // @ts-check
// at the top of your .js and annotate a fetch result with
//   /** @type {ApiState} */

interface ApiState {
  build: string;
  free_bytes: number;
  host: string;
  link_note: string;
  link_up: number;
  ota_pending: number;
  points_done: number;
  points_total: number;
  run_id: number;
  slot_mask: number;
  slots: number;
  sweep_running: number;
  token_ok: number;
  uptime_s: number;
  verdict: string;
}
