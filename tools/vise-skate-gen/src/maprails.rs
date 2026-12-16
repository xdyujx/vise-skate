//! `map-rails`: map-wide grind rails (SKRL v1 cells), a port of tools/gen/gen_skate_map_rails.py that writes the same
//! bytes (Python stays the reference: setup.ps1 -PythonWorldData). Method, thresholds and the cell format: the Python
//! docstring. Every float operation keeps the Python's evaluation order; CPython's own maths (round, hypot, sum, pow,
//! cos) comes from pymath.rs or the same C library.
//!
//! Stages: geom (every .zbn container under levels/americas/map, read in memory: rail candidates from thin primitives,
//! judged against a per-container ground index), name (rail-named prop archetypes: template rails from their embedded
//! bound, placed by every ymap record), merge (duplicates, joins, lower bars, chains, short rails), cells.

use crate::game::Game;
use crate::placement::find;
use crate::pymath::{py_hypot, py_max, py_round_n, NeumaierSum};
use crate::zbn::{self, Bad, Mat, Tri, V3, R};
use crate::{Log, Progress};
use anyhow::Result;
use rayon::prelude::*;
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::hint::black_box;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};
use vicerpf_core::rpf::{Archive, Entry};

const TUBE_R_MAX: f64 = 0.10;
const BOX_W_MAX: f64 = 0.20;
const BOX_H_MAX: f64 = 0.60;
const SLOPE_MAX: f64 = 0.75;
const H_MIN: f64 = 0.15;
const H_MAX: f64 = 1.30;
const BOX_H_MIN_TOP: f64 = 0.30;
const BURY: f64 = 0.46;
const BURY_SIDE: f64 = 0.10;
/// A burying surface that ends within this far of the rail's side (the plugin's clearance volume reaches
/// 0.11 m beyond each strip edge, rails_clear_side) is a cap the clearance cuts away in game (a coarse ped box around a
/// detailed handrail tube), not a wall the rail is inside: the rail is kept.
const CAP_OUT: f64 = 0.13;
const LIP_DROP: f64 = 0.076;
const SIDE_OFF: f64 = 0.06;
const OPEN_MIN: u32 = 1;
const STEP: f64 = 0.25;
const PIECE_MIN: f64 = 0.25;
const PRIM_MIN: f64 = 0.06;
const CHAIN_GAP: f64 = 0.08;
const CHAIN_DEG: f64 = 35.0;
const RAIL_MIN: f64 = 0.50;
const JOIN_GAP: f64 = 0.12;
const JOIN_DEG: f64 = 10.0;
const JOIN_OFF: f64 = 0.04;
const DUP_D: f64 = 0.04;
const DUP_DEG: f64 = 10.0;
const LOWER_DZ: (f64, f64) = (0.03, 0.46);
const CELL: f64 = 64.0;

pub struct Opts {
    pub out: PathBuf,
    pub only: String,
    pub only_meta: String,
    pub props: bool,
}

// ---- CPython maths ----
fn length(a: V3) -> f64 {
    (a[0] * a[0] + a[1] * a[1] + a[2] * a[2]).sqrt()
}
/// `x ** 2` of a Python float: the C library's pow (as CPython calls it), not x * x.
fn sq(x: f64) -> f64 {
    x.powf(black_box(2.0))
}
pub(crate) fn cos_deg(d: f64) -> f64 {
    black_box(black_box(d).to_radians()).cos()
}
pub(crate) fn py_min(a: f64, b: f64) -> f64 {
    if b < a {
        b
    } else {
        a
    }
}
fn floor_i(x: f64) -> i64 {
    x.floor() as i64
}

// =====================================================================================================================
// fast .zbn walk (gen_skate_map_rails.Geo / walk)
// =====================================================================================================================
#[derive(Clone, Copy)]
enum Prim {
    Tube { cyl: bool, p0: V3, p1: V3, r: f64 },
    Box([V3; 4]),
}

struct Geo {
    mat: Mat,
    flags: u64,
    /// Debug trace only.
    include_flags: u64,
    bbox: (V3, V3),
    nv: usize,
    np: usize,
    uq: V3,
    ctr: V3,
    vp: Option<usize>,
    pp: Option<usize>,
}

impl Geo {
    fn new(b: &[u8], o: usize, mat: Mat, flags: u64) -> R<Geo> {
        let (nv, np) = (zbn::u32_at(b, o + 0xD0)? as usize, zbn::u32_at(b, o + 0xD4)? as usize);
        let (uq, ctr) = (zbn::vec3_at(b, o + 0x90)?, zbn::vec3_at(b, o + 0xA0)?);
        let (vp, pp) = (zbn::ptr_at(b, o + 0xB0)?, zbn::ptr_at(b, o + 0x88)?);
        let (mn, mx) = (zbn::vec3_at(b, o + 0x30)?, zbn::vec3_at(b, o + 0x20)?);
        Ok(Geo { bbox: zbn::corners_bbox(&mat, mn, mx), mat, flags, include_flags: 0, nv, np, uq, ctr, vp, pp })
    }
    fn vert(&self, b: &[u8], i: usize) -> R<V3> {
        let q = self.vp.ok_or(Bad)? + 6 * i;
        let s = |k: usize| -> R<f64> { Ok(zbn::u16_at(b, q + 2 * k)? as i16 as f64) };
        Ok(zbn::xf(&self.mat, [s(0)? * self.uq[0] + self.ctr[0], s(1)? * self.uq[1] + self.ctr[1], s(2)? * self.uq[2] + self.ctr[2]]))
    }
    fn verts(&self, b: &[u8]) -> R<Vec<V3>> {
        (0..self.nv).map(|i| self.vert(b, i)).collect()
    }
    fn ty(&self, b: &[u8], k: usize) -> R<u8> {
        zbn::u8_at(b, self.pp.ok_or(Bad)? + 16 * k + 3)
    }
    fn prims(&self, b: &[u8], out: &mut Vec<(Prim, u64)>) -> R<()> {
        for k in 0..self.np {
            let q = self.pp.ok_or(Bad)? + 16 * k;
            match self.ty(b, k)? {
                2 | 4 => {
                    let (a, c) = (zbn::u16_at(b, q)? as usize, zbn::u16_at(b, q + 8)? as usize);
                    let r = zbn::f32_at(b, q + 4)?;
                    out.push((Prim::Tube { cyl: self.ty(b, k)? == 4, p0: self.vert(b, a)?, p1: self.vert(b, c)?, r }, self.flags));
                }
                3 => {
                    let mut v = [[0.0; 3]; 4];
                    for (j, x) in v.iter_mut().enumerate() {
                        *x = self.vert(b, zbn::u16_at(b, q + 4 + 2 * j)? as usize)?;
                    }
                    out.push((Prim::Box(v), self.flags));
                }
                _ => {}
            }
        }
        Ok(())
    }
    /// Index triples of the triangle polygons.
    fn tris(&self, b: &[u8]) -> R<Vec<[usize; 3]>> {
        let mut out = Vec::new();
        for k in 0..self.np {
            let q = self.pp.ok_or(Bad)? + 16 * k;
            if self.ty(b, k)? == 0 {
                let w = |x: usize| -> R<usize> { Ok(zbn::u16_at(b, q + x)? as usize & 0x7FFF) };
                out.push([w(4)?, w(6)?, w(8)?]);
            }
        }
        Ok(out)
    }
}

