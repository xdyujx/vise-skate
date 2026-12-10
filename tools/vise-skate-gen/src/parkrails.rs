//! `park-rails`: the ss_24 skate park's grind rails, prop rail templates and static prop placements
//! (generated/data/park_rails.bin + park_assets.json), a port of tools/gen/gen_skate_park_rails.py with the same bytes.
//! Method, data layout and constants: the Python docstring. Here the ymaps and the `vicerpf find` / `whatis` lookups are
//! read in memory (vicerpf-core); the meshes still come from `vicerpf convert` (same glb cache) and the runtime's rail
//! finder from skate_rail_census.exe (VISE_SKATE_CENSUS), as in the Python. Floats follow the Python's operation order
//! (pymath.rs: sum, hypot, dist, round, min / max ties); random.Random(1).sample is mirrored (MT19937).
//! Not written (the Python does): generated/include/park_rails_data.hpp and the names / drawables caches.

use crate::datafile::{write_file, Writer};
use crate::game::Game;
use crate::glb::{convert, Glb};
use crate::placement::glob;
use crate::pyjson::{dump, fl, s, J};
use crate::pymath::{py_dist, py_hypot, py_max, py_max_of, py_min, py_round_n, NeumaierSum};
use crate::Progress;
use anyhow::{bail, Context, Result};
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::hint::black_box;
use std::path::{Path, PathBuf};
use vicerpf_core::hash::name64;

type V = [f64; 3];
type Q = [f64; 4];

const SUBURBS: &str = "levels.rpf/levels/americas/map/environment/island_01/city/suburbs_south";
const NAMES: [&str; 9] = [
    "ss_24_ground_structure_01",
    "ss_24_ground_structure_01_a",
    "ss_24_ground_structure_01_b",
    "ss_24_ground_structure_01_c",
    "ss_24_ground_structure_01_d",
    "ss_24_ground_structure_01_e",
    "ss_24_ground_structure_01_f",
    "ss_24_ground_structure_01_railsa",
    "ss_24_ground_structure_01_railsb",
];
const PARK_BOUNDS: [f64; 4] = [-1018.0, -944.0, 44.0, 168.0];
const GRINDABLE: &str = r"bench|barrier_concrete|cement_block|breezeblock|_rail|railing|pipe_0|planter|ledge|kerb|curb|picnic|busstop|bollard|step";
const MAP_PATTERNS: [&str; 12] = [
    "*skate*", "*handrail*", "*kicker*", "*grind*", "*funbox*", "*halfpipe*", "*quarterpipe*", "prop_*bench*",
    "prop_*barrier_concrete*", "prop_*planter*", "prop_*fence_rail*", "ss_24_*",
];
const MIN_RAIL: f64 = 0.61;
const CLEARANCE: f64 = 0.46;
const MIN_DROP: f64 = 0.10;
const SIDE_OUT: f64 = 0.06;
const MAX_WIDTH: f64 = 0.30;
const INLIER: f64 = 0.05;
const STEP: f64 = 0.10;
const MAX_SLOPE: f64 = 0.7;
const PAIR_MIN: f64 = 0.02;
const PAIR_MAX: f64 = 0.32;
const PAIR_DZ: f64 = 0.04;
const PROP_MIN_HEIGHT: f64 = 0.15;

// ---- random.Random(1) of CPython: MT19937 seeded by init_by_array([1]), getrandbits, sample(pop, 2) ----
struct Mt {
    s: [u32; 624],
    i: usize,
}

impl Mt {
    fn py(seed: u32) -> Mt {
        let mut m = Mt { s: [0; 624], i: 624 };
        m.s[0] = 19650218;
        for i in 1..624 {
            m.s[i] = 1812433253u32.wrapping_mul(m.s[i - 1] ^ (m.s[i - 1] >> 30)).wrapping_add(i as u32);
        }
        let (mut i, key) = (1usize, [seed]);
        for j in 0..624usize {
            let k = j % key.len();
            m.s[i] = (m.s[i] ^ (m.s[i - 1] ^ (m.s[i - 1] >> 30)).wrapping_mul(1664525)).wrapping_add(key[k]).wrapping_add(k as u32);
            i += 1;
            if i >= 624 {
                m.s[0] = m.s[623];
                i = 1;
            }
        }
        for _ in 0..623 {
            m.s[i] = (m.s[i] ^ (m.s[i - 1] ^ (m.s[i - 1] >> 30)).wrapping_mul(1566083941)).wrapping_sub(i as u32);
            i += 1;
            if i >= 624 {
                m.s[0] = m.s[623];
                i = 1;
            }
        }
        m.s[0] = 0x8000_0000;
        m
    }
    fn u32(&mut self) -> u32 {
        if self.i >= 624 {
            for k in 0..624 {
                let y = (self.s[k] & 0x8000_0000) | (self.s[(k + 1) % 624] & 0x7fff_ffff);
                self.s[k] = self.s[(k + 397) % 624] ^ (y >> 1) ^ if y & 1 != 0 { 0x9908_b0df } else { 0 };
            }
            self.i = 0;
        }
        let mut y = self.s[self.i];
        self.i += 1;
        y ^= y >> 11;
        y ^= (y << 7) & 0x9d2c_5680;
        y ^= (y << 15) & 0xefc6_0000;
        y ^ (y >> 18)
    }
    /// _randbelow_with_getrandbits (n < 2^32).
    fn below(&mut self, n: usize) -> usize {
        let k = usize::BITS - n.leading_zeros();
        loop {
            let r = (self.u32() >> (32 - k)) as usize;
            if r < n {
                return r;
            }
        }
    }
    /// The indices `sample(population, 2)` picks.
    fn sample2(&mut self, n: usize) -> (usize, usize) {
        if n <= 21 {
            let mut pool: Vec<usize> = (0..n).collect();
            let j = self.below(n);
            let a = pool[j];
            pool[j] = pool[n - 1];
            (a, pool[self.below(n - 1)])
        } else {
            let a = self.below(n);
            let mut b = self.below(n);
            while b == a {
                b = self.below(n);
            }
            (a, b)
        }
    }
}

// ---- geometry ----
#[derive(Clone, PartialEq)]
struct Rail {
    src: String,
    a: V,
    b: V,
    w: f64,
    kind: u8,
}

fn qconj(q: Q) -> Q {
    [-q[0], -q[1], -q[2], q[3]]
}
fn qrot(q: Q, v: V) -> V {
    let [x, y, z, w] = q;
    let (cx, cy, cz) = (y * v[2] - z * v[1], z * v[0] - x * v[2], x * v[1] - y * v[0]);
    let (ccx, ccy, ccz) = (y * cz - z * cy, z * cx - x * cz, x * cy - y * cx);
    [v[0] + 2.0 * (w * cx + ccx), v[1] + 2.0 * (w * cy + ccy), v[2] + 2.0 * (w * cz + ccz)]
}
fn min2(a: f64, b: f64) -> f64 {
    if b < a {
        b
    } else {
        a
    }
}
fn lerp(a: V, b: V, s: usize, n: usize) -> V {
    [0, 1, 2].map(|c| a[c] + (b[c] - a[c]) * s as f64 / n as f64)
}
fn floor(x: f64) -> i64 {
    x.floor() as i64
}
fn cmpf(a: f64, b: f64) -> std::cmp::Ordering {
    a.partial_cmp(&b).unwrap_or(std::cmp::Ordering::Equal)
}
fn rkey(v: V, n: usize) -> [u64; 3] {
    v.map(|c| (py_round_n(c, n) + 0.0).to_bits()) // -0.0 == 0.0 as a Python dict / set key
}

