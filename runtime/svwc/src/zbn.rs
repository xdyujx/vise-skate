// Written by worthlessnorms for GTA VI (vise-skate): the GTA VI bound decode shared by the Setup bake and the runtime; PROP_TRANSLATION; a prop keeps only the children people collide with (Apache-2.0, see NOTICE).
//! GTA VI 1.0.2.1 bound trees (`.zbn` resources, the bounds in `.zft` / `.zdr` and the live ones in GTA's memory)
//! decoded through [`Mem`]: live = `ReadProcessMemory` on the game process (the runtime's `static_bounds::Live`), a
//! file = its decoded virtual block ([`FileMem`], mapped at [`BASE`]).
//!
//! Two rule sets:
//! - the static map's (`decode_root`): the world-cache generator's walk (`tools/vise-skate-gen/src/worldcache.rs`):
//!   the flag rule, type 13 as a prism, primitives tessellated;
//! - a prop's (`decode_prop`): the same flag rule (the children people collide with: a weapon-, camera- or
//!   vehicle-only child is left out), type 13 an 8-corner box (mesh triangles), spheres, capsules, cylinders,
//!   right-angled boxes and vehicle wheel discs (type 8) kept as `prop_model` primitives, every part with its
//!   GTA material (the low byte of the material id, as the world cache reads it: a geometry polygon's from the bound's
//!   material table `+0xF0` through its polygon material index `+0x118`, a primitive bound's at `+0x4C`).
//!
//! The runtime's live read (`prop_shapes::entity_shape`) and the Setup bake (`vise-skate-gen prop-bake`, `file_prop`)
//! both end in `decode_prop_checked`, so the same bound bytes give the same `PropModel` (spec 2026-12-13 prop physics
//! revamp, anti-goal: an object that behaves differently by shape source). With an image base every vtable is checked
//! against image + RVA. Every RVA / offset is this build's only.

use crate::prop_model::{build_prop_model, Primitive, PropModel};

/// The prop translation's version: what a bound becomes (this decode, the bake's root choice, `prop_model`, the cache
/// encoding). Both prop caches carry it as their `generator_version` (the Setup bake, `vise-skate-gen prop-bake`, and
/// the runtime cache, `prop_store::RUNTIME_GENERATOR`). A file of another translation is not read: the runtime ignores
/// such a bake (one log line, `prop_store`; Setup rebakes it) and treats such a runtime cache as missing (rebuilt from
/// live reads). Raise it whenever the same bound bytes give another `PropModel`; `the_prop_translation_is_pinned`
/// fails until it is. 3: one counter for both caches (the bake had the generator crate's version, the runtime cache
/// 2). 4: the cache index carries each model's triangle count (`prop_cache` format 2) and the no-composite fallback
/// needs a geometry box with volume. 5: a prop keeps only the children people collide with (`keep_child`). 6: a bound
/// whose children people never collide with is an empty shape (no collision), not a failed decode (the entity's box).
pub const PROP_TRANSLATION: u32 = 6;

/// The 1.0.2.1 image's size (its PE `SizeOfImage`).
pub const IMAGE_SIZE: u32 = 0x0B06_D000;
/// Where a resource's virtual block is mapped in its file (pointers in it are `BASE + offset`).
pub const BASE: u64 = 0x5000_0000;
/// Bound vtable RVAs by GTA VI bound type (others: any vtable inside the image).
pub const VT_BOUND: [(u8, u64); 7] = [(0, 0x667_B950), (1, 0x667_B290), (3, 0x667_B090), (4, 0x667_B510), (5, 0x667_B160), (6, 0x667_B360), (13, 0x667_BAA0)];

pub const T_COMPOSITE: u8 = 6;
const T_BVH: u8 = 5;
const T_GEOM: u8 = 4;
const T_BOX: u8 = 3;
const T_HEX8: u8 = 13;
/// A vehicle wheel disc (props only): axis local x, radius the larger y / z half extent [static, stanier.zft].
const T_WHEEL: u8 = 8;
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

/// A decoded resource's virtual block, mapped at `base` ([`BASE`] in the files).
pub struct FileMem {
    pub base: u64,
    pub bytes: Vec<u8>,
}
impl Mem for FileMem {
    fn read(&self, addr: u64, out: &mut [u8]) -> bool {
        let Some(o) = addr.checked_sub(self.base) else { return false };
        let Ok(o) = usize::try_from(o) else { return false };
        match o.checked_add(out.len()).and_then(|end| self.bytes.get(o..end)) {
            Some(s) => {
                out.copy_from_slice(s);
                true
            }
            None => false,
        }
    }
}

/// A read that failed (unreadable memory, a bad pointer) or a value the decode refuses.
#[derive(Debug)]
pub struct Bad;
pub type R<T> = Result<T, Bad>;