fn walk(b: &[u8], o: usize, mat: &Mat, flags: u64, geos: &mut Vec<Geo>, prims: &mut Vec<(Prim, u64)>) -> R<()> {
    let t = zbn::u8_at(b, o + 0x10)?;
    if t == zbn::T_COMPOSITE {
        let (arr, mats, fl) = (zbn::ptr_at(b, o + 0x70)?, zbn::ptr_at(b, o + 0x78)?, zbn::ptr_at(b, o + 0x88)?);
        for i in 0..zbn::u16_at(b, o + 0x9A)? as usize {
            let Some(c) = zbn::ptr_at(b, arr.ok_or(Bad)? + 8 * i)? else { continue };
            let m = zbn::child_mat(b, mats, i)?;
            let (f, include_flags) = match fl {
                Some(f) => (zbn::u64_at(b, f + 16 * i)?, zbn::u64_at(b, f + 16 * i + 8)?),
                None => (0, 0),
            };
            let first_child_geo = geos.len();
            walk(b, c, &zbn::mul(mat, &m), f, geos, prims)?;
            for g in &mut geos[first_child_geo..] {
                g.include_flags = include_flags;
            }
        }
    } else if t == zbn::T_BVH || t == zbn::T_GEOM {
        geos.push(Geo::new(b, o, *mat, flags)?);
    } else if t == zbn::T_BOX {
        let (mn, mx) = (zbn::vec3_at(b, o + 0x30)?, zbn::vec3_at(b, o + 0x20)?);
        let loc = [[mn[0], mn[1], mn[2]], [mx[0], mx[1], mn[2]], [mx[0], mn[1], mx[2]], [mn[0], mx[1], mx[2]]];
        prims.push((Prim::Box(loc.map(|q| zbn::xf(mat, q))), flags));
    } else if [1, 13, 2, 9, 14].contains(&t) {
        let (mn, mx) = (zbn::vec3_at(b, o + 0x30)?, zbn::vec3_at(b, o + 0x20)?);
        let (cx, cy, cz) = ((mn[0] + mx[0]) * 0.5, (mn[1] + mx[1]) * 0.5, (mn[2] + mx[2]) * 0.5);
        let (r, hy) = ((mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5);
        let h = if t == 1 { py_max(0.0, hy - r) } else { hy };
        prims.push((Prim::Tube { cyl: t != 1, p0: zbn::xf(mat, [cx, cy - h, cz]), p1: zbn::xf(mat, [cx, cy + h, cz]), r }, flags));
    }
    Ok(())
}

// =====================================================================================================================
// candidate lines
// =====================================================================================================================
/// box_line: top line a, b, half width, height of a thin box, or None.
fn box_line(v: [V3; 4]) -> Option<(V3, V3, f64, f64)> {
    let (r, c) = zbn::box_corners(v);
    let e: Vec<V3> = [1, 2, 3].iter().map(|&k| zbn::sub(r[k], v[0])).collect();
    let l: Vec<f64> = e.iter().map(|&x| length(x)).collect();
    if py_min(py_min(l[0], l[1]), l[2]) < 1e-4 {
        return None;
    }
    let mut i = 0;
    for k in 1..3 {
        if l[k] > l[i] {
            i = k;
        }
    }
    let rest: Vec<usize> = (0..3).filter(|&k| k != i).collect();
    let up = if e[rest[1]][2].abs() / l[rest[1]] > e[rest[0]][2].abs() / l[rest[0]] { rest[1] } else { rest[0] };
    let side = if up == rest[0] { rest[1] } else { rest[0] };
    if e[up][2].abs() / l[up] < 0.8 {
        return None;
    }
    if l[side] > BOX_W_MAX || l[up] > BOX_H_MAX || l[i] < PRIM_MIN {
        return None;
    }
    let u = e[i].map(|x| x / l[i]);
    let s = if e[up][2] > 0.0 { 1.0 } else { -1.0 };
    let hu = e[up].map(|x| x * 0.5 * s);
    let top_c = [c[0] + hu[0], c[1] + hu[1], c[2] + hu[2]];
    let p0 = [0, 1, 2].map(|k| top_c[k] - u[k] * l[i] * 0.5);
    let p1 = [0, 1, 2].map(|k| top_c[k] + u[k] * l[i] * 0.5);
    Some((p0, p1, l[side] * 0.5, l[up]))
}

/// prim_line: (a, b, half width, depth below the top, prim id).
fn prim_line(p: &Prim) -> Option<(V3, V3, f64, f64, u8)> {
    match *p {
        Prim::Tube { cyl, p0, p1, r } => {
            if !(0.004 <= r && r <= TUBE_R_MAX) {
                return None;
            }
            Some(([p0[0], p0[1], p0[2] + r], [p1[0], p1[1], p1[2] + r], r, 2.0 * r, cyl as u8))
        }
        Prim::Box(v) => box_line(v).map(|(a, b, hw, h)| (a, b, hw, h, 2)),
    }
}

fn shape_ok(a: V3, b: V3) -> bool {
    let run = py_hypot(b[0] - a[0], b[1] - a[1]);
    run >= PRIM_MIN && (b[2] - a[2]).abs() <= SLOPE_MAX * run
}

// =====================================================================================================================
// ground index
// =====================================================================================================================
/// Cells hold indices into `tris` (Python shares one tuple per triangle; copying it per 0.5 m cell paged at 40+ GB).
#[derive(Default)]
struct Ground {
    tris: Vec<[f64; 9]>,
    cells: HashMap<(i64, i64), Vec<u32>>,
}

impl Ground {
    fn add(&mut self, a: V3, b: V3, c: V3) {
        let det = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
        let n = zbn::cross(zbn::sub(b, a), zbn::sub(c, a));
        let nl = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt();
        if nl < 1e-12 || n[2].abs() < 0.02 * nl || det.abs() < 1e-10 {
            return;
        }
        let k = 1.0 / 0.5;
        let mn = |i: usize| py_min(py_min(a[i], b[i]), c[i]);
        let mx = |i: usize| py_max(py_max(a[i], b[i]), c[i]);
        let (x0, x1) = (floor_i(mn(0) * k), floor_i(mx(0) * k));
        let (y0, y1) = (floor_i(mn(1) * k), floor_i(mx(1) * k));
        if (x1 - x0 + 1) * (y1 - y0 + 1) > 16384 {
            return;
        }
        let inv = 1.0 / det;
        let p1 = ((b[1] - c[1]) * inv, (c[0] - b[0]) * inv);
        let p2 = ((c[1] - a[1]) * inv, (a[0] - c[0]) * inv);
        let t = [p1.0, p1.1, -(p1.0 * c[0] + p1.1 * c[1]), p2.0, p2.1, -(p2.0 * c[0] + p2.1 * c[1]), a[2] - c[2], b[2] - c[2], c[2]];
        let ti = self.tris.len() as u32;
        self.tris.push(t);
        for x in x0..=x1 {
            for y in y0..=y1 {
                self.cells.entry((x, y)).or_default().push(ti);
            }
        }
    }
    fn zs(&self, x: f64, y: f64, out: &mut Vec<f64>) {
        out.clear();
        let Some(lst) = self.cells.get(&(floor_i(x / 0.5), floor_i(y / 0.5))) else { return };
        for &i in lst {
            let [ax, ay, ac, bx, by, bc, za, zb, zc] = self.tris[i as usize];
            let l1 = ax * x + ay * y + ac;
            if l1 < -1e-6 {
                continue;
            }
            let l2 = bx * x + by * y + bc;
            if l2 < -1e-6 || l1 + l2 > 1.000001 {
                continue;
            }
            out.push(zc + l1 * za + l2 * zb);
        }
    }
}

struct Line {
    a: V3,
    b: V3,
    hw: f64,
    depth: f64,
    prim: u8,
    hi: bool,
}

/// judge: the ok runs of a candidate as (a, b, median height) pieces.
fn judge(c: &Line, g: &Ground) -> Vec<(V3, V3, f64)> {
    let (a, b) = (c.a, c.b);
    let l = length(zbn::sub(b, a));
    let n = 2.max((l / STEP) as usize + 1);
    let run = py_hypot(b[0] - a[0], b[1] - a[1]);
    let (ux, uy) = if run > 1e-6 { ((b[0] - a[0]) / run, (b[1] - a[1]) / run) } else { (1.0, 0.0) };
    let (nx, ny) = (-uy, ux);
    let side = c.hw + SIDE_OFF;
    let mut zs = Vec::new();
    let mut zs2 = Vec::new();
    let mut sample = |f: f64| -> (bool, Option<f64>) {
        let p = [a[0] + (b[0] - a[0]) * f, a[1] + (b[1] - a[1]) * f, a[2] + (b[2] - a[2]) * f];
        g.zs(p[0], p[1], &mut zs);
        let bottom = p[2] - c.depth - 0.01;
        let mut gz: Option<f64> = None;
        for &z in &zs {
            if z < bottom && gz.is_none_or(|g| z > g) {
                gz = Some(z);
            }
        }
        let h = gz.map(|g| p[2] - g);
        match h {
            Some(h) if (H_MIN..=H_MAX).contains(&h) => {}
            _ => return (false, h),
        }
        let (lo, hi) = (p[2] + 0.02, p[2] + BURY);
        let mut buried = zs.iter().any(|&z| lo < z && z < hi);
        for s in [-BURY_SIDE, BURY_SIDE] {
            if buried {
                break;
            }
            g.zs(p[0] + nx * s, p[1] + ny * s, &mut zs2);
            buried = zs2.iter().any(|&z| lo < z && z < hi);
        }
        if buried {
            // a cap the clearance removes: nothing just past the clearance volume on either side
            let mut capped = true;
            for s in [-(c.hw + CAP_OUT), c.hw + CAP_OUT] {
                g.zs(p[0] + nx * s, p[1] + ny * s, &mut zs2);
                if zs2.iter().any(|&z| lo < z && z < hi) {
                    capped = false;
                    break;
                }
            }
            if !capped {
                return (false, h);
            }
        }
        let lo = p[2] - LIP_DROP;
        let mut opened = 0;
        for s in [-side, side] {
            g.zs(p[0] + nx * s, p[1] + ny * s, &mut zs2);
            if !zs2.iter().any(|&z| lo < z && z < hi) {
                opened += 1;
            }
        }
        (opened >= OPEN_MIN, h)
    };
    if n > 4 && ![0.1, 0.5, 0.9].iter().any(|&f| sample(f).0) {
        return Vec::new();
    }
    let (mut oks, mut hs) = (Vec::with_capacity(n), Vec::with_capacity(n));
    for i in 0..n {
        let (ok, h) = sample((i as f64 + 0.5) / n as f64);
        oks.push(ok);
        hs.push(h);
    }
    let mut pieces = Vec::new();
    let mut i = 0;
    while i < n {
        if !oks[i] {
            i += 1;
            continue;
        }
        let mut j = i;
        while j + 1 < n && oks[j + 1] {
            j += 1;
        }
        let (f0, f1) = (i as f64 / n as f64, (j + 1) as f64 / n as f64);
        if (f1 - f0) * l >= py_min(PIECE_MIN, l * 0.99) {
            let pa = [0, 1, 2].map(|k| a[k] + (b[k] - a[k]) * f0);
            let pb = [0, 1, 2].map(|k| a[k] + (b[k] - a[k]) * f1);
            let mut hh: Vec<f64> = hs[i..=j].iter().flatten().copied().collect();
            hh.sort_by(|x, y| x.partial_cmp(y).unwrap());
            pieces.push((pa, pb, hh[hh.len() / 2]));
        }
        i = j + 1;
    }
    pieces
}

// =====================================================================================================================
// stage geom: one container
// =====================================================================================================================
#[derive(Clone)]
struct Rail {
    a: V3,
    b: V3,
    hw: f64,
    prim: u8,
    h: Option<f64>,
    kind: u8,
    src: u8,
    arch: u64,
    pts: Option<Vec<V3>>,
}

#[derive(Default)]
struct GeomOut {
    files: u64,
    errors: u64,
    rails: Vec<Rail>,
    failed: Option<String>,
}

/// Entries of an archive as `vicerpf extract` writes them (non-recursive) whose name matches `pat`, by path
/// ('\' between parts, the order the Python's sorted() file list has); a repeated path keeps the last entry.
fn files_of<'a>(game: &Game, a: &'a Archive, pat: &str) -> BTreeMap<String, &'a Entry> {
    let mut m = BTreeMap::new();
    for e in &a.entries {
        let n = game.name(e);
        if crate::placement::glob(pat, &n) {
            m.insert(n.replace('/', "\\"), e);
        }
    }
    m
}

