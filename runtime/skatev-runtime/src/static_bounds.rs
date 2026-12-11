// Written by xdyujx for GTA VI (vise-skate), 2026-12-11: GTA VI 1.0.2.1 StaticBounds store reader + shadow comparison (Apache-2.0, see NOTICE).
//! The static map collision GTA VI has streamed in, read from its own
//! "StaticBounds" streaming module (`.zbn` resources; research:
//! code/brain/world/skate/notes/2026-12-10-live-physics-level-research.md, 2026-12-11 update).
//!
//! - image: the module whose PE size / timestamp are 1.0.2.1's (`larp-image-*.dll` under larp);
//! - module = `*(image + 0x764AA10 + 6 * 8)` (streaming module table, type 6 = .zbn), vtable RVA 0x61CF5A0, ASCII
//!   "StaticBounds" at `+0x18`, slot array `+0x38` (8-byte entries), entry size `+0x40`, capacity `+0x44`, count `+0x48`;
//! - a non-null slot is the resource root; map pieces are composites in world coordinates.
//!
//! The decode is the world-cache generator's (`tools/vise-skate-gen/src/worldcache.rs` `walk`: flag rule, primitive
//! tessellation), reading through [`Mem`]: live = `ReadProcessMemory` on this process (a freed page fails the read
//! instead of faulting), tests = an extracted `.zbn` virtual block. Every vtable is checked against image + RVA and
//! the root is re-read after its decode (stale = dropped). Every RVA / offset is this build's only.
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

const IMAGE_SIZE: u32 = 0x0B06_D000;
const IMAGE_STAMP: u32 = 0x6AF7_83D4;
const MODULE_TABLE: u64 = 0x764_AA10;
const TYPE_ZBN: u64 = 6;
const VT_MODULE: u64 = 0x61C_F5A0;
/// Bound vtable RVAs by GTA VI bound type (others: any vtable inside the image).
const VT_BOUND: [(u8, u64); 7] = [(0, 0x667_B950), (1, 0x667_B290), (3, 0x667_B090), (4, 0x667_B510), (5, 0x667_B160), (6, 0x667_B360), (13, 0x667_BAA0)];

const T_COMPOSITE: u8 = 6;
const T_BVH: u8 = 5;
const T_GEOM: u8 = 4;
const T_BOX: u8 = 3;
const ROUND: [u8; 6] = [0, 1, 2, 9, 13, 14];
const P_TRI: u8 = 0;
const P_SPHERE: u8 = 1;
const P_CAPSULE: u8 = 2;
const P_BOX: u8 = 3;
const P_CYLINDER: u8 = 4;
const PED: u64 = 1 << 9;
const FOLIAGE: u64 = 1 << 19;
const STAIRS: u64 = 1 << 30;
const MAX_DEPTH: u8 = 4;
const MAX_VERTS: usize = 1 << 20;
const MAX_POLYS: usize = 1 << 21;

pub type V3 = [f64; 3];
pub type Tri3 = [[f32; 3]; 3];
type Mat = Option<[V3; 4]>;

/// Memory a bound tree is read from.
pub trait Mem {
    fn read(&self, addr: u64, out: &mut [u8]) -> bool;
}

/// This process's memory (ReadProcessMemory).
pub struct Live;
impl Mem for Live {
    fn read(&self, addr: u64, out: &mut [u8]) -> bool {
        crate::live::read_mem(addr as usize, out)
    }
}

/// A decoded `.zbn` virtual block, mapped at `base` (0x50000000 in the files).
pub struct FileMem {
    pub base: u64,
    pub bytes: Vec<u8>,
}
impl Mem for FileMem {
    fn read(&self, addr: u64, out: &mut [u8]) -> bool {
        let Some(o) = addr.checked_sub(self.base) else { return false };
        match self.bytes.get(o as usize..o as usize + out.len()) {
            Some(s) => {
                out.copy_from_slice(s);
                true
            }
            None => false,
        }
    }
}

#[derive(Debug)]
struct Bad;
type R<T> = Result<T, Bad>;

