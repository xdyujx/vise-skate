// Written by xdyujx for GTA VI (vise-skate), 2026-12-11: GTA VI 1.0.2.1 prop / mover collision shapes read from memory (Apache-2.0, see NOTICE).
// Modified by worthlessnorms for GTA VI (vise-skate): shapes are PropModels decoded by svwc::zbn, with their primitives and GTA materials.
//! Collision shapes of placed props and movers read from GTA VI's memory: the live read the runtime uses for a model
//! the bake and the runtime cache do not have (`dynamic::Templates`; research:
//! code/brain/world/skate/notes/2026-12-11-live-prop-shapes.md, all [live] 2026-12-11):
//!
//! - the host resolves the script handle to the CObject entity (engine `ResolveEntity`, in its tick) and hands the
//!   entity address here with the entity's native position (`sv_note_prop_entity`);
//! - entity `+0x30` type byte 4 (object), `+0x38` physics instance (vtable inside the image), instance `+0x8`
//!   archetype (vtable image + 0x6622850), `+0x90` translation = the entity's position, archetype `+0x20` the bound
//!   (a composite in model space), decoded by `svwc::zbn::decode_prop_checked` (the Setup bake's decode) into
//!   primitives and triangles with their materials; the simulation worker builds the `svwc::prop_model::PropModel`
//!   from them (`Shape::model`), not the game thread.
//!
//! Every read is `ReadProcessMemory` (a freed page fails the read). The chain is re-read after the decode (changed =
//! refused). Build-specific (1.0.2.1).
use crate::static_bounds::{Mem, PropDecode, Stats};
use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock};
use svwc::prop_model::PropModel;

const VT_ARCH: u64 = 0x662_2850;
const IMAGE_SIZE: u64 = 0x0B06_D000;
const TYPE_OBJECT: u8 = 4;
/// The instance's translation must lie this close to the entity's native position (else stale / another entity).
const NEAR_M: f32 = 0.5;
/// Objects of one model tried before the model is given up (memory fails: the cached shape or the box stays).
pub const MAX_TRIES: u8 = 3;

/// `sv_note_prop_entity` results.
pub const OFF: u32 = 0;
pub const RETRY: u32 = 1;
pub const DONE: u32 = 2;
/// `IN_USE | triangles`: the model's memory shape is read; the runtime has a shape for the model.
pub const IN_USE: u32 = 0x8000_0000;

/// A prop's bound read from memory, in model space: the raw decode (no model built on the game thread).
#[derive(Clone, Debug)]
pub struct Shape {
    /// Primitives and mesh triangles, each with its GTA material.
    pub decode: PropDecode,
    pub root_type: u8,
    pub inst_vt: u64,
    pub stats: Stats,
    /// The bound it was read from and its root composite's child slots (non-null, total; 0, 0 not a composite).
    pub bound: u64,
    pub kids: (u16, u16),
    /// Hash of the root composite's current child matrices (+0x78) when it was read (`slots`).
    pub pose: u64,
}

impl Shape {
    /// The shape as a `PropModel` (edges, mass properties): built on the worker, which installs it. The same as the
    /// Setup bake's for the same bound bytes (`PropDecode::model`). Every part has its material.
    pub fn model(&self) -> PropModel {
        self.decode.model()
    }

    /// Where the shape came from, as the runtime log names it: the root composite's child slots as read (a composite
    /// the game holds with other children than the file's shows here).
    pub fn source(&self) -> String {
        format!("bound read from GTA memory ({} of {} children)", self.kids.0, self.kids.1)
    }

    /// The triangles the engine holds for this shape (`dynamic::triangle_count`, no tessellation): its usable mesh
    /// triangles and its volumes' probe triangles.
    pub fn triangles(&self) -> usize {
        let prims: Vec<_> = self.decode.prims.iter().map(|p| p.0).collect();
        crate::dynamic::triangle_count(&prims, self.decode.usable_triangles())
    }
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
    // an undecoded type, a bad index or no usable triangle / primitive is no shape (the bake's rule too)
    let decode = crate::static_bounds::decode_prop_checked(m, Some(image), bound, &mut st)?;
    if q(m, entity + 0x38)? != inst || q(m, inst + 8)? != arch || q(m, arch + 0x20)? != bound || q(m, arch)? != avt {
        return Err("chain changed while read".into());
    }
    let mut h = [0u8; 0x11];
    let root_type = if m.read(bound, &mut h) { h[0x10] } else { 0xFF };
    let (k, n, pose) = slots(m, bound)?;
    // A shape that builds to nothing installs as no collision on the worker.
    Ok(Shape { decode, root_type, inst_vt: inst_vt - image, stats: st, bound, kids: (k, n), pose })
}