/// Debug: SKATE_TRACE_AT="x,y,z,r" prints, for one spot, every rail-like primitive and triangle within r,
/// and how each candidate there is judged (why a rail is or is not made). Unset: nothing.
fn trace_at() -> Option<(V3, f64)> {
    let v: Vec<f64> = std::env::var("SKATE_TRACE_AT").ok()?.split(',').filter_map(|x| x.trim().parse().ok()).collect();
    (v.len() == 4).then(|| ([v[0], v[1], v[2]], v[3]))
}

fn fmt3(p: V3) -> String {
    format!("({:.2}, {:.2}, {:.2})", p[0], p[1], p[2])
}

/// SKATE_TRACE_AT: the rail-like primitives and the triangles of one file within `r` of `q`.
fn trace_parts_near((q, r): (V3, f64), label: &str, path: &str, b: &[u8], geos: &[Geo], prims: &[(Prim, u64)]) {
    for (p, fl) in prims {
        let (p0, p1, what) = match *p {
            Prim::Tube { cyl, p0, p1, r } => (p0, p1, format!("{} r {:.3}", if cyl { "cylinder" } else { "capsule" }, r)),
            Prim::Box(v) => (v[0], v[3], "box".to_string()),
        };
        if seg3_dist(q, p0, p1) > r {
            continue;
        }
        let line = prim_line(p);
        eprintln!(
            "trace {} {path}: {what} {}->{} flags {fl:x}: line {}",
            label,
            fmt3(p0),
            fmt3(p1),
            match line {
                Some((la, lb, hw, d, _)) => format!("{}->{} hw {hw:.3} depth {d:.3}, shape ok {}", fmt3(la), fmt3(lb), shape_ok(la, lb)),
                None => "none (not thin / not a rail shape)".into(),
            }
        );
    }
    let mut n = 0;
    for g in geos {
        let (lo, hi) = g.bbox;
        if (0..3).any(|k| q[k] < lo[k] - r || q[k] > hi[k] + r) {
            continue;
        }
        let (Ok(v), Ok(ts)) = (g.verts(b), g.tris(b)) else { continue };
        for [i0, i1, i2] in ts {
            let (Some(&t0), Some(&t1), Some(&t2)) = (v.get(i0), v.get(i1), v.get(i2)) else { continue };
            let c = [(t0[0] + t1[0] + t2[0]) / 3.0, (t0[1] + t1[1] + t2[1]) / 3.0, (t0[2] + t1[2] + t2[2]) / 3.0];
            if length(zbn::sub(c, q)) > r {
                continue;
            }
            n += 1;
            if n <= 120 {
                eprintln!("trace {} {path}: tri {} {} {} flags {:x} include {:x}", label, fmt3(t0), fmt3(t1), fmt3(t2), g.flags, g.include_flags);
            }
        }
    }
    if n > 0 {
        eprintln!("trace {} {path}: {n} triangles within {r} m", label);
    }
}