/// `n` bytes at `a`.
pub fn rd(m: &impl Mem, a: u64, n: usize) -> R<Vec<u8>> {
    let mut b = vec![0u8; n];
    if m.read(a, &mut b) { Ok(b) } else { Err(Bad) }
}
pub fn u16_at(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
pub fn u32_at(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes(b[o..o + 4].try_into().unwrap())
}
pub fn u64_at(b: &[u8], o: usize) -> u64 {
    u64::from_le_bytes(b[o..o + 8].try_into().unwrap())
}
fn f32_at(b: &[u8], o: usize) -> f64 {
    f32::from_le_bytes(b[o..o + 4].try_into().unwrap()) as f64
}
pub fn vec3_at(b: &[u8], o: usize) -> V3 {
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

/// Whether a composite child with type flags `tf` and include flags `inc` is collision people meet: one people
/// collide with (include PED), unless foliage or stairs; an untagged child (no flags) is kept.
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
    /// The innermost bound a failed decode stopped at (type, vtable, depth).
    pub fail: String,
}

/// Image base for vtable checks (None: a file, vtables are 0), and the rule set: the static map's (type 13 as the
/// world cache's prism) or a prop's (`props`: type 13 = 8-corner box, as the entity-bounds generator reads `.zft`
/// fragments). Both keep the children `keep_child` keeps.
#[derive(Clone, Copy)]
struct Vt(Option<u64>, bool);
impl Vt {
    fn ok(&self, vt: u64, ty: u8) -> bool {
        let Some(img) = self.0 else { return true };
        match VT_BOUND.iter().find(|(t, _)| *t == ty) {
            Some((_, rva)) => vt == img + rva,
            None => vt > img && vt < img + IMAGE_SIZE as u64,
        }
    }
}

/// Where a prop decode puts its primitives and the materials of its triangles (`decode_prop`): `mats[i]` is the
/// material of the walk's triangle `i`. The static map's walk tessellates its primitives and reads no materials
/// (`None`).
#[derive(Default)]
struct PropSink {
    prims: Vec<(Primitive, u8)>,
    mats: Vec<u8>,
}
type Prims<'a> = Option<&'a mut PropSink>;

/// The triangles added since `mats` was last filled take `material` (props only).
fn tag(out: &[[V3; 3]], prims: &mut Prims, material: u8) {
    if let Some(s) = prims.as_deref_mut() {
        s.mats.resize(out.len(), material);
    }
}

/// `walk_in`, noting where a failed decode stopped (the innermost bound) in `st.fail`.
#[allow(clippy::too_many_arguments)]
fn walk(m: &impl Mem, vt: Vt, o: u64, mat: &Mat, flags: (u64, u64), depth: u8, out: &mut Vec<[V3; 3]>, prims: &mut Prims, st: &mut Stats) -> R<()> {
    let r = walk_in(m, vt, o, mat, flags, depth, out, prims, st);
    if r.is_err() && st.fail.is_empty() {
        let mut h = [0u8; 0x128];
        st.fail = if m.read(o, &mut h) || m.read(o, &mut h[..0x18]) {
            let v = u64_at(&h, 0);
            let vts = vt.0.map_or(format!("{v:#x}"), |i| format!("rva {:#x}", v.wrapping_sub(i)));
            let size = match h[0x10] {
                T_COMPOSITE => format!("{} children", u16_at(&h, 0x9A)),
                T_BVH | T_GEOM => format!("{} verts, {} polys", u32_at(&h, 0xD0), u32_at(&h, 0xD4)),
                _ => String::new(),
            };
            format!("bound type {} vtable {vts} at depth {depth} {size}", h[0x10])
        } else {
            format!("bound {o:#x} unreadable at depth {depth}")
        };
    }
    r
}

fn f32v(p: V3) -> [f32; 3] {
    p.map(|c| c as f32)
}

/// A RAGE 4-corner box: a box primitive into `prims` (props), else (the map, or a sheared box) its 12 triangles.
fn box_out(v: [V3; 4], material: u8, out: &mut Vec<[V3; 3]>, prims: &mut Prims) {
    if let Some(p) = prims.as_deref_mut()
        && let Some(b) = crate::prop_model::box_corners(v.map(f32v))
    {
        p.prims.push((b, material));
        return;
    }
    box_tris(v, out);
}

/// The generator's walk: world triangles of the kept children of the bound at `o`. A prop decode (`prims` set) keeps
/// spheres, capsules, cylinders and boxes as primitives instead of tessellating them, and gives every part its
/// material.
#[allow(clippy::too_many_arguments)]
fn walk_in(m: &impl Mem, vt: Vt, o: u64, mat: &Mat, flags: (u64, u64), depth: u8, out: &mut Vec<[V3; 3]>, prims: &mut Prims, st: &mut Stats) -> R<()> {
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
            walk(m, vt, c, &mul(mat, &cm), f, depth + 1, out, prims, st)?;
        }
        return Ok(());
    }
    if !keep_child(flags.0, flags.1) {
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
        // props: the material table (8-byte ids, `+0x120` of them) and the per-polygon index into it (absent: index 0),
        // as the world cache reads them; the static map's walk reads neither
        let (material_ids, poly_material_index) = if prims.is_some() {
            let (material_count, ids_ptr, index_ptr) = (h[0x120] as usize, u64_at(&h, 0xF0), u64_at(&h, 0x118));
            (
                if ids_ptr != 0 && material_count > 0 { rd(m, ids_ptr, 8 * material_count)? } else { Vec::new() },
                if index_ptr != 0 && np > 0 { rd(m, index_ptr, np)? } else { Vec::new() },
            )
        } else {
            (Vec::new(), Vec::new())
        };
        for k in 0..np {
            let q = 16 * k;
            let w = |x: usize| u16_at(&pb, q + 2 * x) as usize;
            let typ = pb[q + 3];
            let material = material_ids.get(8 * poly_material_index.get(k).copied().unwrap_or(0) as usize).copied().unwrap_or(0);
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
                    match prims.as_deref_mut() {
                        Some(p) => {
                            let (a, b) = (f32v(vv[e0]), f32v(vv[e1]));
                            let shape = if typ == P_CAPSULE {
                                crate::prop_model::capsule(a, b, r as f32)
                            } else {
                                crate::prop_model::cylinder(a, b, r as f32)
                            };
                            p.prims.extend(shape.map(|s| (s, material)));
                        }
                        None => prism_tris(vv[e0], vv[e1], r, out),
                    }
                    st.primitives += 1;
                }
            } else if typ == P_BOX {
                let vs = [w(2), w(3), w(4), w(5)];
                if vs.iter().all(|&x| x < nv) {
                    box_out(vs.map(|x| vv[x]), material, out, prims);
                    st.primitives += 1;
                }
            } else if typ == P_SPHERE {
                let (e0, r) = (w(0), f32_at(&pb, q + 4));
                if e0 < nv && 0.0 < r && r < 50.0 {
                    let c = vv[e0];
                    match prims.as_deref_mut() {
                        Some(p) => p.prims.extend(crate::prop_model::sphere(f32v(c), r as f32).map(|s| (s, material))),
                        None => prism_tris([c[0], c[1], c[2] - r * 0.7], [c[0], c[1], c[2] + r * 0.7], r, out),
                    }
                    st.primitives += 1;
                }
            }
            tag(out, prims, material);
        }
        return Ok(());
    }
    let (mn, mx) = (vec3_at(&h, 0x30), vec3_at(&h, 0x20));
    // a primitive bound's material: the low byte of its material id at +0x4C
    let material = h[0x4C];
    if t == T_BOX {
        let loc = [[mn[0], mn[1], mn[2]], [mx[0], mx[1], mn[2]], [mx[0], mn[1], mx[2]], [mn[0], mx[1], mx[2]]];
        box_out(loc.map(|p| xf(mat, p)), material, out, prims);
        st.primitives += 1;
    } else if t == T_HEX8 && vt.1 {
        // 8 corners (vec4, w = flags) inline at +0x70 (world/notes/2026-12-08-zbn-bounds-format.md, corrected 2026-12-10)
        let c = rd(m, o + 0x70, 0x80)?;
        hex8_tris((0..8).map(|i| xf(mat, vec3_at(&c, 16 * i))).collect::<Vec<V3>>().try_into().unwrap(), out);
        st.primitives += 1;
    } else if t == T_WHEEL
        && let Some(p) = prims.as_deref_mut()
    {
        // a wheel disc: the axle runs along local x, the radius is the larger of the y / z half extents
        let (cy, cz) = ((mn[1] + mx[1]) * 0.5, (mn[2] + mx[2]) * 0.5);
        let r = (mx[1] - mn[1]).max(mx[2] - mn[2]) * 0.5;
        let (a, b) = (f32v(xf(mat, [mn[0], cy, cz])), f32v(xf(mat, [mx[0], cy, cz])));
        p.prims.extend(crate::prop_model::cylinder(a, b, r as f32).map(|s| (s, material)));
        st.primitives += 1;
    } else if ROUND.contains(&t) {
        let (cx, cy, cz) = ((mn[0] + mx[0]) * 0.5, (mn[1] + mx[1]) * 0.5, (mn[2] + mx[2]) * 0.5);
        let (r, hy) = ((mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5);
        let h = if t == 1 { if hy - r > 0.0 { hy - r } else { 0.0 } } else { hy * if t == 0 { 0.7 } else { 1.0 } };
        match prims.as_deref_mut() {
            Some(p) => {
                let (a, b) = (f32v(xf(mat, [cx, cy - h, cz])), f32v(xf(mat, [cx, cy + h, cz])));
                let shape = match t {
                    0 => crate::prop_model::sphere(f32v(xf(mat, [cx, cy, cz])), r as f32),
                    1 => crate::prop_model::capsule(a, b, r as f32),
                    _ => crate::prop_model::cylinder(a, b, r as f32),
                };
                p.prims.extend(shape.map(|s| (s, material)));
            }
            None => prism_tris(xf(mat, [cx, cy - h, cz]), xf(mat, [cx, cy + h, cz]), r, out),
        }
        st.primitives += 1;
    } else {
        st.unknown_type += 1;
    }
    tag(out, prims, material);
    Ok(())
}

