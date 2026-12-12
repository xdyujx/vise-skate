// Written by xdyujx for GTA VI (vise-skate), 2026-12-11: GTA VI 1.0.2.1 prop / mover collision shapes read from memory (Apache-2.0, see NOTICE).
//! Collision shapes of placed props and movers read from GTA VI's memory instead of the pre-decoded bound files
//! (research: code/brain/world/skate/notes/2026-12-11-live-prop-shapes.md, all [live] 2026-12-11):
//!
//! - the host resolves the script handle to the CObject entity (engine `ResolveEntity`, in its tick) and hands the
//!   entity address here with the entity's native position (`sv_note_prop_entity`);
//! - entity `+0x30` type byte 4 (object), `+0x38` physics instance (vtable inside the image), instance `+0x8`
//!   archetype (vtable image + 0x6622850), `+0x90` translation = the entity's position, archetype `+0x20` the bound
//!   (a composite in model space), decoded by `static_bounds::decode_bound` with the prop rule set.
//!
//! Every read is `ReadProcessMemory` (a freed page fails the read). The chain is re-read after the decode (changed =
//! refused). Mode `SKATEV_LIVE_PROP_SHAPES` (vise-skate.ini `[skate] live_prop_shapes=off|shadow|on`): shadow reads
//! and compares, on uses the memory shape (the file template is the fallback per model). Build-specific (1.0.2.1).
use crate::static_bounds::{Mem, Stats, Tri3};
use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock};

const VT_ARCH: u64 = 0x662_2850;
const IMAGE_SIZE: u64 = 0x0B06_D000;
const TYPE_OBJECT: u8 = 4;
/// The instance's translation must lie this close to the entity's native position (else stale / another entity).
const NEAR_M: f32 = 0.5;
/// Objects of one model tried before the model is given up (memory fails, file shape stays).
pub const MAX_TRIES: u8 = 3;
/// A shape agrees with the file template when every bbox face is within this (the file is a simplified hull).
pub const BOX_TOL: f32 = 0.10;

/// `sv_note_prop_entity` results.
pub const OFF: u32 = 0;
pub const RETRY: u32 = 1;
pub const DONE: u32 = 2;
/// `IN_USE | triangles`: on mode, the model's memory shape is the one used.
pub const IN_USE: u32 = 0x8000_0000;

pub fn mode() -> &'static str {
    match std::env::var("SKATEV_LIVE_PROP_SHAPES").as_deref() {
        Ok("shadow") => "shadow",
        Ok("on") => "on",
        _ => "off",
    }
}

/// A prop's bound read from memory, in model space.
#[derive(Clone, Debug)]
pub struct Shape {
    pub tris: Vec<Tri3>,
    pub root_type: u8,
    pub lo: [f32; 3],
    pub hi: [f32; 3],
    pub inst_vt: u64,
    pub stats: Stats,
    /// The bound it was read from and its root composite's child slots (non-null, total; 0, 0 not a composite).
    pub bound: u64,
    pub kids: (u16, u16),
    /// Hash of the root composite's current child matrices (+0x78) when it was read (`slots`).
    pub pose: u64,
}

/// A bound's root composite child slots: (non-null, total, pose hash); (0, 0, 0) when it is not a composite.
/// 2026-12-11 gate arms: the engine rewrites +0x78 in place when an arm moves (notes/2026-12-11-gate-arm-pose.md).
fn slots(m: &impl Mem, bound: u64) -> Result<(u16, u16, u64), String> {
    let mut h = [0u8; 0x9C];
    if !m.read(bound, &mut h) {
        return Err(format!("bound {bound:#x} unreadable"));
    }
    let n = u16::from_le_bytes([h[0x9A], h[0x9B]]);
    let arr = u64::from_le_bytes(h[0x70..0x78].try_into().unwrap());
    let mats = u64::from_le_bytes(h[0x78..0x80].try_into().unwrap());
    if h[0x10] != 6 || n == 0 || arr == 0 {
        return Ok((0, 0, 0));
    }
    if n > 4096 {
        return Err(format!("{n} children"));
    }
    let mut a = vec![0u8; 8 * n as usize];
    if !m.read(arr, &mut a) {
        return Err(format!("child array {arr:#x} unreadable"));
    }
    let mut pose = 0;
    if mats != 0 {
        let mut t = vec![0u8; 0x40 * n as usize];
        if !m.read(mats, &mut t) {
            return Err(format!("child matrices {mats:#x} unreadable"));
        }
        // quantized (1 cm / 0.01 per axis component) so float noise at rest does not re-decode the shape
        let q: Vec<i32> = t.chunks(4).map(|c| (f32::from_le_bytes(c.try_into().unwrap()) * 100.0).round() as i32).collect();
        pose = { use std::hash::{Hash, Hasher}; let mut s = std::hash::DefaultHasher::new(); q.hash(&mut s); s.finish() };
    }
    Ok((a.chunks(8).filter(|c| c.iter().any(|&x| x != 0)).count() as u16, n, pose))
}