struct TriGrid {
    tris: Vec<[V; 3]>,
    g: HashMap<(i64, i64), Vec<usize>>,
}

impl TriGrid {
    fn new(tris: Vec<[V; 3]>) -> TriGrid {
        let mut g: HashMap<(i64, i64), Vec<usize>> = HashMap::new();
        for (i, t) in tris.iter().enumerate() {
            let (x0, x1) = (min2(min2(t[0][0], t[1][0]), t[2][0]), py_max(py_max(t[0][0], t[1][0]), t[2][0]));
            let (y0, y1) = (min2(min2(t[0][1], t[1][1]), t[2][1]), py_max(py_max(t[0][1], t[1][1]), t[2][1]));
            for cx in floor(x0)..=floor(x1) {
                for cy in floor(y0)..=floor(y1) {
                    g.entry((cx, cy)).or_default().push(i);
                }
            }
        }
        TriGrid { tris, g }
    }
    /// z of every triangle crossing the vertical line at (x, y).
    fn vertical(&self, x: f64, y: f64) -> Vec<f64> {
        let mut out = Vec::new();
        for &i in self.g.get(&(floor(x), floor(y))).map_or(&[][..], |v| &v[..]) {
            let [a, b, c] = self.tris[i];
            let d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
            if d.abs() < 1e-12 {
                continue;
            }
            let l1 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / d;
            let l2 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / d;
            let l3 = 1.0 - l1 - l2;
            if min2(min2(l1, l2), l3) >= -1e-6 {
                out.push(l1 * a[2] + l2 * b[2] + l3 * c[2]);
            }
        }
        out
    }
}

/// Connected pieces of a primitive (shared vertices, positions equal at 1 cm), each with its long edges sampled every
/// 0.1 m, and whether it is a slab (a broad up-facing triangle).
fn components(verts: &[V], tris: &[[usize; 3]]) -> Vec<(Vec<V>, bool)> {
    let mut par: Vec<usize> = (0..verts.len()).collect();
    fn f(par: &mut [usize], mut a: usize) -> usize {
        while par[a] != a {
            par[a] = par[par[a]];
            a = par[a];
        }
        a
    }
    for t in tris {
        let r = f(&mut par, t[0]);
        let r1 = f(&mut par, t[1]);
        par[r1] = r;
        let (r2, r0) = (f(&mut par, t[2]), f(&mut par, t[0]));
        par[r2] = r0;
    }
    let mut seen: HashMap<[u64; 3], usize> = HashMap::new();
    for (i, v) in verts.iter().enumerate() {
        match seen.get(&rkey(*v, 2)) {
            Some(&j) => {
                let (ri, rj) = (f(&mut par, i), f(&mut par, j));
                par[ri] = rj;
            }
            None => {
                seen.insert(rkey(*v, 2), i);
            }
        }
    }
    let mut order: HashMap<usize, usize> = HashMap::new();
    let mut groups: Vec<(usize, Vec<V>)> = Vec::new();
    for (i, v) in verts.iter().enumerate() {
        let r = f(&mut par, i);
        let gi = *order.entry(r).or_insert_with(|| {
            groups.push((r, Vec::new()));
            groups.len() - 1
        });
        groups[gi].1.push(*v);
    }
    let mut slab = HashSet::new();
    for t in tris {
        let (a, b, c) = (verts[t[0]], verts[t[1]], verts[t[2]]);
        let e1 = [b[0] - a[0], b[1] - a[1], b[2] - a[2]];
        let e2 = [c[0] - a[0], c[1] - a[1], c[2] - a[2]];
        let (nx, ny, nz) = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]);
        let nl = (nx * nx + ny * ny + nz * nz).sqrt();
        if nl < 1e-9 || nz.abs() / nl < 0.65 {
            continue;
        }
        let area2 = nz.abs();
        let longest = py_max(py_max(py_hypot(b[0] - a[0], b[1] - a[1]), py_hypot(c[0] - b[0], c[1] - b[1])), py_hypot(a[0] - c[0], a[1] - c[1]));
        if longest > 0.0 && area2 / longest > 0.3 {
            slab.insert(f(&mut par, t[0]));
        }
    }
    for t in tris {
        let gi = order[&f(&mut par, t[0])];
        for k in 0..3 {
            let (a, b) = (verts[t[k]], verts[t[(k + 1) % 3]]);
            let n = (py_dist(&a, &b) / 0.1) as usize;
            for s in 1..n {
                groups[gi].1.push(lerp(a, b, s, n));
            }
        }
    }
    groups.into_iter().map(|(r, g)| (g, slab.contains(&r))).collect()
}

/// Straight plan runs: (origin, unit dir xy, inlier points), scored by the longest stretch without a 0.4 m gap.
fn ransac_lines(pts: &[V], rng: &mut Mt) -> Vec<(V, [f64; 2], Vec<V>)> {
    let mut out = Vec::new();
    let mut pts = pts.to_vec();
    while pts.len() >= 6 {
        let mut best: Option<((f64, usize), V, [f64; 2], Vec<usize>)> = None;
        let mut tries = 0;
        for _ in 0..4000 {
            let (ia, ib) = rng.sample2(pts.len());
            let (a, b) = (pts[ia], pts[ib]);
            let (dx, dy) = (b[0] - a[0], b[1] - a[1]);
            let l = py_hypot(dx, dy);
            if l < 0.3 {
                continue;
            }
            tries += 1;
            if tries > 400 {
                break;
            }
            let (ux, uy) = (dx / l, dy / l);
            let inl: Vec<usize> = (0..pts.len()).filter(|&k| ((pts[k][0] - a[0]) * -uy + (pts[k][1] - a[1]) * ux).abs() < INLIER).collect();
            let mut ts: Vec<f64> = inl.iter().map(|&k| (pts[k][0] - a[0]) * ux + (pts[k][1] - a[1]) * uy).collect();
            ts.sort_by(|x, y| cmpf(*x, *y));
            let (mut cover, mut start) = (0.0, ts[0]);
            for k in 1..ts.len() {
                if ts[k] - ts[k - 1] > 0.4 {
                    start = ts[k];
                }
                cover = py_max(cover, ts[k] - start);
            }
            let score = (py_round_n(cover, 1), inl.len());
            if best.as_ref().is_none_or(|b| score.0 > b.0 .0 || (score.0 == b.0 .0 && score.1 > b.0 .1)) {
                best = Some((score, a, [ux, uy], inl));
            }
        }
        let Some((score, a, u, inl)) = best else { break };
        if score.0 < 0.6 || score.1 < 6 {
            break;
        }
        let mut drop = vec![false; pts.len()];
        for &k in &inl {
            drop[k] = true;
        }
        out.push((a, u, inl.iter().map(|&k| pts[k]).collect()));
        pts = pts.iter().zip(&drop).filter(|(_, &d)| !d).map(|(p, _)| *p).collect();
    }
    out
}

