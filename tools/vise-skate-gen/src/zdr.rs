//! board-zdr: vise-skate's board model, the shop rack drawable mint_skateboards_dsp_01a rewritten in place into one deck
//! + two trucks + four wheels (port of tools/gen/gen_skateboard_zdr.py, byte-identical output; the format notes, the
//! layout constants and the method are in the Python's docstring). Same checks, same log lines; --render / --analyse
//! stay Python-only. Written as mint_counter_deli_04a.zdr (main.rs): an archetype no map section places, so the
//! override always lands (2026-12-10 board-archetype; the Python's docstring has the why).

use crate::game::Game;
use crate::pymath::{py_dist, py_fmt_g, py_max, py_max_of, py_min, py_repr, py_round, py_round_n, NeumaierSum};
use anyhow::{bail, Context, Result};
use std::f64::consts::PI;
use std::path::Path;

const ENTRY: &str = "levels.rpf/levels/americas/props/commercial/am_shop_fixings.rpf/mint_skateboards_dsp_01a.zdr";
const VFLAGS: u32 = 0x7A5B;
const PFLAGS: u32 = 0xD841;
const VIRT: usize = (VFLAGS & 0x7FFF_FFF0) as usize;
const PHYS: usize = (PFLAGS & !0xF) as usize;
const V0: u64 = 0x5000_0000;
const P0: u64 = 0x6000_0000;

const WHEEL_R: f64 = 0.030;
const WHEEL_W: f64 = 0.030;
const WHEEL_X: f64 = 0.0975;
const WHEEL_Z: f64 = 0.243;
const WHEEL_DROP: f64 = 0.082 - 0.0327;
const TRUCK_Z: f64 = 0.250;
const BASE_H: f64 = 0.012;
const BASE_HX: f64 = 0.030;
const BASE_HZ: f64 = 0.040;
const HANGER_HY: f64 = 0.011;
const HANGER_HZ: f64 = 0.014;
const POST_HX: f64 = 0.016;
const POST_HZ: f64 = 0.014;
const UV_WHEEL: [f64; 2] = [0.322, 0.110];
const UV_TRUCK: [f64; 2] = [0.120, 0.500];

type V3 = [f64; 3];

struct Buf {
    d: Vec<u8>,
    virt: usize,
}
impl Buf {
    fn u8(&self, o: usize) -> u8 {
        self.d[o]
    }
    fn u16(&self, o: usize) -> u16 {
        u16::from_le_bytes(self.d[o..o + 2].try_into().unwrap())
    }
    fn u32(&self, o: usize) -> u32 {
        u32::from_le_bytes(self.d[o..o + 4].try_into().unwrap())
    }
    fn u64(&self, o: usize) -> u64 {
        u64::from_le_bytes(self.d[o..o + 8].try_into().unwrap())
    }
    fn f32(&self, o: usize) -> f64 {
        f32::from_bits(self.u32(o)) as f64
    }
    fn put(&mut self, o: usize, b: &[u8]) -> Result<()> {
        if o + b.len() > self.d.len() {
            bail!("write at 0x{o:x}+{} outside the resource ({} bytes)", b.len(), self.d.len());
        }
        self.d[o..o + b.len()].copy_from_slice(b);
        Ok(())
    }
    fn wf32(&mut self, o: usize, v: f64) -> Result<()> {
        self.put(o, &(v as f32).to_le_bytes())
    }
    fn v(&self, o: usize) -> Result<usize> {
        let p = self.u64(o);
        if !(V0..V0 + self.virt as u64).contains(&p) {
            bail!("pointer at 0x{o:x} = 0x{p:x} is not a virtual-block pointer");
        }
        Ok((p - V0) as usize)
    }
    fn p(&self, o: usize) -> Result<usize> {
        let p = self.u64(o);
        if !(P0..P0 + (self.d.len() - self.virt) as u64).contains(&p) {
            bail!("pointer at 0x{o:x} = 0x{p:x} is not a physical-block pointer");
        }
        Ok(self.virt + (p - P0) as usize)
    }
}

fn octa_decode(w: u32) -> V3 {
    let mut x = (w & 1023) as f64 / 1023.0 * 2.0 - 1.0;
    let mut y = ((w >> 10) & 1023) as f64 / 1023.0 * 2.0 - 1.0;
    let z = 1.0 - x.abs() - y.abs();
    let t = py_max(-z, 0.0);
    x += if x >= 0.0 { -t } else { t };
    y += if y >= 0.0 { -t } else { t };
    let mut n = (x * x + y * y + z * z).sqrt();
    if n == 0.0 {
        n = 1.0;
    }
    [x / n, y / n, z / n]
}

fn octa_encode(n: V3) -> u32 {
    let s = n[0].abs() + n[1].abs() + n[2].abs();
    let (mut x, mut y, z) = (n[0] / s, n[1] / s, n[2] / s);
    if z < 0.0 {
        let sx = if x >= 0.0 { 1.0 } else { -1.0 };
        let sy = if y >= 0.0 { 1.0 } else { -1.0 };
        (x, y) = ((1.0 - y.abs()) * sx, (1.0 - x.abs()) * sy);
    }
    let q = |c: f64| py_round((c + 1.0) / 2.0 * 1023.0).unwrap_or(0).clamp(0, 1023) as u32;
    q(x) | q(y) << 10 | 1 << 31
}

/// IEEE half (struct '<e') to double.
fn fp16(u: u16) -> f64 {
    let (s, e, m) = ((u >> 15) as i32, ((u >> 10) & 31) as i32, (u & 1023) as f64);
    let v = match e {
        0 => m * 2f64.powi(-24),
        31 => if m == 0.0 { f64::INFINITY } else { f64::NAN },
        _ => (1.0 + m / 1024.0) * 2f64.powi(e - 15),
    };
    if s == 1 { -v } else { v }
}