fn q(m: &impl Mem, a: u64) -> Result<u64, String> {
    let mut b = [0u8; 8];
    if m.read(a, &mut b) { Ok(u64::from_le_bytes(b)) } else { Err(format!("{a:#x} unreadable")) }
}

pub fn bbox(tris: &[Tri3]) -> ([f32; 3], [f32; 3]) {
    let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
    for p in tris.iter().flatten() {
        for k in 0..3 {
            lo[k] = lo[k].min(p[k]);
            hi[k] = hi[k].max(p[k]);
        }
    }
    (lo, hi)
}

/// entity -> instance -> archetype -> bound, checked, decoded (model space), the chain re-read afterwards.
pub fn entity_shape(m: &impl Mem, image: u64, entity: u64, pos: [f32; 3]) -> Result<Shape, String> {
    let mut e = [0u8; 0x40];
    if !m.read(entity, &mut e) {
        return Err(format!("entity {entity:#x} unreadable"));
    }
    if e[0x30] != TYPE_OBJECT {
        return Err(format!("entity type byte {} (not an object)", e[0x30]));
    }
    let inst = q(m, entity + 0x38)?;
    if inst == 0 {
        return Err("no physics instance (entity +0x38 = 0)".into());
    }
    let mut ib = [0u8; 0x9C];
    if !m.read(inst, &mut ib) {
        return Err(format!("instance {inst:#x} unreadable"));
    }
    let inst_vt = u64::from_le_bytes(ib[0..8].try_into().unwrap());
    if !(inst_vt > image && inst_vt < image + IMAGE_SIZE) {
        return Err(format!("instance vtable {inst_vt:#x} outside the image"));
    }
    let arch = u64::from_le_bytes(ib[8..16].try_into().unwrap());
    let avt = q(m, arch)?;
    if avt != image + VT_ARCH {
        return Err(format!("archetype vtable rva {:#x} (want {VT_ARCH:#x})", avt.wrapping_sub(image)));
    }
    let bound = q(m, arch + 0x20)?;
    // GET_ENTITY_COORDS is not always the origin (posts read ~0.5 m off, half their height, game 2026-12-11 shadow):
    // the stale guard allows half the bound's diagonal on top of NEAR_M
    let mut bh = [0u8; 0x40];
    if !m.read(bound, &mut bh) {
        return Err(format!("bound {bound:#x} unreadable"));
    }
    let f = |o: usize| f32::from_le_bytes(bh[o..o + 4].try_into().unwrap());
    let half = (0..3).map(|k| (f(0x20 + 4 * k) - f(0x30 + 4 * k)).powi(2)).sum::<f32>().sqrt() * 0.5;
    let t: Vec<f32> = (0..3).map(|k| f32::from_le_bytes(ib[0x90 + 4 * k..0x94 + 4 * k].try_into().unwrap())).collect();
    let d = ((t[0] - pos[0]).powi(2) + (t[1] - pos[1]).powi(2) + (t[2] - pos[2]).powi(2)).sqrt();
    if !(d <= NEAR_M + half.min(50.0)) {
        return Err(format!("instance at ({:.2}, {:.2}, {:.2}) is {d:.2} m from the entity (stale)", t[0], t[1], t[2]));
    }
    let mut st = Stats::default();
    let tris = crate::static_bounds::decode_bound(m, Some(image), bound, true, &mut st).map_err(|_| format!("decode failed: {}", st.fail))?;
    if st.unknown_type > 0 || st.bad_index > 0 || tris.is_empty() {
        return Err(format!("{} unknown bound types, {} bad indices, {} triangles", st.unknown_type, st.bad_index, tris.len()));
    }
    if q(m, entity + 0x38)? != inst || q(m, inst + 8)? != arch || q(m, arch + 0x20)? != bound || q(m, arch)? != avt {
        return Err("chain changed while read".into());
    }
    let mut h = [0u8; 0x11];
    let root_type = if m.read(bound, &mut h) { h[0x10] } else { 0xFF };
    let (k, n, pose) = slots(m, bound)?;
    let tris: Vec<Tri3> = tris.iter().map(|t| t.map(|v| v.map(|c| c as f32))).collect();
    let (lo, hi) = bbox(&tris);
    Ok(Shape { tris, root_type, lo, hi, inst_vt: inst_vt - image, stats: st, bound, kids: (k, n), pose })
}