fn split_runs(a: V, u: [f64; 2], inl: &[V]) -> Vec<Vec<(f64, V)>> {
    let mut ts: Vec<(f64, V)> = inl.iter().map(|p| ((p[0] - a[0]) * u[0] + (p[1] - a[1]) * u[1], *p)).collect();
    ts.sort_by(|x, y| cmpf(x.0, y.0).then(cmpf(x.1[0], y.1[0])).then(cmpf(x.1[1], y.1[1])).then(cmpf(x.1[2], y.1[2])));
    let mut runs = Vec::new();
    let mut cur = vec![ts[0]];
    for t in &ts[1..] {
        if t.0 - cur.last().unwrap().0 > 0.4 {
            runs.push(std::mem::take(&mut cur));
        }
        cur.push(*t);
    }
    runs.push(cur);
    runs.into_iter().filter(|r| r.last().unwrap().0 - r[0].0 >= 0.6 && r.len() >= 6).collect()
}

/// Upper envelope (max z per bin) split into straight pieces: (t0, z0, t1, z1).
fn top_pieces(run: &[(f64, V)]) -> Vec<(f64, f64, f64, f64)> {
    let t0 = run[0].0;
    let mut bins: HashMap<i64, f64> = HashMap::new();
    for (t, p) in run {
        let k = ((t - t0) / STEP) as i64;
        let z = py_max(*bins.get(&k).unwrap_or(&-1e9), p[2]);
        bins.insert(k, z);
    }
    let mut pts: Vec<(f64, f64)> = bins.iter().map(|(&k, &z)| (t0 + (k as f64 + 0.5) * STEP, z)).collect();
    pts.sort_by(|x, y| cmpf(x.0, y.0).then(cmpf(x.1, y.1)));
    pts[0].0 = run[0].0;
    pts.last_mut().unwrap().0 = run.last().unwrap().0;
    fn dp(seg: &[(f64, f64)]) -> Vec<(f64, f64, f64, f64)> {
        let ((ta, za), (tb, zb)) = (seg[0], seg[seg.len() - 1]);
        let (mut worst, mut wi) = (0.0, 0);
        for i in 1..seg.len().saturating_sub(1) {
            let (t, z) = seg[i];
            let zz = za + (zb - za) * (t - ta) / py_max(tb - ta, 1e-6);
            if (z - zz).abs() > worst {
                worst = (z - zz).abs();
                wi = i;
            }
        }
        if worst <= 0.03 || seg.len() < 3 {
            return vec![(ta, za, tb, zb)];
        }
        let mut v = dp(&seg[..=wi]);
        v.extend(dp(&seg[wi..]));
        v
    }
    dp(&pts)
}

type Prim = (String, usize, Vec<V>, Vec<[usize; 3]>);

/// v1 method (tubes / bars as separate non-slab pieces): rails before dedupe.
fn tube_rails(prims: &[Prim], grid: &TriGrid, rng: &mut Mt) -> Vec<Rail> {
    let mut rails = Vec::new();
    let mut skipped = 0;
    for (n, pi, verts, tris) in prims {
        for (comp, slab) in components(verts, tris) {
            if comp.len() < 6 {
                continue;
            }
            if slab {
                skipped += 1;
                continue;
            }
            for (a, u, inl) in ransac_lines(&comp, rng) {
                let tp: Vec<(f64, f64, f64)> = comp
                    .iter()
                    .map(|p| ((p[0] - a[0]) * u[0] + (p[1] - a[1]) * u[1], (p[0] - a[0]) * -u[1] + (p[1] - a[1]) * u[0], p[2]))
                    .collect();
                for run in split_runs(a, u, &inl) {
                    for (ta, za, tb, zb) in top_pieces(&run) {
                        let l = tb - ta;
                        if l < MIN_RAIL || (zb - za).abs() > MAX_SLOPE * l {
                            continue;
                        }
                        let band: Vec<f64> = tp.iter().filter(|&&(t, q, z)| ta <= t && t <= tb && q.abs() <= 0.2 && z >= za + (zb - za) * (t - ta) / l - 0.12).map(|x| x.1).collect();
                        if band.is_empty() {
                            continue;
                        }
                        let (bmax, bmin) = (py_max_of(band.iter().copied()).unwrap(), py_min(band.iter().copied()).unwrap());
                        let width = bmax - bmin;
                        if width > MAX_WIDTH {
                            continue;
                        }
                        let off = (bmax + bmin) * 0.5;
                        let (ox, oy) = (a[0] - u[1] * off, a[1] + u[0] * off);
                        let steps = ((l / STEP) as usize).max(1);
                        let mut ok = Vec::with_capacity(steps + 1);
                        for s in 0..=steps {
                            let t = ta + l * s as f64 / steps as f64;
                            let z = za + (zb - za) * s as f64 / steps as f64;
                            let (x, y) = (ox + u[0] * t, oy + u[1] * t);
                            let mut good = true;
                            for side in [-1.0, 1.0] {
                                let d = side * (width * 0.5 + SIDE_OUT);
                                let below: Vec<f64> = grid.vertical(x - u[1] * d, y + u[0] * d).into_iter().filter(|&h| h <= z + 0.03).collect();
                                if !below.is_empty() && z - py_max_of(below).unwrap() < MIN_DROP {
                                    good = false;
                                }
                            }
                            for d in [0.0, -0.08, 0.08] {
                                if grid.vertical(x - u[1] * d, y + u[0] * d).into_iter().any(|h| z + 0.03 < h && h < z + CLEARANCE) {
                                    good = false;
                                }
                            }
                            ok.push((good, t, z));
                        }
                        let gap_max = ((0.3 / (l / steps as f64)) as usize).max(1);
                        let mut k = 0;
                        while k < ok.len() {
                            if ok[k].0 {
                                k += 1;
                                continue;
                            }
                            let mut e = k;
                            while e + 1 < ok.len() && !ok[e + 1].0 {
                                e += 1;
                            }
                            if k > 0 && e + 1 < ok.len() && e - k + 1 <= gap_max {
                                for m in k..=e {
                                    ok[m].0 = true;
                                }
                            }
                            k = e + 1;
                        }
                        let mut i = 0;
                        while i < ok.len() {
                            if !ok[i].0 {
                                i += 1;
                                continue;
                            }
                            let mut j = i;
                            while j + 1 < ok.len() && ok[j + 1].0 {
                                j += 1;
                            }
                            let ((_, t0, z0), (_, t1, z1)) = (ok[i], ok[j]);
                            if t1 - t0 >= MIN_RAIL {
                                let suf = &n["ss_24_ground_structure_01".len()..];
                                rails.push(Rail {
                                    src: format!("{} p{pi}", if suf.is_empty() { "01" } else { suf }),
                                    a: [ox + u[0] * t0, oy + u[1] * t0, z0],
                                    b: [ox + u[0] * t1, oy + u[1] * t1, z1],
                                    w: width,
                                    kind: 0,
                                });
                            }
                            i = j + 1;
                        }
                    }
                }
            }
        }
    }
    println!("tube method: {} rails before dedupe; {skipped} slab components skipped", rails.len());
    rails
}