struct Meshlet {
    desc: usize,
    ft: usize,
    refs: Vec<usize>,
    tris: Vec<[usize; 3]>,
    new_tris: Vec<Option<[usize; 3]>>,
    donor_slots: Vec<usize>,
    new_geometry: bool,
}

struct Geometry {
    lod: usize,
    index: usize,
    shader: u16,
    vd: usize,
    nv: usize,
    ntri: usize,
    mcount: usize,
    tri_at: usize,
    off: V3,
    scl: V3,
    pos: Vec<V3>,
    nrm: Vec<V3>,
    nword: Vec<u32>,
    uv: Vec<[f64; 2]>,
    meshlets: Vec<Meshlet>,
    model_bounds: usize,
    model_geoms: usize,
    // plan
    kept_v: Vec<bool>,
    nkept: usize,
    new_pos: Vec<V3>,
    new_nrm: Vec<u32>,
    new_uv: Vec<[f64; 2]>,
    assigned: Vec<bool>,
    nassigned: usize,
    placed: Vec<usize>, // triangles of each placed part
    bx: (V3, V3),
}

fn geometry(b: &Buf, lod: usize, index: usize, g: usize, shader: u16) -> Result<Geometry> {
    let vb = b.v(g + 8)?;
    let vd = b.p(vb + 0x18)?;
    let vbytes = b.u32(vb + 8) as usize * b.u16(vb + 0xC) as usize;
    let decl = b.v(vb + 0x40)?;
    let streams: Vec<(usize, u32, u8, u8)> = (0..52).filter(|&s| b.u8(decl + 0xD0 + s) != 0).map(|s| (s, b.u32(decl + 4 * s), b.u8(decl + 0xD0 + s), b.u8(decl + 0x104 + s))).collect();
    if streams.iter().map(|s| s.0).collect::<Vec<_>>() != [0, 4, 24, 28] {
        bail!("LOD{lod} geometry {index}: streams {:?} (expected 0, 4, 24, 28)", streams.iter().map(|s| s.0).collect::<Vec<_>>());
    }
    if (streams[0].2, streams[0].3, streams[1].2, streams[1].3, streams[2].2, streams[2].3, streams[3].2, streams[3].3) != (8, 0x10, 4, 0x29, 4, 0x1C, 4, 0x26) {
        bail!("LOD{lod} geometry {index}: stream formats {streams:?}");
    }
    let offs: Vec<usize> = streams.iter().map(|s| s.1 as usize).collect();
    let nv = offs[1].saturating_sub(offs[0]) / 8;
    if offs != [0x80, 0x80 + 8 * nv, 0x80 + 12 * nv, 0x80 + 16 * nv] || 0x80 + 20 * nv > vbytes {
        bail!("LOD{lod} geometry {index}: stream layout {offs:?} for {nv} vertices");
    }
    let order = b.u32(vd + 0x6C);
    if order != 1 {
        bail!("LOD{lod} geometry {index}: axis order {order} (only 1 handled)");
    }
    let off: V3 = std::array::from_fn(|k| b.f32(vd + 0x60 + 4 * k));
    let scl: V3 = std::array::from_fn(|k| b.f32(vd + 0x70 + 4 * k));
    let (mut pos, mut nrm, mut nword, mut uv) = (Vec::new(), Vec::new(), Vec::new(), Vec::new());
    for i in 0..nv {
        let q = b.u64(vd + 0x80 + 8 * i);
        let f = [((q >> 8) & 0xFF_FFFF) as f64, ((((q >> 32) & 0xFFFF) << 8) | (q & 0xFF)) as f64, (q >> 48) as f64];
        let v: V3 = std::array::from_fn(|k| f[k] * scl[k] + off[k]);
        pos.push([v[1], v[2], v[0]]); // order 1: (A, B, C) = (z, x, y)
        let w = b.u32(vd + offs[1] + 4 * i);
        nword.push(w);
        nrm.push(octa_decode(w));
        let o = vd + offs[3] + 4 * i;
        uv.push([b.u16(o) as i16 as f64 / 8192.0, b.u16(o + 2) as i16 as f64 / 8192.0]);
    }
    let mo = b.v(g + 0x40)?;
    let mb = b.v(mo)?;
    let md = b.p(mb + 0x18)?;
    let mbytes = b.u32(mb + 8) as usize * b.u16(mb + 0xC) as usize;
    let (mcount, ntri, nref) = (b.u16(md) as usize, b.u32(md + 4) as usize, b.u32(md + 8) as usize);
    if b.u16(mo + 8) as usize != mcount || b.u16(mo + 0xA) as usize != ntri || ((b.u32(mo + 0xC) >> 8) & 0xFFFF) as usize != nref {
        bail!("LOD{lod} geometry {index}: meshlet descriptor counts disagree with the buffer");
    }
    let tri_at = md + 12 + 16 * mcount;
    let ref_at = tri_at + 4 * ntri;
    if ref_at + 2 * nref > md + mbytes {
        bail!("LOD{lod} geometry {index}: meshlet data past its buffer");
    }
    let mut starts = Vec::with_capacity(mcount);
    let mut last = (0usize, 0usize);
    for k in 0..mcount {
        let o = md + 12 + 16 * k;
        let (mut fr, mut ft) = (b.u16(o + 4) as usize, b.u16(o + 6) as usize);
        while fr < last.0 {
            fr += 1 << 16;
        }
        while ft < last.1 {
            ft += 1 << 16;
        }
        last = (fr, ft);
        starts.push((o, fr, ft));
    }
    let mut meshlets = Vec::with_capacity(mcount);
    for k in 0..mcount {
        let (desc, fr, ft) = starts[k];
        let (fr2, ft2) = if k + 1 < mcount { (starts[k + 1].1, starts[k + 1].2) } else { (nref, ntri) };
        let refs: Vec<usize> = (fr..fr2).map(|r| b.u16(ref_at + 2 * r) as usize).collect();
        let mut tris = Vec::new();
        for t in ft..ft2 {
            let w = b.u32(tri_at + 4 * t);
            let loc = [(w & 127) as usize, ((w >> 7) & 127) as usize, ((w >> 14) & 127) as usize];
            if (w >> 21) as usize != k || loc.iter().max().unwrap() >= &refs.len() {
                bail!("LOD{lod} geometry {index} meshlet {k}: bad triangle word 0x{w:08x}");
            }
            tris.push(loc);
        }
        if refs.iter().any(|&r| r >= nv) {
            bail!("LOD{lod} geometry {index} meshlet {k}: vertex reference past {nv}");
        }
        meshlets.push(Meshlet { desc, ft, refs, tris, new_tris: Vec::new(), donor_slots: Vec::new(), new_geometry: false });
    }
    Ok(Geometry {
        lod, index, shader, vd, nv, ntri, mcount, tri_at, off, scl, pos, nrm, nword, uv, meshlets, model_bounds: 0, model_geoms: 0,
        kept_v: Vec::new(), nkept: 0, new_pos: Vec::new(), new_nrm: Vec::new(), new_uv: Vec::new(), assigned: Vec::new(), nassigned: 0,
        placed: Vec::new(), bx: ([0.0; 3], [0.0; 3]),
    })
}