/// Shadow verdict of one model.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Verdict {
    Matched,
    Differ,
    MemoryOnly,
    Failed,
}

/// The file template's triangle count and bbox (None: no template).
pub type FileShape = Option<(usize, [f32; 3], [f32; 3])>;

/// Memory shape vs file template: matched when every bbox face agrees within `BOX_TOL` (triangle counts differ by
/// design: the file is a simplified hull set, memory the raw bound).
pub fn compare(mem: &Result<Arc<Shape>, String>, file: FileShape) -> (Verdict, String) {
    let fb = |f: FileShape| match f {
        Some((n, lo, hi)) => format!("file {n} triangles, box ({:.2}, {:.2}, {:.2})..({:.2}, {:.2}, {:.2})", lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]),
        None => "no file template".into(),
    };
    match mem {
        Err(e) => (Verdict::Failed, format!("memory FAILED ({e}); {}", fb(file))),
        Ok(s) => {
            let m = format!(
                "memory {} triangles (root type {}, {} children, {} primitives, instance vt {:#x}), box ({:.2}, {:.2}, {:.2})..({:.2}, {:.2}, {:.2})",
                s.tris.len(), s.root_type, s.stats.child_kept, s.stats.primitives, s.inst_vt, s.lo[0], s.lo[1], s.lo[2], s.hi[0], s.hi[1], s.hi[2]
            );
            match file {
                None => (Verdict::MemoryOnly, format!("{m}; no file template")),
                Some((_, lo, hi)) => {
                    let off = (0..3).map(|k| (s.lo[k] - lo[k]).abs().max((s.hi[k] - hi[k]).abs())).fold(0.0f32, f32::max);
                    let v = if off <= BOX_TOL { Verdict::Matched } else { Verdict::Differ };
                    (v, format!("{m} vs {}; largest box face gap {off:.2} m", fb(file)))
                }
            }
        }
    }
}

// ---- host glue: notes from the game thread, consumed by the worker (dynamic::Templates) ----

#[derive(Default)]
struct Noted {
    tries: u8,
    shape: Option<Arc<Shape>>,
    /// 2026-12-11 (bridge-static): 0 not compared yet, else 1 + `Verdict` (`set_verdict`, `verdict`).
    verdict: u8,
}

/// One object whose composite child count or pose differs from its model's shape: (its bound, non-null children,
/// pose hash, key; 0 = read failed).
struct Inst {
    bound: u64,
    k: u16,
    pose: u64,
    key: u32,
}

#[derive(Default)]
struct Glue {
    models: HashMap<u32, Noted>,
    fresh: Vec<(u32, Result<Arc<Shape>, String>)>,
    insts: HashMap<(u64, u32), Inst>,
    /// (instance key, model, shape) read since the last `take_instances`.
    fresh_inst: Vec<(u32, u32, Arc<Shape>)>,
}

fn glue() -> &'static Mutex<Glue> {
    static G: OnceLock<Mutex<Glue>> = OnceLock::new();
    G.get_or_init(Default::default)
}

fn image() -> Option<u64> {
    static I: OnceLock<Option<u64>> = OnceLock::new();
    *I.get_or_init(crate::static_bounds::find_image)
}