/// (plan distance, dz, point on segment) from p to segment a-b.
fn seg_dist(p: V, a: V, b: V) -> (f64, f64, V) {
    let d = [b[0] - a[0], b[1] - a[1], b[2] - a[2]];
    let mut l2 = NeumaierSum::new();
    let mut dot = NeumaierSum::new();
    for i in 0..3 {
        l2.add(d[i] * d[i]);
        dot.add((p[i] - a[i]) * d[i]);
    }
    let l2 = if l2.value() == 0.0 { 1e-12 } else { l2.value() };
    let x = dot.value() / l2;
    let y = if x < 1.0 { x } else { 1.0 };
    let t = if y > 0.0 { y } else { 0.0 };
    let c = [a[0] + d[0] * t, a[1] + d[1] * t, a[2] + d[2] * t];
    (py_hypot(p[0] - c[0], p[1] - c[1]), p[2] - c[2], c)
}

fn dp3(pts: &[V], i: usize, j: usize, tol: f64) -> Vec<(usize, usize)> {
    if j - i < 2 {
        return vec![(i, j)];
    }
    let (mut worst, mut wi) = (0.0, 0);
    for k in i + 1..j {
        let (pd, dz, _) = seg_dist(pts[k], pts[i], pts[j]);
        let d = py_hypot(pd, dz);
        if d > worst {
            worst = d;
            wi = k;
        }
    }
    if worst <= tol {
        return vec![(i, j)];
    }
    let mut v = dp3(pts, i, wi, tol);
    v.extend(dp3(pts, wi, j, tol));
    v
}

/// Centre lines of lip pairs 2-32 cm apart at one height (straight pieces >= MIN_RAIL).
fn narrow_tops(lips: &[Vec<V>], src: &str) -> Vec<Rail> {
    let segs: Vec<(usize, V, V)> = lips.iter().enumerate().flat_map(|(i, r)| (0..r.len().saturating_sub(1)).map(move |k| (i, r[k], r[k + 1]))).collect();
    let mut grid: HashMap<(i64, i64), Vec<usize>> = HashMap::new();
    for (si, s) in segs.iter().enumerate() {
        let lo = [0, 1].map(|c| min2(s.1[c], s.2[c]) - PAIR_MAX);
        let hi = [0, 1].map(|c| py_max(s.1[c], s.2[c]) + PAIR_MAX);
        for cx in floor(lo[0])..=floor(hi[0]) {
            for cy in floor(lo[1])..=floor(hi[1]) {
                grid.entry((cx, cy)).or_default().push(si);
            }
        }
    }
    let mut out = Vec::new();
    for (i, r) in lips.iter().enumerate() {
        let mut pts = Vec::new();
        for k in 0..r.len().saturating_sub(1) {
            let n = ((py_dist(&r[k], &r[k + 1]) / 0.05) as usize).max(1);
            pts.extend((0..n).map(|s| lerp(r[k], r[k + 1], s, n)));
        }
        pts.push(*r.last().unwrap());
        let centre: Vec<Option<(V, f64)>> = pts
            .iter()
            .map(|&p| {
                let mut best: Option<(f64, V)> = None;
                for &si in grid.get(&(floor(p[0]), floor(p[1]))).map_or(&[][..], |v| &v[..]) {
                    let s = &segs[si];
                    if s.0 == i {
                        continue;
                    }
                    let (pd, dz, c) = seg_dist(p, s.1, s.2);
                    if PAIR_MIN <= pd && pd <= PAIR_MAX && dz.abs() < PAIR_DZ && best.is_none_or(|b| pd < b.0) {
                        best = Some((pd, c));
                    }
                }
                best.map(|(pd, c)| ([0, 1, 2].map(|k| (p[k] + c[k]) * 0.5), pd))
            })
            .collect();
        let mut k = 0;
        while k < centre.len() {
            let Some(first) = centre[k] else {
                k += 1;
                continue;
            };
            let mut run = vec![first];
            let mut gap = 0usize;
            let mut m = k + 1;
            while m < centre.len() && gap as f64 * 0.05 <= 0.3 {
                match centre[m] {
                    None => gap += 1,
                    Some(c) => {
                        gap = 0;
                        run.push(c);
                    }
                }
                m += 1;
            }
            k = m;
            let pts3: Vec<V> = run.iter().map(|c| c.0).collect();
            for (ia, ib) in dp3(&pts3, 0, pts3.len() - 1, 0.02) {
                let (a, b) = (pts3[ia], pts3[ib]);
                let l = py_dist(&a, &b);
                let hl = py_hypot(b[0] - a[0], b[1] - a[1]);
                if l >= MIN_RAIL && (b[2] - a[2]).abs() <= MAX_SLOPE * py_max(hl, 1e-6) {
                    let mut w = NeumaierSum::new();
                    for c in &run[ia..=ib] {
                        w.add(c.1);
                    }
                    out.push(Rail { src: src.to_string(), a, b, w: w.value() / (ib - ia + 1) as f64, kind: 0 });
                }
            }
        }
    }
    out
}

/// Longest first; a rail keeps its stretches (>= MIN_RAIL) farther than `radius` from every kept rail.
fn dedupe(mut rails: Vec<Rail>, mut kept: Vec<Rail>, radius: f64) -> Vec<Rail> {
    rails.sort_by(|x, y| cmpf(-py_dist(&x.a, &x.b), -py_dist(&y.a, &y.b)));
    for r in rails {
        let (a, b) = (r.a, r.b);
        let n = ((py_dist(&a, &b) / 0.05) as usize).max(1);
        let pts: Vec<V> = (0..=n).map(|s| lerp(a, b, s, n)).collect();
        let free: Vec<bool> = pts.iter().map(|&p| !kept.iter().any(|k| py_dist(&p, &seg_dist(p, k.a, k.b).2) < radius)).collect();
        let mut i = 0;
        while i <= n {
            if !free[i] {
                i += 1;
                continue;
            }
            let mut j = i;
            while j < n && free[j + 1] {
                j += 1;
            }
            if py_dist(&pts[i], &pts[j]) >= MIN_RAIL {
                kept.push(Rail { a: pts[i], b: pts[j], ..r.clone() });
            }
            i = j + 1;
        }
    }
    kept
}

fn under_another(i: usize, rails: &[Rail]) -> bool {
    let r = &rails[i];
    let m = [0, 1, 2].map(|c| (r.a[c] + r.b[c]) * 0.5);
    rails.iter().enumerate().any(|(j, o)| {
        if j == i {
            return false;
        }
        let (pd, dz, _) = seg_dist(m, o.a, o.b);
        pd < 0.15 && -CLEARANCE < dz && dz < -0.03
    })
}

// ---- inputs ----
struct Ent {
    ymap: String,
    off: usize,
    n64: u64,
    joaat: u32,
    flags: u32,
    pos: V,
    quat: Q,
    scale: (f64, f64),
}

