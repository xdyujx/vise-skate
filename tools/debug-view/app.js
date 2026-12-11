// vise-skate debug view: replays / follows bin\vise.log ([skate] lines) and plugins\skate\skatev-runtime.log
// on one time axis, to find stutter causes. No build step: open index.html in Chrome / Edge.
// While following, the newest session's numbers come from plugins\skate\skate-stats.jsonl (one record a second from
// the plugin, parseStat below); the logs still give the events, the raw lines and every older session.
//
// Time axis = seconds since the runtime started (skatev-runtime.log "[  12.345]" stamps). vise.log has no per-line
// time, so its lines are placed by anchors: the plugin's "runtime ... loaded: ABI" line = runtime t 0, and each
// "[skate] host world push N" = the runtime's "host world: generation N" (same N, same triangle count in practice).
// Lines between anchors are interpolated by line number, lines after the last one use the average line rate.
// skatev-runtime.log is appended across runs (one "SkateVRuntime ABI" header per runtime load); vise.log is rewritten
// each game start, with one "runtime ... loaded" per load (plugin hot reload = new load). The newest K runtime
// sessions pair with the K loads in vise.log.
'use strict';

// ---- parser table: add a line format here (src 'vl' = vise.log [skate] body, 'rt' = runtime body) ----
const MARK = 160;  // marker events keep this much text (everything else keeps numbers only)
const RULES = [
  { src: 'rt', k: 'gen', re: /^host world: generation (\d+), (\d+) triangles/, f: m => ({ gen: +m[1], tris: +m[2] }) },
  { src: 'rt', k: 'rtperf', re: /^perf [\d.]+s: \d+ ticks \(([\d.]+)\/s, period [\d.]+ms\) tick avg ([\d.]+)ms max ([\d.]+)ms.*?install max ([\d.]+)ms/,
    f: m => ({ tps: +m[1], tickAvg: +m[2], tickMax: +m[3], installMax: +m[4] }) },
  { src: 'rt', k: 'csrc', re: /^collision source around .*?host world generation (\d+): (\d+) of \d+ triangles.*?built (\d+) ms/,
    f: m => ({ gen: +m[1], tris: +m[2], built: +m[3] }) },
  { src: 'rt', k: 'stream', re: /^collision streamed around \([-\d]+, [-\d]+\)( while inactive)?: (\d+) triangles, (\d+) rails, (\d+)ms after/,
    f: m => ({ inactive: !!m[1], tris: +m[2], rails: +m[3], lat: +m[4] }) },
  { src: 'rt', k: 'lsb', re: /^live static bounds: area around \([-\d]+, [-\d]+\): (\d+) pieces \((\d+) failed, (\d+) stale.*?\), (\d+) live triangles \+ (\d+) host \(non-tile\) \+ (\d+) tile triangles kept \((\d+) dropped.*?walk (\d+) ms, built (\d+) ms/,
    f: m => ({ pieces: +m[1], failed: +m[2], stale: +m[3], live: +m[4], host: +m[5], tile: +m[6], dropped: +m[7], walk: +m[8], built: +m[9] }) },
  { src: 'rt', k: 'lsbask', re: /^live static bounds: rebuild asked: (.*)/, mark: true },
  { src: 'rt', k: 'bail', re: /^bail tick=/, mark: true },
  { src: 'rt', k: 'lifecycle', re: /^lifecycle (\w+) -> (\w+)/, mark: true },
  { src: 'vl', k: 'push', re: /^host world push (\d+) \(([^)]+)\).*?sv_set_host_world\((\d+) triangles = (\d+) heightfield.*?\+ (\d+) fine \+ (\d+) baked .*?\+ (\d+) walls \+ (\d+) rails/,
    f: m => ({ gen: +m[1], why: m[2], tris: +m[3], hf: +m[4], fine: +m[5], baked: +m[6], walls: +m[7], rails: +m[8] }) },
  { src: 'vl', k: 'lean', re: /^lean \(5 s\): (\d+) ticks \(game frames since the last tick: 0 in (\d+), 2\+ in (\d+)\); pose tick (\d+) us avg \/ (\d+) max/,
    f: m => ({ ticks: +m[1], zero: +m[2], skip: +m[3], skipPct: +m[1] ? 100 * m[3] / m[1] : 0, poseAvg: +m[4], poseMax: +m[5] }) },
  { src: 'vl', k: 'perf', re: /^perf: 1 s \(([a-z ]+)\): game frame avg ([\d.]+) ms \(\d+ fps\), max ([\d.]+) ms .*?tick interval avg ([\d.]+) ms \(\d+ fps\), max ([\d.]+) ms \| our tick avg (\d+) us, max (\d+) us/,
    f: m => ({ riding: m[1] === 'riding', frameAvg: +m[2], frameMax: +m[3], gapAvg: +m[4], gapMax: +m[5], ourAvg: +m[6], ourMax: +m[7] }) },
  { src: 'vl', k: 'rails1s', re: /^rails: 1 s: (\d+) of (\d+) rails in range \(map rails (\d+), (\d+) capped\) -> (\d+) emitted \((\d+) tris\)/,
    f: m => ({ inRange: +m[1], total: +m[2], map: +m[3], capped: +m[4], emitted: +m[5], tris: +m[6] }) },
  { src: 'vl', k: 'railsnear', re: /^rails: (\d+) of (\d+) rails within ([\d.]+) m of/, f: m => ({ near: +m[1], total: +m[2], r: +m[3] }) },
  { src: 'vl', k: 'propsrails', re: /props scan \d+ .*?-> (\d+) live rails added, (\d+) dropped/, mark: true, f: m => ({ added: +m[1], dropped: +m[2] }) },
  { src: 'vl', k: 'wcache', re: /^wcache: \[1 s\] tiles (\d+) loaded \((\d+) pending, (\d+) absent, (\d+) bad\), (\d+) pushed = (\d+) triangles/,
    f: m => ({ loaded: +m[1], pending: +m[2], absent: +m[3], bad: +m[4], pushed: +m[5], tris: +m[6] }) },
  { src: 'vl', k: 'mover', re: /^dynamic: mover #(\d+) (\S+) (STARTS MOVING|moving|STOPPED) /,
    f: (m, b) => { const h = /hinge bone \d+ at ([-\d.]+) deg/.exec(b); return { id: +m[1], name: m[2], state: m[3], hinge: h ? +h[1] : null }; } },
  { src: 'vl', k: 'fragment', re: /^dynamic: fragment (\S+) #(\d+)/, f: m => ({ name: m[1], id: +m[2] }) },
  { src: 'vl', k: 'objdrop', re: /^dynamic: object #(\d+) (\S+) .*? dropped:/, f: m => ({ id: +m[1], name: m[2] }) },
  { src: 'vl', k: 'hit', re: /^dynamic: hit: (\w+)/, f: m => ({ what: m[1] }) },
  { src: 'vl', k: 'impulse', re: /^dynamic: impulse: (\w+)/, f: m => ({ what: m[1] }) },
  { src: 'vl', k: 'dyn1s', re: /^dynamic: 1 s: (\d+) list reads \(game listed (\d+) vehicles, (\d+) peds.*?\), (\d+) tracked \| sent (\d+) times, avg ([\d.]+) bodies/,
    f: m => ({ reads: +m[1], veh: +m[2], peds: +m[3], tracked: +m[4], sends: +m[5], bodies: +m[6] }) },
  { src: 'vl', k: 'exact1s', re: /^dynamic: 1 s exact: avg ([\d.]+) bodies .*?\(([\d.]+) triangles\), ([\d.]+) props \(object scan listed (\d+)\)/,
    f: m => ({ bodies: +m[1], tris: +m[2], props: +m[3], listed: +m[4] }) },
  { src: 'vl', k: 'objscan', re: /object scan (\d+) at .*?: (\d+) entities, (\d+) become bodies/, mark: true, f: m => ({ entities: +m[2], bodies: +m[3] }) },
  { src: 'vl', k: 'fine', re: /^fine: pass done in (\d+) ms \/ (\d+) ticks/, f: m => ({ ms: +m[1], ticks: +m[2] }) },
  { src: 'vl', k: 'transition', re: /^transition: (start|stop): worst tick ([\d.]+) ms.*?worst gap before a tick ([\d.]+) ms/, mark: true,
    f: m => ({ worst: +m[2], gap: +m[3] }) },
  // a fall and its reset are one line (the respawn is the reset); positions optional so older line formats still count
  { src: 'vl', k: 'safeguard', re: /^safeguard: fell through(?: at \(([-\d.]+), ([-\d.]+), ([-\d.]+)\))?(?:.*?respawn at \(([-\d.]+), ([-\d.]+), ([-\d.]+)\))?/, mark: true,
    f: m => ({ pos: m[1] && [+m[1], +m[2], +m[3]], to: m[4] && [+m[4], +m[5], +m[6]] }) },
  { src: 'vl', k: 'bailp', re: /^bail \(/, mark: true },
  { src: 'vl', k: 'release', re: /^release \(/, mark: true },
  { src: 'vl', k: 'hold', re: /^hold \(/, mark: true },
  { src: 'vl', k: 'start', re: /^start \(/, mark: true },
  { src: 'vl', k: 'teleport', re: /teleport/, mark: true },
];
const RULES_BY = { vl: RULES.filter(r => r.src === 'vl'), rt: RULES.filter(r => r.src === 'rt') };
const MARKS = new Set(RULES.filter(r => r.mark).map(r => r.k));

// ---- live stats: plugins\skate\skate-stats.jsonl, one record a second written by the plugin (src/stats.cpp) ----
// A record becomes events of the kinds the log rules make, so the charts and panels are shared. It carries the runtime
// log's clock (sk.rt), so it sits on the same axis as the logs. The file holds the newest session only; while it has
// records, the log lines of these kinds are left out of that session's view (they would be the same numbers twice).
const STAT_KINDS = new Set(['perf', 'lean', 'rtperf', 'gen', 'push', 'lsb', 'csrc', 'stream', 'rails1s', 'dyn1s', 'exact1s']);
function parseStat(S, line, n) {
  let r;
  try { r = JSON.parse(line); } catch { return; }
  const k = r.sk, p = r.push || {}, t = k ? k.rt : r.t;
  // the runtime was recreated (recovery): its log clock restarted, and the logs show that as a new session
  if (k && k.rt < S.lastRt) S.ev.length = 0;
  if (k) S.lastRt = k.rt;
  const add = (kind, o) => { o.k = kind; o.n = n; o.t = t; S.ev.push(o); };
  add('perf', { riding: !!r.riding, frameAvg: r.frame_avg, frameMax: r.frame_max, gapAvg: r.gap_avg, gapMax: r.gap_max,
    ourAvg: r.tick_avg_us, ourMax: r.tick_max_us, statsUs: r.stats_us });
  if (r.riding) add('lean', { ticks: r.ticks, skip: r.skip, skipPct: r.ticks ? 100 * r.skip / r.ticks : 0 });
  if (p.sent) add('push', { gen: p.gen, why: p.why, tris: p.tris, hf: p.hf, fine: p.fine, baked: p.baked, walls: p.walls, rails: p.rails });
  if (k) {
    add('rtperf', { tickAvg: k.step_avg, tickMax: k.step_max, installMax: k.install_max });
    add('gen', { gen: k.gen, tris: k.world_tris });
    if (k.builds) add('lsb', { pieces: k.pieces, failed: k.failed, stale: k.stale, live: k.live_tris, host: k.host_tris,
      tile: k.tile_tris, walk: k.walk_ms, built: k.build_ms });
    if (k.installs) add('stream', { count: k.installs, tris: k.stream_tris, rails: k.stream_rails });
  }
  if (r.rails) add('rails1s', { inRange: r.rails.in_range, total: r.rails.total, emitted: r.rails.emitted, tris: r.rails.tris });
  const d = r.dyn;
  if (d) {
    add('dyn1s', { reads: d.scans, veh: d.veh, peds: d.peds, tracked: d.tracked, bodies: d.bodies });
    add('exact1s', { props: d.props, listed: d.listed });
    add('movers1s', { reads: d.mreads, lost: d.mlost, scans: d.oscans, failed: d.ofail, usAvg: d.us_avg, usMax: d.us_max });
  }
}

// ---- parse state (numbers only; raw text is re-read from the file by byte offset on click) ----
function newSource() { return { offs: [], times: [], n: 0, groups: [], ev: [] }; }  // groups = runtime sessions / vise.log loads
function newState() { return { vl: newSource(), rt: newSource(), st: newSource() }; }

// bytes: a Uint8Array that ends right after a '\n'; base: its byte offset in the file
function ingest(st, src, bytes, base) {
  const S = st[src], text = new TextDecoder().decode(bytes);
  let pos = 0;
  const lines = text.split('\n'); lines.pop();
  for (const raw of lines) {
    S.offs[S.n] = base + pos;
    pos = bytes.indexOf(10, pos) + 1;  // UTF-8 never has 0x0A inside a character, so the k-th '\n' lines up
    const line = raw.endsWith('\r') ? raw.slice(0, -1) : raw;
    parseLine(S, src, line, S.n++);
  }
  S.offs[S.n] = base + pos;  // end of the last line
}

function parseLine(S, src, line, n) {
  let body, t;
  if (src === 'st') return parseStat(S, line, n);
  if (src === 'rt') {
    const m = /^\[\s*([\d.]+)\] (.*)$/.exec(line);
    if (!m) { S.times[n] = S.times[n - 1] || 0; return; }
    t = +m[1]; body = m[2]; S.times[n] = t;
    if (body.startsWith('SkateVRuntime ABI')) S.groups.push({ line: n, gen: [], tMax: 0 });
    const g = S.groups[S.groups.length - 1];
    if (!g) return;
    if (t > g.tMax) g.tMax = t;
  } else {
    const m = /^\[\w+\] \[skate\] (?:\[skate\] )?(.*)$/.exec(line);
    if (!m) return;
    body = m[1];
    if (/^runtime .*SkateVRuntime\.dll loaded/.test(body)) { S.groups.push({ line: n, anchors: [] }); return; }
  }
  let gi = S.groups.length - 1;
  for (const r of RULES_BY[src]) {
    const m = r.re.exec(body);
    if (!m) continue;
    // shortcut: a vise.log without its "runtime ... loaded" line (the vodka 15:13 run lost its head) becomes one load
    // from its first event; a load line that comes later still starts a second one
    if (gi < 0 && src === 'vl') { S.groups.push({ line: 0, anchors: [] }); gi = 0; }
    const ev = r.f ? r.f(m, body) : {};
    ev.k = r.k; ev.n = n; ev.g = gi;
    if (src === 'rt') ev.t = t;
    if (r.mark) ev.txt = body.slice(0, MARK);
    if (gi >= 0) S.ev.push(ev);
    if (r.k === 'gen' && gi >= 0) S.groups[gi].gen[ev.gen] = t;
    if (r.k === 'push' && gi >= 0) S.groups[gi].anchors.push({ n, gen: ev.gen });
    break;
  }
}

// ---- views: one runtime session (+ its vise.log load) on one time axis ----
function views(st) {
  const R = st.rt.groups.length, K = st.vl.groups.length, out = [];
  for (let k = 0; k < K - R; k++) out.push({ rt: -1, vl: k });
  for (let r = 0; r < R; r++) out.push({ rt: r, vl: r - (R - K) >= 0 ? r - (R - K) : -1 });
  if (!out.length && st.st.ev.length) out.push({ rt: -1, vl: -1 });  // a stats file alone
  return out;
}

// anchors (vise.log line -> runtime t) for one view, plus a time function
function timeline(st, v) {
  const L = v.vl >= 0 ? st.vl.groups[v.vl] : null, R = v.rt >= 0 ? st.rt.groups[v.rt] : null;
  const a = [];
  if (L) {
    a.push({ n: L.line, t: 0 });
    for (const x of L.anchors) {
      const t = R && R.gen[x.gen];
      if (t !== undefined && t >= a[a.length - 1].t) a.push({ n: x.n, t });
    }
  }
  const last = a[a.length - 1];
  // s per line past the last anchor: this load's own rate once it spans 30 s, else the rate of all paired loads
  const rate = last && last.t - a[0].t >= 30 ? (last.t - a[0].t) / (last.n - a[0].n) : pooledRate(st);
  const tMax = Math.max(R ? R.tMax : 0, last ? last.t : 0);
  const at = n => {
    if (!a.length) return 0;
    if (n >= last.n) return last.t + (n - last.n) * rate;
    let lo = 0, hi = a.length - 1;
    while (hi - lo > 1) { const mid = (lo + hi) >> 1; if (a[mid].n <= n) lo = mid; else hi = mid; }
    const p = a[lo], q = a[hi];
    return q.n === p.n ? p.t : p.t + (q.t - p.t) * (n - p.n) / (q.n - p.n);
  };
  return { anchors: a, at, tMax, L, R };
}

function pooledRate(st) {
  const R = st.rt.groups.length, K = st.vl.groups.length;
  let dt = 0, dn = 0;
  st.vl.groups.forEach((L, k) => {
    const rs = st.rt.groups[k + R - K], x = L.anchors[L.anchors.length - 1];
    const t = rs && x && rs.gen[x.gen];
    if (t > 0) { dt += t; dn += x.n - L.line; }
  });
  return dn ? dt / dn : 0.02;
}

// events of one view, by kind, sorted by time
function collect(st, v) {
  const tl = timeline(st, v), by = {};
  const add = e => (by[e.k] || (by[e.k] = [])).push(e);
  // live stats belong to the newest session; there they replace the log lines of the same kinds
  const live = st.st.ev.length > 0 && v.rt === st.rt.groups.length - 1 && v.vl === st.vl.groups.length - 1;
  const keep = e => !live || !STAT_KINDS.has(e.k);
  if (v.rt >= 0) for (const e of st.rt.ev) if (e.g === v.rt && keep(e)) add(e);
  if (v.vl >= 0) for (const e of st.vl.ev) if (e.g === v.vl && keep(e)) { e.t = tl.at(e.n); add(e); }
  if (live) {
    st.st.ev.forEach(add);
    for (const k in by) by[k].sort((a, b) => a.t - b.t);  // the clock changes from t to sk.rt once the runtime is up
  }
  let tEnd = tl.tMax;
  for (const k in by) { const l = by[k]; if (l.length && l[l.length - 1].t > tEnd) tEnd = l[l.length - 1].t; }
  return { by, tl, tEnd, live };
}

const lastAt = (list, t) => {  // last event with e.t <= t
  if (!list || !list.length || list[0].t > t) return null;
  let lo = 0, hi = list.length;
  while (hi - lo > 1) { const mid = (lo + hi) >> 1; if (list[mid].t <= t) lo = mid; else hi = mid; }
  return list[lo];
};
const countIn = (list, t0, t1) => (list || []).reduce((c, e) => c + (e.t > t0 && e.t <= t1), 0);

// line range [a, b) of a source whose times fall in [t0, t1)
function lineRange(st, src, view, tl, t0, t1) {
  const S = st[src];
  let lo, hi, time;
  if (src === 'rt') {
    if (view.rt < 0) return null;
    lo = S.groups[view.rt].line; hi = view.rt + 1 < S.groups.length ? S.groups[view.rt + 1].line : S.n;
    time = n => S.times[n];
  } else {
    if (view.vl < 0) return null;
    lo = S.groups[view.vl].line; hi = view.vl + 1 < S.groups.length ? S.groups[view.vl + 1].line : S.n;
    time = tl.at;
  }
  const first = t => { let a = lo, b = hi; while (a < b) { const m = (a + b) >> 1; if (time(m) < t) a = m + 1; else b = m; } return a; };
  return [first(t0), first(t1)];
}

// ---- self-test (browser: ?selftest; node: node app.js --selftest) ----
function selftest(sample) {
  const st = newState(), enc = new TextEncoder(), out = [];
  ingest(st, 'vl', enc.encode(sample.vise), 0);
  ingest(st, 'rt', enc.encode(sample.runtime), 0);
  const vs = views(st), v = vs[vs.length - 1], c = collect(st, v), x = sample.expect;
  const check = (name, got, want) => out.push({ name, got, want, ok: got === want });
  check('runtime sessions', st.rt.groups.length, x.rtSessions);
  check('vise.log loads', st.vl.groups.length, x.viseLoads);
  for (const k in x) if (!['rtSessions', 'viseLoads'].includes(k)) check('events ' + k, (c.by[k] || []).length, x[k]);
  const p = c.by.push || [], lean = (c.by.lean || [])[0];
  check('push 1 at generation 1 time', p[0] && p[0].t, 10);
  check('push 2 at generation 2 time', p[1] && p[1].t, 20);
  const fall = (c.by.safeguard || [])[0];
  check('fall marker: fall and reset positions', fall && fall.pos.join() + '>' + fall.to.join(), '1,2,3>4,5,6.5');
  check('line between push 1 and 2 interpolated', !!lean && lean.t > 10 && lean.t < 20, true);
  const r = lineRange(st, 'rt', v, c.tl, 12, 13);
  check('runtime raw lines in second 12', r && r[1] - r[0], 1);
  check('byte offsets end at file size', st.vl.offs[st.vl.n], enc.encode(sample.vise).length);
  // live stats: the records replace the log lines of their kinds and sit on the runtime clock
  ingest(st, 'st', enc.encode(sample.stats), 0);
  const s = collect(st, v), n = k => (s.by[k] || []).length;
  check('stats: view is live', s.live, true);
  check('stats: perf from the 3 records, not the log line', n('perf'), 3);
  check('stats: skipped frames from riding records', s.by.lean.reduce((a, e) => a + e.skip, 0), 3);
  check('stats: push only when one was sent', n('push'), 1);
  check('stats: record at the runtime clock', s.by.rtperf[0].t, 12.5);
  check('stats: record without the runtime at its own clock', s.by.perf[0].t, 1);
  check('stats: rebuild installed', s.by.stream[0].rails, 1612);
  check('stats: movers', s.by.movers1s[0].reads, 7);
  check('stats: log-only kinds stay', n('mover'), 3);
  check('stats: an older session stays log-only', collect(st, vs[0]).live, false);
  const before = st.st.ev.length, again = sample.stats.split('\n')[1].replace('"rt":12.500', '"rt":2.000') + '\n';
  ingest(st, 'st', enc.encode(again), 0);
  check('stats: runtime clock going back drops the old records', st.st.ev.length < before && st.st.ev[0].t, 2);
  return out;
}

if (typeof module !== 'undefined') {
  module.exports = { RULES, newState, ingest, views, collect, lineRange, selftest };
  if (require.main === module) {
    const fs = require('fs'), path = require('path');
    if (process.argv[2] === '--selftest') {
      const res = selftest(require('./sample/sample.js'));
      for (const r of res) console.log((r.ok ? 'PASS ' : 'FAIL ') + r.name + ': ' + r.got + (r.ok ? '' : ' (want ' + r.want + ')'));
      process.exit(res.every(r => r.ok) ? 0 : 1);
    }
    // node app.js <vise.log> <skatev-runtime.log>: parse and print counts per kind for the newest view
    const st = newState();
    const [vl, rt] = process.argv.slice(2);
    const t0 = Date.now();
    if (vl) ingest(st, 'vl', fs.readFileSync(vl), 0);
    if (rt) ingest(st, 'rt', fs.readFileSync(rt), 0);
    const vs = views(st);
    console.log(`parsed in ${Date.now() - t0} ms: vise.log ${st.vl.n} lines, ${st.vl.groups.length} loads, ${st.vl.ev.length} events; ` +
      `runtime ${st.rt.n} lines, ${st.rt.groups.length} sessions, ${st.rt.ev.length} events; ${vs.length} views`);
    const all = {};
    for (const e of st.vl.ev.concat(st.rt.ev)) all[e.k] = (all[e.k] || 0) + 1;
    console.log('all events by kind:', JSON.stringify(all));
    for (const v of vs.slice(-4)) {
      const c = collect(st, v), cnt = {};
      for (const k in c.by) cnt[k] = c.by[k].length;
      console.log(`view rt#${v.rt} vl#${v.vl}: ${c.tEnd.toFixed(1)} s, ${c.tl.anchors.length} anchors: ${JSON.stringify(cnt)}`);
    }
  }
}

// =====================================================================================================
// Browser UI
// =====================================================================================================
if (typeof document !== 'undefined') (() => {
  const $ = id => document.getElementById(id);
  const PAL = ['#4e79a7', '#f28e2b', '#e15759', '#76b7b2', '#59a14f', '#edc948', '#b07aa1', '#ff9da7', '#9c755f', '#bab0ac'];
  const CHUNK = 8 << 20;
  const NAMES = { vl: 'vise.log', rt: 'plugins/skate/skatev-runtime.log', st: 'plugins/skate/skate-stats.jsonl' };
  let st = newState(), files = { vl: null, rt: null, st: null }, follow = null, view = null, data = null, scrub = 0, pinned = false;
  let viewKey = 'latest', dirty = true;

  // ---- reading ----
  async function readInto(src, blob, from) {  // parse [from, size) up to the last '\n'; returns the new offset
    let off = from;
    while (off < blob.size) {
      const buf = new Uint8Array(await blob.slice(off, Math.min(blob.size, off + CHUNK)).arrayBuffer());
      const end = buf.lastIndexOf(10) + 1;
      if (end === 0) { if (off + buf.length < blob.size) throw new Error('line over 8 MB'); break; }
      ingest(st, src, buf.subarray(0, end), off);
      off += end; dirty = true;
      $('status').textContent = `reading ${NAMES[src]}: ${(off / 1048576).toFixed(1)} / ${(blob.size / 1048576).toFixed(1)} MB`;
      await new Promise(r => setTimeout(r));  // keep the page responsive on big logs
    }
    return off;
  }

  async function openFiles(list) {
    stopFollow(); st = newState(); files = { vl: null, rt: null, st: null };
    for (const f of list) {
      const head = await f.slice(0, 64).text();
      const src = head.startsWith('{') ? 'st' : /^\[\s*[\d.]+\] /.test(head) || /runtime/i.test(f.name) ? 'rt' : 'vl';
      files[src] = f;
      await readInto(src, f, 0);
    }
    $('badge').hidden = true;
    $('status').textContent = `loaded: ${st.vl.n + st.rt.n} lines`;
    render();
  }

  // ---- live follow (File System Access API) ----
  const idb = (mode, fn) => new Promise((res, rej) => {
    const o = indexedDB.open('skate-debug-view', 1);
    o.onupgradeneeded = () => o.result.createObjectStore('kv');
    o.onerror = () => rej(o.error);
    o.onsuccess = () => { const tx = o.result.transaction('kv', mode), q = fn(tx.objectStore('kv')); tx.oncomplete = () => res(q.result); tx.onerror = () => rej(tx.error); };
  });
  async function fileIn(dir, path) {
    const parts = path.split('/');
    for (const p of parts.slice(0, -1)) dir = await dir.getDirectoryHandle(p);
    return (await dir.getFileHandle(parts[parts.length - 1])).getFile();
  }
  async function startFollow(dir) {
    stopFollow();
    st = newState();
    follow = { dir, off: { vl: 0, rt: 0, st: 0 }, busy: false, timer: 0 };
    $('badge').hidden = false;
    await poll();
    follow.timer = setInterval(poll, 1000);
  }
  function stopFollow() { if (follow) clearInterval(follow.timer); follow = null; $('badge').hidden = true; }
  async function poll() {
    if (!follow || follow.busy) return;
    follow.busy = true;
    try {
      for (const src of ['vl', 'rt', 'st']) {
        let f;
        try { f = await fileIn(follow.dir, NAMES[src]); } catch { files[src] = null; continue; }  // not there (yet)
        files[src] = f;
        // shortcut: "shrank" is the only rewrite test; a rewrite that outgrows the old size within 1 s is missed
        if (f.size < follow.off[src]) { st[src] = newSource(); follow.off[src] = 0; dirty = true; }
        follow.off[src] = await readInto(src, f, follow.off[src]);
      }
      $('status').textContent = '';  // a good poll clears the startup "reading ..." text and an earlier error
    } catch (e) { $('status').textContent = 'follow error: ' + e.message; }
    follow.busy = false;
    if (dirty) render();
  }

  // ---- charts ----
  const scrubPlugin = { id: 'scrub', afterDatasetsDraw(c) {
    const x = c.scales.x.getPixelForValue(scrub), a = c.chartArea;
    if (x < a.left || x > a.right) return;
    c.ctx.save(); c.ctx.strokeStyle = '#e15759'; c.ctx.lineWidth = 1; c.ctx.beginPath();
    c.ctx.moveTo(x, a.top); c.ctx.lineTo(x, a.bottom); c.ctx.stroke(); c.ctx.restore();
  } };
  // one dashed orange line per fall-through + reset on every chart; hovering within 5 px shows time and positions
  const p3 = p => p ? `(${p.map(v => v.toFixed(1)).join(', ')})` : '?';
  const fallText = (e, i) => `fall #${i + 1} at ${e.t.toFixed(1)} s: fell at ${p3(e.pos)}, reset to ${p3(e.to)}`;
  const fallPlugin = { id: 'falls',
    afterDatasetsDraw(c) {
      const a = c.chartArea, ctx = c.ctx;
      ctx.save(); ctx.strokeStyle = '#f28e2b'; ctx.lineWidth = 1.5; ctx.setLineDash([4, 3]);
      for (const e of (data && data.by.safeguard) || []) {
        const x = c.scales.x.getPixelForValue(e.t);
        if (x < a.left || x > a.right) continue;
        ctx.beginPath(); ctx.moveTo(x, a.top); ctx.lineTo(x, a.bottom); ctx.stroke();
      }
      ctx.restore();
    },
    afterEvent(c, args) {  // native title tooltip: Chart.js tooltips are per dataset point, a marker has none
      if (args.event.type !== 'mousemove') return;
      const falls = (data && data.by.safeguard) || [];
      const i = falls.findIndex(e => Math.abs(c.scales.x.getPixelForValue(e.t) - args.event.x) <= 5);
      c.canvas.title = i < 0 ? '' : fallText(falls[i], i);
    } };
  // series: k = event kind, y = value, label, or group = split into one dataset per key
  const CHARTS = [
    { id: 'c-tick', title: 'Tick gap and Skate step (ms)', series: [
      { k: 'perf', label: 'tick interval max', y: e => e.gapMax },
      { k: 'perf', label: 'game frame max', y: e => e.frameMax },
      { k: 'perf', label: 'our tick max', y: e => e.ourMax / 1000 },
      { k: 'rtperf', label: 'Skate step max (runtime)', y: e => e.tickMax },
      { k: 'rtperf', label: 'Skate install max (runtime)', y: e => e.installMax },
      { k: 'lean', label: 'pose tick max (log only, 5 s)', y: e => e.poseMax / 1000 } ] },
    { id: 'c-skip', title: 'Skipped frames: ticks after 2+ game frames (% of ticks; live 1 s, logs 5 s windows)', series: [
      { k: 'lean', label: 'skipped %', y: e => e.skipPct } ] },
    { id: 'c-rebuild', title: 'Rebuild duration (ms)', type: 'bar', series: [
      { k: 'lsb', label: 'live static bounds built', y: e => e.built },
      { k: 'csrc', label: 'collision source built', y: e => e.built },
      { k: 'fine', label: 'fine pass', y: e => e.ms } ] },
    { id: 'c-push', title: 'Host world re-sends (triangles sent, by reason)', scatter: true, series: [
      { k: 'push', group: e => e.why, y: e => e.tris } ] },
    { id: 'c-rails', title: 'Rails (count)', series: [
      { k: 'stream', label: 'streamed (runtime, rails_runtime_verbose)', y: e => e.rails },
      { k: 'rails1s', label: 'in range (1 s)', y: e => e.inRange },
      { k: 'rails1s', label: 'emitted (1 s)', y: e => e.emitted } ] },
    { id: 'c-movers', title: 'Mover hinge angle (deg)', scatter: true, series: [
      { k: 'mover', group: e => '#' + e.id + ' ' + e.name, y: e => e.hinge } ] },
  ];
  const charts = {};
  function makeCharts() {
    if (typeof Chart === 'undefined') { $('status').textContent = 'Chart.js did not load (offline?): charts off'; return; }
    Chart.defaults.color = getComputedStyle(document.body).getPropertyValue('--fg-dim');
    Chart.defaults.borderColor = getComputedStyle(document.body).getPropertyValue('--grid');
    for (const c of CHARTS) {
      const box = document.createElement('section'); box.className = 'chart';
      const h = document.createElement('h3'); h.textContent = c.title;
      const cv = document.createElement('canvas'); cv.setAttribute('role', 'img'); cv.setAttribute('aria-label', c.title);
      box.append(h, cv); $('timelines').append(box);
      charts[c.id] = new Chart(cv, {
        type: c.type || (c.scatter ? 'scatter' : 'line'), data: { datasets: [] }, plugins: [scrubPlugin, fallPlugin],
        options: { animation: false, maintainAspectRatio: false, parsing: false, normalized: true,
          interaction: { mode: 'nearest', intersect: false },
          scales: { x: { type: 'linear', title: { display: true, text: 'runtime time (s)' } }, y: { beginAtZero: true } },
          plugins: { legend: { labels: { boxWidth: 10 } } },
          onClick: (evt, els, ch) => { const t = ch.scales.x.getValueForPixel(evt.x); setScrub(t); showRaw(Math.floor(t)); } },
      });
    }
  }
  function datasets(c, by) {
    const out = [];
    for (const s of c.series) {
      const list = by[s.k] || [];
      if (s.group) {
        const g = new Map();
        for (const e of list) { const y = s.y(e); if (y === null || y === undefined) continue; const key = s.group(e); (g.get(key) || g.set(key, []).get(key)).push({ x: e.t, y }); }
        for (const [label, pts] of g) out.push({ label, data: pts });
      } else out.push({ label: s.label, data: list.map(e => ({ x: e.t, y: s.y(e) })) });
    }
    out.forEach((d, i) => Object.assign(d, { borderColor: PAL[i % PAL.length], backgroundColor: PAL[i % PAL.length],
      pointRadius: c.scatter ? 3 : 0, borderWidth: 1.5, barThickness: 3 }));
    return out;
  }

  // ---- render ----
  function render() {
    dirty = false;
    const vs = views(st), sel = $('session');
    const want = viewKey === 'latest' ? vs[vs.length - 1] : vs.find(v => v.rt + ':' + v.vl === viewKey) || vs[vs.length - 1];
    sel.textContent = '';
    sel.append(new Option('latest session (follows new ones)', 'latest'));
    vs.slice().reverse().forEach((v, i) => {
      const R = v.rt >= 0 ? st.rt.groups[v.rt] : null;
      sel.append(new Option(`runtime session ${v.rt >= 0 ? v.rt + 1 : '-'}${R ? ', ' + R.tMax.toFixed(0) + ' s' : ''}${v.vl >= 0 ? ' + vise.log load ' + (v.vl + 1) : ''}`, v.rt + ':' + v.vl));
    });
    sel.value = viewKey;
    view = want;
    if (!view) { $('status').textContent = 'no data yet'; return; }
    data = collect(st, view);
    const slider = $('scrub');
    slider.max = Math.ceil(data.tEnd);
    if (!pinned) scrub = data.tEnd;  // follow the end until the user scrubs
    slider.value = scrub;
    for (const c of CHARTS) {
      const ch = charts[c.id];
      if (!ch) continue;
      ch.data.datasets = datasets(c, data.by);
      ch.options.scales.x.min = 0; ch.options.scales.x.max = Math.ceil(data.tEnd) || 1;
      ch.update('none');
    }
    renderState();
  }

  function setScrub(t) { scrub = Math.max(0, t); pinned = scrub < data.tEnd - 1; $('scrub').value = scrub; for (const id in charts) charts[id].draw(); renderState(); }

  function kv(el, title, rows) {  // rows: [label, value]; textContent only
    const box = $(el); box.textContent = '';
    const h = document.createElement('h3'); h.textContent = title; box.append(h);
    const tb = document.createElement('table');
    for (const [a, b] of rows) { const tr = tb.insertRow(); tr.insertCell().textContent = a; tr.insertCell().textContent = b ?? '-'; }
    box.append(tb);
  }
  const fmt = n => n === undefined || n === null ? '-' : Math.round(n).toLocaleString();
  const ago = e => e ? ` (${(scrub - e.t).toFixed(1)} s ago)` : '';

  function renderState() {
    const b = data.by, t = scrub;
    $('scrub-t').textContent = t.toFixed(1) + ' s';
    // KPIs
    const lean = b.lean || [], sumT = lean.reduce((a, e) => a + e.ticks, 0), sumS = lean.reduce((a, e) => a + e.skip, 0);
    // rebuilds = areas installed (lsb and csrc lines describe the same build: counted only when nothing better is there)
    const rebuilds = (b.stream || []).reduce((a, e) => a + (e.count || 1), 0) || (b.lsb || []).length || (b.csrc || []).length;
    const gen = lastAt(b.gen, t), pf = lastAt(b.perf, t);
    const mv = movers(t), active = [...mv.values()].filter(m => m.state !== 'STOPPED').length;
    const kpi = [['Skipped frames', sumT ? (100 * sumS / sumT).toFixed(1) + ' %' : 'no riding ticks'],
      ['Our tick avg / max (us)', pf ? `${fmt(pf.ourAvg)} / ${fmt(pf.ourMax)}` : 'Perf profile off'],
      ['Stats cost (us per second)', pf && pf.statsUs !== undefined ? pf.statsUs.toFixed(1) : '-'],
      ['Rebuilds / min', data.tEnd ? (rebuilds / (data.tEnd / 60)).toFixed(1) : '-'],
      ['Host world triangles', gen ? fmt(gen.tris) : '-'], ['Movers active', String(active)],
      ['Falls / resets (orange lines)', String((b.safeguard || []).length)],
      ['Source', data.live ? 'live stats' : 'logs']];
    $('kpis').textContent = '';
    for (const [a, v] of kpi) { const d = document.createElement('div'); d.className = 'kpi'; const s1 = document.createElement('span'); s1.textContent = a; const s2 = document.createElement('b'); s2.textContent = v; d.append(s2, s1); $('kpis').append(d); }
    // collision inventory
    const p = lastAt(b.push, t), l = lastAt(b.lsb, t), w = lastAt(b.wcache, t), s = lastAt(b.stream, t);
    kv('inv-collision', 'Collision inventory', [
      ['host world (runtime)', gen ? fmt(gen.tris) + ' tris, generation ' + gen.gen + ago(gen) : null],
      ['last push', p ? `#${p.gen} (${p.why}) ${fmt(p.tris)} tris${ago(p)}` : null],
      ['  baked / fine / heightfield', p ? `${fmt(p.baked)} / ${fmt(p.fine)} / ${fmt(p.hf)}` : null],
      ['  walls / rails', p ? `${fmt(p.walls)} / ${fmt(p.rails)}` : null],
      ['live map pieces', l ? `${l.pieces} in (${l.failed} failed, ${l.stale} stale)${ago(l)}` : null],
      ['  live / host / tile tris', l ? `${fmt(l.live)} / ${fmt(l.host)} / ${fmt(l.tile)}` : null],
      ['  dropped tris', l ? fmt(l.dropped) : null],
      ['tiles (wcache)', w ? `${w.loaded} loaded, ${w.pending} pending, ${w.absent} absent, ${w.pushed} pushed = ${fmt(w.tris)} tris` : null],
      ['last rebuild', l ? `walk ${fmt(l.walk)} ms, built ${fmt(l.built)} ms` : null],
      ['streamed', s ? `${fmt(s.tris)} tris, ${s.rails} rails${s.lat !== undefined ? `, ${s.lat} ms after request` : ''}${s.inactive ? ' (inactive)' : ''}${ago(s)}` : null],
    ]);
    const r = lastAt(b.rails1s, t), rn = lastAt(b.railsnear, t), pr = lastAt(b.propsrails, t);
    kv('inv-rails', 'Rails', [
      ['streamed (runtime)', s ? String(s.rails) : null],
      ['in range / total', r ? `${r.inRange} / ${r.total}${r.map !== undefined ? ` (map ${r.map}, capped ${r.capped})` : ''}` : null],
      ['emitted', r ? `${r.emitted} (${fmt(r.tris)} tris)` : null],
      ['found near', rn ? `${rn.near} of ${rn.total} within ${rn.r} m${ago(rn)}` : null],
      ['props scan', pr ? `+${pr.added} added, -${pr.dropped} dropped${ago(pr)}` : null],
      ['collision streams so far', String(countIn(b.stream, -1, t))],
    ]);
    const d = lastAt(b.dyn1s, t), x = lastAt(b.exact1s, t), m1 = lastAt(b.movers1s, t);
    const rows = [
      ['cars / peds listed', d ? `${d.veh} / ${d.peds} (${d.tracked} tracked, ${d.bodies} bodies, ${d.reads} list reads / s)` : 'needs log_verbose=1'],
      ['props', x ? `${x.props} (object scan listed ${x.listed})` : 'needs log_verbose=1'],
      ['prop scans / mover reads (per s)', m1 ? `${m1.scans} (${m1.failed} failed) / ${m1.reads} (${m1.lost} lost)` : 'live stats only'],
      ['cars / peds / props tick (us)', m1 ? `${fmt(m1.usAvg)} avg, ${fmt(m1.usMax)} max` : 'live stats only'],
      ['fragments / dropped (last 10 s)', `${countIn(b.fragment, t - 10, t)} / ${countIn(b.objdrop, t - 10, t)}`],
      ['hits / impulses (last 10 s)', `${countIn(b.hit, t - 10, t)} / ${countIn(b.impulse, t - 10, t)}`]];
    for (const [id, m] of mv) rows.push([`mover #${id} ${m.name}`, `${m.state}${m.hinge !== null ? ', hinge ' + m.hinge.toFixed(1) + ' deg' : ''}, ${m.lines} lines${ago(m)}`]);
    kv('inv-entities', 'Entities and movers', rows);
    // marker events near the scrub time
    const ul = $('events'); ul.textContent = '';
    const near = [];
    for (const k of MARKS) for (const e of b[k] || []) if (e.t >= t - 30 && e.t <= t + 5) near.push(e);
    near.sort((a, c) => a.t - c.t);
    for (const e of near.slice(-60)) {
      const li = document.createElement('li'); li.textContent = `${e.t.toFixed(1)} s  ${e.k}: ${e.txt}`;
      li.onclick = () => { setScrub(e.t); showRaw(Math.floor(e.t)); };
      ul.append(li);
    }
    if (!near.length) ul.append(Object.assign(document.createElement('li'), { textContent: 'no marked events in the 30 s before the scrub time' }));
  }

  function movers(t) {  // id -> state at time t
    const m = new Map();
    for (const e of data.by.mover || []) {
      if (e.t > t) break;
      const o = m.get(e.id) || { name: e.name, lines: 0 };
      Object.assign(o, { state: e.state, hinge: e.hinge, t: e.t, lines: o.lines + 1 });
      m.set(e.id, o);
    }
    return m;
  }

  async function showRaw(sec) {
    const out = $('raw'); out.textContent = '';
    $('raw-title').textContent = `Raw lines, second ${sec} to ${sec + 1}`;
    for (const src of ['vl', 'rt']) {
      const blob = files[src], rg = lineRange(st, src, view, data.tl, sec, sec + 1);
      const h = document.createElement('h4'); h.textContent = NAMES[src] + (src === 'vl' ? ' (times interpolated)' : '');
      const pre = document.createElement('pre');
      if (!blob || !rg || rg[0] >= rg[1]) pre.textContent = '(no lines)';
      else {
        const b = Math.min(rg[1], rg[0] + 400), S = st[src];
        const text = await blob.slice(S.offs[rg[0]], S.offs[b]).text();
        pre.textContent = (src === 'vl' ? text.split('\n').filter(x => x.includes('[skate]')).join('\n') : text) +
          (b < rg[1] ? `\n... ${rg[1] - b} more lines` : '');
      }
      out.append(h, pre);
    }
  }

  // ---- wiring ----
  $('open').onchange = e => openFiles([...e.target.files]);
  $('session').onchange = e => { viewKey = e.target.value; pinned = false; render(); };
  $('scrub').oninput = e => setScrub(+e.target.value);
  $('live').onclick = async () => {
    try { const dir = await showDirectoryPicker({ id: 'vise-bin', mode: 'read' }); await idb('readwrite', s => s.put(dir, 'dir')); startFollow(dir); }
    catch (e) { if (e.name !== 'AbortError') $('status').textContent = 'folder: ' + e.message; }
  };
  makeCharts();

  if (new URLSearchParams(location.search).has('selftest')) {
    const res = selftest(SAMPLE), ok = res.every(r => r.ok);
    const box = $('selftest'); box.hidden = false;
    box.textContent = `Self-test ${ok ? 'PASS' : 'FAIL'}: ` + res.map(r => `${r.ok ? 'ok' : 'FAIL'} ${r.name}=${r.got}`).join('; ');
    box.className = ok ? 'pass' : 'fail';
    const enc = new TextEncoder();
    ingest(st, 'vl', enc.encode(SAMPLE.vise), 0); ingest(st, 'rt', enc.encode(SAMPLE.runtime), 0);
    ingest(st, 'st', enc.encode(SAMPLE.stats), 0);
    files = { vl: new Blob([SAMPLE.vise]), rt: new Blob([SAMPLE.runtime]), st: null };
    render();
    return;
  }
  if (!('showDirectoryPicker' in window)) {
    $('live').disabled = true;
    $('status').textContent = 'Live follow needs Chrome or Edge (File System Access API). "Open log files" still replays.';
    return;
  }
  // the folder picked last time: follow it at once when Chrome still grants it, else one click (it needs a gesture)
  idb('readonly', s => s.get('dir')).then(async dir => {
    if (!dir) return;
    if ((await dir.queryPermission({ mode: 'read' })) === 'granted') return startFollow(dir);
    const b = $('resume'); b.hidden = false; b.textContent = 'Reconnect to ' + dir.name;
    b.onclick = async () => { if ((await dir.requestPermission({ mode: 'read' })) === 'granted') { b.hidden = true; startFollow(dir); } };
  }).catch(() => {});
})();