/// One object of `model` (low 32 bits of the key) at `entity`, native position `pos`: reads its shape unless the
/// model is settled. Returns OFF (mode off / wrong build: stop calling), RETRY (not read yet: another object of the
/// model may be offered), DONE (settled: no memory shape used) or IN_USE | triangles (on: the memory shape is used).
pub fn note(model: u32, entity: u64, pos: [f32; 3]) -> u32 {
    let on = match mode() {
        "off" => return OFF,
        m => m == "on",
    };
    let Some(img) = image() else { return OFF };
    let mut g = glue().lock().unwrap();
    let n = g.models.entry(model).or_default();
    if n.shape.is_none() && n.tries < MAX_TRIES && model != 0 && entity != 0 {
        match entity_shape(&crate::static_bounds::Live, img, entity, pos) {
            Ok(s) => {
                let s = Arc::new(s);
                n.shape = Some(s.clone());
                g.fresh.push((model, Ok(s)));
            }
            Err(e) => {
                n.tries += 1;
                if n.tries == MAX_TRIES {
                    g.fresh.push((model, Err(format!("{e} (after {MAX_TRIES} objects)"))));
                }
            }
        }
    }
    let n = &g.models[&model];
    status(n.shape.as_ref().map(|s| s.tris.len()), n.tries, on)
}

fn status(tris: Option<usize>, tries: u8, on: bool) -> u32 {
    match tris {
        Some(t) if on => IN_USE | (t as u32).min(IN_USE - 1),
        Some(_) => DONE,
        None if tries >= MAX_TRIES => DONE,
        None => RETRY,
    }
}

/// 2026-12-11 (user: treat a still drawbridge as static): the worker's memory-vs-file verdict of a model, for the host
/// (`sv_prop_shape_verdict`): it only moves a still mover into the static world when the file template it holds is the
/// shape the runtime collides with (a gate arm's memory shape is raised while its file is lowered: Differ).
pub fn set_verdict(model: u32, v: Verdict) {
    glue().lock().unwrap().models.entry(model).or_default().verdict = v as u8 + 1;
}

/// 0 not compared yet, 1 Matched, 2 Differ, 3 MemoryOnly, 4 Failed.
pub fn verdict(model: u32) -> u32 {
    glue().lock().unwrap().models.get(&model).map_or(0, |n| n.verdict as u32)
}

/// Models settled since the last call (shape read, or given up), for the worker.
pub fn take_fresh() -> Vec<(u32, Result<Arc<Shape>, String>)> {
    std::mem::take(&mut glue().lock().unwrap().fresh)
}

/// 2026-12-11 (user: half-broken bridge gate arm still collides where its broken piece was): per-object check of a
/// model whose memory shape is settled. A fragment whose piece broke off is expected to hold its own composite with
/// that child's slot nulled (RAGE fragment cache [inferred]; the barrier arms' memory composite already carried the
/// instance's own pose [log 2026-12-11]). When the object's non-null child count differs from the model shape's, its
/// own shape is read (null children are skipped by the decode) and gets a key of its own. Same when its current child
/// matrices (+0x78) differ from the model shape's: a drawbridge gate arm raised / lowered (notes/2026-12-11-gate-arm-pose.md).
/// Returns (key, parts): key 0 = use the model's shape; parts = broken (model's non-null - this object's, 0 if more)
/// | model's non-null << 16 | 0x8000_0000 when the object's bound is not the model shape's (probe).
pub fn instance(model: u32, entity: u64, pos: [f32; 3]) -> (u32, u32) {
    if mode() == "off" {
        return (0, 0);
    }
    let Some(img) = image() else { return (0, 0) };
    instance_in(&mut glue().lock().unwrap(), &crate::static_bounds::Live, img, model, entity, pos)
}