// ---- host glue: notes from the game thread, consumed by the worker (dynamic::Templates) ----

#[derive(Default)]
struct Noted {
    tries: u8,
    shape: Option<Arc<Shape>>,
    /// The triangles the runtime collides with for the shape (`Shape::triangles`), for the host's budgets.
    tris: u32,
}

/// One object whose composite child count or pose differs from its model's shape: (its bound, non-null children,
/// pose hash, key; 0 = read failed).
struct Inst {
    bound: u64,
    k: u16,
    pose: u64,
    key: u32,
    /// when its shape was last decoded (a pose-only change re-reads at most every POSE_REREAD)
    read_at: std::time::Instant,
}

/// An object whose children keep moving (wind-swayed: re-read every 0.5 s scan, an 84-child object decodes 1.5k
/// triangles on the game thread and replaces Skate's moving geometry each time) is re-read for its pose at most this
/// often; a broken-off child or a changed bound is still read at once.
const POSE_REREAD: std::time::Duration = std::time::Duration::from_secs(2);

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
/// model is settled. Returns OFF (wrong build: stop calling), RETRY (not read yet: another object of the model may be
/// offered), DONE (settled without a memory shape) or IN_USE | triangles (the memory shape is read).
pub fn note(model: u32, entity: u64, pos: [f32; 3]) -> u32 {
    let Some(img) = image() else { return OFF };
    let mut g = glue().lock().unwrap();
    let n = g.models.entry(model).or_default();
    if n.shape.is_none() && n.tries < MAX_TRIES && model != 0 && entity != 0 {
        match entity_shape(&crate::static_bounds::Live, img, entity, pos) {
            Ok(s) => {
                let s = Arc::new(s);
                n.tris = s.triangles() as u32;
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
    status(n.shape.as_ref().map(|_| n.tris as usize), n.tries)
}

fn status(tris: Option<usize>, tries: u8) -> u32 {
    match tris {
        Some(t) => IN_USE | (t as u32).min(IN_USE - 1),
        None if tries >= MAX_TRIES => DONE,
        None => RETRY,
    }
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
    let Some(img) = image() else { return (0, 0) };
    instance_in(&mut glue().lock().unwrap(), &crate::static_bounds::Live, img, model, entity, pos, std::time::Instant::now())
}

fn instance_in(g: &mut Glue, m: &impl Mem, img: u64, model: u32, entity: u64, pos: [f32; 3], now: std::time::Instant) -> (u32, u32) {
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
    if let Some(i) = g.insts.get(&(entity, model)).filter(|i| {
        i.bound == bound && i.k == k && (i.pose == pose || (i.key != 0 && now.saturating_duration_since(i.read_at) < POSE_REREAD))
    }) {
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
    g.insts.insert((entity, model), Inst { bound, k, pose, key, read_at: now });
    (key, parts)
}

/// Per-object shapes read since the last call: (key, model, shape), for the worker.
pub fn take_instances() -> Vec<(u32, u32, Arc<Shape>)> {
    std::mem::take(&mut glue().lock().unwrap().fresh_inst)
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use crate::static_bounds::FileMem;

    pub(crate) const IMG: u64 = 0x1_4000_0000;
    const AXES: [[f32; 3]; 3] = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]];
    const BASE: u64 = 0x5000_0000;

    fn put(b: &mut [u8], o: usize, v: &[u8]) {
        b[o..o + v.len()].copy_from_slice(v);
    }

    /// entity at +0, instance +0x100, archetype +0x200, composite +0x300 with one box child (+0x400) and one
    /// type 13 child (+0x500), child arrays at +0x600.
    fn world() -> Vec<u8> {
        world_at(BASE)
    }

    /// `world()` with its pointers for a block at `base` (live.rs puts it in real memory).
    pub(crate) fn world_at(base: u64) -> Vec<u8> {
        let mut b = vec![0u8; 0x800];
        let p = |o: u64| (base + o).to_le_bytes();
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
        // the box child is a box primitive, the type 13 box (8 corners, faces of two sizes) 12 mesh triangles
        assert_eq!((s.model().prims.len(), s.model().mesh.len(), s.root_type, s.inst_vt), (1, 12, 6, 0x653_5930));
        assert_eq!(s.model().prims[0].0, svwc::prop_model::Primitive::Box { c: [0.0, 0.0, 1.0], basis: AXES, half: [1.0, 0.5, 1.0], r: 0.0 });
        assert_eq!((s.model().lo, s.model().hi), ([-1.0, -0.5, 0.0], [5.0, 1.0, 2.0]));
        // every face of the type 13 box points away from its centre (4, 0.5, 1)
        for t in s.model().mesh.iter().map(|t| t.v) {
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
        g.models.insert(7, Noted { tries: 0, shape: Some(Arc::new(s)), tris: 0 });
        assert_eq!(instance_in(&mut g, &intact, img, 7, BASE, [10.0, 20.0, 3.0], t0()), (0, 2 << 16));
        let mut b = world();
        put(&mut b, 0x608, &0u64.to_le_bytes()); // the type 13 child broke off
        let broken = FileMem { base: BASE, bytes: b };
        let (key, parts) = instance_in(&mut g, &broken, img, 7, BASE, [10.0, 20.0, 3.0], t0());
        assert!(key > 2 && key != 7);
        assert_eq!(parts, 1 | 2 << 16);
        let (k2, m2, sh) = g.fresh_inst.pop().unwrap();
        assert_eq!((k2, m2, sh.model().prims.len(), sh.model().mesh.len(), sh.model().hi[0]), (key, 7, 1, 0, 1.0)); // only the box child
        assert_eq!(instance_in(&mut g, &broken, img, 7, BASE, [10.0, 20.0, 3.0], t0()).0, key); // cached, not re-read
        assert!(g.fresh_inst.is_empty());
        assert_eq!(instance_in(&mut g, &intact, img, 7, BASE, [10.0, 20.0, 3.0], t0()).0, 0);
    }

    /// world() with a third child, a box at x 4..6 (+0x440, slot 2 of the child array).
    fn world3() -> Vec<u8> {
        let mut b = world();
        b[0x39A] = 3;
        put(&mut b, 0x610, &(BASE + 0x440).to_le_bytes());
        put(&mut b, 0x440, &(IMG + 0x667_B090).to_le_bytes());
        b[0x450] = 3;
        for (k, v) in [6.0f32, 0.5, 1.0].iter().enumerate() {
            put(&mut b, 0x460 + 4 * k, &v.to_le_bytes());
        }
        for (k, v) in [4.0f32, -0.5, 0.0].iter().enumerate() {
            put(&mut b, 0x470 + 4 * k, &v.to_le_bytes());
        }
        b
    }

    #[test]
    fn broken_instance_gets_own_model() {
        let p = [10.0, 20.0, 3.0];
        let mut g = Glue::default();
        let intact = FileMem { base: BASE, bytes: world3() };
        let whole = entity_shape(&intact, IMG, BASE, p).unwrap();
        assert_eq!(whole.kids, (3, 3));
        let whole_model = whole.model();
        g.models.insert(7, Noted { tries: 0, shape: Some(Arc::new(whole)), tris: 0 });
        let mut b = world3();
        put(&mut b, 0x610, &0u64.to_le_bytes()); // the third child broke off
        let (key, parts) = instance_in(&mut g, &FileMem { base: BASE, bytes: b }, IMG, 7, BASE, p, t0());
        assert!(key > 2);
        assert_eq!(parts, 1 | 3 << 16);
        let (_, _, sh) = g.fresh_inst.pop().unwrap();
        let broken = sh.model();
        // the broken child's volume is gone and the model is its own: other centre of mass, smaller extent
        assert_eq!((whole_model.prims.len(), broken.prims.len()), (2, 1));
        assert!(whole_model.com != broken.com, "{:?} vs {:?}", whole_model.com, broken.com);
        assert_eq!((whole_model.hi[0], broken.hi[0]), (6.0, 5.0));
        assert_eq!(whole_model.mesh.len(), 12);
        assert_eq!(broken.mesh.len(), 12); // the nulled child is a box primitive: the mesh child stays
        // the other case: the mesh child (type 13, 12 triangles) breaks off: its triangles go, both boxes stay
        let mut b = world3();
        put(&mut b, 0x608, &0u64.to_le_bytes());
        let mut g = Glue::default();
        g.models.insert(7, Noted { tries: 0, shape: Some(Arc::new(entity_shape(&intact, IMG, BASE, p).unwrap())), tris: 0 });
        instance_in(&mut g, &FileMem { base: BASE, bytes: b }, IMG, 7, BASE, p, t0());
        let nomesh = g.fresh_inst.pop().unwrap().2.model();
        assert_eq!((nomesh.prims.len(), nomesh.mesh.len()), (2, 0));
        assert!(nomesh.com != whole_model.com);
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

    fn t0() -> std::time::Instant {
        std::time::Instant::now()
    }

    #[test]
    fn a_moved_arm_is_re_read_with_its_pose_and_a_broken_child_dropped() {
        let p = [10.0, 20.0, 3.0];
        let mut g = Glue::default();
        let rest = FileMem { base: BASE, bytes: posed(0.0) };
        let s = entity_shape(&rest, IMG, BASE, p).unwrap();
        assert_eq!(s.model().hi[2], 2.0);
        g.models.insert(7, Noted { tries: 0, shape: Some(Arc::new(s)), tris: 0 });
        let t = t0();
        let later = |s: u64| t + std::time::Duration::from_secs(s);
        assert_eq!(instance_in(&mut g, &rest, IMG, 7, BASE, p, t).0, 0); // same pose as the model: model shape
        assert_eq!(instance_in(&mut g, &FileMem { base: BASE, bytes: posed(0.001) }, IMG, 7, BASE, p, t).0, 0); // noise
        let up = FileMem { base: BASE, bytes: posed(10.0) };
        let (key, parts) = instance_in(&mut g, &up, IMG, 7, BASE, p, t);
        assert!(key > 2);
        assert_eq!(parts, 2 << 16); // nothing broken
        let (_, _, sh) = g.fresh_inst.pop().unwrap();
        assert_eq!((sh.model().mesh.len(), sh.model().hi[2]), (12, 12.0)); // the moved child decoded at its live pose
        assert_eq!(instance_in(&mut g, &up, IMG, 7, BASE, p, later(1)).0, key); // at rest: cached, not re-read
        assert!(g.fresh_inst.is_empty());
        let mut b = posed(5.0);
        // moved again within POSE_REREAD of the last read (wind sway): the last shape stays, nothing decoded
        assert_eq!(instance_in(&mut g, &FileMem { base: BASE, bytes: b.clone() }, IMG, 7, BASE, p, later(1)).0, key);
        assert!(g.fresh_inst.is_empty());
        assert_eq!(instance_in(&mut g, &FileMem { base: BASE, bytes: b.clone() }, IMG, 7, BASE, p, later(3)).0, key); // same key
        assert_eq!(g.fresh_inst.pop().unwrap().2.model().hi[2], 7.0); // re-read at the new pose
        put(&mut b, 0x608, &0u64.to_le_bytes()); // the moved child broke off: read at once
        let (k3, parts) = instance_in(&mut g, &FileMem { base: BASE, bytes: b }, IMG, 7, BASE, p, later(3));
        assert_eq!((k3, parts), (key, 1 | 2 << 16));
        let sh = g.fresh_inst.pop().unwrap().2;
        assert_eq!((sh.model().prims.len(), sh.model().mesh.len(), sh.model().hi[2]), (1, 0, 2.0)); // only the box child
        assert_eq!(instance_in(&mut g, &rest, IMG, 7, BASE, p, later(3)).0, 0); // back at rest, whole: model shape again
    }

    /// A fragment's virtual block as the bake reads it (mapped at `svwc::zbn::BASE`) with the vtables GTA's memory holds,
    /// and the entity -> instance -> archetype chain at +0x1000 pointing at its composite (+0x100). The composite's 5
    /// children, each with its own material: a box (+0x200, material 9), a geometry (+0x300: a triangle of material id
    /// 0x2_0007 and a box polygon of 0x1_0004 through the material table +0x700 / polygon index +0x720), a type 13 box
    /// (+0x800, material 0x21), a sphere (+0x900, material 12) placed 5 m along x by the child matrices (+0xA00) and a
    /// type 8 wheel (+0x980, material 0x2E). Two decoy composites the bake's root choice must pass over: a smaller one
    /// before it (+0x000, 1 child) and one with as many children after it (+0xC00, the box 5 times: the first of a tie
    /// is the root).
    fn fragment() -> Vec<u8> {
        let base = svwc::zbn::BASE;
        let p = |o: u64| (base + o).to_le_bytes();
        let mut b = vec![0u8; 0x1300];
        let f3 = |b: &mut Vec<u8>, o: usize, v: [f32; 3]| (0..3).for_each(|k| put(b, o + 4 * k, &v[k].to_le_bytes()));
        // composite
        put(&mut b, 0x100, &(IMG + 0x667_B360).to_le_bytes());
        b[0x110] = 6;
        f3(&mut b, 0x120, [8.0, 8.0, 8.0]);
        f3(&mut b, 0x130, [-1.0, -1.0, -1.0]);
        put(&mut b, 0x170, &p(0x600));
        put(&mut b, 0x178, &p(0xA00));
        put(&mut b, 0x198, &5u16.to_le_bytes());
        put(&mut b, 0x19A, &5u16.to_le_bytes());
        for (i, c) in [0x200u64, 0x300, 0x800, 0x900, 0x980].iter().enumerate() {
            put(&mut b, 0x600 + 8 * i, &p(*c));
        }
        for i in 0..5 {
            for k in 0..3 {
                put(&mut b, 0xA00 + 0x40 * i + 0x14 * k, &1.0f32.to_le_bytes());
            }
        }
        put(&mut b, 0xA00 + 0xC0 + 0x30, &5.0f32.to_le_bytes());
        // box child 1 x 1 x 2, material 9
        put(&mut b, 0x200, &(IMG + 0x667_B090).to_le_bytes());
        b[0x210] = 3;
        f3(&mut b, 0x220, [1.0, 1.0, 2.0]);
        b[0x24C] = 9;
        // geometry child: 7 vertices (quantum 0.01) at +0x440, polygons at +0x500
        put(&mut b, 0x300, &(IMG + 0x667_B510).to_le_bytes());
        b[0x310] = 4;
        f3(&mut b, 0x390, [0.01; 3]);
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
        b[0x503] = 0;
        for (x, i) in [(2, 0u16), (3, 1), (4, 2)] {
            put(&mut b, 0x500 + 2 * x, &i.to_le_bytes());
        }
        b[0x513] = 3;
        for (x, i) in [(2, 3u16), (3, 4), (4, 5), (5, 6)] {
            put(&mut b, 0x510 + 2 * x, &i.to_le_bytes());
        }
        b[0x420] = 2;
        put(&mut b, 0x3F0, &p(0x700));
        put(&mut b, 0x700, &0x1_0004u64.to_le_bytes());
        put(&mut b, 0x708, &0x2_0007u64.to_le_bytes());
        put(&mut b, 0x418, &p(0x720));
        b[0x720] = 1;
        // type 13 box: bottom 2 x 2, top 1 x 1 (as `world`), material 0x21
        put(&mut b, 0x800, &(IMG + 0x667_BAA0).to_le_bytes());
        b[0x810] = 13;
        b[0x84C] = 0x21;
        let corners = [[3.0, 0.0, 0.0], [5.0, 0.0, 2.0], [5.0, 0.0, 0.0], [3.0, 0.0, 2.0], [3.5, 1.0, 0.5], [4.5, 1.0, 1.5], [3.5, 1.0, 1.5], [4.5, 1.0, 0.5f32]];
        for (i, c) in corners.iter().enumerate() {
            f3(&mut b, 0x870 + 16 * i, *c);
        }
        // sphere (type 0) of radius 0.5 about (0, 0, 3) in its own space, material 12
        put(&mut b, 0x900, &(IMG + 0x667_B950).to_le_bytes());
        b[0x910] = 0;
        f3(&mut b, 0x920, [0.5, 0.5, 3.5]);
        f3(&mut b, 0x930, [-0.5, -0.5, 2.5]);
        b[0x94C] = 12;
        // type 8 wheel: axle x 0..0.3, half extents y 0.35 / z 0.3, material 0x2E (a vtable in the image, not a listed one)
        put(&mut b, 0x980, &(IMG + 0x667_C000).to_le_bytes());
        b[0x990] = 8;
        f3(&mut b, 0x9A0, [0.3, 0.35, 0.3]);
        f3(&mut b, 0x9B0, [0.0, -0.35, -0.3]);
        b[0x9CC] = 0x2E;
        // decoys: a 1-child composite before the real one, a 5-child one after it (child array +0xD00)
        b[0x10] = 6;
        f3(&mut b, 0x20, [1.0, 1.0, 2.0]);
        put(&mut b, 0x70, &p(0xD00));
        put(&mut b, 0x98, &1u16.to_le_bytes());
        put(&mut b, 0x9A, &1u16.to_le_bytes());
        b[0xC10] = 6;
        f3(&mut b, 0xC20, [1.0, 1.0, 2.0]);
        put(&mut b, 0xC70, &p(0xD00));
        put(&mut b, 0xC98, &5u16.to_le_bytes());
        put(&mut b, 0xC9A, &5u16.to_le_bytes());
        for i in 0..5 {
            put(&mut b, 0xD00 + 8 * i, &p(0x200));
        }
        // entity -> instance -> archetype
        b[0x1030] = TYPE_OBJECT;
        put(&mut b, 0x1038, &p(0x1100));
        put(&mut b, 0x1100, &(IMG + 0x653_5930).to_le_bytes());
        put(&mut b, 0x1108, &p(0x1200));
        put(&mut b, 0x1190, &10.0f32.to_le_bytes());
        put(&mut b, 0x1200, &(IMG + VT_ARCH).to_le_bytes());
        put(&mut b, 0x1220, &p(0x100));
        b
    }

    #[test]
    fn bake_matches_live_decode() {
        // the same bound bytes, as the bake reads them from the file and as the live read finds them in memory
        let bytes = fragment();
        let base = svwc::zbn::BASE;

        let baked = svwc::zbn::file_prop(bytes.clone()).expect("the bake decodes the fragment").model();
        let live = entity_shape(&FileMem { base, bytes }, IMG, base + 0x1000, [10.0, 0.0, 0.0]).expect("the live read decodes it").model();

        // one PropModel, every part with its own material (not 0)
        assert_eq!(baked, live);
        let mut prims: Vec<u8> = live.prims.iter().map(|p| p.1).collect();
        prims.sort_unstable();
        assert_eq!(prims, vec![4, 9, 12, 0x2E]);
        let mut mesh: Vec<u8> = live.mesh.iter().map(|t| t.material).collect();
        mesh.dedup();
        assert_eq!(mesh, vec![7, 0x21]);
        assert!(live.prims.iter().any(|(p, _)| matches!(p, svwc::prop_model::Primitive::Sphere { c, .. } if *c == [5.0, 0.0, 3.0])));
        // the root is the real composite (the decoys hold the box alone)
        assert_eq!(svwc::zbn::find_prop_root(&fragment()), Some(0x100));
    }

    #[test]
    fn the_source_names_the_live_composites_children() {
        // the fragment with its second child slot empty (a part the game's composite does not hold)
        let base = svwc::zbn::BASE;
        let mut bytes = fragment();
        put(&mut bytes, 0x608, &0u64.to_le_bytes());

        let s = entity_shape(&FileMem { base, bytes }, IMG, base + 0x1000, [10.0, 0.0, 0.0]).unwrap();

        assert_eq!(s.source(), "bound read from GTA memory (4 of 5 children)");
    }

    #[test]
    fn status_reports_the_triangles_in_use() {
        assert_eq!(status(Some(24), 0), IN_USE | 24);
        assert_eq!((status(None, 1), status(None, MAX_TRIES)), (RETRY, DONE));
    }
}