/// SKATE_TRACE_AT: how each candidate line within `r` of `q` is judged, and the ground heights along it.
fn trace_judgements_near((q, r): (V3, f64), label: &str, uniq: &[Line], gr: &Ground) {
    for c in uniq.iter().filter(|c| seg3_dist(q, c.a, c.b) <= r) {
        let pieces = judge(c, gr);
        eprintln!(
            "trace {} judge {}->{} hw {:.3}: {} pieces {}",
            label,
            fmt3(c.a),
            fmt3(c.b),
            c.hw,
            pieces.len(),
            pieces.iter().map(|(pa, pb, h)| format!("{}->{} h {h:.2}", fmt3(*pa), fmt3(*pb))).collect::<Vec<_>>().join(", ")
        );
        let mut zs = Vec::new();
        for f in [0.05, 0.25, 0.5, 0.75, 0.95] {
            let p = [0, 1, 2].map(|k| c.a[k] + (c.b[k] - c.a[k]) * f);
            gr.zs(p[0], p[1], &mut zs);
            eprintln!("trace   at {f:.2} {}: ground z under {:?}", fmt3(p), zs.iter().map(|z| (z * 100.0).round() / 100.0).collect::<Vec<_>>());
        }
    }
}

fn do_container(game: &Game, a: &Archive) -> GeomOut {
    let trace = trace_at();
    let mut res = GeomOut::default();
    let mut loaded: Vec<(Vec<Geo>, Vec<(Prim, u64)>, Vec<u8>)> = Vec::new();
    let mut lines: Vec<Line> = Vec::new();
    let r: R<()> = (|| {
        for (path, e) in files_of(game, a, "*.zbn") {
            let base = path.rsplit('\\').next().unwrap();
            if !base.ends_with(".zbn") {
                continue;
            }
            res.files += 1;
            let Ok(b) = a.read(&game.exe, e) else {
                res.errors += 1;
                continue;
            };
            let (mut geos, mut prims) = (Vec::new(), Vec::new());
            if walk(&b, 0, &None, 0, &mut geos, &mut prims).is_err() {
                res.errors += 1;
                continue;
            }
            let hi = base.starts_with("hi@");
            for g in &geos {
                let nt = (0..g.np).filter(|&k| matches!(g.ty(&b, k), Ok(0))).count();
                if nt != g.np {
                    g.prims(&b, &mut prims)?;
                }
            }
            if let Some(spot) = trace {
                trace_parts_near(spot, &a.label, &path, &b, &geos, &prims);
            }
            for (p, _) in &prims {
                let Some((a, b, hw, depth, prim)) = prim_line(p) else { continue };
                if !shape_ok(a, b) {
                    continue;
                }
                lines.push(Line { a, b, hw, depth, prim, hi });
            }
            loaded.push((geos, prims, b));
        }
        Ok(())
    })();
    if r.is_err() {
        res.failed = Some("a geometry the Python cannot read either (its worker would stop)".into());
        return res;
    }
    // identical lines (mover and hi@ sets): one is judged, the hi@ one when there is one
    let mut uniq: Vec<Line> = Vec::new();
    let mut at: HashMap<[u64; 6], usize> = HashMap::new();
    for c in lines {
        let k = [c.a[0], c.a[1], c.a[2], c.b[0], c.b[1], c.b[2]].map(|v| py_round_n(v, 2).to_bits());
        match at.get(&k) {
            None => {
                at.insert(k, uniq.len());
                uniq.push(c);
            }
            Some(&i) if c.hi => uniq[i] = c,
            _ => {}
        }
    }
    if uniq.is_empty() {
        return res;
    }
    let mut keys: HashSet<(i64, i64)> = HashSet::new();
    for c in &uniq {
        for x in floor_i((py_min(c.a[0], c.b[0]) - 0.5) / 4.0)..=floor_i((py_max(c.a[0], c.b[0]) + 0.5) / 4.0) {
            for y in floor_i((py_min(c.a[1], c.b[1]) - 0.5) / 4.0)..=floor_i((py_max(c.a[1], c.b[1]) + 0.5) / 4.0) {
                keys.insert((x, y));
            }
        }
    }
    let meets = |lo: [f64; 2], hi: [f64; 2]| -> bool {
        for x in floor_i(lo[0] / 4.0)..=floor_i(hi[0] / 4.0) {
            for y in floor_i(lo[1] / 4.0)..=floor_i(hi[1] / 4.0) {
                if keys.contains(&(x, y)) {
                    return true;
                }
            }
        }
        false
    };
    let plan = |t: &Tri| -> ([f64; 2], [f64; 2]) {
        let mn = |i: usize| py_min(py_min(t[0][i], t[1][i]), t[2][i]);
        let mx = |i: usize| py_max(py_max(t[0][i], t[1][i]), t[2][i]);
        ([mn(0), mn(1)], [mx(0), mx(1)])
    };
    let mut gr = Ground::default();
    let mut tl: Vec<Tri> = Vec::new();
    let r: R<()> = (|| {
        for (geos, prims, b) in &loaded {
            for g in geos {
                if !meets([g.bbox.0[0], g.bbox.0[1]], [g.bbox.1[0], g.bbox.1[1]]) {
                    continue;
                }
                let v = g.verts(b)?;
                for [i0, i1, i2] in g.tris(b)? {
                    let t = [*v.get(i0).ok_or(Bad)?, *v.get(i1).ok_or(Bad)?, *v.get(i2).ok_or(Bad)?];
                    let (lo, hi) = plan(&t);
                    if meets(lo, hi) {
                        gr.add(t[0], t[1], t[2]);
                    }
                }
            }
            for (p, _) in prims {
                if let Some(pl) = prim_line(p) {
                    if shape_ok(pl.0, pl.1) {
                        continue;
                    }
                }
                tl.clear();
                match *p {
                    Prim::Box(v) => zbn::box_tris(v, &mut tl),
                    Prim::Tube { p0, p1, r, .. } => zbn::tube4_tris(p0, p1, r, &mut tl),
                }
                for t in &tl {
                    let (lo, hi) = plan(t);
                    if meets(lo, hi) {
                        gr.add(t[0], t[1], t[2]);
                    }
                }
            }
        }
        Ok(())
    })();
    if r.is_err() {
        res.failed = Some("a geometry the Python cannot read either (its worker would stop)".into());
        return res;
    }
    if let Some(spot) = trace {
        trace_judgements_near(spot, &a.label, &uniq, &gr);
    }
    for c in &uniq {
        for (pa, pb, h) in judge(c, &gr) {
            res.rails.push(Rail {
                a: pa.map(|v| py_round_n(v, 4)),
                b: pb.map(|v| py_round_n(v, 4)),
                hw: py_round_n(c.hw, 4),
                prim: c.prim,
                h: Some(py_round_n(h, 3)),
                kind: 1,
                src: 1,
                arch: 0,
                pts: None,
            });
        }
    }
    res
}