/// Decodes one bound tree (a `.zbn` root) into world triangles with the static map's rule set (flag rule, type 13
/// prism, primitives tessellated); Err when any read or vtable fails.
pub fn decode_root(m: &impl Mem, image: Option<u64>, root: u64, st: &mut Stats) -> Result<Vec<[V3; 3]>, ()> {
    let mut out = Vec::new();
    walk(m, Vt(image, false), root, &None, (0, 0), 0, &mut out, &mut None, st).map_err(|_| ())?;
    Ok(out)
}

/// A prop's bound decoded with the prop rule set (model space): mesh triangles and primitives, each with its GTA
/// material.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct PropDecode {
    pub mesh: Vec<([V3; 3], u8)>,
    pub prims: Vec<(Primitive, u8)>,
}

impl PropDecode {
    /// The `PropModel` (edges, mass properties) of the decode: what the bake stores and the runtime installs.
    pub fn model(&self) -> PropModel {
        let mesh = self.mesh.iter().map(|(t, material)| (t.map(f32v), *material)).collect();
        build_prop_model(self.prims.clone(), mesh)
    }

    /// Its usable mesh triangles (`build_prop_model` keeps only these).
    pub fn usable_triangles(&self) -> usize {
        self.mesh.iter().filter(|(t, _)| crate::prop_model::usable_triangle(&t.map(f32v))).count()
    }

    /// Whether it holds a usable triangle or primitive (else it is no shape).
    pub fn usable(&self) -> bool {
        self.usable_triangles() > 0 || self.prims.iter().any(|(p, _)| p.usable())
    }
}