fn rd(m: &impl Mem, a: u64, n: usize) -> R<Vec<u8>> {
    let mut b = vec![0u8; n];
    if m.read(a, &mut b) { Ok(b) } else { Err(Bad) }
}
fn u16_at(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn u32_at(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
fn u64_at(b: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(b[o..o + 8].try_into().unwrap())
}
fn f32_at(b: &[u8], o: usize) -> f64 {
    f32::from_le_bytes(b[o..o + 4].try_into().unwrap()) as f64
}
fn vec3_at(b: &[u8], o: usize) -> V3 {
    [f32_at(b, o), f32_at(b, o + 4), f32_at(b, o + 8)]
}

// ---- geometry helpers (the generator's zbn.rs, same evaluation order) ----
fn sub(a: V3, b: V3) -> V3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
fn add(a: V3, b: V3) -> V3 {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}
fn mulv(a: V3, s: f64) -> V3 {
    [a[0] * s, a[1] * s, a[2] * s]
}
fn cross(a: V3, b: V3) -> V3 {
    [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}
fn dot(a: V3, b: V3) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
fn norm(a: V3) -> V3 {
    let l = dot(a, a).sqrt();
    if l > 1e-12 { [a[0] / l, a[1] / l, a[2] / l] } else { [0.0, 0.0, 1.0] }
}
fn xf(m: &Mat, p: V3) -> V3 {
    match m {
        None => p,
        Some(m) => [
            m[0][0] * p[0] + m[1][0] * p[1] + m[2][0] * p[2] + m[3][0],
            m[0][1] * p[0] + m[1][1] * p[1] + m[2][1] * p[2] + m[3][1],
            m[0][2] * p[0] + m[1][2] * p[1] + m[2][2] * p[2] + m[3][2],
        ],
    }
}
fn mul(a: &Mat, b: &Mat) -> Mat {
    let Some(am) = a else { return *b };
    let Some(bm) = b else { return *a };
    let mut cols = [[0.0; 3]; 4];
    for i in 0..3 {
        let c = xf(a, bm[i]);
        cols[i] = [c[0] - am[3][0], c[1] - am[3][1], c[2] - am[3][2]];
    }
    cols[3] = xf(a, bm[3]);
    Some(cols)
}
fn out_tri(tris: &mut Vec<[V3; 3]>, t: [V3; 3], mid: V3) {
    let n = cross(sub(t[1], t[0]), sub(t[2], t[0]));
    let m = mulv(add(add(t[0], t[1]), t[2]), 1.0 / 3.0);
    tris.push(if dot(n, sub(m, mid)) >= 0.0 { t } else { [t[0], t[2], t[1]] });
}
/// A 6-gon prism p0 -> p1 of radius r (the generator's prism_tris).
fn prism_tris(p0: V3, p1: V3, r: f64, tris: &mut Vec<[V3; 3]>) {
    const SIDES: usize = 6;
    let mut ax = sub(p1, p0);
    if dot(ax, ax).sqrt() < 1e-6 {
        ax = [0.0, 0.0, 1.0];
    }
    let w = norm(ax);
    let u = norm(cross(w, if w[2].abs() < 0.9 { [0.0, 0.0, 1.0] } else { [1.0, 0.0, 0.0] }));
    let v = cross(w, u);
    let ring: Vec<V3> = (0..SIDES)
        .map(|i| {
            let a = 2.0 * std::f64::consts::PI * (i as f64) / (SIDES as f64);
            add(mulv(u, a.cos() * r), mulv(v, a.sin() * r))
        })
        .collect();
    let a: Vec<V3> = ring.iter().map(|&q| add(p0, q)).collect();
    let b: Vec<V3> = ring.iter().map(|&q| add(p1, q)).collect();
    let mid = mulv(add(p0, p1), 0.5);
    for i in 0..SIDES {
        let j = (i + 1) % SIDES;
        out_tri(tris, [a[i], a[j], b[j]], mid);
        out_tri(tris, [a[i], b[j], b[i]], mid);
    }
    for i in 1..SIDES - 1 {
        out_tri(tris, [a[0], a[i], a[i + 1]], mid);
        out_tri(tris, [b[0], b[i], b[i + 1]], mid);
    }
}
/// 12 triangles of a box given by four mutually non-adjacent corners.
fn box_tris(v: [V3; 4], tris: &mut Vec<[V3; 3]>) {
    let c = mulv(add(add(v[0], v[1]), add(v[2], v[3])), 0.25);
    let r = v.map(|x| sub(mulv(c, 2.0), x));
    for i in 0..4 {
        for j in i + 1..4 {
            let ks: Vec<usize> = (0..4).filter(|&k| k != i && k != j).collect();
            let q = [v[i], r[ks[0]], v[j], r[ks[1]]];
            out_tri(tris, [q[0], q[1], q[2]], c);
            out_tri(tris, [q[0], q[2], q[3]], c);
        }
    }
}

fn keep_child(tf: u64, inc: u64) -> bool {
    (tf == 0 && inc == 0) || (inc & PED != 0 && tf & FOLIAGE == 0 && tf & STAIRS == 0)
}

/// Counts of one decode / walk.
#[derive(Default, Debug, Clone)]
pub struct Stats {
    pub child_kept: usize,
    pub child_dropped: usize,
    pub tris: usize,
    pub primitives: usize,
    pub bad_index: usize,
    pub unknown_type: usize,
    pub bad_vtable: usize,
}

/// Image base for vtable checks (None: a file, vtables are 0).
#[derive(Clone, Copy)]
struct Vt(Option<u64>);
impl Vt {
    fn ok(&self, vt: u64, ty: u8) -> bool {
        let Some(img) = self.0 else { return true };
        match VT_BOUND.iter().find(|(t, _)| *t == ty) {
            Some((_, rva)) => vt == img + rva,
            None => vt > img && vt < img + IMAGE_SIZE as u64,
        }
    }
}

/// The generator's walk: world triangles of the kept children of the bound at `o`.
fn walk(m: &impl Mem, vt: Vt, o: u64, mat: &Mat, flags: (u64, u64), depth: u8, out: &mut Vec<[V3; 3]>, st: &mut Stats) -> R<()> {
    let mut h = rd(m, o, 0x60)?;
    let t = h[0x10];
    match t {
        T_COMPOSITE => h = rd(m, o, 0xA0)?,
        T_BVH | T_GEOM => h = rd(m, o, 0x128)?,
        _ => {}
    }
    if !vt.ok(u64_at(&h, 0), t) {
        st.bad_vtable += 1;
        return Err(Bad);
    }
    if t == T_COMPOSITE {
        if depth >= MAX_DEPTH {
            return Err(Bad);
        }
        let (arr, mats, fl) = (u64_at(&h, 0x70), u64_at(&h, 0x78), u64_at(&h, 0x88));
        let n = u16_at(&h, 0x9A) as usize;
        if n == 0 {
            return Ok(());
        }
        if arr == 0 {
            return Err(Bad);
        }
        let kids = rd(m, arr, 8 * n)?;
        let mats = if mats != 0 { Some(rd(m, mats, 0x40 * n)?) } else { None };
        let fl = if fl != 0 { Some(rd(m, fl, 16 * n)?) } else { None };
        for i in 0..n {
            let c = u64_at(&kids, 8 * i);
            if c == 0 {
                continue;
            }
            let mut cm: Mat = None;
            if let Some(mb) = &mats {
                let v: Vec<f64> = (0..16).map(|k| f32_at(mb, 0x40 * i + 4 * k)).collect();
                let mm = [[v[0], v[1], v[2]], [v[4], v[5], v[6]], [v[8], v[9], v[10]], [v[12], v[13], v[14]]];
                if !(0..4).all(|a| (0..3).all(|k| (mm[a][k] - if a == k { 1.0 } else { 0.0 }).abs() < 1e-7)) {
                    cm = Some(mm);
                }
            }
            let f = fl.as_ref().map_or((0, 0), |b| (u64_at(b, 16 * i), u64_at(b, 16 * i + 8)));
            walk(m, vt, c, &mul(mat, &cm), f, depth + 1, out, st)?;
        }
        return Ok(());
    }
    let keep = keep_child(flags.0, flags.1);
    if !keep {
        st.child_dropped += 1;
        return Ok(());
    }
    if t == T_BVH || t == T_GEOM {
        st.child_kept += 1;
        let (nv, np) = (u32_at(&h, 0xD0) as usize, u32_at(&h, 0xD4) as usize);
        if nv > MAX_VERTS || np > MAX_POLYS {
            return Err(Bad);
        }
        let (uq, ctr) = (vec3_at(&h, 0x90), vec3_at(&h, 0xA0));
        let (vp, pp) = (u64_at(&h, 0xB0), u64_at(&h, 0x88));
        if (vp == 0 && nv > 0) || (pp == 0 && np > 0) {
            return Err(Bad);
        }
        let vb = rd(m, vp, 6 * nv)?;
        let vv: Vec<V3> = (0..nv)
            .map(|i| {
                let s = |k: usize| u16_at(&vb, 6 * i + 2 * k) as i16 as f64;
                xf(mat, [s(0) * uq[0] + ctr[0], s(1) * uq[1] + ctr[1], s(2) * uq[2] + ctr[2]])
            })
            .collect();
        let pb = rd(m, pp, 16 * np)?;
        for k in 0..np {
            let q = 16 * k;
            let w = |x: usize| u16_at(&pb, q + 2 * x) as usize;
            let typ = pb[q + 3];
            if typ == P_TRI {
                let (i0, i1, i2) = (w(2) & 0x7FFF, w(3) & 0x7FFF, w(4) & 0x7FFF);
                if i0 >= nv || i1 >= nv || i2 >= nv {
                    st.bad_index += 1;
                    continue;
                }
                out.push([vv[i0], vv[i1], vv[i2]]);
                st.tris += 1;
            } else if typ == P_CAPSULE || typ == P_CYLINDER {
                let (e0, e1, r) = (w(0), w(4), f32_at(&pb, q + 4));
                if e0 < nv && e1 < nv && 0.0 < r && r < 50.0 {
                    prism_tris(vv[e0], vv[e1], r, out);
                    st.primitives += 1;
                }
            } else if typ == P_BOX {
                let vs = [w(2), w(3), w(4), w(5)];
                if vs.iter().all(|&x| x < nv) {
                    box_tris(vs.map(|x| vv[x]), out);
                    st.primitives += 1;
                }
            } else if typ == P_SPHERE {
                let (e0, r) = (w(0), f32_at(&pb, q + 4));
                if e0 < nv && 0.0 < r && r < 50.0 {
                    let c = vv[e0];
                    prism_tris([c[0], c[1], c[2] - r * 0.7], [c[0], c[1], c[2] + r * 0.7], r, out);
                    st.primitives += 1;
                }
            }
        }
        return Ok(());
    }
    let (mn, mx) = (vec3_at(&h, 0x30), vec3_at(&h, 0x20));
    if t == T_BOX {
        let loc = [[mn[0], mn[1], mn[2]], [mx[0], mx[1], mn[2]], [mx[0], mn[1], mx[2]], [mn[0], mx[1], mx[2]]];
        box_tris(loc.map(|p| xf(mat, p)), out);
        st.primitives += 1;
    } else if ROUND.contains(&t) {
        let (cx, cy, cz) = ((mn[0] + mx[0]) * 0.5, (mn[1] + mx[1]) * 0.5, (mn[2] + mx[2]) * 0.5);
        let (r, hy) = ((mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5);
        let h = if t == 1 { if hy - r > 0.0 { hy - r } else { 0.0 } } else { hy * if t == 0 { 0.7 } else { 1.0 } };
        prism_tris(xf(mat, [cx, cy - h, cz]), xf(mat, [cx, cy + h, cz]), r, out);
        st.primitives += 1;
    } else {
        st.unknown_type += 1;
    }
    Ok(())
}

/// Decodes one bound tree (a `.zbn` root) into world triangles; Err when any read or vtable fails.
pub fn decode_root(m: &impl Mem, image: Option<u64>, root: u64, st: &mut Stats) -> Result<Vec<[V3; 3]>, ()> {
    let mut out = Vec::new();
    walk(m, Vt(image), root, &None, (0, 0), 0, &mut out, st).map_err(|_| ())?;
    Ok(out)
}

#[cfg(windows)]
#[link(name = "kernel32")]
unsafe extern "system" {
    fn K32EnumProcessModules(process: isize, modules: *mut usize, cb: u32, needed: *mut u32) -> i32;
    fn GetCurrentProcess() -> isize;
}

/// The 1.0.2.1 image: a loaded module whose PE header has this build's size and timestamp.
#[cfg(windows)]
fn find_image() -> Option<u64> {
    let mut mods = vec![0usize; 1024];
    let mut need = 0u32;
    // SAFETY: the buffer holds 1024 handles and its size is passed.
    if unsafe { K32EnumProcessModules(GetCurrentProcess(), mods.as_mut_ptr(), (mods.len() * 8) as u32, &mut need) } == 0 {
        return None;
    }
    mods.truncate((need as usize / 8).min(1024));
    mods.into_iter().map(|b| b as u64).find(|&b| {
        let Ok(dos) = rd(&Live, b, 0x40) else { return false };
        if &dos[0..2] != b"MZ" {
            return false;
        }
        let Ok(nt) = rd(&Live, b + u32_at(&dos, 0x3C) as u64, 0x58) else { return false };
        &nt[0..4] == b"PE\0\0" && u32_at(&nt, 8) == IMAGE_STAMP && u16_at(&nt, 0x18) == 0x20B && u32_at(&nt, 0x50) == IMAGE_SIZE
    })
}
#[cfg(not(windows))]
fn find_image() -> Option<u64> {
    None
}

/// The StaticBounds module, located and checked.
#[derive(Clone, Copy, Debug)]
pub struct Store {
    pub image: u64,
    pub module: u64,
}

/// One store walk around a point.
#[derive(Default, Debug)]
pub struct Walk {
    pub slots: usize,
    pub loaded: usize,
    pub composites: usize,
    pub other: usize,
    pub in_reach: usize,
    pub decoded: usize,
    pub failed: usize,
    pub stale: usize,
    pub stats: Stats,
    pub tris: Vec<Tri3>,
    /// (slot, root) of the composites read, for a later changed-near check.
    pub ids: Vec<(u32, u64)>,
}

impl Store {
    pub fn locate() -> Result<Store, String> {
        let image = find_image().ok_or("no 1.0.2.1 image (PE size 0x0B06D000 / timestamp 0x6AF783D4) among the loaded modules")?;
        let module = rd(&Live, image + MODULE_TABLE + TYPE_ZBN * 8, 8).map_err(|_| "module table unreadable")?;
        let s = Store { image, module: u64_at(&module, 0) };
        s.header()?;
        Ok(s)
    }

    /// (slot array, count) after the module checks.
    fn header(&self) -> Result<(u64, usize), String> {
        let h = rd(&Live, self.module, 0x50).map_err(|_| format!("module {:#x} unreadable", self.module))?;
        let vt = u64_at(&h, 0);
        if vt != self.image + VT_MODULE {
            return Err(format!("module {:#x}: vtable {:#x} is not image + {VT_MODULE:#x}", self.module, vt.wrapping_sub(self.image)));
        }
        if &h[0x18..0x25] != b"StaticBounds\0" {
            return Err(format!("module {:#x}: name is not StaticBounds", self.module));
        }
        let (arr, esz, cap, n) = (u64_at(&h, 0x38), u32_at(&h, 0x40), u32_at(&h, 0x44), u32_at(&h, 0x48));
        if esz != 8 || n > cap || cap > 1_000_000 || arr == 0 {
            return Err(format!("module {:#x}: entry size {esz}, count {n}, capacity {cap}, array {arr:#x}", self.module));
        }
        Ok((arr, n as usize))
    }

    /// Composites whose bbox reaches the square `centre +- half`, decoded (kept children, world triangles).
    pub fn walk(&self, centre: [f32; 2], half: f32) -> Result<Walk, String> {
        let (arr, n) = self.header()?;
        let slots = rd(&Live, arr, 8 * n).map_err(|_| "slot array unreadable")?;
        let mut w = Walk { slots: n, ..Default::default() };
        let (x0, x1, y0, y1) = ((centre[0] - half) as f64, (centre[0] + half) as f64, (centre[1] - half) as f64, (centre[1] + half) as f64);
        for i in 0..n {
            let p = u64_at(&slots, 8 * i) & !0xF;
            if p == 0 {
                continue;
            }
            w.loaded += 1;
            let Ok(h) = rd(&Live, p, 0x40) else {
                w.failed += 1;
                continue;
            };
            if u64_at(&h, 0) != self.image + VT_BOUND[5].1 || h[0x10] != T_COMPOSITE {
                w.other += 1;
                continue;
            }
            w.composites += 1;
            let (mx, mn) = (vec3_at(&h, 0x20), vec3_at(&h, 0x30));
            if mx[0] < x0 || mn[0] > x1 || mx[1] < y0 || mn[1] > y1 {
                continue;
            }
            w.in_reach += 1;
            let mut st = Stats::default();
            let Ok(tris) = decode_root(&Live, Some(self.image), p, &mut st) else {
                w.failed += 1;
                continue;
            };
            // freed or reused while read: the slot or the root changed
            let again = rd(&Live, arr + 8 * i as u64, 8).ok().map(|b| u64_at(&b, 0) & !0xF);
            let root_vt = rd(&Live, p, 8).ok().map(|b| u64_at(&b, 0));
            if again != Some(p) || root_vt != Some(self.image + VT_BOUND[5].1) {
                w.stale += 1;
                continue;
            }
            w.decoded += 1;
            w.ids.push((i as u32, p));
            w.stats.child_kept += st.child_kept;
            w.stats.child_dropped += st.child_dropped;
            w.stats.tris += st.tris;
            w.stats.primitives += st.primitives;
            w.stats.bad_index += st.bad_index;
            w.stats.unknown_type += st.unknown_type;
            w.tris.extend(tris.iter().map(|t| t.map(|v| v.map(|c| c as f32))));
        }
        Ok(w)
    }
}

// ---- shadow mode ----

/// `SKATEV_LIVE_STATIC_BOUNDS` (the plugin sets it from vise-skate.ini `[skate] live_static_bounds`).
pub fn mode() -> &'static str {
    match std::env::var("SKATEV_LIVE_STATIC_BOUNDS").as_deref() {
        Ok("shadow") => "shadow",
        Ok("on") => "on",
        _ => "off",
    }
}

const SHADOW_EVERY: Duration = Duration::from_secs(5);
/// Half-size of the compared square (the host set is built around the same centre).
const SHADOW_HALF: f32 = 64.0;
const GRID: f32 = 2.0;

/// The shadow thread's input: the latest host world the worker received.
pub struct Shadow {
    latest: Arc<Mutex<Option<Arc<crate::world::HostWorld>>>>,
}

impl Shadow {
    /// Started only in shadow / on mode (on is not implemented: it runs the shadow comparison).
    pub fn start(log: crate::worker::Log) -> Option<Shadow> {
        let mode = mode();
        if mode == "off" {
            return None;
        }
        let latest: Arc<Mutex<Option<Arc<crate::world::HostWorld>>>> = Arc::default();
        let input = latest.clone();
        let started = std::thread::Builder::new().name("skatev-live-bounds".into()).spawn(move || {
            // the runtime starts before GTA fills its streaming module table (module 0 at 0.2 s, 2026-12-11): retry
            // each period for a while, the build check first (a wrong build stops at once)
            if find_image().is_none() {
                return log("live static bounds OFF: no 1.0.2.1 image (PE size 0x0B06D000 / timestamp 0x6AF783D4) among the loaded modules");
            }
            let mut tries = 0;
            let store = loop {
                std::thread::sleep(SHADOW_EVERY);
                match Store::locate() {
                    Ok(s) => break s,
                    Err(e) if tries >= 120 => return log(&format!("live static bounds OFF: {e} (after {tries} tries)")),
                    Err(_) => tries += 1,
                }
            };
            log(&format!("live static bounds ({mode}): store at {:#x} (image {:#x}) after {tries} retries; comparing with the host world every {} s", store.module, store.image, SHADOW_EVERY.as_secs()));
            if mode == "on" {
                log("live static bounds: 'on' is not implemented yet; running the shadow comparison only");
            }
            let mut last_gen = u32::MAX;
            loop {
                std::thread::sleep(SHADOW_EVERY);
                let Some(host) = input.lock().unwrap().clone() else { continue };
                let c = [host.center.x, host.center.y];
                let t0 = Instant::now();
                match store.walk(c, SHADOW_HALF) {
                    Ok(w) => {
                        let ms = t0.elapsed().as_secs_f64() * 1000.0;
                        log(&compare(&w, &host, c, SHADOW_HALF, ms, host.generation != last_gen));
                    }
                    Err(e) => return log(&format!("live static bounds OFF: {e}")),
                }
                last_gen = host.generation;
            }
        });
        started.ok().map(|_| Shadow { latest })
    }

    pub fn offer(&self, host: &Option<Arc<crate::world::HostWorld>>) {
        if let Some(h) = host {
            *self.latest.lock().unwrap() = Some(h.clone());
        }
    }
}

/// Floor coverage of a triangle set on a GRID-metre lattice over the square: per point, the top z of the upward
/// facing triangles over it (NaN = none).
fn coverage(tris: impl Iterator<Item = Tri3>, c: [f32; 2], half: f32) -> Vec<f32> {
    let n = (2.0 * half / GRID) as usize;
    let mut top = vec![f32::NAN; n * n];
    let (ox, oy) = (c[0] - half + GRID * 0.5, c[1] - half + GRID * 0.5);
    for t in tris {
        let [a, b, d] = t;
        let nz = (b[0] - a[0]) * (d[1] - a[1]) - (b[1] - a[1]) * (d[0] - a[0]);
        let len = {
            let u = [b[0] - a[0], b[1] - a[1], b[2] - a[2]];
            let v = [d[0] - a[0], d[1] - a[1], d[2] - a[2]];
            let x = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], nz];
            (x[0] * x[0] + x[1] * x[1] + x[2] * x[2]).sqrt()
        };
        if len <= 1e-9 || (nz / len).abs() < 0.5 {
            continue; // walls and steep faces are not floor
        }
        let lo = |k: usize, o: f32| (((a[k].min(b[k]).min(d[k]) - o) / GRID).ceil().max(0.0)) as usize;
        let hi = |k: usize, o: f32| ((a[k].max(b[k]).max(d[k]) - o) / GRID).floor();
        let (hx, hy) = (hi(0, ox), hi(1, oy));
        if hx < 0.0 || hy < 0.0 {
            continue;
        }
        for j in lo(1, oy)..=(hy as usize).min(n - 1) {
            for i in lo(0, ox)..=(hx as usize).min(n - 1) {
                let (px, py) = (ox + i as f32 * GRID, oy + j as f32 * GRID);
                let w0 = ((b[0] - px) * (d[1] - py) - (b[1] - py) * (d[0] - px)) / nz;
                let w1 = ((d[0] - px) * (a[1] - py) - (d[1] - py) * (a[0] - px)) / nz;
                let w2 = 1.0 - w0 - w1;
                if w0 < -1e-5 || w1 < -1e-5 || w2 < -1e-5 {
                    continue;
                }
                let z = w0 * a[2] + w1 * b[2] + w2 * d[2];
                let p = &mut top[j * n + i];
                if p.is_nan() || z > *p {
                    *p = z;
                }
            }
        }
    }
    top
}

fn inside(t: &Tri3, c: [f32; 2], half: f32) -> bool {
    let (x, y) = ((t[0][0] + t[1][0] + t[2][0]) / 3.0, (t[0][1] + t[1][1] + t[2][1]) / 3.0);
    (x - c[0]).abs() <= half && (y - c[1]).abs() <= half
}

/// The shadow log line: live store vs host world in the same square.
fn compare(w: &Walk, host: &crate::world::HostWorld, c: [f32; 2], half: f32, ms: f64, new_host: bool) -> String {
    let live: Vec<Tri3> = w.tris.iter().filter(|t| inside(t, c, half)).copied().collect();
    let hostv: Vec<Tri3> = host.tris.iter().map(|t| t.v).filter(|t| inside(t, c, half)).collect();
    let (lc, hc) = (coverage(live.iter().copied(), c, half), coverage(hostv.iter().copied(), c, half));
    let (mut both, mut only_l, mut only_h, mut zdiff) = (0, 0, 0, 0);
    for (l, h) in lc.iter().zip(&hc) {
        match (l.is_nan(), h.is_nan()) {
            (false, false) => {
                both += 1;
                if (l - h).abs() > 0.25 {
                    zdiff += 1;
                }
            }
            (false, true) => only_l += 1,
            (true, false) => only_h += 1,
            _ => {}
        }
    }
    // per 64 m world cell (the world-cache tile grid): live / host triangles by centroid
    let mut cells: std::collections::BTreeMap<(i32, i32), (usize, usize)> = Default::default();
    let key = |t: &Tri3| (((t[0][0] + t[1][0] + t[2][0]) / 3.0 / 64.0).floor() as i32, ((t[0][1] + t[1][1] + t[2][1]) / 3.0 / 64.0).floor() as i32);
    live.iter().for_each(|t| cells.entry(key(t)).or_default().0 += 1);
    hostv.iter().for_each(|t| cells.entry(key(t)).or_default().1 += 1);
    let cells: Vec<String> = cells.iter().map(|((x, y), (l, h))| format!("{x}_{y} {l}/{h}")).collect();
    let pts = lc.len();
    format!(
        "live static bounds shadow around ({:.0}, {:.0}) +-{half:.0} m{}: read {ms:.1} ms; store {} slots, {} loaded, {} composites ({} other), {} in reach: {} decoded, {} failed, {} stale; \
         children {} kept / {} dropped by flags, {} triangles + {} primitives, {} bad indices, {} unknown types | triangles in the square: live {} vs host {} (host set g{} has {}) | \
         floor coverage on a {GRID:.0} m grid ({pts} points): both {both}, live only {only_l}, host only {only_h}, neither {}, top z differs > 0.25 m at {zdiff}; live covers {:.1}% of the host's floor | per 64 m cell live/host: {}",
        c[0],
        c[1],
        if new_host { "" } else { " (same host set)" },
        w.slots,
        w.loaded,
        w.composites,
        w.other,
        w.in_reach,
        w.decoded,
        w.failed,
        w.stale,
        w.stats.child_kept,
        w.stats.child_dropped,
        w.stats.tris,
        w.stats.primitives,
        w.stats.bad_index,
        w.stats.unknown_type,
        live.len(),
        hostv.len(),
        host.generation,
        host.tris.len(),
        pts - both - only_l - only_h,
        if both + only_h > 0 { 100.0 * both as f64 / (both + only_h) as f64 } else { 0.0 },
        cells.join(", ")
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

    const AN: &str = r"C:\Users\Chris\games\GTA6\extracted\_analysis";
    const REF: &str = r"C:\Users\Chris\games\GTA6\extracted\_analysis\engine-decomp\2026-12-11-live-static-bounds";

    /// Decodes extracted .zbn files through the live decoder path (FileMem) and compares with the world-cache
    /// generator's own walk (ref_counts.py output). Skips when the game-derived files are absent.
    fn check(tsv: &str, dir: &str) {
        let Ok(text) = std::fs::read_to_string(Path::new(REF).join(tsv)) else {
            eprintln!("skipped: {tsv} absent");
            return;
        };
        let mut n = 0;
        for line in text.lines().skip(1) {
            let f: Vec<&str> = line.split('\t').collect();
            let bytes = std::fs::read(Path::new(AN).join(dir).join(f[0])).expect("zbn file");
            let mut st = Stats::default();
            let got = decode_root(&FileMem { base: 0x5000_0000, bytes }, None, 0x5000_0000, &mut st);
            if f[1] == "error" {
                continue;
            }
            let tris = got.unwrap_or_else(|_| panic!("{} failed to decode", f[0]));
            let sum: f64 = tris.iter().flatten().flatten().sum();
            assert_eq!(tris.len(), f[1].parse::<usize>().unwrap(), "{} triangles", f[0]);
            assert_eq!((st.child_kept, st.child_dropped), (f[2].parse().unwrap(), f[3].parse().unwrap()), "{} children", f[0]);
            let want: f64 = f[4].parse().unwrap();
            assert!((sum - want).abs() <= 1e-6 * want.abs().max(1.0), "{} coordinate sum {sum} vs {want}", f[0]);
            n += 1;
        }
        assert!(n > 0);
    }

    #[test]
    fn decodes_ss24_files_like_the_world_cache_generator() {
        check("ref_counts_ss24.tsv", r"objrails\zbn\levels.rpf_levels_americas_map_environment_island_01_city_suburbs_south_ss_merged.rpf\levels.rpf\levels\americas\map\environment\island_01\city\suburbs_south\ss_merged.rpf");
    }

    #[test]
    fn decodes_dn11_files_like_the_world_cache_generator() {
        check("ref_counts_dn11.tsv", r"automesh\raw\levels.rpf_levels_americas_map_environment_island_01_city_downtown_north_dn_merged.rpf\levels.rpf\levels\americas\map\environment\island_01\city\downtown_north\dn_merged.rpf");
    }

    #[test]
    fn a_bad_pointer_fails_soft_and_a_vtable_mismatch_is_refused() {
        let mut bytes = vec![0u8; 0x200];
        bytes[0x10] = T_COMPOSITE;
        bytes[0x9A] = 1;
        bytes[0x70..0x78].copy_from_slice(&0xDEAD_0000u64.to_le_bytes()); // child array outside the block
        let m = FileMem { base: 0x5000_0000, bytes };
        assert!(decode_root(&m, None, 0x5000_0000, &mut Stats::default()).is_err());
        let mut st = Stats::default();
        assert!(decode_root(&m, Some(0x1_4000_0000), 0x5000_0000, &mut st).is_err());
        assert_eq!(st.bad_vtable, 1);
    }

    #[test]
    fn coverage_marks_floor_points_and_skips_walls() {
        let floor: Tri3 = [[-10.0, -10.0, 1.0], [10.0, -10.0, 1.0], [-10.0, 10.0, 1.0]];
        let wall: Tri3 = [[0.0, 0.0, 0.0], [5.0, 0.0, 0.0], [0.0, 0.0, 5.0]];
        let top = coverage([floor, wall].into_iter(), [0.0, 0.0], 8.0);
        let hit = top.iter().filter(|z| !z.is_nan()).count();
        assert!(hit > 20 && hit < 64, "{hit}");
        assert!(top.iter().filter(|z| !z.is_nan()).all(|&z| (z - 1.0).abs() < 1e-5));
    }
}