fn parse(b: &Buf) -> Result<Vec<Geometry>> {
    let mut geoms = Vec::new();
    for lod in 0..4 {
        if b.u64(0x50 + 8 * lod) == 0 {
            continue;
        }
        let l = b.v(0x50 + 8 * lod)?;
        let (ml, mn) = (b.v(l)?, b.u16(l + 8) as usize);
        for mi in 0..mn {
            let m = b.v(ml + 8 * mi)?;
            let (ga, gn) = (b.v(m + 8)?, b.u16(m + 0x10) as usize);
            let sm = b.v(m + 0x20)?;
            for gi in 0..gn {
                let mut g = geometry(b, lod, gi, b.v(ga + 8 * gi)?, b.u16(sm + 2 * gi))?;
                g.model_bounds = b.v(m + 0x18)?;
                g.model_geoms = gn;
                geoms.push(g);
            }
        }
    }
    Ok(geoms)
}

fn grip(geoms: &[Geometry], lod: usize) -> Result<usize> {
    geoms.iter().position(|g| g.lod == lod && g.shader == 2).with_context(|| format!("LOD{lod}: no geometry with shader 2"))
}

fn deck_ranges(geoms: &[Geometry]) -> Result<Vec<(f64, f64)>> {
    let g = &geoms[grip(geoms, 0)?];
    let mut xs: Vec<f64> = g.pos.iter().map(|p| p[0]).collect();
    xs.sort_by(|a, b| a.partial_cmp(b).unwrap());
    let (mut out, mut lo, mut prev) = (Vec::new(), xs[0], xs[0]);
    for &x in &xs[1..] {
        if x - prev > 0.03 {
            out.push((lo, prev));
            lo = x;
        }
        prev = x;
    }
    out.push((lo, prev));
    if out.len() != 5 {
        bail!("expected 5 decks on the rack, found {}: {out:?}", out.len());
    }
    Ok(out)
}

#[derive(Default)]
struct Shape {
    v: Vec<(V3, V3, [f64; 2])>,
    t: Vec<[usize; 3]>,
}
impl Shape {
    fn add(&mut self, p: V3, n: V3, uv: [f64; 2]) -> usize {
        self.v.push((p, n, uv));
        self.v.len() - 1
    }
}

fn norm(v: V3) -> V3 {
    let mut s = NeumaierSum::new();
    for c in v {
        s.add(c * c);
    }
    let mut l = s.value().sqrt();
    if l == 0.0 {
        l = 1.0;
    }
    [v[0] / l, v[1] / l, v[2] / l]
}

fn cuboid(lo: V3, hi: V3, uv: [f64; 2], flat: bool) -> Shape {
    let mut s = Shape::default();
    let corners: Vec<V3> = (0..8).map(|i| [[lo[0], hi[0]][i & 1], [lo[1], hi[1]][(i >> 1) & 1], [lo[2], hi[2]][(i >> 2) & 1]]).collect();
    let faces: [([usize; 4], V3); 6] = [
        ([0, 2, 6, 4], [-1.0, 0.0, 0.0]), ([1, 5, 7, 3], [1.0, 0.0, 0.0]),
        ([0, 4, 5, 1], [0.0, -1.0, 0.0]), ([2, 3, 7, 6], [0.0, 1.0, 0.0]),
        ([0, 1, 3, 2], [0.0, 0.0, -1.0]), ([4, 6, 7, 5], [0.0, 0.0, 1.0]),
    ];
    if flat {
        for (ids, n) in faces {
            let q: Vec<usize> = ids.iter().map(|&i| s.add(corners[i], n, uv)).collect();
            s.t.push([q[0], q[1], q[2]]);
            s.t.push([q[0], q[2], q[3]]);
        }
    } else {
        let mid: V3 = std::array::from_fn(|k| (lo[k] + hi[k]) / 2.0);
        let idx: Vec<usize> = corners.iter().map(|cp| s.add(*cp, norm(std::array::from_fn(|k| cp[k] - mid[k])), uv)).collect();
        for (ids, _) in faces {
            let q: Vec<usize> = ids.iter().map(|&i| idx[i]).collect();
            s.t.push([q[0], q[1], q[2]]);
            s.t.push([q[0], q[2], q[3]]);
        }
    }
    s
}