fn f32s<const N: usize>(d: &[u8], o: usize) -> [f64; N] {
    std::array::from_fn(|k| f32::from_le_bytes(d[o + 4 * k..o + 4 * k + 4].try_into().unwrap()) as f64)
}
fn qnorm(q: &Q) -> f64 {
    let mut s = NeumaierSum::new();
    for c in q {
        s.add(c * c);
    }
    s.value()
}

/// Every entity record in the park's ymaps.
fn parse_ymaps(meta: &BTreeMap<String, Vec<u8>>) -> Vec<Ent> {
    let mut out = Vec::new();
    for (f, d) in meta {
        let mut r = 0x10;
        while r + 0x60 < d.len() {
            let q: Q = f32s(d, r - 0x10);
            let p: V = f32s(d, r + 0x18);
            let [sxy, sz]: [f64; 2] = f32s(d, r + 0x34);
            if !((qnorm(&q) - 1.0).abs() > 1e-3) && p.iter().all(|c| c.is_finite() && c.abs() < 20000.0) && 0.05 < sxy && sxy < 20.0 && 0.05 < sz && sz < 20.0 {
                let u32at = |o: usize| u32::from_le_bytes(d[o..o + 4].try_into().unwrap());
                out.push(Ent {
                    ymap: f.clone(),
                    off: r,
                    n64: u64::from_le_bytes(d[r..r + 8].try_into().unwrap()),
                    joaat: u32at(r + 0x24),
                    flags: u32at(r + 0x28),
                    pos: p,
                    quat: q,
                    scale: (sxy, sz),
                });
            }
            r += 8;
        }
    }
    out
}

/// The 9 park structures' placements (ss_24_hd* ymaps): name -> [(pos, quat, ymap)].
fn find_entities(meta: &BTreeMap<String, Vec<u8>>) -> HashMap<&'static str, Vec<(V, Q, String)>> {
    let mut ents: HashMap<&str, Vec<(V, Q, String)>> = HashMap::new();
    for (f, d) in meta.iter().filter(|(f, _)| f.starts_with("ss_24_hd")) {
        for n in NAMES {
            let key = name64(n).to_le_bytes();
            let find = |from: usize| d.get(from..).and_then(|t| t.windows(8).position(|w| w == key)).map(|i| i + from);
            let mut i = find(0);
            while let Some(at) = i.filter(|&at| at >= 0x10) {
                let q: Q = f32s(d, at - 0x10);
                let p: V = f32s(d, at + 0x18);
                if -1100.0 < p[0] && p[0] < -900.0 && 0.0 < p[1] && p[1] < 250.0 && (qnorm(&q) - 1.0).abs() < 1e-3 {
                    ents.entry(n).or_default().push((p, q, f.clone()));
                }
                i = find(at + 1);
            }
        }
    }
    ents
}

fn mesh0(g: &Glb, path: &Path) -> Result<Vec<(Vec<V>, Vec<usize>)>> {
    let bad = || anyhow::anyhow!("{}: unreadable glTF", path.display());
    let mut out = Vec::new();
    for pr in g.j["meshes"][0]["primitives"].as_array().ok_or_else(bad)? {
        let pos = g.acc(pr["attributes"]["POSITION"].as_u64().ok_or_else(bad)? as usize).ok_or_else(bad)?;
        let idx = g.acc(pr["indices"].as_u64().ok_or_else(bad)? as usize).ok_or_else(bad)?;
        out.push((pos.iter().map(|v| [v[0], -v[2], v[1]]).collect(), idx.iter().map(|t| t[0] as usize).collect()));
    }
    Ok(out)
}
fn tri_idx(idx: &[usize]) -> Vec<[usize; 3]> {
    (0..idx.len().saturating_sub(2)).step_by(3).map(|k| [idx[k], idx[k + 1], idx[k + 2]]).collect()
}
/// Triangles of mesh 0 in the drawable's own space (game axes).
fn local_mesh(path: &Path) -> Result<Vec<[V; 3]>> {
    let g = Glb::load(path)?;
    Ok(mesh0(&g, path)?.into_iter().flat_map(|(loc, idx)| tri_idx(&idx).into_iter().map(move |t| t.map(|i| loc[i]))).collect())
}

/// The runtime's rails over `tris` (skate_rail_census.exe): polylines + its summary line.
fn census(exe: &Path, work: &Path, tris: &[[V; 3]], tag: &str) -> Result<(Vec<Vec<V>>, String)> {
    std::fs::create_dir_all(work)?;
    let path = work.join(format!("{tag}.bin"));
    let mut b = Vec::with_capacity(tris.len() * 40);
    for t in tris {
        for v in t {
            for c in v {
                b.extend((*c as f32).to_le_bytes());
            }
        }
        b.extend(0u32.to_le_bytes());
    }
    std::fs::write(&path, b).with_context(|| format!("writing {}", path.display()))?;
    let r = std::process::Command::new(exe).arg(&path).output().with_context(|| format!("running {}", exe.display()))?;
    if !r.status.success() {
        bail!("{} {} failed: {}", exe.display(), path.display(), String::from_utf8_lossy(&r.stderr).trim());
    }
    let text = String::from_utf8_lossy(&r.stdout);
    let mut rails = Vec::new();
    for line in text.lines().filter(|l| l.starts_with("RAIL ")) {
        let mut pl = Vec::new();
        for p in line.split_whitespace().skip(1) {
            let c: Vec<f64> = p.split(',').map(|x| x.parse::<f64>()).collect::<Result<_, _>>().with_context(|| format!("census output: {line}"))?;
            pl.push([c[0], c[1], c[2]]);
        }
        rails.push(pl);
    }
    let head = text.lines().find(|l| l.starts_with("census")).unwrap_or("").to_string();
    Ok((rails, head))
}

fn in_park(p: V) -> bool {
    PARK_BOUNDS[0] < p[0] && p[0] < PARK_BOUNDS[1] && PARK_BOUNDS[2] < p[1] && p[1] < PARK_BOUNDS[3]
}
fn place(e: &Ent, a: V) -> V {
    let w = qrot(qconj(e.quat), [a[0] * e.scale.0, a[1] * e.scale.0, a[2] * e.scale.1]);
    [0, 1, 2].map(|c| w[c] + e.pos[c])
}
fn r3(v: V, n: usize) -> J {
    fl(&v.map(|c| py_round_n(c, n)))
}
fn o(v: Vec<(&str, J)>) -> J {
    J::O(v.into_iter().map(|(k, v)| (k.to_string(), v)).collect())
}