// =====================================================================================================================
// stage name: prop templates + placements
// =====================================================================================================================
type TRail = (V3, V3, f64, u8);

fn plan_dist(p: V3, a: V3, b: V3) -> (f64, f64) {
    let (dx, dy) = (b[0] - a[0], b[1] - a[1]);
    let l2 = dx * dx + dy * dy;
    let t = if l2 < 1e-12 { 0.0 } else { py_max(0.0, py_min(1.0, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / l2)) };
    (py_hypot(p[0] - a[0] - dx * t, p[1] - a[1] - dy * t), a[2] + (b[2] - a[2]) * t)
}

/// template_rails: rails of one prop's embedded bound in prop space (None = no usable bound).
fn template_rails(b: &[u8]) -> Option<Vec<TRail>> {
    let roots = zbn::find_embedded(b, b.len()).ok()?;
    let mut parts = Vec::new();
    if let Some(&r) = roots.first() {
        zbn::load_parts(b, r, &None, &mut parts).ok()?;
    }
    if parts.is_empty() {
        return None;
    }
    let zmin = parts.iter().map(|p| p.bbox.0[2]).fold(f64::INFINITY, py_min);
    let mut rails: Vec<TRail> = Vec::new();
    for p in &parts {
        let v = &p.verts;
        let mut got = false;
        for &(t, ix, r) in &p.polys {
            let pl = match t {
                zbn::P_CAPSULE | zbn::P_CYLINDER => prim_line(&Prim::Tube { cyl: t == zbn::P_CYLINDER, p0: v[ix[0]], p1: v[ix[1]], r }),
                zbn::P_BOX => prim_line(&Prim::Box(ix.map(|i| v[i]))),
                _ => continue,
            };
            if let Some(pl) = pl {
                if shape_ok(pl.0, pl.1) {
                    rails.push((pl.0, pl.1, pl.2, pl.4));
                    got = true;
                }
            }
        }
        if !got && p.polys.iter().any(|x| x.0 == zbn::P_TRI) {
            let (mn, mx) = p.bbox;
            let (dx, dy, dz) = (mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]);
            if dz <= BOX_H_MAX && py_min(dx, dy) <= BOX_W_MAX && py_max(dx, dy) >= PIECE_MIN {
                let (cx, cy) = ((mn[0] + mx[0]) * 0.5, (mn[1] + mx[1]) * 0.5);
                let (a, b) = if dx >= dy { ([mn[0], cy, mx[2]], [mx[0], cy, mx[2]]) } else { ([cx, mn[1], mx[2]], [cx, mx[1], mx[2]]) };
                rails.push((a, b, py_min(dx, dy) * 0.5, 3));
            }
        }
    }
    let keep: Vec<TRail> = rails
        .into_iter()
        .filter(|r| {
            let h = py_min(r.0[2], r.1[2]) - zmin;
            H_MIN - 0.05 <= h && h <= H_MAX + 0.2
        })
        .collect();
    let mut out = Vec::new();
    for (i, &(a, b, hw, pid)) in keep.iter().enumerate() {
        let mid = [0, 1, 2].map(|k| (a[k] + b[k]) * 0.5);
        let lower = keep.iter().enumerate().any(|(j, &(a2, b2, _, _))| {
            if i == j {
                return false;
            }
            let (d, z2) = plan_dist(mid, a2, b2);
            d < 0.15 && LOWER_DZ.0 < z2 - mid[2] && z2 - mid[2] < LOWER_DZ.1
        });
        if !lower {
            out.push((a, b, hw, pid));
        }
    }
    Some(out)
}

fn qrot(q: [f64; 4], v: V3) -> V3 {
    let [x, y, z, w] = q;
    let (cx, cy, cz) = (y * v[2] - z * v[1], z * v[0] - x * v[2], x * v[1] - y * v[0]);
    let (ccx, ccy, ccz) = (y * cz - z * cy, z * cx - x * cz, x * cy - y * cx);
    [v[0] + 2.0 * (w * cx + ccx), v[1] + 2.0 * (w * cy + ccy), v[2] + 2.0 * (w * cz + ccz)]
}

struct Ent {
    k: u64,
    pos: V3,
    q: [f64; 4],
    sxy: f64,
    sz: f64,
}

/// do_meta: entity records of the selected archetypes in one *_metadata.rpf (the Python's regex scan: matches do
/// not overlap).
fn do_meta(game: &Game, a: &Archive, keys: &HashSet<u64>, first: &[bool; 256]) -> (u64, u64, Vec<Ent>) {
    let (mut nfiles, mut nbytes, mut ents) = (0, 0, Vec::new());
    for (_, e) in files_of(game, a, "*") {
        let Ok(d) = a.read(&game.exe, e) else { continue };
        nfiles += 1;
        nbytes += d.len() as u64;
        let f = |o: usize| f32::from_le_bytes(d[o..o + 4].try_into().unwrap()) as f64;
        let mut r = 0;
        while r + 8 <= d.len() {
            if !first[d[r] as usize] {
                r += 1;
                continue;
            }
            let k = u64::from_le_bytes(d[r..r + 8].try_into().unwrap());
            if !keys.contains(&k) {
                r += 1;
                continue;
            }
            let at = r;
            r += 8;
            if at < 0x10 || at + 0x3C > d.len() || at % 8 != 0 {
                continue;
            }
            let q = [f(at - 0x10), f(at - 0xC), f(at - 8), f(at - 4)];
            let mut s = NeumaierSum::new();
            for c in q {
                s.add(c * c);
            }
            if !q.iter().all(|c| c.is_finite()) || (s.value() - 1.0).abs() > 1e-3 {
                continue;
            }
            let pos = [f(at + 0x18), f(at + 0x1C), f(at + 0x20)];
            if !pos.iter().all(|c| c.is_finite() && c.abs() < 30000.0) {
                continue;
            }
            let (sxy, sz) = (f(at + 0x34), f(at + 0x38));
            if !(0.05 < sxy && sxy < 20.0 && 0.05 < sz && sz < 20.0) {
                continue;
            }
            ents.push(Ent { k, pos, q, sxy, sz });
        }
    }
    (nfiles, nbytes, ents)
}