/// A prop's archetype bound (model space) with the prop rule set: the children people collide with (`keep_child`),
/// type 13 an 8-corner box (mesh triangles), and spheres, capsules, cylinders and right-angled boxes as primitives
/// (`prop_model`), each part with its material. Err as `decode_root`.
pub fn decode_prop(m: &impl Mem, image: Option<u64>, root: u64, st: &mut Stats) -> Result<PropDecode, ()> {
    let (mut out, mut sink) = (Vec::new(), PropSink::default());
    walk(m, Vt(image, true), root, &None, (0, 0), 0, &mut out, &mut Some(&mut sink), st).map_err(|_| ())?;
    debug_assert_eq!(out.len(), sink.mats.len());
    let mesh = out.into_iter().zip(sink.mats).collect();
    Ok(PropDecode { mesh, prims: sink.prims })
}

/// `decode_prop` with the acceptance rule both prop sources apply: a bound with an undecoded type or a bad polygon
/// index, or with no usable triangle or primitive, is no shape (a hole the box would hide). A bound whose children
/// people never collide with (`keep_child` left children out and nothing else decoded) is a shape all the same, an
/// empty one: GTA lets people through it, so its entity gets no collision, not a box. The error names why.
pub fn decode_prop_checked(m: &impl Mem, image: Option<u64>, root: u64, st: &mut Stats) -> Result<PropDecode, String> {
    let d = decode_prop(m, image, root, st).map_err(|_| format!("decode failed: {}", st.fail))?;
    let nothing_people_collide_with = st.child_dropped > 0 && d.mesh.is_empty() && d.prims.is_empty();
    if st.unknown_type > 0 || st.bad_index > 0 || !(d.usable() || nothing_people_collide_with) {
        return Err(format!("{} unknown bound types, {} bad indices, {} triangles, {} primitives", st.unknown_type, st.bad_index, d.mesh.len(), d.prims.len()));
    }
    Ok(d)
}

/// The 12 triangles of a type 13 box: top (+y) and bottom (-y) faces of 4 corners each, each ring ordered by angle
/// around its centre in local x / z (the faces are not the same size, so `box_tris`' mirror rule does not hold).
fn hex8_tris(p: [V3; 8], out: &mut Vec<[V3; 3]>) {
    let c = mulv(p.iter().fold([0.0; 3], |a, &q| add(a, q)), 0.125);
    let mut idx: Vec<usize> = (0..8).collect();
    idx.sort_by(|&a, &b| p[a][1].total_cmp(&p[b][1]));
    let ring = |ids: &[usize]| {
        let m = mulv(ids.iter().fold([0.0; 3], |a, &i| add(a, p[i])), 0.25);
        let mut r = ids.to_vec();
        r.sort_by(|&a, &b| (p[a][2] - m[2]).atan2(p[a][0] - m[0]).total_cmp(&(p[b][2] - m[2]).atan2(p[b][0] - m[0])));
        r
    };
    let (lo, hi) = (ring(&idx[..4]), ring(&idx[4..]));
    for i in 0..4 {
        let j = (i + 1) % 4;
        out_tri(out, [p[lo[i]], p[lo[j]], p[hi[j]]], c);
        out_tri(out, [p[lo[i]], p[hi[j]], p[hi[i]]], c);
    }
    for r in [&lo, &hi] {
        out_tri(out, [p[r[0]], p[r[1]], p[r[2]]], c);
        out_tri(out, [p[r[0]], p[r[2]], p[r[3]]], c);
    }
}

// ---- files: a drawable's / fragment's own bound ----

/// `file_prop`'s error for a file that holds no bound it reads (a drawable with no collision).
pub const NO_BOUND: &str = "no bound";
/// `file_prop`'s error for a file whose bound composites all hold a child type the prop decode does not read.
pub const UNREAD_COMPOSITE: &str = "a bound composite with a child type the prop decode does not read";

/// The bound composite of a `.zft` fragment or `.zdr` drawable (its decoded virtual block): the embedded composite
/// (type 6) whose children are all of a type the prop decode reads, the one with the most children (the entity-bounds
/// generator's `find_root`; the archetype's bound in memory is this composite). None when it has none.
pub fn find_prop_root(b: &[u8]) -> Option<usize> {
    composites(b).into_iter().filter(|c| c.2).fold(None, |best: Option<(usize, usize)>, (o, n, _)| if best.is_none_or(|(_, bn)| n > bn) { Some((o, n)) } else { best }).map(|(o, _)| o)
}

/// The composites (type 6) embedded in a file's virtual block, in file order: offset, child count and whether every
/// child is of a type the prop decode reads. A composite has a sane child count, its child array and children in the
/// block, and a sane box.
fn composites(b: &[u8]) -> Vec<(usize, usize, bool)> {
    let ok_type = |t: u8| matches!(t, T_BOX | T_GEOM | T_BVH | T_COMPOSITE | T_WHEEL) || ROUND.contains(&t);
    let at = |o: usize, n: usize| b.get(o..o.checked_add(n)?);
    let ptr = |o: usize| -> Option<Option<usize>> {
        let p = u64::from_le_bytes(at(o, 8)?.try_into().ok()?);
        if p == 0 {
            return Some(None);
        }
        (BASE <= p && p < BASE + b.len() as u64).then(|| Some((p - BASE) as usize))
    };
    let mut out = Vec::new();
    for o in (0..b.len().saturating_sub(0xB0)).step_by(16) {
        if b[o + 0x10] != T_COMPOSITE {
            continue;
        }
        let found = (|| -> Option<(usize, bool)> {
            let (child_count, child_capacity) = (u16_at(b, o + 0x9A) as usize, u16_at(b, o + 0x98) as usize);
            if !(0 < child_count && child_count <= child_capacity && child_capacity <= 4096) {
                return None;
            }
            let arr = ptr(o + 0x70)??;
            let mut all_ok = true;
            for i in 0..child_count {
                if let Some(k) = ptr(arr + 8 * i)? {
                    all_ok &= ok_type(*b.get(k + 0x10)?);
                }
            }
            let (lo, hi) = (vec3_at(b, o + 0x30), vec3_at(b, o + 0x20));
            (lo.iter().chain(hi.iter()).all(|v| v.abs() < 1e4) && (0..3).all(|k| hi[k] >= lo[k])).then_some((child_count, all_ok))
        })();
        if let Some((n, all_ok)) = found {
            out.push((o, n, all_ok));
        }
    }
    out
}