/// Benches stand on the park's ground: foot vertices on the ground mesh with q and with conj(q).
fn quaternion_check(ents: &[Ent], name_of: &dyn Fn(u64) -> Option<String>, grid: &TriGrid, glb: Option<PathBuf>) -> Result<J> {
    let Some(glb) = glb else { return Ok(o(vec![("result", s("not run (no bench drawable)"))])) };
    let loc: Vec<V> = local_mesh(&glb)?.into_iter().flatten().collect();
    let zmin = py_min(loc.iter().map(|v| v[2])).context("empty bench mesh")?;
    let mut fs = HashSet::new();
    let feet: Vec<V> = loc.iter().filter(|v| v[2] < zmin + 0.05 && fs.insert(v.map(|c| (c + 0.0).to_bits()))).copied().collect();
    let (mut rows, mut seen, mut votes) = (Vec::new(), HashSet::new(), [0usize; 2]);
    for e in ents {
        if name_of(e.n64).as_deref() != Some("prop_am_bench_22a") || !seen.insert(rkey(e.pos, 2)) {
            continue;
        }
        let mut res = [0usize; 2];
        for (k, q) in [e.quat, qconj(e.quat)].into_iter().enumerate() {
            for v in &feet {
                let w = qrot(q, *v);
                let (x, y, z) = (w[0] + e.pos[0], w[1] + e.pos[1], w[2] + e.pos[2]);
                let hs = py_max_of(grid.vertical(x, y).into_iter().filter(|&h| h < z + 0.3));
                res[k] += hs.is_some_and(|h| (h - z).abs() < 0.06) as usize;
            }
            votes[k] += (res[k] == feet.len()) as usize;
        }
        let yaw = black_box(e.quat[2]).atan2(black_box(e.quat[3])) * (180.0 / std::f64::consts::PI);
        rows.push(o(vec![
            ("pos", r3(e.pos, 3)),
            ("yaw_deg", J::F(py_round_n(2.0 * yaw, 1))),
            ("feet", J::Int(feet.len() as i128)),
            ("on_ground_q", J::Int(res[0] as i128)),
            ("on_ground_conj", J::Int(res[1] as i128)),
        ]));
    }
    let result = if votes[1] > votes[0] {
        "conjugate (ymap stores the inverse rotation)"
    } else if votes[0] > votes[1] {
        "as stored"
    } else {
        "undecided"
    };
    println!("quaternion check: {result} q {} conj {} over {} benches", votes[0], votes[1], rows.len());
    Ok(o(vec![
        ("result", s(result)),
        ("benches", J::Int(rows.len() as i128)),
        ("all_feet_on_ground", o(vec![("q", J::Int(votes[0] as i128)), ("conj", J::Int(votes[1] as i128))])),
        ("rows", J::L(rows)),
    ]))
}

struct Arch {
    count: usize,
    ymaps: BTreeSet<String>,
    name64: String,
    joaat: String,
    drawable: Option<Option<String>>,
    bbox: Option<[V; 2]>,
}
struct Tpl {
    model: u64,
    joaat: u32,
    rails: Vec<Rail>,
}