fn prop_stage(game: &Game, archives: &[Archive], opts: &Opts, log: &Log, prog: &Progress) -> Result<Vec<Rail>> {
    let t0 = std::time::Instant::now();
    let name_re = regex::Regex::new(r"(railing|handrail|guardrail|guard_rail|fence_rail|fencerail|fence_rails|fencetech_rail|_rail_stand_|fence_barrier_metal|barrier_metal_0|crash_barrier)").unwrap();
    // 2026-12-10 (user): movers (plugin ini dyn_mover_patterns default) are never prebaked: the plugin follows them
    // live. Same rule in gen_skate_map_rails.py.
    let skip_re = regex::Regex::new(r"(batch|slod|_lod|_frame$|towel|clothing|coat_rail|shelving|_track_|sign|signal|sleeper|railcar|trailer|_rope|_planks|ladder|_post(_nc)?$|bracket|_cover_|prefab_am_bridge_|_bascule|barrier_bridge|drawbridge)").unwrap();
    let mut lst = find(game, archives, "*.zft");
    lst.extend(find(game, archives, "*.zdr"));
    lst.retain(|l| l.contains("levels/americas/props/") && !l.contains("core_bvh4"));
    let mut paths: BTreeMap<String, String> = BTreeMap::new();
    for line in &lst {
        let base = line.rsplit('/').next().unwrap();
        let (name, ext) = match base.rfind('.') {
            Some(i) if i > 0 => (&base[..i], &base[i..]),
            _ => (base, ""),
        };
        if name_re.is_match(name) && !skip_re.is_match(name) && (!paths.contains_key(name) || ext == ".zft") {
            paths.insert(name.to_string(), line.clone());
        }
    }
    log.line(&format!("name source: {} prop archetypes match the rail name rule (of {} prop drawables / fragments)", paths.len(), lst.len()));
    let by_label: HashMap<&str, &Archive> = archives.iter().map(|a| (a.label.as_str(), a)).collect();
    // templates, by name (sorted)
    let templates: Vec<(String, Vec<TRail>)> = paths
        .par_iter()
        .map(|(name, p)| {
            let (arch, ent) = p.rsplit_once('/').unwrap();
            let bytes = by_label.get(arch).and_then(|a| {
                let e = a.entries.iter().filter(|e| crate::placement::glob(ent, &game.name(e))).last()?;
                a.read(&game.exe, e).ok()
            });
            (name.clone(), bytes.and_then(|b| template_rails(&b)).unwrap_or_default())
        })
        .collect();
    let with_r: BTreeMap<&str, &Vec<TRail>> = templates.iter().filter(|t| !t.1.is_empty()).map(|t| (t.0.as_str(), &t.1)).collect();
    log.line(&format!(
        "templates: {} archetypes decoded, {} with rails ({} template rails)",
        templates.len(),
        with_r.len(),
        with_r.values().map(|v| v.len()).sum::<usize>()
    ));
    if with_r.is_empty() {
        return Ok(Vec::new());
    }
    let by_key: HashMap<u64, &str> = with_r.keys().map(|n| (vicerpf_core::hash::name64(n), *n)).collect();
    let keys: HashSet<u64> = by_key.keys().copied().collect();
    let mut first = [false; 256];
    for k in &keys {
        first[(k & 0xFF) as usize] = true;
    }
    let mut metas: Vec<&Archive> = archives
        .iter()
        .filter(|a| crate::placement::glob("*_metadata.rpf", &a.label) && a.label.contains("levels/americas/map/") && a.label.contains(opts.only_meta.as_str()))
        .collect();
    metas.sort_by(|a, b| a.label.cmp(&b.label));
    log.line(&format!("placements: scanning {} *_metadata.rpf containers for {} archetypes", metas.len(), keys.len()));
    let done = AtomicUsize::new(0);
    let scans: Vec<(u64, u64, Vec<Ent>)> = metas
        .par_iter()
        .map(|a| {
            let s = do_meta(game, a, &keys, &first);
            let d = done.fetch_add(1, Ordering::Relaxed) + 1;
            prog.report_n(d, metas.len(), 80.0, 90.0, &format!("placements: containers {d} / {}", metas.len()));
            s
        })
        .collect();
    let mut seen: HashSet<(u64, [u64; 3])> = HashSet::new();
    let (mut nfiles, mut nbytes, mut nents) = (0, 0, 0);
    let mut rails = Vec::new();
    let mut per: HashMap<&str, u64> = HashMap::new();
    for (f, b, ents) in &scans {
        nfiles += f;
        nbytes += b;
        for e in ents {
            if !seen.insert((e.k, e.pos.map(|c| py_round_n(c, 2).to_bits()))) {
                continue;
            }
            nents += 1;
            let Some(&n) = by_key.get(&e.k) else { continue };
            *per.entry(n).or_default() += 1;
            let q = [-e.q[0], -e.q[1], -e.q[2], e.q[3]];
            let s = [e.sxy, e.sxy, e.sz];
            for &(ta, tb, hw, prim) in with_r[n].iter() {
                let pts = [ta, tb].map(|v| {
                    let w = qrot(q, [v[0] * s[0], v[1] * s[1], v[2] * s[2]]);
                    [w[0] + e.pos[0], w[1] + e.pos[1], w[2] + e.pos[2]]
                });
                if !shape_ok(pts[0], pts[1]) {
                    continue;
                }
                rails.push(Rail { a: pts[0], b: pts[1], hw: hw * s[0], prim, h: None, kind: 2, src: 2, arch: e.k, pts: None });
            }
        }
    }
    log.line(&format!(
        "placements: {nfiles} metadata files ({:.1} GB) -> {nents} placements of rail-named props; prop stage: {} world prop rails, {:.0} s",
        nbytes as f64 / 1e9,
        rails.len(),
        t0.elapsed().as_secs_f64()
    ));
    Ok(rails)
}

// =====================================================================================================================
// merge
// =====================================================================================================================
fn direction(r: &Rail) -> V3 {
    let d = zbn::sub(r.b, r.a);
    let l = length(d);
    if l > 1e-9 {
        d.map(|x| x / l)
    } else {
        [1.0, 0.0, 0.0]
    }
}

fn seg3_dist(p: V3, a: V3, b: V3) -> f64 {
    let ab = zbn::sub(b, a);
    let l2 = sq(ab[0]) + sq(ab[1]) + sq(ab[2]);
    let t = if l2 < 1e-12 { 0.0 } else { py_max(0.0, py_min(1.0, ((p[0] - a[0]) * ab[0] + (p[1] - a[1]) * ab[1] + (p[2] - a[2]) * ab[2]) / l2)) };
    let q = [a[0] + ab[0] * t, a[1] + ab[1] * t, a[2] + ab[2] * t];
    length(zbn::sub(p, q))
}

fn parallel(r1: &Rail, r2: &Rail, cosmin: f64) -> bool {
    let (d1, d2) = (direction(r1), direction(r2));
    let mut s = NeumaierSum::new();
    for k in 0..3 {
        s.add(d1[k] * d2[k]);
    }
    s.value().abs() >= cosmin
}

#[derive(Default)]
struct Grid {
    m: HashMap<(i64, i64), Vec<usize>>,
}
impl Grid {
    fn keys(r: &Rail, pad: f64) -> impl Iterator<Item = (i64, i64)> {
        let (x0, x1) = (py_min(r.a[0], r.b[0]) - pad, py_max(r.a[0], r.b[0]) + pad);
        let (y0, y1) = (py_min(r.a[1], r.b[1]) - pad, py_max(r.a[1], r.b[1]) + pad);
        let (ya, yb) = (floor_i(y0 / 2.0), floor_i(y1 / 2.0));
        (floor_i(x0 / 2.0)..=floor_i(x1 / 2.0)).flat_map(move |x| (ya..=yb).map(move |y| (x, y)))
    }
    fn add(&mut self, i: usize, r: &Rail) {
        for k in Grid::keys(r, 0.2) {
            self.m.entry(k).or_default().push(i);
        }
    }
    /// The Python's set, sorted.
    fn near(&self, r: &Rail, pad: f64) -> BTreeSet<usize> {
        let mut s = BTreeSet::new();
        for k in Grid::keys(r, pad) {
            if let Some(v) = self.m.get(&k) {
                s.extend(v.iter().copied());
            }
        }
        s
    }
}