/// The geometry / BVH bounds (types 4 / 5) embedded in a file's virtual block whose vertex and polygon arrays lie in
/// the block and whose box is sane and has volume, the most polygons first (the first in the file on a tie).
pub fn find_geometry_bounds(b: &[u8]) -> Vec<usize> {
    let inside = |p: u64, n: usize| BASE <= p && (p - BASE).checked_add(n as u64).is_some_and(|end| end <= b.len() as u64);
    let mut found: Vec<(usize, usize)> = Vec::new();
    for o in (0..b.len().saturating_sub(0x128)).step_by(16) {
        if !matches!(b[o + 0x10], T_GEOM | T_BVH) {
            continue;
        }
        let (vert_count, poly_count) = (u32_at(b, o + 0xD0) as usize, u32_at(b, o + 0xD4) as usize);
        if !(0 < vert_count && vert_count <= MAX_VERTS && 0 < poly_count && poly_count <= MAX_POLYS) {
            continue;
        }
        if !inside(u64_at(b, o + 0xB0), 6 * vert_count) || !inside(u64_at(b, o + 0x88), 16 * poly_count) {
            continue;
        }
        let (lo, hi) = (vec3_at(b, o + 0x30), vec3_at(b, o + 0x20));
        // a zeroed run of bytes has an empty box
        let sane_box_with_volume = lo.iter().chain(hi.iter()).all(|v| v.abs() < 1e4) && (0..3).all(|k| hi[k] > lo[k]);
        if sane_box_with_volume {
            found.push((o, poly_count));
        }
    }
    found.sort_by(|a, b| b.1.cmp(&a.1).then(a.0.cmp(&b.0)));
    found.into_iter().map(|(o, _)| o).collect()
}