fn wheel(centre: V3, r: f64, w: f64, sides: usize, uv: [f64; 2], split: bool) -> Shape {
    let mut s = Shape::default();
    let [cx, cy, cz] = centre;
    let xs = [cx - w / 2.0, cx + w / 2.0];
    let ring: Vec<(f64, f64)> = (0..sides).map(|k| ((2.0 * PI * k as f64 / sides as f64).cos(), (2.0 * PI * k as f64 / sides as f64).sin())).collect();
    if split {
        let side: Vec<Vec<usize>> = xs.iter().map(|&x| ring.iter().map(|&(a, bb)| s.add([x, cy + r * a, cz + r * bb], [0.0, a, bb], uv)).collect()).collect();
        for k in 0..sides {
            let k2 = (k + 1) % sides;
            s.t.push([side[0][k], side[0][k2], side[1][k2]]);
            s.t.push([side[0][k], side[1][k2], side[1][k]]);
        }
        for (e, &x) in xs.iter().enumerate() {
            let n = [if e == 0 { -1.0 } else { 1.0 }, 0.0, 0.0];
            let c = s.add([x, cy, cz], n, uv);
            let rim: Vec<usize> = ring.iter().map(|&(a, bb)| s.add([x, cy + r * a, cz + r * bb], n, uv)).collect();
            for k in 0..sides {
                let k2 = (k + 1) % sides;
                s.t.push(if e == 0 { [c, rim[k2], rim[k]] } else { [c, rim[k], rim[k2]] });
            }
        }
    } else {
        let side: Vec<Vec<usize>> = xs
            .iter()
            .enumerate()
            .map(|(e, &x)| ring.iter().map(|&(a, bb)| s.add([x, cy + r * a, cz + r * bb], norm([if e == 0 { -0.5 } else { 0.5 }, a, bb]), uv)).collect())
            .collect();
        for k in 0..sides {
            let k2 = (k + 1) % sides;
            s.t.push([side[0][k], side[0][k2], side[1][k2]]);
            s.t.push([side[0][k], side[1][k2], side[1][k]]);
        }
        for e in 0..2 {
            for k in 1..sides - 1 {
                let (a, bb, c) = (side[e][0], side[e][k], side[e][k + 1]);
                s.t.push(if e == 0 { [a, c, bb] } else { [a, bb, c] });
            }
        }
    }
    s
}

fn fix_winding(mut s: Shape) -> Shape {
    for i in 0..s.t.len() {
        let [a, b_, c] = s.t[i];
        let p = [s.v[a].0, s.v[b_].0, s.v[c].0];
        let e1: V3 = std::array::from_fn(|k| p[1][k] - p[0][k]);
        let e2: V3 = std::array::from_fn(|k| p[2][k] - p[0][k]);
        let cr = [e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]];
        let n: V3 = std::array::from_fn(|k| {
            let mut s_ = NeumaierSum::new();
            for j in [a, b_, c] {
                s_.add(s.v[j].1[k]);
            }
            s_.value()
        });
        let mut d = NeumaierSum::new();
        for k in 0..3 {
            d.add(cr[k] * n[k]);
        }
        if d.value() < 0.0 {
            s.t[i] = [a, c, b_];
        }
    }
    s
}

fn board_shapes(level: &str, c: V3, bottom_y: f64) -> Vec<(String, Shape)> {
    let (cx, cz) = (c[0], c[2]);
    let wy = bottom_y - WHEEL_DROP;
    let mut shapes = Vec::new();
    for (end, sz) in [("front", 1.0), ("back", -1.0)] {
        let tz = cz + sz * TRUCK_Z;
        let wz = cz + sz * WHEEL_Z;
        let base = ([cx - BASE_HX, bottom_y - BASE_H, tz - BASE_HZ], [cx + BASE_HX, bottom_y, tz + BASE_HZ]);
        if level == "minimal" {
            shapes.push((format!("axle+wheels {end}"), cuboid([cx - WHEEL_X - WHEEL_W / 2.0, wy - WHEEL_R, wz - WHEEL_R], [cx + WHEEL_X + WHEEL_W / 2.0, wy + WHEEL_R, wz + WHEEL_R], UV_WHEEL, false)));
            shapes.push((format!("baseplate {end}"), cuboid(base.0, base.1, UV_TRUCK, false)));
            continue;
        }
        let flat = level == "full";
        for (side, sx) in [("left", -1.0), ("right", 1.0)] {
            shapes.push((format!("wheel {end} {side}"), wheel([cx + sx * WHEEL_X, wy, wz], WHEEL_R, WHEEL_W, if flat { 8 } else { 6 }, UV_WHEEL, flat)));
        }
        let hx = WHEEL_X - WHEEL_W / 2.0;
        shapes.push((format!("hanger {end}"), cuboid([cx - hx, wy - HANGER_HY, wz - HANGER_HZ], [cx + hx, wy + HANGER_HY, wz + HANGER_HZ], UV_TRUCK, flat)));
        shapes.push((format!("baseplate {end}"), cuboid(base.0, base.1, UV_TRUCK, flat)));
        if flat {
            shapes.push((format!("post {end}"), cuboid([cx - POST_HX, wy + HANGER_HY, (wz + tz) / 2.0 - POST_HZ], [cx + POST_HX, bottom_y - BASE_H, (wz + tz) / 2.0 + POST_HZ], UV_TRUCK, flat)));
        }
    }
    shapes.into_iter().map(|(n, s)| (n, fix_winding(s))).collect()
}

fn level(lod: usize) -> &'static str {
    match lod {
        0 => "full",
        3 => "minimal",
        _ => "coarse",
    }
}

fn lods(geoms: &[Geometry]) -> Vec<usize> {
    let mut l: Vec<usize> = geoms.iter().map(|g| g.lod).collect();
    l.sort();
    l.dedup();
    l
}