fn covered(r: &Rail, by: &Rail, cos_dup: f64) -> bool {
    if !parallel(r, by, cos_dup) {
        return false;
    }
    let mid = [0, 1, 2].map(|k| (r.a[k] + r.b[k]) * 0.5);
    let tol = DUP_D + py_max(r.hw, by.hw) * 0.5;
    [r.a, r.b, mid].iter().all(|&p| seg3_dist(p, by.a, by.b) <= tol)
}

fn pts_of(r: &Rail) -> Vec<V3> {
    r.pts.clone().unwrap_or_else(|| vec![r.a, r.b])
}

fn rail_len(r: &Rail) -> f64 {
    let p = pts_of(r);
    let mut s = NeumaierSum::new();
    for i in 0..p.len() - 1 {
        s.add(length(zbn::sub(p[i + 1], p[i])));
    }
    s.value()
}

fn merge(rails: Vec<Rail>, log: &Log) -> Vec<Rail> {
    let (cos_dup, cos_join, cosmax) = (cos_deg(DUP_DEG), cos_deg(JOIN_DEG), cos_deg(CHAIN_DEG));
    log.line(&format!("merge: {} input pieces", rails.len()));
    let mut rails: Vec<Rail> = rails.into_iter().filter(|r| !(r.prim == 2 && r.h.is_some_and(|h| h < BOX_H_MIN_TOP))).collect();
    // 1. duplicates: longest first (stable)
    let key: Vec<f64> = rails.iter().map(|r| -length(zbn::sub(r.b, r.a))).collect();
    let mut ord: Vec<usize> = (0..rails.len()).collect();
    ord.sort_by(|&i, &j| key[i].partial_cmp(&key[j]).unwrap());
    let mut taken: Vec<Option<Rail>> = rails.drain(..).map(Some).collect();
    let rails: Vec<Rail> = ord.iter().map(|&i| taken[i].take().unwrap()).collect();
    let mut g = Grid::default();
    let mut kept: Vec<Rail> = Vec::new();
    let mut dup = 0;
    for r in rails {
        let hit = g.near(&r, 0.1).into_iter().find(|&j| covered(&r, &kept[j], cos_dup));
        if let Some(j) = hit {
            let h = &mut kept[j];
            h.src |= r.src;
            if r.src & 2 != 0 && h.arch == 0 {
                h.arch = r.arch;
            }
            dup += 1;
            continue;
        }
        g.add(kept.len(), &r);
        kept.push(r);
    }
    log.line(&format!("merge: {dup} duplicates dropped -> {}", kept.len()));
    // 2. joins
    let mut joins = 0;
    let mut g = Grid::default();
    for (i, r) in kept.iter().enumerate() {
        g.add(i, r);
    }
    let mut alive = vec![true; kept.len()];
    for i in 0..kept.len() {
        if !alive[i] {
            continue;
        }
        let mut grown = true;
        while grown {
            grown = false;
            let r = kept[i].clone();
            for j in g.near(&r, JOIN_GAP) {
                if j == i || !alive[j] {
                    continue;
                }
                let s = &kept[j];
                if r.kind != s.kind || !parallel(&r, s, cos_join) {
                    continue;
                }
                let mut dmin = f64::INFINITY;
                for pa in [r.a, r.b] {
                    for pb in [s.a, s.b] {
                        dmin = py_min(dmin, length(zbn::sub(pa, pb)));
                    }
                }
                if dmin > JOIN_GAP {
                    continue;
                }
                let ends = [r.a, r.b, s.a, s.b];
                let mut far = (ends[0], ends[0]);
                let mut best = f64::NEG_INFINITY;
                for p in ends {
                    for q in ends {
                        let d = length(zbn::sub(p, q));
                        if d > best {
                            best = d;
                            far = (p, q);
                        }
                    }
                }
                if ends.iter().any(|&p| seg3_dist(p, far.0, far.1) > JOIN_OFF) {
                    continue;
                }
                let mut nr = r.clone();
                nr.a = far.0;
                nr.b = far.1;
                nr.hw = py_max(r.hw, s.hw);
                nr.src = r.src | s.src;
                if nr.arch == 0 && s.arch != 0 {
                    nr.arch = s.arch;
                }
                g.add(i, &nr);
                kept[i] = nr;
                alive[j] = false;
                joins += 1;
                grown = true;
                break;
            }
        }
    }
    let kept: Vec<Rail> = kept.into_iter().zip(alive).filter(|x| x.1).map(|x| x.0).collect();
    log.line(&format!("merge: {joins} joins -> {} rails", kept.len()));
    // 3. lower bars
    let mut g = Grid::default();
    for (i, r) in kept.iter().enumerate() {
        g.add(i, r);
    }
    let lower: Vec<bool> = kept
        .par_iter()
        .enumerate()
        .map(|(i, r)| {
            let l = length(zbn::sub(r.b, r.a));
            let n = 2.max((l / 0.25) as usize);
            let near: Vec<&Rail> = g.near(r, 0.2).into_iter().filter(|&j| j != i).map(|j| &kept[j]).collect();
            let mut under = 0;
            for k in 0..n {
                let f = (k as f64 + 0.5) / n as f64;
                let p = [0, 1, 2].map(|c| r.a[c] + (r.b[c] - r.a[c]) * f);
                for s in &near {
                    let (d, z) = plan_dist(p, s.a, s.b);
                    if d < 0.15 && LOWER_DZ.0 < z - p[2] && z - p[2] < LOWER_DZ.1 {
                        under += 1;
                        break;
                    }
                }
            }
            under * 2 >= n
        })
        .collect();
    let nlow = lower.iter().filter(|x| **x).count();
    let kept: Vec<Rail> = kept.into_iter().zip(lower).filter(|x| !x.1).map(|x| x.0).collect();
    log.line(&format!("merge: {nlow} lower bars dropped"));
    let kept = chain(kept, cosmax, log);
    let n0 = kept.len();
    let kept: Vec<Rail> = kept.into_iter().filter(|r| rail_len(r) >= RAIL_MIN).collect();
    log.line(&format!("merge: {} rails under {RAIL_MIN:.1} m dropped -> {} rails", n0 - kept.len(), kept.len()));
    kept
}