pub fn run(game: &Game, gen: &Path, prog: &Progress) -> Result<()> {
    let t0 = std::time::Instant::now();
    let work = gen.join("work");
    let park_dir = work.join("extracted").join("_analysis").join("skatepark");
    let (glb_dir, cwork) = (park_dir.join("glb"), park_dir.join("census"));
    let census_exe = std::env::var_os("VISE_SKATE_CENSUS")
        .filter(|v| !v.is_empty())
        .map_or_else(|| work.join("skate_rail_census").join("target").join("release").join("skate_rail_census.exe"), PathBuf::from);
    if !census_exe.exists() {
        bail!("skate_rail_census.exe not found ({}): setup.ps1 builds it (tools/gen/skate_rail_census, cargo)", census_exe.display());
    }
    let game_fwd = game.dir.to_string_lossy().replace('\\', "/").trim_end_matches('/').to_string();
    let mut rng = Mt::py(1);

    // archives: the park's ymaps (vicerpf extract ss_metadata.rpf -p ss_24_*), drawables, the map-wide name search
    prog.report(2.0, "reading the game archives");
    let archives = game.archives(&[])?;
    let meta_rpf = format!("{SUBURBS}/ss_metadata.rpf");
    let ma = archives.iter().find(|a| a.label == meta_rpf).with_context(|| format!("{meta_rpf} not found in the game dump"))?;
    let mut meta = BTreeMap::new();
    for e in &ma.entries {
        let n = game.name(e);
        if glob("ss_24_*", &n) {
            meta.insert(n, ma.read(&game.exe, e)?);
        }
    }
    let mut drawables: HashMap<String, Vec<String>> = HashMap::new();
    let mut search: Vec<BTreeSet<String>> = vec![BTreeSet::new(); MAP_PATTERNS.len()];
    let mut zbn = Vec::new();
    for a in &archives {
        for e in &a.entries {
            let n = game.name(e);
            let path = format!("{}/{n}", a.label);
            let low = n.to_ascii_lowercase();
            let model = path.ends_with(".zdr") || path.ends_with(".zft");
            if low.ends_with(".zdr") || low.ends_with(".zft") {
                drawables.entry(low).or_default().push(path.clone());
            }
            if model && !path.contains("core_bvh4") {
                for (k, pat) in MAP_PATTERNS.iter().enumerate() {
                    if glob(pat, &n) || glob(pat, &path) {
                        let base = path.rsplit('/').next().unwrap();
                        search[k].insert(base.rsplit_once('.').map_or(base, |x| x.0).to_string());
                    }
                }
            }
            if glob("*ss_24_*.zbn", &n) || glob("*ss_24_*.zbn", &path) {
                zbn.push(path.rsplit('/').next().unwrap().to_string());
            }
        }
    }
    zbn.sort();
    let find_drawable = |name: &str| -> Option<String> {
        for ext in [".zdr", ".zft"] {
            let file = format!("{name}{ext}");
            let tail = format!("/{file}");
            if let Some(h) = drawables.get(&file.to_ascii_lowercase()).and_then(|v| v.iter().find(|h| !h.contains("core_bvh4") && h.ends_with(&tail))) {
                return Some(h.clone());
            }
        }
        None
    };
    let name_of = |k: u64| game.names.get(k).map(|n| n.to_string());
    let grindable = regex::Regex::new(GRINDABLE).unwrap();

    // 1. inventory of the park's ymaps
    let ents = parse_ymaps(&meta);
    println!("{} entity records in {} ymaps; {} in the park bounds", ents.len(), meta.len(), ents.iter().filter(|e| in_park(e.pos)).count());

    // 2. park structures (world) -> runtime lips -> narrow tops
    prog.report(10.0, "park structures");
    let sents = find_entities(&meta);
    let mut prims: Vec<Prim> = Vec::new();
    for n in NAMES {
        let Some(list) = sents.get(n) else {
            println!("missing entity {n}");
            continue;
        };
        let entry = format!("{SUBURBS}/ss_merged.rpf/{n}.zdr");
        let p = convert(&game.dir, gen, &entry, &glb_dir, false)?.with_context(|| format!("vicerpf convert {entry}: no glb (VISE_SKATE_VICERPF)"))?;
        let g = Glb::load(&p)?;
        for (pos, q, _) in list {
            let qw = qconj(*q);
            for (pi, (loc, idx)) in mesh0(&g, &p)?.into_iter().enumerate() {
                let wv: Vec<V> = loc.iter().map(|v| {
                    let r = qrot(qw, *v);
                    [r[0] + pos[0], r[1] + pos[1], r[2] + pos[2]]
                }).collect();
                prims.push((n.to_string(), pi, wv, tri_idx(&idx)));
            }
        }
    }
    let alltris: Vec<[V; 3]> = prims.iter().flat_map(|(_, _, v, ts)| ts.iter().map(|t| t.map(|i| v[i]))).collect();
    println!("{} primitives, {} triangles (park structures, world space)", prims.len(), alltris.len());
    let (lips, head) = census(&census_exe, &cwork, &alltris, "park_structures")?;
    let grid = TriGrid::new(alltris);
    println!("runtime rail census of the park meshes: {head} -> {} lips", lips.len());
    let lip_rails = narrow_tops(&lips, "lip");
    let n_lip = lip_rails.len();
    let mut kept = dedupe(lip_rails, Vec::new(), 0.06);
    println!("narrow tops (lip pairs 2-32 cm apart): {n_lip} pieces -> {} after dedupe", kept.len());

    // 3. v1 tubes the lip pass missed
    prog.report(30.0, "v1 tube rails");
    let tubes = tube_rails(&prims, &grid, &mut rng);
    let (n_tubes, before) = (tubes.len(), kept.len());
    kept = dedupe(tubes, kept, 0.06);
    for r in &mut kept[before..] {
        r.kind = 1;
    }
    let lower: Vec<Rail> = (before..kept.len()).filter(|&i| under_another(i, &kept)).map(|i| kept[i].clone()).collect();
    let added = kept.len() - before;
    kept.retain(|r| !(r.kind == 1 && lower.contains(r)));
    println!("v1 tubes: {n_tubes} pieces, {added} not covered by lips, {} dropped (a rail within 0.46 m above) -> {} structure rails", lower.len(), kept.len());

    // 4. quaternion convention
    prog.report(60.0, "quaternion check");
    let bench = find_drawable("prop_am_bench_22a").map(|p| convert(&game.dir, gen, &p, &glb_dir, false)).transpose()?.flatten();
    let qc = quaternion_check(&ents, &name_of, &grid, bench)?;

    // 5. prop templates
    prog.report(65.0, "prop templates");
    let mut archetypes: BTreeMap<String, Arch> = BTreeMap::new();
    for e in &ents {
        let Some(n) = name_of(e.n64) else { continue };
        if !in_park(e.pos) {
            continue;
        }
        let a = archetypes.entry(n).or_insert_with(|| Arch {
            count: 0,
            ymaps: BTreeSet::new(),
            name64: format!("0x{:016X}", e.n64),
            joaat: format!("0x{:08X}", e.joaat),
            drawable: None,
            bbox: None,
        });
        a.count += 1;
        a.ymaps.insert(e.ymap.clone());
    }
    let is_grindable = |n: &str| grindable.is_match(n) && !n.ends_with("_dtl") && !NAMES.contains(&n);
    let mut templates: BTreeMap<String, Tpl> = BTreeMap::new();
    for (n, a) in archetypes.iter_mut() {
        if !is_grindable(n) {
            continue;
        }
        let path = find_drawable(n);
        a.drawable = Some(path.clone());
        let glb = match &path {
            Some(p) => convert(&game.dir, gen, p, &glb_dir, false)?,
            None => None,
        };
        let Some(glb) = glb else {
            println!("template {n:<36} no drawable converted ({path:?})");
            continue;
        };
        let tris = local_mesh(&glb)?;
        let all = || tris.iter().flatten();
        let zmin = py_min(all().map(|v| v[2])).with_context(|| format!("{n}: empty mesh"))?;
        let zmax = py_max_of(all().map(|v| v[2])).unwrap();
        a.bbox = Some([[0, 1, 2].map(|c| py_min(all().map(|v| v[c])).unwrap()), [0, 1, 2].map(|c| py_max_of(all().map(|v| v[c])).unwrap())]);
        let (plips, phead) = census(&census_exe, &cwork, &tris, &format!("tpl_{n}"))?;
        let pr: Vec<Rail> = dedupe(narrow_tops(&plips, n), Vec::new(), 0.06).into_iter().filter(|r| min2(r.a[2], r.b[2]) >= zmin + PROP_MIN_HEIGHT).collect();
        println!("template {n:<36} {:5} tris, {:3} lips, {:2} rails (height {:.2} m) {phead}", tris.len(), plips.len(), pr.len(), zmax - zmin);
        if !pr.is_empty() {
            templates.insert(n.clone(), Tpl { model: u64::from_str_radix(&a.name64[2..], 16)?, joaat: u32::from_str_radix(&a.joaat[2..], 16)?, rails: pr });
        }
    }

    // 6. static placements of the templates
    let mut statics: Vec<(&Ent, String, [u64; 3])> = Vec::new();
    let mut prop_rails = Vec::new();
    for e in &ents {
        let Some(n) = name_of(e.n64).filter(|n| templates.contains_key(n)) else { continue };
        if !in_park(e.pos) {
            continue;
        }
        let key = rkey(e.pos, 2);
        if statics.iter().any(|s| s.1 == n && s.2 == key) {
            continue;
        }
        statics.push((e, n.clone(), key));
        for r in &templates[&n].rails {
            prop_rails.push(Rail { src: format!("{n}#{}", statics.len() - 1), a: place(e, r.a), b: place(e, r.b), w: r.w, kind: 2 });
        }
    }
    println!("{} static prop placements with a template -> {} prop rails", statics.len(), prop_rails.len());
    let mut allr = kept;
    allr.extend(prop_rails);
    allr.sort_by(|x, y| x.kind.cmp(&y.kind).then(cmpf(x.a[0], y.a[0])).then(cmpf(x.a[1], y.a[1])));
    for r in &allr {
        println!(
            "{} {:<30} ({:.2}, {:.2}, {:.2}) -> ({:.2}, {:.2}, {:.2}) len {:.2} w {:.3}",
            r.kind, r.src, r.a[0], r.a[1], r.a[2], r.b[0], r.b[1], r.b[2], py_dist(&r.a, &r.b), r.w
        );
    }
    let kinds = [0, 1, 2].map(|k| allr.iter().filter(|r| r.kind == k).count());
    println!("{} rails: {} lip, {} tube, {} prop", allr.len(), kinds[0], kinds[1], kinds[2]);

    // park_rails.bin
    let mut w = Writer::default();
    let f3 = |w: &mut Writer, v: f64| w.f32t(&format!("{v:.3}"));
    for r in &allr {
        for v in r.a.iter().chain(&r.b).chain([&r.w]) {
            f3(&mut w, *v);
        }
        w.str(&r.src);
        w.u8(r.kind);
    }
    w.u32(templates.values().map(|t| t.rails.len()).sum::<usize>() as u32);
    for t in templates.values() {
        for r in &t.rails {
            for v in r.a.iter().chain(&r.b).chain([&r.w]) {
                f3(&mut w, *v);
            }
        }
    }
    w.u32(templates.len() as u32);
    let mut first = 0;
    for (n, t) in &templates {
        w.u64(t.model);
        w.u32(t.joaat);
        w.str(n);
        w.u16(first as u16);
        w.u16(t.rails.len() as u16);
        first += t.rails.len();
    }
    w.u32(statics.len() as u32);
    for (e, n, _) in &statics {
        w.u64(templates[n].model);
        for v in e.pos {
            f3(&mut w, v);
        }
        for v in qconj(e.quat) {
            w.f32t(&format!("{v:.5}"));
        }
    }
    let bin = gen.join("data").join("park_rails.bin");
    let nb = write_file(&bin, b"SKPR", allr.len() as u32, &w.b)?;
    println!("wrote {} ({nb} bytes)", bin.display());

    // park_assets.json
    prog.report(95.0, "park_assets.json");
    let mut park: Vec<((bool, String, Vec<f64>), J)> = Vec::new();
    for e in ents.iter().filter(|e| in_park(e.pos)) {
        let n = name_of(e.n64);
        let kind = match &n {
            Some(n) if NAMES.contains(&n.as_str()) => "structure",
            Some(n) if templates.contains_key(n) => "template",
            Some(n) if grindable.is_match(n) => "grindable-name",
            Some(_) => "other",
            None => "unresolved",
        };
        let pos = e.pos.map(|c| py_round_n(c, 3));
        park.push((
            (kind != "structure", n.clone().unwrap_or_default(), pos.to_vec()),
            o(vec![
                ("name", n.as_deref().map_or(J::Null, s)),
                ("name64", J::S(format!("0x{:016X}", e.n64))),
                ("joaat", J::S(format!("0x{:08X}", e.joaat))),
                ("ymap", s(&e.ymap)),
                ("offset", J::S(format!("0x{:X}", e.off))),
                ("flags", J::S(format!("0x{:08X}", e.flags))),
                ("pos", fl(&pos)),
                ("quat_ymap", fl(&e.quat.map(|c| py_round_n(c, 5)))),
                ("scale", fl(&[py_round_n(e.scale.0, 3), py_round_n(e.scale.1, 3)])),
                ("kind", s(kind)),
            ]),
        ));
    }
    let n_park = park.len();
    park.sort_by(|x, y| {
        let (a, b) = (&x.0, &y.0);
        a.0.cmp(&b.0).then_with(|| a.1.cmp(&b.1)).then_with(|| a.2.iter().zip(&b.2).map(|(p, q)| cmpf(*p, *q)).find(|o| o.is_ne()).unwrap_or(std::cmp::Ordering::Equal))
    });
    let arch_json = archetypes
        .iter()
        .map(|(n, a)| {
            let mut v = vec![
                ("count", J::Int(a.count as i128)),
                ("ymaps", J::L(a.ymaps.iter().map(|y| s(y)).collect())),
                ("name64", s(&a.name64)),
                ("joaat", s(&a.joaat)),
                ("structure", J::Bool(NAMES.contains(&n.as_str()))),
                ("grindable_name", J::Bool(is_grindable(n))),
            ];
            if let Some(d) = &a.drawable {
                v.push(("drawable", d.as_deref().map_or(J::Null, s)));
            }
            if let Some(bb) = &a.bbox {
                v.push(("bbox_local", J::L(bb.iter().map(|x| r3(*x, 3)).collect())));
            }
            v.push(("template_rails", J::Int(templates.get(n).map_or(0, |t| t.rails.len()) as i128)));
            (n.clone(), o(v))
        })
        .collect();
    let inv = o(vec![
        ("generated", s("2026-12-08 by tools/gen/gen_skate_park_rails.py v2")),
        ("game", s("GTA VI Xbox Series 1.0.2.1")),
        ("park_bounds", o(vec![("x", fl(&PARK_BOUNDS[..2])), ("y", fl(&PARK_BOUNDS[2..]))])),
        (
            "ymaps",
            o(vec![
                ("folder", J::S(meta_rpf.clone())),
                ("copies", s("extracted/_analysis/skatepark/ss_24_meta")),
                ("files", J::Int(meta.len() as i128)),
                ("entity_records", J::Int(ents.len() as i128)),
                ("in_park", J::Int(n_park as i128)),
                ("record_layout", s("stride 0x90; from name64 R: quat xyzw R-0x10 (inverse rotation), name64 R, pos R+0x18, joaat R+0x24, flags R+0x28, scale xy/z R+0x34/R+0x38")),
            ]),
        ),
        (
            "structures",
            // the Python's MERGED[5:]: the game path + archive path with its first 5 characters cut (kept as is)
            J::O(NAMES.iter().map(|n| (n.to_string(), o(vec![("drawable", J::S(format!("{}/{n}.zdr", skip_chars(&format!("{game_fwd}/{SUBURBS}/ss_merged.rpf"), 5))))]))).collect()),
        ),
        (
            "collision",
            o(vec![
                ("files", J::L(zbn.iter().map(|z| s(z)).collect())),
                ("decoded", J::Bool(false)),
                ("note", s("static bounds of the ss_24 map block (vicerpf does not convert bounds); in game the v1 stair / flat-bar rails were in GTA collision within 0-2.6 cm of the visual top")),
            ]),
        ),
        ("quaternion_check", qc),
        ("archetypes_in_park", J::O(arch_json)),
        (
            "static_template_placements",
            J::L(statics.iter().map(|(e, n, _)| o(vec![("name", s(n)), ("pos", r3(e.pos, 3)), ("quat_ymap", fl(&e.quat.map(|c| py_round_n(c, 5)))), ("ymap", s(&e.ymap))])).collect()),
        ),
        (
            "rails",
            o(vec![
                ("total", J::Int(allr.len() as i128)),
                ("lip", J::Int(kinds[0] as i128)),
                ("tube", J::Int(kinds[1] as i128)),
                ("prop", J::Int(kinds[2] as i128)),
            ]),
        ),
        (
            "map_search",
            J::O(MAP_PATTERNS
                .iter()
                .zip(&search)
                .map(|(p, set)| (p.to_string(), o(vec![("count", J::Int(set.len() as i128)), ("names", J::L(set.iter().take(40).map(|x| s(x)).collect()))])))
                .collect()),
        ),
        ("entities", J::L(park.into_iter().map(|x| x.1).collect())),
    ]);
    let inv_path = gen.join("data").join("park_assets.json");
    std::fs::write(&inv_path, dump(&inv, 1).replace('\n', "\r\n")).with_context(|| format!("writing {}", inv_path.display()))?; // Python text mode on Windows: CRLF
    println!("wrote {} ({n_park} park entities, {} archetypes)", inv_path.display(), archetypes.len());
    println!("done in {:.1} s", t0.elapsed().as_secs_f64());
    prog.report(100.0, "park rails done");
    Ok(())
}

fn skip_chars(x: &str, n: usize) -> &str {
    x.char_indices().nth(n).map_or("", |(i, _)| &x[i..])
}

#[cfg(test)]
mod tests {
    use super::Mt;

    #[test]
    fn random_1_matches_cpython() {
        let mut r = Mt::py(1);
        assert_eq!([r.u32(), r.u32(), r.u32()], [577090037, 2444712010, 3639700191]);
        let mut r = Mt::py(1);
        let small: Vec<(usize, usize)> = (0..3).map(|_| r.sample2(10)).collect();
        let big: Vec<(usize, usize)> = (0..3).map(|_| r.sample2(100)).collect();
        assert_eq!(small, [(2, 1), (4, 1), (7, 9)]);
        assert_eq!(big, [(60, 83), (48, 26), (12, 62)]);
    }
}