fn plan(geoms: &mut [Geometry], log: &mut dyn FnMut(String)) -> Result<(V3, f64)> {
    let decks = deck_ranges(geoms)?;
    let keep = 2;
    let (klo, khi) = (decks[keep].0 - 0.01, decks[keep].1 + 0.01);
    let g0 = &geoms[grip(geoms, 0)?];
    let kz: Vec<f64> = g0.pos.iter().filter(|p| klo <= p[0] && p[0] <= khi).map(|p| p[2]).collect();
    let ky: Vec<f64> = g0.pos.iter().filter(|p| klo <= p[0] && p[0] <= khi).map(|p| p[1]).collect();
    let (kz0, kz1) = (py_min(kz.iter().copied()).context("no kept deck")?, py_max_of(kz.iter().copied()).unwrap());
    let mid_z = (kz0 + kz1) / 2.0;
    let bottom_y = py_min(geoms.iter().filter(|g| g.lod == 0).flat_map(|g| g.pos.iter()).filter(|p| klo <= p[0] && p[0] <= khi && (p[2] - mid_z).abs() < 0.32).map(|p| p[1])).context("no deck bottom")?;
    let grip_y = py_max_of(g0.pos.iter().enumerate().filter(|(i, p)| klo <= p[0] && p[0] <= khi && (p[2] - mid_z).abs() < 0.32 && g0.nrm[*i][1] > 0.9).map(|(_, p)| p[1])).context("no grip")?;
    let c = [(decks[keep].0 + decks[keep].1) / 2.0, (bottom_y + grip_y) / 2.0, (kz0 + kz1) / 2.0];
    log(format!("decks (x ranges): [{}]; keeping deck {keep}", decks.iter().map(|(a, b)| format!("({}, {})", py_repr(py_round_n(*a, 4)), py_repr(py_round_n(*b, 4)))).collect::<Vec<_>>().join(", ")));
    log(format!(
        "kept deck: x {:.4}..{:.4}, y {:.4}..{:.4}, z {:.4}..{:.4}; bottom {bottom_y:.4}, grip at centre {grip_y:.4}",
        decks[keep].0, decks[keep].1, py_min(ky.iter().copied()).unwrap(), py_max_of(ky.iter().copied()).unwrap(), kz0, kz1
    ));
    log(format!("model origin for the host (deck centre, mid thickness): C = ({:.4}, {:.4}, {:.4})", c[0], c[1], c[2]));

    for g in geoms.iter_mut() {
        g.kept_v = g.pos.iter().map(|p| klo <= p[0] && p[0] <= khi).collect();
        g.nkept = g.kept_v.iter().filter(|&&k| k).count();
        g.new_pos = g.pos.clone();
        g.new_nrm = g.nword.clone();
        g.new_uv = g.uv.clone();
        g.assigned = vec![false; g.nv];
        let (lod, index) = (g.lod, g.index);
        for (k, m) in g.meshlets.iter_mut().enumerate() {
            for (si, t) in m.tris.iter().enumerate() {
                let kept: Vec<bool> = t.iter().map(|&l| g.kept_v[m.refs[l]]).collect();
                if kept.iter().all(|&x| x) {
                    m.new_tris.push(Some(*t));
                } else if !kept.iter().any(|&x| x) {
                    m.new_tris.push(None);
                    m.donor_slots.push(si);
                } else {
                    bail!("LOD{lod} g{index} meshlet {k}: triangle mixes kept and other decks");
                }
            }
        }
    }

    for lod in lods(geoms) {
        let gi = grip(geoms, lod)?;
        let g = &mut geoms[gi];
        let shapes = board_shapes(level(lod), c, bottom_y);
        for (name, s) in &shapes {
            let mut ok = false;
            for k in 0..g.meshlets.len() {
                let m = &g.meshlets[k];
                let mut seen = std::collections::HashSet::new();
                let uniq: Vec<usize> = (0..m.refs.len()).filter(|&l| !g.kept_v[m.refs[l]] && !g.assigned[m.refs[l]] && seen.insert(m.refs[l])).collect();
                let free_slots: Vec<usize> = m.donor_slots.iter().copied().filter(|&si| m.new_tris[si].is_none()).collect();
                if uniq.len() < s.v.len() || free_slots.len() < s.t.len() {
                    continue;
                }
                let loc = &uniq[..s.v.len()];
                for ((p, n, uv), &l) in s.v.iter().zip(loc) {
                    let v = g.meshlets[k].refs[l];
                    if !g.assigned[v] {
                        g.assigned[v] = true;
                        g.nassigned += 1;
                    }
                    g.new_pos[v] = *p;
                    g.new_nrm[v] = octa_encode(*n);
                    g.new_uv[v] = *uv;
                }
                let m = &mut g.meshlets[k];
                for (t, &si) in s.t.iter().zip(&free_slots) {
                    m.new_tris[si] = Some([loc[t[0]], loc[t[1]], loc[t[2]]]);
                }
                m.new_geometry = true;
                g.placed.push(s.t.len());
                ok = true;
                break;
            }
            if !ok {
                log(format!("LOD{lod}: no meshlet has room for {name} ({} vertices, {} triangles)", s.v.len(), s.t.len()));
            }
        }
        let donors_v = g.nv - g.nkept;
        let donors_t: usize = g.meshlets.iter().map(|m| m.donor_slots.len()).sum();
        let used_t: usize = g.placed.iter().sum();
        log(format!(
            "LOD{lod} grip geometry: {}/{} parts placed, {}/{donors_v} donor vertices and {used_t}/{donors_t} donor triangle slots used",
            g.placed.len(), shapes.len(), g.nassigned
        ));
    }
    for g in geoms.iter_mut() {
        for v in 0..g.nv {
            if !g.kept_v[v] && !g.assigned[v] && g.shader == 2 {
                g.new_pos[v] = c;
            }
        }
    }
    Ok((c, bottom_y))
}

fn f32r(x: f64) -> f64 {
    x as f32 as f64
}