fn instance_in(g: &mut Glue, m: &impl Mem, img: u64, model: u32, entity: u64, pos: [f32; 3]) -> (u32, u32) {
    let Some(base) = g.models.get(&model).and_then(|n| n.shape.clone()) else { return (0, 0) };
    if base.kids.1 < 2 || entity == 0 {
        return (0, 0); // not a multi-part composite: nothing can break off
    }
    let Ok(bound) = q(m, entity + 0x38).and_then(|i| q(m, i + 8)).and_then(|a| q(m, a + 0x20)) else { return (0, 0) };
    let Ok((k, n, pose)) = slots(m, bound) else { return (0, 0) };
    let parts = base.kids.0.saturating_sub(k) as u32 | (base.kids.0 as u32) << 16 | if bound != base.bound { 0x8000_0000 } else { 0 };
    if (k == base.kids.0 && pose == base.pose) || n == 0 {
        g.insts.remove(&(entity, model));
        return (0, parts);
    }
    if let Some(i) = g.insts.get(&(entity, model)).filter(|i| i.bound == bound && i.k == k && i.pose == pose) {
        return (i.key, parts);
    }
    // one key per object: a re-read (arm moved, piece broke) replaces its triangles in place (dynamic install)
    let h = (entity ^ (entity >> 29) ^ model as u64).wrapping_mul(0x9E37_79B9_7F4A_7C15);
    let key = match entity_shape(m, img, entity, pos) {
        Ok(s) => {
            let key = ((h >> 32) as u32 | 1).max(3); // never 0 (no key) or a status value
            g.fresh_inst.push((key, model, Arc::new(s)));
            key
        }
        Err(_) => 0, // model shape stays until this object's bound, child count or pose changes
    };
    g.insts.insert((entity, model), Inst { bound, k, pose, key });
    (key, parts)
}