/// A `.zft` / `.zdr` file's prop shape (its decoded virtual block): `find_prop_root`, then `decode_prop_checked` with
/// no image (file vtables are not checked). The Setup bake's decode. A file with no composite is its largest
/// geometry / BVH bound that decodes (`find_geometry_bounds`).
pub fn file_prop(bytes: Vec<u8>) -> Result<PropDecode, String> {
    if let Some(root) = find_prop_root(&bytes) {
        let m = FileMem { base: BASE, bytes };
        return decode_prop_checked(&m, None, BASE + root as u64, &mut Stats::default());
    }
    if !composites(&bytes).is_empty() {
        // a composite the decode cannot read whole is not replaced by one of its parts
        return Err(UNREAD_COMPOSITE.into());
    }
    let candidates = find_geometry_bounds(&bytes);
    let m = FileMem { base: BASE, bytes };
    candidates.into_iter().find_map(|o| decode_prop_checked(&m, None, BASE + o as u64, &mut Stats::default()).ok()).ok_or_else(|| NO_BOUND.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn put(b: &mut [u8], o: usize, v: &[u8]) {
        b[o..o + v.len()].copy_from_slice(v);
    }
    fn p(o: u64) -> [u8; 8] {
        (BASE + o).to_le_bytes()
    }

    /// A file block: a composite (+0x100) with a box child (+0x200, material 9) and a geometry child (+0x300, vertices
    /// +0x440, polygons +0x500: one triangle of material id 0x2_0007 through index 1, one box polygon of material
    /// 0x1_0004 through index 0).
    fn block() -> Vec<u8> {
        let mut b = vec![0u8; 0x800];
        b[0x110] = T_COMPOSITE;
        put(&mut b, 0x170, &p(0x600));
        put(&mut b, 0x198, &2u16.to_le_bytes());
        put(&mut b, 0x19A, &2u16.to_le_bytes());
        for (k, v) in [3.0f32, 3.0, 3.0].iter().enumerate() {
            put(&mut b, 0x120 + 4 * k, &v.to_le_bytes());
        }
        put(&mut b, 0x600, &p(0x200));
        put(&mut b, 0x608, &p(0x300));
        // box child 1 x 1 x 2
        b[0x210] = T_BOX;
        for (k, v) in [1.0f32, 1.0, 2.0].iter().enumerate() {
            put(&mut b, 0x220 + 4 * k, &v.to_le_bytes());
        }
        b[0x24C] = 9;
        // geometry child: quantum 0.01, 7 vertices, 2 polygons
        b[0x310] = T_GEOM;
        for k in 0..3 {
            put(&mut b, 0x390 + 4 * k, &0.01f32.to_le_bytes());
        }
        let verts: [[i16; 3]; 7] = [[200, 0, 0], [300, 0, 0], [200, 100, 0], [200, 0, 0], [300, 100, 0], [300, 0, 100], [200, 100, 100]];
        for (i, v) in verts.iter().enumerate() {
            for k in 0..3 {
                put(&mut b, 0x440 + 6 * i + 2 * k, &v[k].to_le_bytes());
            }
        }
        put(&mut b, 0x3B0, &p(0x440));
        put(&mut b, 0x3D0, &7u32.to_le_bytes());
        put(&mut b, 0x3D4, &2u32.to_le_bytes());
        put(&mut b, 0x388, &p(0x500));
        // polygon 0: triangle 0 1 2 (indices at u16 2..4); polygon 1: box corners 3 4 5 6 (u16 2..5)
        b[0x503] = P_TRI;
        for (x, i) in [(2, 0u16), (3, 1), (4, 2)] {
            put(&mut b, 0x500 + 2 * x, &i.to_le_bytes());
        }
        b[0x513] = P_BOX;
        for (x, i) in [(2, 3u16), (3, 4), (4, 5), (5, 6)] {
            put(&mut b, 0x510 + 2 * x, &i.to_le_bytes());
        }
        // material table: id 0x1_0004 (index 0), id 0x2_0007 (index 1); polygon 0 -> 1, polygon 1 -> 0
        b[0x420] = 2;
        put(&mut b, 0x3F0, &p(0x700));
        put(&mut b, 0x700, &0x1_0004u64.to_le_bytes());
        put(&mut b, 0x708, &0x2_0007u64.to_le_bytes());
        put(&mut b, 0x418, &p(0x720));
        b[0x720] = 1;
        b[0x721] = 0;
        b
    }

    #[test]
    fn a_prop_decode_gives_every_part_its_material() {
        let m = FileMem { base: BASE, bytes: block() };

        let d = decode_prop(&m, None, BASE + 0x100, &mut Stats::default()).unwrap();

        // the box child (its +0x4C) and the box polygon (table index 0) as primitives, the triangle (index 1)
        let materials: Vec<u8> = d.prims.iter().map(|p| p.1).collect();
        assert_eq!(materials, vec![9, 4]);
        let mesh: Vec<([[f32; 3]; 3], u8)> = d.mesh.iter().map(|(t, m)| (t.map(f32v), *m)).collect();
        assert_eq!(mesh, vec![([[2.0, 0.0, 0.0], [3.0, 0.0, 0.0], [2.0, 1.0, 0.0]], 7)]);
    }

    #[test]
    fn a_prop_keeps_only_the_children_people_collide_with() {
        // Arrange: the composite's child flags (type, include): the box child is weapon-only (type 0x2; include
        // projectile, weapon and camera tests), people collide with the geometry child (include PED)
        let mut b = block();
        put(&mut b, 0x188, &p(0x780));
        put(&mut b, 0x780, &0x2u64.to_le_bytes());
        put(&mut b, 0x788, &0x61_0000u64.to_le_bytes());
        put(&mut b, 0x790, &0x3eu64.to_le_bytes());
        put(&mut b, 0x798, &0x20_07f3_3e40u64.to_le_bytes());
        let m = FileMem { base: BASE, bytes: b };

        let d = decode_prop(&m, None, BASE + 0x100, &mut Stats::default()).unwrap();

        // the box child (material 9) is gone; the geometry's box polygon (4) and triangle stay
        let materials: Vec<u8> = d.prims.iter().map(|p| p.1).collect();
        assert_eq!(materials, vec![4]);
        assert_eq!(d.mesh.len(), 1);
    }

    /// `block()` with both children weapon-only (type 0x2; include projectile, weapon and camera tests), as the
    /// roadcone's four spheres: people never collide with it.
    fn weapon_only() -> Vec<u8> {
        let mut b = block();
        put(&mut b, 0x188, &p(0x780));
        for i in 0..2 {
            put(&mut b, 0x780 + 16 * i, &0x2u64.to_le_bytes());
            put(&mut b, 0x788 + 16 * i, &0x61_0000u64.to_le_bytes());
        }
        b
    }

    #[test]
    fn a_prop_whose_children_people_never_collide_with_has_no_collision() {
        // Arrange
        let b = weapon_only();

        // Act
        let decoded = file_prop(b);

        // Assert: a shape with nothing in it, not a failed decode (which leaves the entity its box)
        let model = decoded.expect("a bound people pass through is a shape").model();
        assert!(!model.has_collision(), "{model:?}");
    }

    #[test]
    fn a_bound_with_nothing_usable_and_nothing_left_out_is_still_no_shape() {
        // Arrange: the box child flat (no volume), the geometry child gone
        let mut b = block();
        put(&mut b, 0x198, &1u16.to_le_bytes());
        put(&mut b, 0x19A, &1u16.to_le_bytes());
        put(&mut b, 0x220, &[0u8; 12]);

        // Act
        let err = decode_prop_checked(&FileMem { base: BASE, bytes: b }, None, BASE + 0x100, &mut Stats::default());

        // Assert
        assert!(err.is_err(), "{err:?}");
    }

    #[test]
    fn a_geometry_without_an_index_array_takes_material_index_0() {
        let mut b = block();
        put(&mut b, 0x418, &0u64.to_le_bytes());

        let d = decode_prop(&FileMem { base: BASE, bytes: b }, None, BASE + 0x100, &mut Stats::default()).unwrap();

        assert_eq!((d.mesh[0].1, d.prims[1].1), (4, 4));
    }

    #[test]
    fn the_static_map_decode_is_unchanged_by_the_material_reads() {
        // the map walk reads no material table: a bad table pointer does not fail it, the prop walk it does
        let mut b = block();
        put(&mut b, 0x3F0, &(BASE + 0x10_0000).to_le_bytes());
        let m = FileMem { base: BASE, bytes: b };

        let map = decode_root(&m, None, BASE + 0x100, &mut Stats::default()).unwrap();

        assert_eq!(map.len(), 12 + 1 + 12);
        assert!(decode_prop(&m, None, BASE + 0x100, &mut Stats::default()).is_err());
    }

    #[test]
    fn a_files_root_is_its_largest_decodable_composite() {
        // Arrange: a second, one-child composite at +0x000 pointing at the box
        let mut b = block();
        b[0x10] = T_COMPOSITE;
        put(&mut b, 0x70, &p(0x680));
        put(&mut b, 0x98, &1u16.to_le_bytes());
        put(&mut b, 0x9A, &1u16.to_le_bytes());
        put(&mut b, 0x680, &p(0x200));

        // Act + Assert
        assert_eq!(find_prop_root(&b), Some(0x100));
        let d = file_prop(b).unwrap();
        assert_eq!((d.prims.len(), d.mesh.len()), (2, 1));
    }

    #[test]
    fn a_file_with_no_composite_falls_back_to_its_largest_decodable_geometry() {
        // block() with its composite gone (the geometry at +0x300 has 2 polygons), a 1-polygon geometry
        // (+0x800, the same vertices and its first polygon) before it in size order, and a 9-polygon one (+0x980)
        // whose polygons lie outside the file (not decodable)
        let mut b = block();
        b[0x110] = 0;
        geometry_box(&mut b, 0x300, [2.0, 0.0, 0.0], [3.0, 1.0, 1.0]);
        b.resize(0xB00, 0);
        b.copy_within(0x300..0x428, 0x800);
        put(&mut b, 0x8D4, &1u32.to_le_bytes());
        b.copy_within(0x300..0x428, 0x980);
        put(&mut b, 0x980 + 0x88, &p(0x10_0000));
        put(&mut b, 0x980 + 0xD4, &9u32.to_le_bytes());

        let d = file_prop(b).unwrap();

        // the 2-polygon geometry: its triangle and its box polygon
        assert_eq!((d.mesh.len(), d.prims.len()), (1, 1));
        assert_eq!(d.prims[0].1, 4);
        // a file with neither is no bound
        assert_eq!(file_prop(vec![0u8; 0x400]).err().as_deref(), Some(NO_BOUND));
        // a composite with a child type the decode does not read is not replaced by its geometry child
        let mut c = block();
        c[0x210] = 7;
        assert_eq!(file_prop(c).err().as_deref(), Some(UNREAD_COMPOSITE));
    }

    /// A bound's box (`+0x30` lo, `+0x20` hi).
    fn geometry_box(b: &mut [u8], o: usize, lo: [f32; 3], hi: [f32; 3]) {
        for k in 0..3 {
            put(b, o + 0x30 + 4 * k, &lo[k].to_le_bytes());
            put(b, o + 0x20 + 4 * k, &hi[k].to_le_bytes());
        }
    }

    #[test]
    fn a_fallback_geometry_needs_a_box_with_volume() {
        // block() with its composite gone; its geometry (+0x300) with a 1 m box, then with a flat one
        let mut b = block();
        b[0x110] = 0;
        geometry_box(&mut b, 0x300, [2.0, 0.0, 0.0], [3.0, 1.0, 1.0]);
        let mut flat = b.clone();
        geometry_box(&mut flat, 0x300, [2.0, 0.0, 0.0], [3.0, 1.0, 0.0]);

        let (boxed, flattened) = (find_geometry_bounds(&b), find_geometry_bounds(&flat));

        // a box with no volume is not a bound (a zeroed run of bytes has one)
        assert_eq!((boxed, flattened), (vec![0x300], vec![]));
        assert_eq!(file_prop(flat).err().as_deref(), Some(NO_BOUND));
    }

    #[test]
    fn a_vehicle_wheel_is_a_disc_and_its_fragment_has_a_root() {
        // the box child replaced by a type 8 wheel: x 0..0.3 (its axle), y / z half extents 0.35 / 0.3,
        // material 0x2E
        let mut b = block();
        b[0x210] = T_WHEEL;
        for (k, v) in [0.3f32, 0.35, 0.3].iter().enumerate() {
            put(&mut b, 0x220 + 4 * k, &v.to_le_bytes());
        }
        for (k, v) in [0.0f32, -0.35, -0.3].iter().enumerate() {
            put(&mut b, 0x230 + 4 * k, &v.to_le_bytes());
        }
        b[0x24C] = 0x2E;

        let d = file_prop(b.clone()).unwrap();

        // a cylinder along x of radius 0.35 (the larger half extent), its axle 0.3 long, with its material
        let want = crate::prop_model::cylinder([0.0; 3], [0.3, 0.0, 0.0], 0.35).unwrap();
        assert_eq!(d.prims[0], (want, 0x2E));
        // the static map's rule set still does not read wheels
        let mut st = Stats::default();
        decode_root(&FileMem { base: BASE, bytes: b }, None, BASE + 0x100, &mut st).unwrap();
        assert_eq!(st.unknown_type, 1);
    }

    #[test]
    fn an_undecoded_type_is_no_shape() {
        let mut b = block();
        b[0x210] = 7;

        let err = decode_prop_checked(&FileMem { base: BASE, bytes: b }, None, BASE + 0x100, &mut Stats::default()).unwrap_err();

        assert!(err.contains("1 unknown bound types"), "{err}");
    }

    /// Every part the translation knows, in one composite: `block()`'s box and geometry (a triangle, a box, a sphere,
    /// a capsule and a cylinder polygon, each with its own material), a type 13 box, a type 8 wheel and a type 0 sphere
    /// moved by its child matrix, all of them collision people meet; and a sixth child, the box again, weapon-only
    /// (left out).
    fn golden() -> Vec<u8> {
        let mut b = block();
        b.resize(0xC00, 0);
        let f = |b: &mut Vec<u8>, o: usize, v: [f32; 3]| (0..3).for_each(|k| put(b, o + 4 * k, &v[k].to_le_bytes()));
        // geometry: three more polygons (sphere at vertex 0 r 0.25, capsule 1-2 r 0.1, cylinder 4-6 r 0.2)
        put(&mut b, 0x3D4, &5u32.to_le_bytes());
        b[0x523] = P_SPHERE;
        put(&mut b, 0x524, &0.25f32.to_le_bytes());
        b[0x533] = P_CAPSULE;
        put(&mut b, 0x530, &1u16.to_le_bytes());
        put(&mut b, 0x534, &0.1f32.to_le_bytes());
        put(&mut b, 0x538, &2u16.to_le_bytes());
        b[0x543] = P_CYLINDER;
        put(&mut b, 0x540, &4u16.to_le_bytes());
        put(&mut b, 0x544, &0.2f32.to_le_bytes());
        put(&mut b, 0x548, &6u16.to_le_bytes());
        b[0x420] = 3;
        put(&mut b, 0x710, &0x3_0011u64.to_le_bytes());
        b[0x722] = 2;
        b[0x723] = 1;
        b[0x724] = 2;
        // four more children: type 13 (+0x800), wheel (+0x900), sphere (+0x980), the box child again (+0x200); child
        // matrices at +0xA00, child flags (type, include) at +0xB80: people meet the first five, the sixth is weapon-only
        put(&mut b, 0x198, &6u16.to_le_bytes());
        put(&mut b, 0x19A, &6u16.to_le_bytes());
        for (i, o) in [0x800u64, 0x900, 0x980, 0x200].iter().enumerate() {
            put(&mut b, 0x610 + 8 * i, &p(*o));
        }
        put(&mut b, 0x188, &p(0xB80));
        for i in 0..6 {
            let (type_flags, include_flags) = if i < 5 { (0x3eu64, 0x20_07f3_3e40u64) } else { (0x2, 0x61_0000) };
            put(&mut b, 0xB80 + 16 * i, &type_flags.to_le_bytes());
            put(&mut b, 0xB88 + 16 * i, &include_flags.to_le_bytes());
        }
        b[0x810] = T_HEX8;
        b[0x84C] = 0x21;
        let corners = [[3.0, 0.0, 0.0], [5.0, 0.0, 2.0], [5.0, 0.0, 0.0], [3.0, 0.0, 2.0], [3.5, 1.0, 0.5], [4.5, 1.0, 1.5], [3.5, 1.0, 1.5], [4.5, 1.0, 0.5f32]];
        for (i, c) in corners.iter().enumerate() {
            f(&mut b, 0x870 + 16 * i, *c);
        }
        b[0x910] = T_WHEEL;
        f(&mut b, 0x920, [0.3, 0.35, 0.3]);
        f(&mut b, 0x930, [0.0, -0.35, -0.3]);
        b[0x94C] = 0x2E;
        b[0x990] = 0;
        f(&mut b, 0x9A0, [0.5, 0.5, 0.5]);
        f(&mut b, 0x9B0, [-0.5, -0.5, -0.5]);
        b[0x9CC] = 12;
        put(&mut b, 0x178, &p(0xA00));
        for i in 0..6 {
            for k in 0..3 {
                put(&mut b, 0xA00 + 0x40 * i + 0x14 * k, &1.0f32.to_le_bytes());
            }
        }
        f(&mut b, 0xA00 + 0x40 * 4 + 0x30, [5.0, 0.0, 3.0]);
        b
    }

    /// The geometry polygon kinds as the prop decode keeps them: a box polygon a box, a sphere polygon a sphere, a
    /// capsule polygon a capsule, a cylinder polygon `prop_model::cylinder`.
    #[test]
    fn geometry_polygons_become_their_primitives() {
        use crate::prop_model::{capsule, cylinder, sphere};

        let d = decode_prop(&FileMem { base: BASE, bytes: golden() }, None, BASE + 0x100, &mut Stats::default()).unwrap();

        // the box child, then the geometry's box, sphere (vertex 0), capsule (1-2) and cylinder (4-6) polygons
        let kinds: Vec<&str> = d.prims.iter().map(|(p, _)| match p {
            Primitive::Sphere { .. } => "sphere",
            Primitive::Capsule { .. } => "capsule",
            Primitive::Box { .. } => "box",
        }).collect();
        assert_eq!(&kinds[..5], ["box", "box", "sphere", "capsule", "capsule"], "{:?}", d.prims);
        assert_eq!(d.prims[2].0, sphere([2.0, 0.0, 0.0], 0.25).unwrap());
        assert_eq!(d.prims[3].0, capsule([3.0, 0.0, 0.0], [2.0, 1.0, 0.0], 0.1).unwrap());
        assert_eq!(d.prims[4].0, cylinder([3.0, 1.0, 0.0], [2.0, 1.0, 1.0], 0.2).unwrap());
    }

    /// The prop translation's output for `golden()` and `weapon_only()` (decode, `build_prop_model`, the cache
    /// encoding), pinned: any change to what a bound becomes changes this hash, and must raise PROP_TRANSLATION (the
    /// bake's and the runtime cache's `generator_version`) so Setup re-bakes and the runtime drops its old cache.
    #[test]
    fn the_prop_translation_is_pinned() {
        let model = file_prop(golden()).unwrap().model();
        assert_eq!((model.prims.len(), model.mesh.len()), (7, 13), "the fixture covers every part kind: {:?}", model.prims);
        let no_collision = file_prop(weapon_only()).unwrap().model();

        let bytes = crate::prop_cache::encode_cache(&std::collections::BTreeMap::from([(1, model), (2, no_collision)]), 0);
        let hash = bytes.iter().fold(0xcbf2_9ce4_8422_2325u64, |h, &b| (h ^ b as u64).wrapping_mul(0x100_0000_01b3));

        assert_eq!(
            (PROP_TRANSLATION, hash),
            (6, 0xa123_8d7b_3a97_667c),
            "the prop translation changed (svwc::zbn, svwc::prop_model or the cache encoding): raise PROP_TRANSLATION, then pin the new (PROP_TRANSLATION, hash) here"
        );
    }
}