fn list_round5(v: &V3) -> String {
    format!("[{}]", v.iter().map(|x| py_repr(py_round_n(*x, 5))).collect::<Vec<_>>().join(", "))
}
fn list_g4(v: &V3) -> String {
    format!("[{}]", v.iter().map(|x| format!("'{}'", py_fmt_g(*x, 4))).collect::<Vec<_>>().join(", "))
}

fn write_geometry(b: &mut Buf, g: &Geometry, log: &mut dyn FnMut(String)) -> Result<f64> {
    let axes = [2usize, 0, 1];
    let bits = [24u32, 24, 16];
    let (mut off, mut scl) = (g.off, g.scl);
    let mut changed = false;
    for k in 0..3 {
        let (ax, nb) = (axes[k], bits[k]);
        let lo = py_min(g.new_pos.iter().map(|p| p[ax])).unwrap();
        let hi = py_max_of(g.new_pos.iter().map(|p| p[ax])).unwrap();
        let top = off[k] + scl[k] * ((1u64 << nb) - 1) as f64;
        if lo < off[k] - 1e-7 || hi > top + 1e-7 {
            off[k] = f32r(lo);
            scl[k] = f32r((hi - lo) / ((1u64 << nb) - 1) as f64 * (1.0 + 1e-6));
            if scl[k] == 0.0 {
                scl[k] = f32r(1e-7);
            }
            changed = true;
        }
    }
    if changed {
        log(format!(
            "LOD{} g{}: position range rewritten: offsets {} scales {} (was {} {})",
            g.lod, g.index, list_round5(&off), list_g4(&scl), list_round5(&g.off), list_g4(&g.scl)
        ));
        for k in 0..3 {
            b.wf32(g.vd + 0x60 + 4 * k, off[k])?;
            b.wf32(g.vd + 0x70 + 4 * k, scl[k])?;
        }
    }
    let mut worst = 0.0f64;
    for (i, p) in g.new_pos.iter().enumerate() {
        let mut f = [0u64; 3];
        for k in 0..3 {
            let (ax, nb) = (axes[k], bits[k]);
            let q = py_round((p[ax] - off[k]) / scl[k]).with_context(|| format!("LOD{} g{} vertex {i}: axis {ax} value {} out of range", g.lod, g.index, p[ax]))?;
            if !(0..(1i64 << nb)).contains(&q) {
                bail!("LOD{} g{} vertex {i}: axis {ax} value {} out of range", g.lod, g.index, py_repr(p[ax]));
            }
            worst = py_max(worst, (q as f64 * scl[k] + off[k] - p[ax]).abs());
            f[k] = q as u64;
        }
        let [a, bb, cc] = f;
        let word = (a << 8) | ((bb >> 8) << 32) | (bb & 0xFF) | (cc << 48);
        b.put(g.vd + 0x80 + 8 * i, &word.to_le_bytes())?;
        b.put(g.vd + 0x80 + 8 * g.nv + 4 * i, &g.new_nrm[i].to_le_bytes())?;
        let mut uvb = [0u8; 4];
        for (j, c) in g.new_uv[i].iter().enumerate() {
            let u = py_round(c * 8192.0).filter(|u| (-32768..=32767).contains(u)).with_context(|| format!("LOD{} g{} vertex {i}: UV {:?} out of range", g.lod, g.index, g.new_uv[i]))?;
            uvb[2 * j..2 * j + 2].copy_from_slice(&(u as i16).to_le_bytes());
        }
        b.put(g.vd + 0x80 + 16 * g.nv + 4 * i, &uvb)?;
    }
    if worst > 2e-5 {
        bail!("LOD{} g{}: quantisation error {worst}", g.lod, g.index);
    }
    for (k, m) in g.meshlets.iter().enumerate() {
        for (j, t) in m.new_tris.iter().enumerate() {
            let t = t.unwrap_or([0, 0, 0]); // degenerate: nothing is drawn
            if t.iter().max().unwrap() >= &m.refs.len() {
                bail!("LOD{} g{} meshlet {k}: local index past its {} refs", g.lod, g.index, m.refs.len());
            }
            b.put(g.tri_at + 4 * (m.ft + j), &((t[0] | t[1] << 7 | t[2] << 14 | k << 21) as u32).to_le_bytes())?;
        }
    }
    Ok(worst)
}

fn used_aabb(g: &Geometry) -> Option<(V3, V3)> {
    let mut pts = Vec::new();
    for m in &g.meshlets {
        for t in m.new_tris.iter().flatten() {
            let v = [m.refs[t[0]], m.refs[t[1]], m.refs[t[2]]];
            if v[0] != v[1] && v[1] != v[2] && v[0] != v[2] {
                pts.extend(v.iter().map(|&i| g.new_pos[i]));
            }
        }
    }
    if pts.is_empty() {
        return None;
    }
    Some((std::array::from_fn(|k| py_min(pts.iter().map(|p| p[k])).unwrap()), std::array::from_fn(|k| py_max_of(pts.iter().map(|p| p[k])).unwrap())))
}

fn write_record(b: &mut Buf, at: usize, (lo, hi): (V3, V3)) -> Result<()> {
    for k in 0..3 {
        b.wf32(at + 4 * k, lo[k])?;
        b.wf32(at + 16 + 4 * k, hi[k])?;
    }
    b.wf32(at + 12, lo[0])?; // the stored records repeat x in w
    b.wf32(at + 28, hi[0])
}

fn union(boxes: &[(V3, V3)]) -> (V3, V3) {
    (std::array::from_fn(|k| py_min(boxes.iter().map(|x| x.0[k])).unwrap()), std::array::from_fn(|k| py_max_of(boxes.iter().map(|x| x.1[k])).unwrap()))
}