/// Per-object shapes read since the last call: (key, model, shape), for the worker.
pub fn take_instances() -> Vec<(u32, u32, Arc<Shape>)> {
    std::mem::take(&mut glue().lock().unwrap().fresh_inst)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::static_bounds::FileMem;

    const IMG: u64 = 0x1_4000_0000;
    const BASE: u64 = 0x5000_0000;

    fn put(b: &mut [u8], o: usize, v: &[u8]) {
        b[o..o + v.len()].copy_from_slice(v);
    }

    /// entity at +0, instance +0x100, archetype +0x200, composite +0x300 with one box child (+0x400) and one
    /// type 13 child (+0x500), child arrays at +0x600.
    fn world() -> Vec<u8> {
        let mut b = vec![0u8; 0x800];
        let p = |o: u64| (BASE + o).to_le_bytes();
        b[0x30] = TYPE_OBJECT;
        put(&mut b, 0x38, &p(0x100));
        put(&mut b, 0x100, &(IMG + 0x653_5930).to_le_bytes());
        put(&mut b, 0x108, &p(0x200));
        for (k, v) in [10.0f32, 20.0, 3.0].iter().enumerate() {
            put(&mut b, 0x190 + 4 * k, &v.to_le_bytes());
        }
        put(&mut b, 0x200, &(IMG + VT_ARCH).to_le_bytes());
        put(&mut b, 0x220, &p(0x300));
        put(&mut b, 0x300, &(IMG + 0x667_B360).to_le_bytes());
        b[0x310] = 6;
        put(&mut b, 0x370, &p(0x600));
        b[0x39A] = 2;
        put(&mut b, 0x600, &p(0x400));
        put(&mut b, 0x608, &p(0x500));
        // box child: min (-1, -0.5, 0) max (1, 0.5, 2), flags would drop it under the map rule (no flag array = 0, 0)
        put(&mut b, 0x400, &(IMG + 0x667_B090).to_le_bytes());
        b[0x410] = 3;
        for (k, v) in [1.0f32, 0.5, 2.0].iter().enumerate() {
            put(&mut b, 0x420 + 4 * k, &v.to_le_bytes());
        }
        for (k, v) in [-1.0f32, -0.5, 0.0].iter().enumerate() {
            put(&mut b, 0x430 + 4 * k, &v.to_le_bytes());
        }
        // type 13: bottom face (y = 0) 2 x 2 at x 3..5 / z 0..2, top face (y = 1) 1 x 1 at x 3.5..4.5 / z 0.5..1.5
        put(&mut b, 0x500, &(IMG + 0x667_BAA0).to_le_bytes());
        b[0x510] = 13;
        let corners = [[3.0, 0.0, 0.0], [5.0, 0.0, 2.0], [5.0, 0.0, 0.0], [3.0, 0.0, 2.0], [3.5, 1.0, 0.5], [4.5, 1.0, 1.5], [3.5, 1.0, 1.5], [4.5, 1.0, 0.5f32]];
        for (i, c) in corners.iter().enumerate() {
            for k in 0..3 {
                put(&mut b, 0x570 + 16 * i + 4 * k, &c[k].to_le_bytes());
            }
        }
        b
    }

    #[test]
    fn reads_an_objects_bound_through_instance_and_archetype() {
        let m = FileMem { base: BASE, bytes: world() };
        let s = entity_shape(&m, IMG, BASE, [10.1, 20.0, 3.0]).unwrap();
        assert_eq!((s.tris.len(), s.root_type, s.inst_vt), (24, 6, 0x653_5930));
        assert_eq!((s.lo, s.hi), ([-1.0, -0.5, 0.0], [5.0, 1.0, 2.0]));
        // every face of the type 13 box points away from its centre (4, 0.5, 1)
        for t in &s.tris[12..] {
            let (a, b, c) = (t[0], t[1], t[2]);
            let u = [b[0] - a[0], b[1] - a[1], b[2] - a[2]];
            let v = [c[0] - a[0], c[1] - a[1], c[2] - a[2]];
            let n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
            let mid = [(a[0] + b[0] + c[0]) / 3.0 - 4.0, (a[1] + b[1] + c[1]) / 3.0 - 0.5, (a[2] + b[2] + c[2]) / 3.0 - 1.0];
            assert!(n[0] * mid[0] + n[1] * mid[1] + n[2] * mid[2] > 0.0, "{t:?}");
        }
    }

    #[test]
    fn refuses_a_far_instance_a_wrong_archetype_and_a_non_object() {
        let m = FileMem { base: BASE, bytes: world() };
        assert!(entity_shape(&m, IMG, BASE, [12.0, 20.0, 3.0]).unwrap_err().contains("stale"));
        let mut b = world();
        put(&mut b, 0x200, &(IMG + 0x1234).to_le_bytes());
        assert!(entity_shape(&FileMem { base: BASE, bytes: b }, IMG, BASE, [10.0, 20.0, 3.0]).unwrap_err().contains("archetype vtable"));
        let mut b = world();
        b[0x30] = 2;
        assert!(entity_shape(&FileMem { base: BASE, bytes: b }, IMG, BASE, [10.0, 20.0, 3.0]).is_err());
        let mut b = world();
        put(&mut b, 0x38, &0u64.to_le_bytes());
        assert!(entity_shape(&FileMem { base: BASE, bytes: b }, IMG, BASE, [10.0, 20.0, 3.0]).unwrap_err().contains("no physics instance"));
        let mut b = world();
        b[0x510] = 7; // an undecoded type fails the shape instead of leaving a hole
        put(&mut b, 0x500, &(IMG + 0x667_C280).to_le_bytes());
        assert!(entity_shape(&FileMem { base: BASE, bytes: b }, IMG, BASE, [10.0, 20.0, 3.0]).is_err());
    }

    #[test]
    fn a_broken_instance_gets_its_own_shape_without_the_broken_child() {
        let img = IMG;
        let mut g = Glue::default();
        let intact = FileMem { base: BASE, bytes: world() };
        let s = entity_shape(&intact, img, BASE, [10.0, 20.0, 3.0]).unwrap();
        assert_eq!(s.kids, (2, 2));
        g.models.insert(7, Noted { tries: 0, shape: Some(Arc::new(s)), verdict: 0 });
        assert_eq!(instance_in(&mut g, &intact, img, 7, BASE, [10.0, 20.0, 3.0]), (0, 2 << 16));
        let mut b = world();
        put(&mut b, 0x608, &0u64.to_le_bytes()); // the type 13 child broke off
        let broken = FileMem { base: BASE, bytes: b };
        let (key, parts) = instance_in(&mut g, &broken, img, 7, BASE, [10.0, 20.0, 3.0]);
        assert!(key > 2 && key != 7);
        assert_eq!(parts, 1 | 2 << 16);
        let (k2, m2, sh) = g.fresh_inst.pop().unwrap();
        assert_eq!((k2, m2, sh.tris.len(), sh.hi[0]), (key, 7, 12, 1.0)); // only the box child's 12 triangles
        assert_eq!(instance_in(&mut g, &broken, img, 7, BASE, [10.0, 20.0, 3.0]).0, key); // cached, not re-read
        assert!(g.fresh_inst.is_empty());
        assert_eq!(instance_in(&mut g, &intact, img, 7, BASE, [10.0, 20.0, 3.0]).0, 0);
    }

    /// world() with an identity current-matrix table (+0x78) at +0x700; child 1 lifted by `dz`.
    fn posed(dz: f32) -> Vec<u8> {
        let mut b = world();
        put(&mut b, 0x378, &(BASE + 0x700).to_le_bytes());
        for i in 0..2 {
            for k in 0..3 {
                put(&mut b, 0x700 + 0x40 * i + 0x14 * k, &1.0f32.to_le_bytes());
            }
        }
        put(&mut b, 0x700 + 0x40 + 0x38, &dz.to_le_bytes());
        b
    }

    #[test]
    fn a_moved_arm_is_re_read_with_its_pose_and_a_broken_child_dropped() {
        let p = [10.0, 20.0, 3.0];
        let mut g = Glue::default();
        let rest = FileMem { base: BASE, bytes: posed(0.0) };
        let s = entity_shape(&rest, IMG, BASE, p).unwrap();
        assert_eq!(s.hi[2], 2.0);
        g.models.insert(7, Noted { tries: 0, shape: Some(Arc::new(s)), verdict: 0 });
        assert_eq!(instance_in(&mut g, &rest, IMG, 7, BASE, p).0, 0); // same pose as the model: model shape
        assert_eq!(instance_in(&mut g, &FileMem { base: BASE, bytes: posed(0.001) }, IMG, 7, BASE, p).0, 0); // noise
        let up = FileMem { base: BASE, bytes: posed(10.0) };
        let (key, parts) = instance_in(&mut g, &up, IMG, 7, BASE, p);
        assert!(key > 2);
        assert_eq!(parts, 2 << 16); // nothing broken
        let (_, _, sh) = g.fresh_inst.pop().unwrap();
        assert_eq!((sh.tris.len(), sh.hi[2]), (24, 12.0)); // the moved child decoded at its live pose
        assert_eq!(instance_in(&mut g, &up, IMG, 7, BASE, p).0, key); // at rest: cached, not re-read
        assert!(g.fresh_inst.is_empty());
        let mut b = posed(5.0);
        assert_eq!(instance_in(&mut g, &FileMem { base: BASE, bytes: b.clone() }, IMG, 7, BASE, p).0, key); // same key
        assert_eq!(g.fresh_inst.pop().unwrap().2.hi[2], 7.0); // re-read at the new pose
        put(&mut b, 0x608, &0u64.to_le_bytes()); // the moved child broke off
        let (k3, parts) = instance_in(&mut g, &FileMem { base: BASE, bytes: b }, IMG, 7, BASE, p);
        assert_eq!((k3, parts), (key, 1 | 2 << 16));
        let sh = g.fresh_inst.pop().unwrap().2;
        assert_eq!((sh.tris.len(), sh.hi[2]), (12, 2.0)); // only the box child
        assert_eq!(instance_in(&mut g, &rest, IMG, 7, BASE, p).0, 0); // back at rest, whole: model shape again
    }

    #[test]
    fn verdicts() {
        let s = entity_shape(&FileMem { base: BASE, bytes: world() }, IMG, BASE, [10.0, 20.0, 3.0]).map(Arc::new);
        assert_eq!(compare(&s, Some((12, [-1.0, -0.5, 0.0], [5.05, 1.0, 2.0]))).0, Verdict::Matched);
        assert_eq!(compare(&s, Some((12, [-1.0, -0.5, 0.0], [4.0, 1.0, 2.0]))).0, Verdict::Differ);
        assert_eq!(compare(&s, None).0, Verdict::MemoryOnly);
        assert_eq!(compare(&Err("x".into()), None).0, Verdict::Failed);
        // 2026-12-11 bridge-static: the host's view (sv_prop_shape_verdict): 0 until compared, then 1 + verdict
        assert_eq!(verdict(0xB5_1D6E), 0);
        set_verdict(0xB5_1D6E, Verdict::Matched);
        set_verdict(0xB5_1D6F, Verdict::Differ);
        assert_eq!((verdict(0xB5_1D6E), verdict(0xB5_1D6F)), (1, 2));
        assert_eq!(status(Some(24), 0, true), IN_USE | 24);
        assert_eq!((status(Some(24), 0, false), status(None, 1, true), status(None, MAX_TRIES, true)), (DONE, RETRY, DONE));
    }
}