fn chain(rails: Vec<Rail>, cosmax: f64, log: &Log) -> Vec<Rail> {
    let mut g = Grid::default();
    for (i, r) in rails.iter().enumerate() {
        g.add(i, r);
    }
    let end_dir = |r: &Rail, e: u8| {
        let d = direction(r);
        if e == 1 {
            d
        } else {
            [-d[0], -d[1], -d[2]]
        }
    };
    let best: HashMap<(usize, u8), (usize, u8)> = rails
        .par_iter()
        .enumerate()
        .flat_map_iter(|(i, r)| {
            let near = g.near(r, CHAIN_GAP);
            let mut out = Vec::new();
            for (e, p) in [(0u8, r.a), (1, r.b)] {
                let mut cand: Option<(f64, usize, u8)> = None;
                for &j in &near {
                    if j == i || rails[j].kind != r.kind {
                        continue;
                    }
                    let s = &rails[j];
                    for (f, q) in [(0u8, s.a), (1, s.b)] {
                        let dd = length(zbn::sub(p, q));
                        if dd > CHAIN_GAP {
                            continue;
                        }
                        let (d1, d2) = (end_dir(r, e), end_dir(s, f));
                        if -(d1[0] * d2[0] + d1[1] * d2[1] + d1[2] * d2[2]) < cosmax {
                            continue;
                        }
                        if cand.is_none_or(|c| dd < c.0) {
                            cand = Some((dd, j, f));
                        }
                    }
                }
                if let Some(c) = cand {
                    out.push(((i, e), (c.1, c.2)));
                }
            }
            out
        })
        .collect();
    let link: HashMap<(usize, u8), (usize, u8)> = best.iter().filter(|(k, v)| best.get(v) == Some(k)).map(|(k, v)| (*k, *v)).collect();
    let mut seen = vec![false; rails.len()];
    let mut out = Vec::new();
    let (mut chained, mut polys) = (0, 0);
    for i in 0..rails.len() {
        if seen[i] {
            continue;
        }
        let (mut start, mut e) = (i, 0u8);
        let mut steps = 0;
        while let Some(&(j, f)) = link.get(&(start, e)) {
            if steps >= 100000 || j == i {
                break;
            }
            start = j;
            e = 1 - f;
            steps += 1;
        }
        let (mut pts, mut members): (Vec<V3>, Vec<usize>) = (Vec::new(), Vec::new());
        let (mut cur, mut ent) = (start, e);
        loop {
            if seen[cur] {
                break;
            }
            seen[cur] = true;
            members.push(cur);
            let r = &rails[cur];
            let seq = if ent == 0 { [r.a, r.b] } else { [r.b, r.a] };
            match pts.last_mut() {
                Some(l) if length(zbn::sub(*l, seq[0])) <= CHAIN_GAP => {
                    *l = [0, 1, 2].map(|k| (l[k] + seq[0][k]) * 0.5);
                    pts.push(seq[1]);
                }
                _ => pts.extend(seq),
            }
            match link.get(&(cur, 1 - ent)) {
                Some(&(j, f)) => {
                    cur = j;
                    ent = f;
                }
                None => break,
            }
        }
        if members.len() == 1 {
            out.push(rails[members[0]].clone());
            continue;
        }
        let mut base = rails[members[0]].clone();
        base.a = pts[0];
        base.b = *pts.last().unwrap();
        base.pts = Some(pts);
        base.hw = members.iter().map(|&m| rails[m].hw).fold(rails[members[0]].hw, py_max);
        base.src = members.iter().fold(0, |s, &m| s | rails[m].src);
        chained += members.len();
        polys += 1;
        out.push(base);
    }
    log.line(&format!("merge: {chained} pieces chained into {polys} polylines"));
    out
}

// =====================================================================================================================
// output
// =====================================================================================================================
fn write_cells(rails: &[Rail], out_dir: &Path) -> Result<(usize, usize)> {
    std::fs::create_dir_all(out_dir)?;
    for f in std::fs::read_dir(out_dir)? {
        let p = f?.path();
        if p.extension().is_some_and(|x| x == "bin") {
            std::fs::remove_file(p)?;
        }
    }
    let mut cells: BTreeMap<(i64, i64), Vec<&Rail>> = BTreeMap::new();
    for r in rails {
        let (mx, my) = ((r.a[0] + r.b[0]) * 0.5, (r.a[1] + r.b[1]) * 0.5);
        cells.entry((floor_i(mx / CELL), floor_i(my / CELL))).or_default().push(r);
    }
    let mut total = 0;
    for ((cx, cy), lst) in &cells {
        let mut b: Vec<u8> = Vec::new();
        b.extend_from_slice(b"SKRL");
        b.extend_from_slice(&1u32.to_le_bytes());
        b.extend_from_slice(&(*cx as i32).to_le_bytes());
        b.extend_from_slice(&(*cy as i32).to_le_bytes());
        b.extend_from_slice(&(lst.len() as u32).to_le_bytes());
        b.extend_from_slice(&0u32.to_le_bytes());
        for r in lst {
            let mut p = pts_of(r);
            p.truncate(255);
            b.extend_from_slice(&[r.kind, r.src, p.len() as u8, r.prim]);
            b.extend_from_slice(&(r.hw as f32).to_le_bytes());
            b.extend_from_slice(&r.arch.to_le_bytes());
            for q in p {
                for c in q {
                    b.extend_from_slice(&(c as f32).to_le_bytes());
                }
            }
        }
        std::fs::write(out_dir.join(format!("{cx}_{cy}.bin")), &b)?;
        total += b.len();
    }
    Ok((cells.len(), total))
}

pub fn run(game: &Game, opts: &Opts, log: &Log, prog: &Progress) -> Result<()> {
    let t0 = std::time::Instant::now();
    prog.report(0.0, "opening the archives");
    let archives = game.archives(&[])?;
    let mut todo: Vec<&Archive> = archives
        .iter()
        .filter(|a| a.label.contains("/map/") && a.label.contains(opts.only.as_str()) && a.entries.iter().any(|e| crate::placement::glob("*.zbn", &game.name(e))))
        .collect();
    todo.sort_by(|a, b| a.label.cmp(&b.label));
    log.line(&format!("geom stage: {} containers, {} threads", todo.len(), rayon::current_num_threads()));
    // label order (as the Python pool): big-first put the largest containers in memory together and paged (36 GB)
    let done = AtomicUsize::new(0);
    let mut res: Vec<(usize, GeomOut)> = (0..todo.len())
        .into_par_iter()
        .map(|i| {
            let r = do_container(game, todo[i]);
            let d = done.fetch_add(1, Ordering::Relaxed) + 1;
            prog.report_n(d, todo.len(), 0.0, 80.0, &format!("geometry: containers {d} / {}", todo.len()));
            (i, r)
        })
        .collect();
    res.sort_by_key(|x| x.0);
    let mut pieces = Vec::new();
    let (mut files, mut errors) = (0, 0);
    for (i, r) in res {
        if let Some(why) = r.failed {
            anyhow::bail!("{}: {why}", todo[i].label);
        }
        files += r.files;
        errors += r.errors;
        pieces.extend(r.rails);
    }
    log.line(&format!("geom stage: {files} files, {errors} unreadable, {} pieces, {:.1} s", pieces.len(), t0.elapsed().as_secs_f64()));
    if opts.props {
        pieces.extend(prop_stage(game, &archives, opts, log, prog)?);
    }
    drop(archives);
    prog.report(90.0, "merging");
    let rails = merge(pieces, log);
    let (n_cells, nbytes) = write_cells(&rails, &opts.out)?;
    let km = rails.iter().map(rail_len).sum::<f64>() / 1000.0;
    log.line(&format!("output: {} rails ({km:.0} km) in {n_cells} cells, {:.2} MB -> {}; {:.1} s", rails.len(), nbytes as f64 / 1e6, opts.out.display(), t0.elapsed().as_secs_f64()));
    prog.report(100.0, "map rails done");
    Ok(())
}