fn rewrite(data: &[u8], log: &mut dyn FnMut(String)) -> Result<(Vec<u8>, V3, f64)> {
    let mut b = Buf { d: data.to_vec(), virt: VIRT };
    let mut geoms = parse(&b)?;
    let (c, bottom_y) = plan(&mut geoms, log)?;
    for g in &geoms {
        write_geometry(&mut b, g, log)?;
    }
    // culling words of the meshlets with new parts: from the cone-free meshlet holding most of the kept deck
    for lod in lods(&geoms) {
        let g = &geoms[grip(&geoms, lod)?];
        let kept_tris = |m: &Meshlet| m.new_tris.iter().flatten().filter(|t| t.iter().all(|&l| g.kept_v[m.refs[l]])).count();
        let mut src: Option<usize> = None;
        for (k, m) in g.meshlets.iter().enumerate() {
            if b.u16(m.desc + 14) == 0 && kept_tris(m) > 0 && src.is_none_or(|s| kept_tris(m) > kept_tris(&g.meshlets[s])) {
                src = Some(k);
            }
        }
        let sk = src.with_context(|| format!("LOD{lod}: no cone-free meshlet holds the kept deck"))?;
        let sm = &g.meshlets[sk];
        let sp: Vec<V3> = sm.refs.iter().map(|&r| g.pos[r]).collect();
        let sc: V3 = std::array::from_fn(|i| (py_min(sp.iter().map(|p| p[i])).unwrap() + py_max_of(sp.iter().map(|p| p[i])).unwrap()) / 2.0);
        let mut need = 0.0f64;
        for (k, m) in g.meshlets.iter().enumerate() {
            if m.new_geometry || k == sk {
                for t in m.new_tris.iter().flatten() {
                    need = py_max(need, py_max_of(t.iter().map(|&l| py_dist(&g.new_pos[m.refs[l]], &sc))).unwrap());
                }
            }
        }
        let rad = fp16(b.u16(sm.desc + 2));
        if need > rad {
            bail!("LOD{lod}: new parts reach {need:.3} from meshlet {sk}'s centre, its radius is {rad:.3}");
        }
        let mut words = b.d[sm.desc + 2..sm.desc + 4].to_vec();
        words.extend_from_slice(&b.d[sm.desc + 8..sm.desc + 16]);
        for (k, m) in g.meshlets.iter().enumerate() {
            if m.new_geometry && k != sk {
                b.d[m.desc + 2..m.desc + 4].copy_from_slice(&words[..2]);
                b.d[m.desc + 8..m.desc + 16].copy_from_slice(&words[2..]);
            }
        }
        let with: Vec<String> = g.meshlets.iter().enumerate().filter(|(_, m)| m.new_geometry).map(|(k, _)| k.to_string()).collect();
        log(format!(
            "LOD{lod}: meshlets with new parts [{}] take the culling words of meshlet {sk} (radius {rad:.3}; farthest new vertex {need:.3} from its box centre)",
            with.join(", ")
        ));
    }
    // bounds: per geometry, per model (record 0 = union), drawable header (LOD0)
    for g in geoms.iter_mut() {
        g.bx = match used_aabb(g) {
            Some(x) => x,
            None => {
                log(format!("LOD{} g{} (shader {}): no triangles left, box set to the deck centre", g.lod, g.index, g.shader));
                (c, c)
            }
        };
        write_record(&mut b, g.model_bounds + 32 * (g.index + 1), g.bx)?;
    }
    let mut lod_union = Vec::new();
    for lod in lods(&geoms) {
        let gs: Vec<&Geometry> = geoms.iter().filter(|g| g.lod == lod).collect();
        let u = union(&gs.iter().map(|g| g.bx).collect::<Vec<_>>());
        write_record(&mut b, gs[0].model_bounds, u)?;
        lod_union.push(u);
    }
    let (lo, hi) = union(&lod_union);
    let centre: V3 = std::array::from_fn(|k| (lo[k] + hi[k]) / 2.0);
    let mut s = NeumaierSum::new();
    for k in 0..3 {
        s.add((hi[k] - lo[k]).powf(std::hint::black_box(2.0)));
    }
    let radius = s.value().sqrt() / 2.0;
    for k in 0..3 {
        b.wf32(0x20 + 4 * k, centre[k])?;
        b.wf32(0x30 + 4 * k, lo[k])?;
        b.wf32(0x40 + 4 * k, hi[k])?;
    }
    b.wf32(0x2C, radius)?;
    let r4 = |v: V3| format!("[{}]", v.iter().map(|x| py_repr(py_round_n(*x, 4))).collect::<Vec<_>>().join(", "));
    log(format!("drawable bounds: min {} max {} sphere ({:.4}, {:.4}, {:.4}) r {radius:.4}", r4(lo), r4(hi), centre[0], centre[1], centre[2]));
    Ok((b.d, c, bottom_y))
}

/// Re-parse the result with the same reader and check what the game will read.
fn verify(src: &[u8], out: &[u8], c: V3, log: &mut dyn FnMut(String)) -> Result<()> {
    let (a, b) = (Buf { d: src.to_vec(), virt: VIRT }, Buf { d: out.to_vec(), virt: VIRT });
    let (ga, gb) = (parse(&a)?, parse(&b)?);
    if ga.len() != gb.len() {
        bail!("geometry count changed");
    }
    let mut allowed = vec![false; src.len()];
    let mut allow = |o: usize, n: usize| allowed[o..o + n].iter_mut().for_each(|x| *x = true);
    allow(0x20, 0x30);
    for g in &gb {
        allow(g.vd + 0x60, 0x20);
        allow(g.vd + 0x80, 20 * g.nv);
        allow(g.tri_at, 4 * g.ntri);
        for m in &g.meshlets {
            allow(m.desc + 2, 2);
            allow(m.desc + 8, 8);
        }
        allow(g.model_bounds, 32 * (g.model_geoms + 1));
    }
    let diff: Vec<usize> = (0..src.len()).filter(|&i| src[i] != out[i] && !allowed[i]).collect();
    if !diff.is_empty() {
        bail!("{} bytes changed outside the edited fields, first at 0x{:x}", diff.len(), diff[0]);
    }
    let mut drawn: Vec<(usize, usize)> = Vec::new();
    for (g0, g1) in ga.iter().zip(&gb) {
        if (g0.lod, g0.index, g0.nv, g0.ntri, g0.mcount) != (g1.lod, g1.index, g1.nv, g1.ntri, g1.mcount) {
            bail!("geometry layout changed");
        }
        for (k, m) in g1.meshlets.iter().enumerate() {
            let w = b.u16(m.desc) as usize;
            if w != (m.refs.len() - 1) | (m.tris.len() - 1) << 7 {
                bail!("LOD{} g{} meshlet {k}: count word 0x{w:04x} disagrees", g1.lod, g1.index);
            }
        }
        let (mut lo, mut hi): (Option<V3>, Option<V3>) = (None, None);
        let mut n = 0;
        for (m0, m1) in g0.meshlets.iter().zip(&g1.meshlets) {
            for (_, t1) in m0.tris.iter().zip(&m1.tris) {
                let v1 = [m1.refs[t1[0]], m1.refs[t1[1]], m1.refs[t1[2]]];
                if v1[0] == v1[1] || v1[1] == v1[2] || v1[0] == v1[2] {
                    continue;
                }
                n += 1;
                for v in v1 {
                    let p = g1.pos[v];
                    lo = Some(match lo { None => p, Some(l) => std::array::from_fn(|i| py_min([l[i], p[i]]).unwrap()) });
                    hi = Some(match hi { None => p, Some(h) => std::array::from_fn(|i| py_max_of([h[i], p[i]]).unwrap()) });
                }
            }
        }
        let rec: Vec<f64> = [0, 1, 2, 4, 5, 6].iter().map(|i| b.f32(g1.model_bounds + 32 * (g1.index + 1) + 4 * i)).collect();
        let (lo, hi) = (lo.unwrap_or(c), hi.unwrap_or(c));
        if rec.iter().zip(lo.iter().chain(hi.iter())).any(|(x, y)| (x - y).abs() > 1e-4) {
            bail!("LOD{} g{}: stored box {rec:?} does not hold the drawn triangles {lo:?} {hi:?}", g1.lod, g1.index);
        }
        match drawn.iter_mut().find(|d| d.0 == g1.lod) {
            Some(d) => d.1 += n,
            None => drawn.push((g1.lod, n)),
        }
    }
    for (g0, g1) in ga.iter().zip(&gb) {
        let kept: Vec<usize> = (0..g0.nv).filter(|&i| (g0.pos[i][0] - c[0]).abs() < 0.15).collect();
        let err = py_max_of(kept.iter().map(|&i| py_dist(&g0.pos[i], &g1.pos[i]))).unwrap_or(0.0);
        if err > 2e-5 {
            bail!("LOD{} g{}: kept deck moved by {err}", g0.lod, g0.index);
        }
        if kept.iter().any(|&i| g0.nword[i] != g1.nword[i]) {
            bail!("LOD{} g{}: kept deck normals changed", g0.lod, g0.index);
        }
    }
    log(format!(
        "verify: re-parsed OK; only the edited fields differ; kept deck unchanged; drawn triangles per LOD {{{}}}",
        drawn.iter().map(|(l, n)| format!("{l}: {n}")).collect::<Vec<_>>().join(", ")
    ));
    Ok(())
}

pub fn run(game: &Game, out: &Path) -> Result<()> {
    let mut log = |s: String| println!("{s}");
    let (mut src, _) = game
        .read_path(ENTRY)?
        .with_context(|| format!("mint_skateboards_dsp_01a: not found in the game archives ({ENTRY}): check the game folder (VISE_SKATE_GAME) and vicerpf's names list (VICERPF_NAMES)"))?;
    if src.len() == VIRT + PHYS + 16 && src[..16].iter().all(|&x| x == 0) {
        src.drain(..16); // archive form: 16 zero lead bytes
    }
    if src.len() != VIRT + PHYS {
        bail!("{ENTRY}: {} bytes, expected {} (a different build or entry?)", src.len(), VIRT + PHYS);
    }
    let (body, c, bottom_y) = rewrite(&src, &mut log)?;
    verify(&src, &body, c, &mut log)?;
    let mut file = Vec::with_capacity(16 + body.len());
    file.extend_from_slice(b"RSC8");
    file.extend_from_slice(&(0x1F00 | (VFLAGS & 0xF) << 4 | (PFLAGS & 0xF)).to_le_bytes());
    file.extend_from_slice(&VFLAGS.to_le_bytes());
    file.extend_from_slice(&PFLAGS.to_le_bytes());
    file.extend_from_slice(&body);
    if let Some(d) = out.parent() {
        std::fs::create_dir_all(d)?;
    }
    std::fs::write(out, &file).with_context(|| format!("writing {}", out.display()))?;
    log(format!("wrote {} ({} bytes: RSC8 header + {VIRT} virtual + {PHYS} physical)", out.display(), file.len()));
    log(format!("host offsets: deck centre in model space ({:.4}, {:.4}, {:.4}); deck bottom y {bottom_y:.4}", c[0], c[1], c[2]));
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn half_and_octahedral() {
        assert_eq!(fp16(0x3C00), 1.0);
        assert_eq!(fp16(0xB800), -0.5);
        assert_eq!(fp16(0x0001), 2f64.powi(-24));
        for n in [[0.0, 1.0, 0.0], [0.0, 0.0, -1.0], [-1.0, 0.0, 0.0]] {
            let d = octa_decode(octa_encode(n));
            assert!(py_dist(&d, &n) < 1e-2, "{n:?} -> {d:?}");
        }
    }
}
