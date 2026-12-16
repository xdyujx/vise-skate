// Modified by xdyujx for GTA VI (vise-skate), 2026-12-11: live prop shapes (memory vs file template per model, on mode installs the memory shape); the verdict kept for the host (sv_prop_shape_verdict).
// Modified by worthlessnorms for GTA VI (vise-skate): prop models from the bake, the runtime cache or a live read, with their mass and inertia; static copies of still movers.
//! Moving GTA entities (vehicles, peds, props) as Skate dynamic geometry.
//! The host supplies entity transforms and explicit box fallbacks each frame.
//! Each model's shape is a `svwc::prop_model::PropModel`, looked up by model hash in Setup's bake, then the runtime
//! cache, then read live from GTA (and kept in the runtime cache); a body whose model has none is its box when the host
//! allows it. A model's primitives reach Skate as contact volumes and its mesh as triangles with their edge data
//! (`Geometry`); the contact-exchange proxy carries the model's mass distribution. Static Los Santos collision never
//! comes through here.
use crate::coords;
use bevy_math::{Mat3, Quat, Vec3};
use skate_core::physics::{collision::Sphere, world_contact::ContactPrimitive};
pub use skate_host::bridge::{DynTri, DynVolume};
use std::{
    collections::{HashMap, HashSet},
    path::Path,
    sync::Arc,
};
use svwc::prop_cache::PropFile;
use svwc::prop_model::{MeshTri, Primitive, PropModel};

/// The moving geometry of one host update, Skate space: mesh triangles with their edge data and contact volumes.
#[derive(Clone, Debug, Default)]
pub struct Geometry {
    pub triangles: Vec<DynTri>,
    pub volumes: Vec<DynVolume>,
}

impl Geometry {
    /// Replaces the session's moving geometry with this (one compose).
    pub fn install(&self, s: &mut skate_host::bridge::Session) {
        s.set_dynamic_geometry(&self.triangles, &self.volumes);
    }
}

#[derive(Clone, Debug)]
pub struct HostBody {
    pub model: u32,
    pub position: Vec3,
    pub axes: [Vec3; 3],
    pub fallback: HostBox,
    pub allow_box: bool,
    /// Host-sampled world velocities (GTA space, m/s and rad/s); `None` when
    /// the sample is not finite or implausible (no contact exchange).
    pub velocity: Option<(Vec3, Vec3)>,
    /// Vehicle `bumper_r` bone (GTA world), when the host found one.
    pub grab_point: Option<Vec3>,
    /// GTA's mass for the entity, kg; not finite or not positive: kinematic in the solve.
    pub mass_kg: f32,
    /// GTA holds it in place (`SV_BODY_HELD`): immovable in the solve.
    pub held: bool,
    /// Mission entity or mover (`SV_BODY_NO_REPLY`): its impulses are reported flagged, never to be applied, and the
    /// solve does not carry it.
    pub no_reply: bool,
    /// A vehicle someone drives (`SV_BODY_DRIVEN`).
    pub driven: bool,
}

impl HostBody {
    pub fn from_abi(b: &crate::SvDynamicBody) -> Option<Self> {
        let v = |p: crate::SvVec3| Vec3::new(p.x, p.y, p.z);
        let position = v(b.position);
        let axes = [v(b.right), v(b.forward), v(b.up)];
        let determinant = axes[0].cross(axes[1]).dot(axes[2]);
        if !position.is_finite() || axes.iter().any(|a| !a.is_finite() || a.length_squared() > 10000.)
            || !determinant.is_finite() || determinant.abs() < 1e-6 { return None; }
        let q = b.fallback.rotation;
        let rotation = Quat::from_xyzw(q.x, q.y, q.z, q.w);
        let fallback = HostBox { tag: b.fallback.tag & !DYNAMIC_TAG,
            center: v(b.fallback.center), rotation: rotation.normalize(), half_extents: v(b.fallback.half_extents) };
        if b.flags & 1 != 0 && !usable(&fallback) { return None; }
        let velocity = Some((v(b.linear_velocity), v(b.angular_velocity)))
            .filter(|(l, a)| l.is_finite() && a.is_finite() && l.length() < 500.0 && a.length() < 200.0);
        let grab_point = (b.grab_flags & 1 != 0)
            .then(|| v(b.grab_point))
            .filter(|p| p.is_finite());
        Some(Self { model: b.model_hash, position, axes, fallback, allow_box: b.flags & 1 != 0, velocity, grab_point,
            mass_kg: b.mass_kg, held: b.body_flags & crate::SV_BODY_HELD != 0, no_reply: b.body_flags & crate::SV_BODY_NO_REPLY != 0,
            driven: b.body_flags & crate::SV_BODY_DRIVEN != 0 })
    }

    /// A model-space point in GTA space.
    pub fn point(&self, p: [f32; 3]) -> Vec3 {
        self.position + self.axes[0] * p[0] + self.axes[1] * p[1] + self.axes[2] * p[2]
    }

    /// A mirroring transform (negative determinant): its triangles are rewound to keep their outward side.
    pub fn mirrored(&self) -> bool {
        self.axes[0].cross(self.axes[1]).dot(self.axes[2]) < 0.
    }

    /// A model-space triangle in Skate space with this body's tag; a mirrored body's is rewound (vertices 1 and 2
    /// swapped).
    pub fn transform(&self, v: &[[f32; 3]; 3]) -> ([[f32; 3]; 3], u32) {
        let mut points = v.map(|p| coords::to_skate(self.point(p)).to_array());
        if self.mirrored() { points.swap(1, 2); }
        (points, self.fallback.tag | DYNAMIC_TAG)
    }

    /// A model mesh triangle in Skate space with its edge data. Rewinding a mirrored body's triangle (v0, v2, v1)
    /// reverses its edges: new edge k runs along old edge 2 - k, so the cosines and the convex bits (0x20 << edge) are
    /// permuted with them, and corner bits 1 and 2 (0x200 << corner) swap.
    pub fn mesh_triangle(&self, t: &MeshTri, surface: u32) -> DynTri {
        let (v, tag) = self.transform(&t.v);
        let (mut edge_cos, mut flags) = (t.edge_cos, t.flags);
        if self.mirrored() {
            edge_cos = [t.edge_cos[2], t.edge_cos[1], t.edge_cos[0]];
            let bit = |b: u16| t.flags & b != 0;
            flags = t.flags & !(0x20 | 0x80 | 0x400 | 0x800);
            for (on, b) in [(bit(0x80), 0x20), (bit(0x20), 0x80), (bit(0x800), 0x400), (bit(0x400), 0x800)] {
                if on {
                    flags |= b;
                }
            }
        }
        DynTri { v, tag, surface, edge_cos, flags }
    }

    /// A model primitive as a Skate contact volume (Skate space) with this body's tag: points take the full transform,
    /// a box's axes its rotation (a scaled axis scales its half extent; a mirrored frame keeps a right-handed basis:
    /// `Primitive::placed`), a radius the transform's mean scale (the cube root of its determinant: 1 for GTA's rigid
    /// placements). None when the result is not finite.
    pub fn volume(&self, p: &Primitive, surface: u32) -> Option<DynVolume> {
        let skate = |v: Vec3| coords::to_skate(v).to_array();
        let place = svwc::bounds::Place {
            rows: [skate(self.axes[0]), skate(self.axes[1]), skate(self.axes[2]), skate(self.position)],
            identity: false,
        };
        let scale = self.axes[0].cross(self.axes[1]).dot(self.axes[2]).abs().cbrt();
        let v = |p: [f32; 3]| skate_core::math::Vector3::new(p[0], p[1], p[2]);
        let primitive = match p.placed(&place) {
            Primitive::Sphere { c, r } => ContactPrimitive::Sphere(Sphere { center: v(c), radius: r * scale }),
            Primitive::Capsule { a, b, r } => {
                let (a, b) = (Vec3::from_array(a), Vec3::from_array(b));
                let length = (b - a).length();
                let centre = v(((a + b) * 0.5).to_array());
                // as svwc::prop_model::capsule: a segment shorter than 1e-4 is a sphere
                if length < 1e-4 {
                    ContactPrimitive::Sphere(Sphere { center: centre, radius: r * scale })
                } else {
                    ContactPrimitive::Capsule { center: centre, axis: v(((b - a) / length).to_array()), half_length: length * 0.5, radius: r * scale }
                }
            }
            Primitive::Box { c, basis, half, r } => ContactPrimitive::RoundedBox {
                center: v(c),
                basis: skate_core::math::Basis3 { columns: basis },
                half_extents: v(half),
                radius: r * scale,
            },
        };
        let finite = |x: skate_core::math::Vector3| x.x.is_finite() && x.y.is_finite() && x.z.is_finite();
        let ok = match primitive {
            ContactPrimitive::Sphere(s) => finite(s.center) && s.radius.is_finite(),
            ContactPrimitive::Capsule { center, axis, half_length, radius } => finite(center) && finite(axis) && half_length.is_finite() && radius.is_finite(),
            ContactPrimitive::RoundedBox { center, basis, half_extents, radius } => {
                finite(center) && basis.columns.iter().flatten().all(|c| c.is_finite()) && finite(half_extents) && radius.is_finite()
            }
            ContactPrimitive::Triangle(_) => false,
        };
        ok.then_some(DynVolume { primitive, tag: self.fallback.tag | DYNAMIC_TAG, surface })
    }
}

/// Each model's shape, resolved once per model on the simulation worker. File IO happens on the prop cache's own thread
/// (`prop_store`), never here and never on the ScriptHookV fiber: a baked model is asked for (`PropStore::fetch`) and
/// installed when it arrives, its bodies their box (when allowed) until then. A model with no shape is logged once; a
/// fallback is used only when the host explicitly allows its small box.
pub struct Templates {
    store: crate::prop_store::PropStore,
    /// Each model's shape (None: none found, logged once).
    models: HashMap<u32, Option<Installed>>,
    /// Model space bound box of each installed model (min, max).
    extents: HashMap<u32, (Vec3, Vec3)>,
    /// Bake models asked of the IO thread and not answered yet.
    fetching: HashSet<u32>,
    /// Live reads of models the bake has (or may have: read before the caches arrived), kept until the bake's model
    /// arrives to be compared with it (`live`).
    to_compare: HashMap<u32, (PropModel, String)>,
    /// Baked models a live read was compared with (`live`): each is compared once.
    compared: HashSet<u32>,
    /// Asked again when next met; the failure is logged once per model.
    failed_reads: HashSet<u32>,
    /// Metres the skitch grab line sits behind the rearmost bound.
    pub standoff: f32,
    /// Live reads of baked models are compared with the bake (`live`): a diagnostic, on while the verbose log is.
    pub compare_live_reads: bool,
}

/// An installed model: its shape, and its mesh triangles and primitives with their packed surfaces.
struct Installed {
    model: Arc<PropModel>,
    mesh: Vec<(MeshTri, u32)>,
    prims: Vec<(Primitive, u32)>,
}

/// A model as triangles alone, for the static world (a still mover's static copy, bridge-static): the mesh, and each
/// primitive tessellated as the static map tessellates GTA's (svwc `bounds::shapes`; a rounded box as its outer box).
/// The static world computes its own edge data.
pub fn model_triangles(m: &PropModel) -> Vec<svwc::Tri> {
    use svwc::bounds::shapes;
    let mut out: Vec<svwc::Tri> = m.mesh.iter().map(|t| svwc::Tri { v: t.v, material: t.material }).collect();
    let mut scratch = Vec::new();
    for &(p, material) in &m.prims {
        scratch.clear();
        match p {
            Primitive::Sphere { c, r } => shapes::sphere(c, r, &mut scratch),
            Primitive::Capsule { a, b, r } => shapes::capsule(a, b, r, &mut scratch),
            Primitive::Box { c, basis, half, r } => {
                let c = Vec3::from_array(c);
                let [x, y, z] = [0, 1, 2].map(|k| Vec3::from_array(basis[k]) * (half[k] + r));
                let corners = [c - x - y - z, c + x + y - z, c + x - y + z, c - x + y + z].map(|v| v.to_array());
                shapes::box_from_corners(corners, &mut scratch);
            }
        }
        out.extend(scratch.drain(..).map(|v| svwc::Tri { v, material }));
    }
    out
}

/// A still mover's static copy (bridge-static): its installed model's `model_triangles` posed at `body` (GTA space),
/// wound outward (a mirrored body's rewound).
pub fn static_copy(m: &PropModel, body: &HostBody) -> Vec<svwc::Tri> {
    model_triangles(m)
        .into_iter()
        .map(|t| {
            let mut v = t.v.map(|p| body.point(p).to_array());
            if body.mirrored() {
                v.swap(1, 2);
            }
            svwc::Tri { v, material: t.material }
        })
        .collect()
}

/// Bridge-static: the static sources of the latest dynamic-bodies job (`Templates::static_sources`), published by the
/// worker for `sv_get_static_copy` (the plugin's script tick). Process-wide, as `prop_shapes`' notes are.
static STATIC_SOURCES: std::sync::Mutex<Option<HashMap<u32, (Arc<PropModel>, HostBody)>>> = std::sync::Mutex::new(None);

/// The worker: the static sources of the job just processed replace the previous ones (`None` clears them).
pub fn publish_static_sources(sources: Option<HashMap<u32, (Arc<PropModel>, HostBody)>>) {
    *STATIC_SOURCES.lock().unwrap_or_else(|e| e.into_inner()) = sources;
}

/// The static copy (`static_copy`, GTA space) of the body tagged `tag` (`SvBox::tag` without `DYNAMIC_TAG`) in the
/// latest dynamic-bodies job, if it has an installed model.
pub fn static_copy_of(tag: u32) -> Option<Vec<svwc::Tri>> {
    // the entry is cloned under the lock (an Arc and a pose), tessellated and posed after it is released
    let (model, body) = {
        let sources = STATIC_SOURCES.lock().unwrap_or_else(|e| e.into_inner());
        sources.as_ref()?.get(&(tag & !DYNAMIC_TAG)).map(|(m, b)| (Arc::clone(m), b.clone()))?
    };
    Some(static_copy(&model, &body))
}

/// The number of triangles the engine holds for a model of these primitives and `mesh` triangles, without building it
/// (the game thread reports it to the host's budgets): `svwc::prop_model::triangle_count`, the mesh and each volume's
/// probe triangles (skate-core `board_world::probe_triangles`, which Skate's line and scene probes see; a capsule
/// shorter than 1e-4 is a sphere). The cache index stores the same count. `mesh` counts the usable triangles
/// (`svwc::prop_model::usable_triangle`).
pub fn triangle_count(prims: &[Primitive], mesh: usize) -> usize {
    svwc::prop_model::triangle_count(prims, mesh)
}

/// The edge data (cosines, flags) of `box_triangles`' 12 triangles, in their order: the static map's convention for a
/// closed box (its faces' diagonals are internal, its edges convex at 90 degrees), the same for every box (scale and
/// rotation keep the angles).
fn box_edges() -> &'static [([f32; 3], u16); 12] {
    static EDGES: std::sync::OnceLock<[([f32; 3], u16); 12]> = std::sync::OnceLock::new();
    EDGES.get_or_init(|| {
        let tris: Vec<([[f32; 3]; 3], u8)> = box_quads()
            .iter()
            .flat_map(|q| {
                let p = q.map(|(x, y, z)| [x, y, z]);
                [([p[0], p[1], p[2]], 0), ([p[0], p[2], p[3]], 0)]
            })
            .collect();
        let m = svwc::prop_model::build_prop_model(Vec::new(), tris);
        std::array::from_fn(|i| (m.mesh[i].edge_cos, m.mesh[i].flags))
    })
}

/// Grab line height above the body's underside for a vehicle with no
/// `bumper_r` bone (Skate raises a line under its own reach floor anyway).
pub const NO_BONE_HEIGHT: f32 = 0.6;

/// Default skitch standoff (`SkitchStandoff` in the INI overrides it).
pub const SKITCH_STANDOFF: f32 = 0.3;

impl Templates {
    /// The models in the prop cache directory `cache_dir` (`plugins/skate/cache`), read on the prop cache's thread
    /// (None: no cache files, live reads only, nothing kept); its triangle counts published to `counts` (the plugin's
    /// budgets, `sv_prop_triangles`); the runtime's own bake (`prop_bake_job`, `bake`: the installed generator) once
    /// the caches are loaded: a missing or stale bake is made in the background and swapped in when it lands. The
    /// prop cache's thread writes its lines (and the bake's) to `log` itself, as they happen.
    pub fn open(
        cache_dir: Option<&Path>,
        counts: Arc<crate::prop_store::ShapeCounts>,
        bake: Option<crate::prop_bake_job::BakePaths>,
        log: crate::worker::Log,
    ) -> Self {
        Self::with_store(crate::prop_store::PropStore::with_bake_job(cache_dir, counts, bake, log))
    }

    /// Tests: `open` with no bake job, the prop cache's lines on stderr.
    #[cfg(test)]
    pub(crate) fn new(cache_dir: Option<&Path>) -> Self {
        Self::with_counts(cache_dir, Arc::default())
    }

    /// Tests: `new`, publishing the caches' triangle counts to `counts`.
    #[cfg(test)]
    pub(crate) fn with_counts(cache_dir: Option<&Path>, counts: Arc<crate::prop_store::ShapeCounts>) -> Self {
        Self::open(cache_dir, counts, None, Arc::new(|line: &str| eprintln!("{line}")))
    }

    /// Tests: `open` with no bake job, its IO thread looking for a new bake on disk every `poll`.
    #[cfg(test)]
    pub(crate) fn with_poll(cache_dir: Option<&Path>, counts: Arc<crate::prop_store::ShapeCounts>, poll: std::time::Duration, log: crate::worker::Log) -> Self {
        Self::with_store(crate::prop_store::PropStore::with_poll(cache_dir, counts, poll, log))
    }

    fn with_store(store: crate::prop_store::PropStore) -> Self {
        Self {
            store,
            models: HashMap::new(),
            extents: HashMap::new(),
            fetching: HashSet::new(),
            to_compare: HashMap::new(),
            compared: HashSet::new(),
            failed_reads: HashSet::new(),
            standoff: SKITCH_STANDOFF,
            compare_live_reads: true,
        }
    }

    /// A new bake (its index read beforehand, off the solve path: `PropFile::open`): replaces the old one in one
    /// assignment, and the models it has are looked up in it again (the bake wins). The runtime cache drops them at
    /// its next rewrite. Fetches still out for the old bake are dropped (their answers are of the old generation) and
    /// asked again. An installed model the new bake has stays installed until the bake's model arrives (its bodies
    /// never fall back to their box for a swap); one found in no cache is looked up again.
    pub fn reload_bake(&mut self, bake: Arc<PropFile>) {
        self.compared.clear();
        self.fetching.clear();
        self.failed_reads.clear();
        self.store.set_bake(Arc::clone(&bake));
        let covered: Vec<(u32, bool)> = self.models.iter().filter(|&(&m, _)| bake.index().contains(m)).map(|(&m, i)| (m, i.is_some())).collect();
        for (model, installed) in covered {
            if !installed || !self.ask(model) {
                self.models.remove(&model);
                self.extents.remove(&model);
            }
        }
        self.compare_pending();
    }

    /// Tests: waits for the IO thread to handle what was sent (writing what is pending), then polls.
    #[cfg(test)]
    pub(crate) fn sync_store(&mut self) {
        self.store.sync();
    }

    /// The installed shape of a model (or of a damaged object's own key).
    pub fn model(&self, model: u32) -> Option<&Arc<PropModel>> {
        self.models.get(&model).and_then(|m| m.as_ref()).map(|m| &m.model)
    }

    fn forget(&mut self, covered: impl Fn(u32) -> bool) {
        self.models.retain(|&m, _| !covered(m));
        self.extents.retain(|&m, _| !covered(m));
    }

    /// Asks the IO thread for a bake model once (true: asked now or already out).
    fn ask(&mut self, model: u32) -> bool {
        if self.fetching.contains(&model) {
            return true;
        }
        let asked = self.store.fetch(model);
        if asked {
            self.fetching.insert(model);
        }
        asked
    }

    /// The live reads waiting for a comparison whose model the bake has: asked for (the others are dropped, the bake
    /// has nothing to compare them with).
    fn compare_pending(&mut self) {
        let models: Vec<u32> = self.to_compare.keys().copied().collect();
        for model in models {
            if !self.store.in_bake(model) || !self.ask(model) {
                self.to_compare.remove(&model);
            }
        }
    }

    /// A live read compared with the bake's model, once per model: a difference beyond the tolerances is logged with
    /// the first field that differs (same bytes give the same model, so it means the game's bound is not the file's,
    /// or a decoder drifted).
    fn compare(&mut self, model: u32, baked: &PropModel, m: &PropModel, source: &str, messages: &mut Vec<String>) {
        if !self.compared.insert(model) {
            return;
        }
        let Some(first) = first_difference(baked, m) else { return };
        messages.push(format!(
            "dynamic model {model:08x}: the live read ({source}) differs from the bake (bake / live), first at {first}; the bake is used"
        ));
    }

    /// Contact-exchange proxies (Skate space) for the moving vehicles and objects among `bodies` (none for a model people
    /// never collide with). Mass is GTA's own (`mass_kg`). A body is kinematic for the solve when it is held, or when its
    /// mass is not a positive finite number whose inverse is finite too (a subnormal mass has an infinite inverse). A
    /// body with an installed model is centred on the model's centre of mass, its frame on the model's principal axes
    /// and its inertia the model's own distribution (`body_inertia`); one with none is its host box (centre, uniform box
    /// inertia). Peds are excluded (separate path).
    pub fn proxies(&self, bodies: &[HostBody]) -> Vec<skate_host::bridge::HostBody> {
        let mut out = Vec::new();
        for b in bodies {
            let Some((linear, angular)) = b.velocity else { continue };
            let kind = (b.fallback.tag >> 28) & 0x7;
            if kind == 1 {
                continue;
            }
            let scale = Vec3::new(b.axes[0].length(), b.axes[1].length(), b.axes[2].length());
            if !(scale.min_element() > 1e-5) { continue; }
            let movable = !b.held && b.mass_kg.is_finite() && b.mass_kg > 0.0 && (1.0 / b.mass_kg).is_finite();
            let inv = |v: f32| if v.is_finite() && v > 1e-6 { 1.0 / v } else { 0.0 };
            let (centre, frame, inverse_inertia) = match self.model(b.model) {
                Some(m) if !m.has_collision() => continue,
                Some(m) => {
                    let (frame, moments) = body_inertia(m, b);
                    (b.point(m.com), frame, (moments * b.mass_kg).to_array().map(inv))
                }
                None => {
                    let frame = entity_frame(b);
                    let h2 = b.fallback.half_extents * b.fallback.half_extents;
                    let i = Vec3::new(h2.y + h2.z, h2.x + h2.z, h2.x + h2.y) * (b.mass_kg / 3.0);
                    (b.fallback.center, frame, [inv(i.x), inv(i.y), inv(i.z)])
                }
            };
            let (inverse_mass, inverse_inertia) = if movable { (1.0 / b.mass_kg, inverse_inertia) } else { (0.0, [0.0; 3]) };
            let q = Quat::from_mat3(&frame).normalize();
            // its mesh's support box is taken in the entity's own frame, whatever the inertia frame
            let entity_frame_in_body = Quat::from_mat3(&(frame.transpose() * entity_frame(b))).normalize();
            out.push(skate_host::bridge::HostBody {
                tag: b.fallback.tag | DYNAMIC_TAG,
                position: coords::to_skate(centre).to_array(),
                orientation: q.to_array(),
                linear_velocity: coords::to_skate(linear).to_array(),
                angular_velocity: coords::to_skate(angular).to_array(),
                inverse_mass,
                inverse_inertia,
                collision_group: if kind == 0 { skate_host::bridge::VEHICLE_GROUP } else { 0 },
                volumes: Vec::new(),
                shape_orientation: if entity_frame_in_body.is_finite() { entity_frame_in_body.to_array() } else { [0.0, 0.0, 0.0, 1.0] },
                no_reply: b.no_reply,
                driven: b.driven,
            });
        }
        out
    }
    /// Skitch grab lines: every vehicle gets one. A two-point line across the
    /// body's full width (lo.x..hi.x) at the `bumper_r` bone's model-space
    /// height (vans, buses, planes, bikes have none: `NO_BONE_HEIGHT` above
    /// the body's underside), at the rearmost extent (lo.y) of the exact
    /// template, or of the host's model box when the model has no template:
    /// the bone sits inside the bumper, and on cars
    /// whose body reaches further back (SUV spare wheels, tow bars) a line at
    /// the bone held the rider inside the body. Approach is the outward rear
    /// normal, model (0, -1, 0). A line under Skate's reach is raised by the
    /// session (`Session::set_grab_lines`).
    /// The line is an invisible wall `standoff` behind that rearmost extent:
    /// at the bodywork the rider's hands met the car's contacts, GTA's
    /// physics on the car and the limb colliders at once.
    /// Points and approach stay in model space; the frame carries the
    /// entity's live axes and position into Skate space.
    /// Model space bound box (min, max) of a loaded template.
    pub fn extent(&self, model: u32) -> Option<(Vec3, Vec3)> {
        self.extents.get(&model).copied()
    }

    pub fn grab_lines(&self, bodies: &[HostBody]) -> Vec<skate_host::bridge::GrabLine> {
        let mut out = Vec::new();
        for b in bodies {
            if (b.fallback.tag >> 28) & 0x7 != 0 { continue; }
            let m = bevy_math::Mat3::from_cols(b.axes[0], b.axes[1], b.axes[2]);
            if !(m.determinant().abs() > 1e-6) { continue; }
            let (lo, hi) = match self.extents.get(&b.model) {
                Some(&e) => e,
                None => {
                    // No template: the host's model box, in model space.
                    let scale = Vec3::new(b.axes[0].length(), b.axes[1].length(), b.axes[2].length());
                    let c = m.inverse() * (b.fallback.center - b.position);
                    let half = b.fallback.half_extents / scale;
                    (c - half, c + half)
                }
            };
            let z = match b.grab_point {
                Some(world) => (m.inverse() * (world - b.position)).z,
                None => lo.z + NO_BONE_HEIGHT.min((hi.z - lo.z) * 0.5),
            };
            if !(lo.is_finite() && hi.is_finite() && z.is_finite()) { continue; }
            let row = |v: Vec3| { let s = coords::to_skate(v); [s.x, s.y, s.z, 0.0] };
            let (linear, _) = b.velocity.unwrap_or((Vec3::ZERO, Vec3::ZERO));
            out.push(skate_host::bridge::GrabLine {
                tag: b.fallback.tag | DYNAMIC_TAG,
                frame: [row(b.axes[0]), row(b.axes[1]), row(b.axes[2]), row(b.position)],
                velocity: row(linear),
                points: [[lo.x, lo.y - self.standoff, z, 0.0], [hi.x, lo.y - self.standoff, z, 0.0]],
                approach: [0.0, -1.0, 0.0, 0.0],
            });
        }
        out
    }
    fn install(&mut self, model: u32, m: PropModel, source: &str, messages: &mut Vec<String>) {
        messages.push(if m.has_collision() {
            format!("dynamic model {model:08x}: {} primitives, {} mesh triangles ({source})", m.prims.len(), m.mesh.len())
        } else {
            format!("dynamic model {model:08x}: no part people collide with, no collision and no box ({source})")
        });
        self.extents.insert(model, (Vec3::from_array(m.lo), Vec3::from_array(m.hi)));
        let surface = |material: u8| crate::materials::surface(material).packed();
        let mesh = m.mesh.iter().map(|t| (*t, surface(t.material))).collect();
        let prims = m.prims.iter().map(|&(p, material)| (p, surface(material))).collect();
        self.models.insert(model, Some(Installed { model: Arc::new(m), mesh, prims }));
    }

    /// A model read live from GTA: installed and kept in the runtime cache, unless the bake or the runtime cache has
    /// the model (they win: the lookup takes it from there). While `compare_live_reads` is on, a live read of a baked
    /// model is compared with the bake once (`compare`): at once when the bake's model is installed, else when it arrives from the IO thread; a read
    /// made before the caches were loaded is kept until they are, then compared if the bake has the model.
    pub(crate) fn live(&mut self, model: u32, m: PropModel, source: &str, messages: &mut Vec<String>) {
        if model != 0 && self.compare_live_reads && !self.compared.contains(&model) {
            let installed = self.models.get(&model).and_then(|i| i.as_ref()).map(|i| Arc::clone(&i.model));
            match installed {
                Some(baked) if self.store.in_bake(model) => self.compare(model, &baked, &m, source, messages),
                _ if !self.store.loaded() => {
                    self.to_compare.entry(model).or_insert_with(|| (m.clone(), source.to_string()));
                }
                _ if self.store.in_bake(model) => {
                    self.to_compare.entry(model).or_insert_with(|| (m.clone(), source.to_string()));
                    if !self.ask(model) {
                        self.to_compare.remove(&model);
                    }
                }
                _ => {}
            }
        }
        if model == 0 || self.store.has(model) {
            return;
        }
        self.store.add(model, &m);
        self.install(model, m, source, messages);
    }

    /// One object's own shape (a damaged fragment, `prop_shapes::take_instances`) under its key. One with no part people
    /// collide with is installed too: the object gets no collision, not a box.
    fn instance(&mut self, key: u32, model: u32, m: PropModel, kids: (u16, u16), messages: &mut Vec<String>) {
        let source = format!("one object of model {model:08x} at its live pose from GTA memory ({} of {} children)", kids.0, kids.1);
        self.install(key, m, &source, messages);
    }

    /// Bridge-static: each body with an installed model, by its tag (`SvBox::tag`, the host's entity id), with that
    /// model and the body as last sent (its pose). A still mover's static copy is `static_copy` of its entry.
    pub fn static_sources(&self, bodies: &[HostBody]) -> HashMap<u32, (Arc<PropModel>, HostBody)> {
        bodies
            .iter()
            .filter_map(|b| self.model(b.model).map(|m| (b.fallback.tag & !DYNAMIC_TAG, (Arc::clone(m), b.clone()))))
            .collect()
    }

    /// A model met for the first time: the bake (asked of the IO thread: the body is its box until the model arrives),
    /// then the runtime cache; else none until a live read of GTA memory arrives (`prop_shapes`, `live`).
    fn resolve(&mut self, body: &HostBody, messages: &mut Vec<String>) {
        let model = body.model;
        if self.store.in_bake(model) && self.ask(model) {
            return;
        }
        if let Some(m) = self.store.runtime.get(model) {
            return self.install(model, m, "runtime cache", messages);
        }
        messages.push(format!("dynamic model {model:08x}: not in the bake or the runtime cache, no live read (yet); box fallback {}", body.allow_box));
        self.models.insert(model, None);
    }

    /// The bake models the IO thread answered: each installed (and compared with a live read waiting for it). A bad
    /// record is a miss, logged once: the model is looked up past the bake (a waiting live read is used). A failed read
    /// (an IO error) is asked again when the model is next met, logged once per model; a live read waiting for it is
    /// installed meanwhile. A model still installed from before a bake swap keeps its shape until the new one arrives.
    fn take_fetched(&mut self, messages: &mut Vec<String>) {
        for (model, read) in self.store.take_fetched() {
            if !self.fetching.remove(&model) {
                continue;
            }
            match read {
                Ok(m) => {
                    if let Some((live, source)) = self.to_compare.remove(&model) {
                        self.compare(model, &m, &live, &source, messages);
                    }
                    self.install(model, m, "bake", messages);
                }
                Err(crate::prop_store::FetchFail::Retry(e)) => {
                    if self.failed_reads.insert(model) {
                        messages.push(format!("dynamic model {model:08x}: the bake's record did not read ({e}); asked again when next met"));
                    }
                    // a live read waiting for it is the model meanwhile (the same bytes give the same model); not kept
                    // in the runtime cache, which leaves baked models to the bake
                    if let Some((live, source)) = self.to_compare.remove(&model) {
                        self.compared.insert(model);
                        if !matches!(self.models.get(&model), Some(Some(_))) {
                            self.install(model, live, &source, messages);
                        }
                    }
                }
                Err(crate::prop_store::FetchFail::Bad(e)) => {
                    messages.push(format!("dynamic model {model:08x}: the bake's record did not read ({e}); a miss: the runtime cache or a live read is used"));
                    if !matches!(self.models.get(&model), Some(Some(_))) {
                        self.models.remove(&model);
                    }
                    if let Some((live, source)) = self.to_compare.remove(&model) {
                        self.compared.insert(model);
                        self.live(model, live, &source, messages);
                    }
                }
            }
        }
    }

    /// The IO thread ended: no fetch will be answered and the bake is gone (`PropStore::poll`). Bodies waiting for a
    /// baked model are looked up again (the runtime cache, else their box); a live read waiting to be compared with
    /// the bake is installed.
    fn io_ended(&mut self, messages: &mut Vec<String>) {
        self.fetching.clear();
        let waiting: Vec<(u32, (PropModel, String))> = self.to_compare.drain().collect();
        for (model, (live, source)) in waiting {
            self.compared.insert(model);
            self.live(model, live, &source, messages);
        }
    }

    /// The moving geometry of `bodies` (Skate space): each installed model's mesh triangles with their edge data and
    /// its primitives as contact volumes; a body with no model (none found, or its baked model not arrived yet) its
    /// host box (when allowed) as a closed box mesh.
    pub fn geometry(&mut self, bodies: &[HostBody]) -> (Geometry, Vec<String>) {
        let mut out = Geometry::default();
        let mut messages = Vec::new();
        self.store.poll();
        if self.store.take_arrived() {
            // the caches arrived: a model read live before that is looked up in them again (they win), and compared
            // with the bake's
            let (bake, runtime) = (Arc::clone(&self.store.bake), Arc::clone(&self.store.runtime));
            self.forget(|m| bake.index().contains(m) || runtime.contains(m));
            self.compare_pending();
        }
        if self.store.take_died() {
            self.io_ended(&mut messages);
        }
        if let Some(bake) = self.store.take_reloaded() {
            self.reload_bake(bake);
        }
        self.take_fetched(&mut messages);
        // every model the host noted, whether or not it is sent with its key (no shape / box: model 0)
        for (model, read) in crate::prop_shapes::take_fresh() {
            match read {
                Ok(s) => self.live(model, s.model(), &s.source(), &mut messages),
                Err(e) => messages.push(format!("dynamic model {model:08x}: GTA memory read failed ({e})")),
            }
        }
        // a damaged fragment object's own shape (broken pieces left out) is not cached to disk. Shortcut: keys of
        // objects gone or repaired stay installed (a few KB each); evict if that ever grows.
        for (key, model, s) in crate::prop_shapes::take_instances() {
            self.instance(key, model, s.model(), s.kids, &mut messages);
        }
        for body in bodies {
            // until the caches are read a model is not looked up (box this tick, if allowed)
            if body.model != 0 && !self.models.contains_key(&body.model) && self.store.loaded() {
                self.resolve(body, &mut messages);
            }
            if let Some(Some(model)) = self.models.get(&body.model) {
                out.triangles.extend(model.mesh.iter().map(|(t, surface)| body.mesh_triangle(t, *surface)));
                out.volumes.extend(model.prims.iter().filter_map(|(p, surface)| body.volume(p, *surface)));
            } else if body.allow_box {
                out.triangles.extend(box_mesh(&body.fallback));
            }
        }
        (out, messages)
    }
}

/// `first_difference`'s diagnostic tolerances: a float difference at most this large is not reported. They keep the
/// log to differences worth reading; they are not measured noise levels.
/// Positions, sizes and extents (metres), and unit vectors (box axes, principal axes).
pub const SAME_WITHIN: f32 = 1e-3;
/// Edge cosines.
pub const EDGE_COS_SAME_WITHIN: f32 = 1e-5;
/// Inertia per kg: this fraction of the larger value (plus `f32::EPSILON` m², so two zeros are the same).
pub const INERTIA_SAME_WITHIN: f32 = 1e-3;

/// A float field as the comparison line prints it: a number, or a vector in parentheses.
fn floats_text(v: &[f32]) -> String {
    match v {
        [x] => format!("{x:.4}"),
        _ => format!("({})", v.iter().map(|x| format!("{x:.4}")).collect::<Vec<_>>().join(", ")),
    }
}

/// A primitive's kind and its named floats, in `first_difference`'s order.
fn primitive_fields(p: &Primitive) -> (&'static str, Vec<(&'static str, Vec<f32>)>) {
    match *p {
        Primitive::Sphere { c, r } => ("sphere", vec![("c", c.to_vec()), ("r", vec![r])]),
        Primitive::Capsule { a, b, r } => ("capsule", vec![("a", a.to_vec()), ("b", b.to_vec()), ("r", vec![r])]),
        Primitive::Box { c, basis, half, r } => (
            "box",
            vec![("c", c.to_vec()), ("axis 0", basis[0].to_vec()), ("axis 1", basis[1].to_vec()), ("axis 2", basis[2].to_vec()), ("half", half.to_vec()), ("r", vec![r])],
        ),
    }
}

/// `name a / b (d apart)` when two float fields differ by more than `allowed(a, b)` in any component.
fn float_difference(name: &str, a: &[f32], b: &[f32], allowed: fn(f32, f32) -> f32) -> Option<String> {
    if a.iter().zip(b).all(|(&x, &y)| (x - y).abs() <= allowed(x, y)) {
        return None;
    }
    let apart = a.iter().zip(b).map(|(x, y)| (x - y) * (x - y)).sum::<f32>().sqrt();
    Some(format!("{name} {} / {} ({apart:.4} apart)", floats_text(a), floats_text(b)))
}

fn length_or_unit_tolerance(_: f32, _: f32) -> f32 {
    SAME_WITHIN
}

fn edge_cos_tolerance(_: f32, _: f32) -> f32 {
    EDGE_COS_SAME_WITHIN
}

fn inertia_tolerance(a: f32, b: f32) -> f32 {
    INERTIA_SAME_WITHIN * a.abs().max(b.abs()) + f32::EPSILON
}

/// Where a live read first differs from the bake's model, with both values (bake / live): the primitive and triangle
/// counts, then each primitive (kind, material, its floats), each mesh triangle (material, vertices, edge cosines,
/// edge flags), then the bounding box, centre of mass, inertia and principal axes. Floats within their tolerance
/// (`SAME_WITHIN`, `EDGE_COS_SAME_WITHIN`, `INERTIA_SAME_WITHIN`) are the same. None: no difference.
pub fn first_difference(bake: &PropModel, live: &PropModel) -> Option<String> {
    if bake.prims.len() != live.prims.len() {
        return Some(format!("primitives {} / {}", bake.prims.len(), live.prims.len()));
    }
    if bake.mesh.len() != live.mesh.len() {
        return Some(format!("mesh triangles {} / {}", bake.mesh.len(), live.mesh.len()));
    }
    for (i, ((p, pm), (q, qm))) in bake.prims.iter().zip(&live.prims).enumerate() {
        let ((pk, pf), (qk, qf)) = (primitive_fields(p), primitive_fields(q));
        if pk != qk {
            return Some(format!("primitive {i} kind {pk} / {qk}"));
        }
        if pm != qm {
            return Some(format!("primitive {i} ({pk}) material {pm} / {qm}"));
        }
        if let Some(d) = pf.iter().zip(&qf).find_map(|((name, a), (_, b))| float_difference(name, a, b, length_or_unit_tolerance)) {
            return Some(format!("primitive {i} ({pk}) {d}"));
        }
    }
    for (i, (s, t)) in bake.mesh.iter().zip(&live.mesh).enumerate() {
        if s.material != t.material {
            return Some(format!("mesh triangle {i} material {} / {}", s.material, t.material));
        }
        if let Some(d) = (0..3).find_map(|k| float_difference(&format!("vertex {k}"), &s.v[k], &t.v[k], length_or_unit_tolerance)) {
            return Some(format!("mesh triangle {i} {d}"));
        }
        if let Some(d) = float_difference("edge cosines", &s.edge_cos, &t.edge_cos, edge_cos_tolerance) {
            return Some(format!("mesh triangle {i} {d}"));
        }
        if s.flags != t.flags {
            return Some(format!("mesh triangle {i} flags {:#06x} / {:#06x}", s.flags, t.flags));
        }
    }
    let fields: [(&str, [f32; 3], [f32; 3], fn(f32, f32) -> f32); 4] = [
        ("lo", bake.lo, live.lo, length_or_unit_tolerance),
        ("hi", bake.hi, live.hi, length_or_unit_tolerance),
        ("com", bake.com, live.com, length_or_unit_tolerance),
        ("inertia per kg", bake.inertia_unit, live.inertia_unit, inertia_tolerance),
    ];
    if let Some(d) = fields.iter().find_map(|(name, a, b, tolerance)| float_difference(name, a, b, *tolerance)) {
        return Some(d);
    }
    (0..3).find_map(|k| float_difference(&format!("principal axis {k}"), &bake.principal_axes[k], &live.principal_axes[k], length_or_unit_tolerance))
}

/// A body's principal inertia frame (Skate space: unit, right-handed columns) and its moments per kg about the model's
/// centre of mass, from the model's own distribution (`PropModel::inertia_unit` about `principal_axes`, P).
/// - A rigid placement (unit, orthogonal axes A, a mirror included): the frame is A P (one axis negated when that is
///   left-handed: negating a principal axis keeps the tensor) and the moments are `inertia_unit`, fixed by the model:
///   a cube's equal moments keep the model's own axes, every tick.
/// - Axes with scale or shear: the second moment per kg `S = tr(I)/2 - I` maps as `A S Aᵀ` and `I = tr(S) - S` again,
///   decomposed (`svwc::prop_model::principal`).
pub fn body_inertia(m: &PropModel, b: &HostBody) -> (Mat3, Vec3) {
    let p = Mat3::from_cols(
        Vec3::from_array(m.principal_axes[0]),
        Vec3::from_array(m.principal_axes[1]),
        Vec3::from_array(m.principal_axes[2]),
    );
    let a = Mat3::from_cols(coords::to_skate(b.axes[0]), coords::to_skate(b.axes[1]), coords::to_skate(b.axes[2]));
    let right_handed = |mut f: Mat3| {
        if f.determinant() < 0.0 {
            f.z_axis = -f.z_axis;
        }
        f
    };
    if rigid(a) {
        return (right_handed(a * p), Vec3::from_array(m.inertia_unit).max(Vec3::ZERO));
    }
    let model = p * Mat3::from_diagonal(Vec3::from_array(m.inertia_unit)) * p.transpose();
    let trace = |t: &Mat3| t.x_axis.x + t.y_axis.y + t.z_axis.z;
    let second = Mat3::from_diagonal(Vec3::splat(trace(&model) * 0.5)) - model;
    let second = a * second * a.transpose();
    let world = Mat3::from_diagonal(Vec3::splat(trace(&second))) - second;
    let cells: [[f64; 3]; 3] = std::array::from_fn(|i| std::array::from_fn(|j| f64::from(world.col(j)[i])));
    let (moments, vectors) = svwc::prop_model::principal(cells);
    let column = |k: usize| Vec3::new(vectors[0][k] as f32, vectors[1][k] as f32, vectors[2][k] as f32).normalize_or_zero();
    (right_handed(Mat3::from_cols(column(0), column(1), column(2))), Vec3::new(moments[0] as f32, moments[1] as f32, moments[2] as f32).max(Vec3::ZERO))
}

/// Unit, mutually orthogonal columns (1e-4): a rotation, or a mirror of one.
fn rigid(a: Mat3) -> bool {
    let g = a.transpose() * a;
    (g - Mat3::IDENTITY).to_cols_array().iter().all(|d| d.abs() < 1e-4)
}

/// The entity's own frame (Skate space, right-handed): its axes made orthonormal (Gram-Schmidt in order, the third
/// negated for a mirror). The frame its mesh's support box is taken in (`proxies`: `shape_orientation`).
pub fn entity_frame(b: &HostBody) -> Mat3 {
    let x = coords::to_skate(b.axes[0]).normalize_or_zero();
    let y = (coords::to_skate(b.axes[1]) - x * x.dot(coords::to_skate(b.axes[1]))).normalize_or_zero();
    Mat3::from_cols(x, y, x.cross(y))
}

/// Test and bench builds: Skate-space triangles `(points, entity tag, surface)` as moving mesh triangles with the edge
/// data the runtime gives a model's mesh (svwc `build_prop_model`, per run of one entity's triangles, in the order
/// given; degenerate ones dropped).
#[cfg(test)]
pub(crate) fn edged(triangles: &[([[f32; 3]; 3], u32, u32)]) -> Vec<DynTri> {
    let mut out = Vec::with_capacity(triangles.len());
    let mut start = 0;
    while start < triangles.len() {
        let tag = triangles[start].1;
        let end = start + triangles[start..].iter().take_while(|t| t.1 == tag).count();
        // the triangles a model keeps (a degenerate one is dropped, as `build_prop_model` drops it)
        let run: Vec<_> = triangles[start..end].iter().filter(|t| svwc::prop_model::usable_triangle(&t.0)).collect();
        let m = svwc::prop_model::build_prop_model(Vec::new(), run.iter().map(|t| (t.0, 0)).collect());
        out.extend(run.iter().zip(&m.mesh).map(|(t, e)| DynTri { v: t.0, tag: t.1, surface: t.2, edge_cos: e.edge_cos, flags: e.flags }));
        start = end;
    }
    out
}

/// High bit marks host entities in triangle tags; static map tags never set it.
pub const DYNAMIC_TAG: u32 = 0x8000_0000;

#[derive(Clone, Copy, Debug)]
pub struct HostBox {
    pub tag: u32,
    pub center: Vec3,
    pub rotation: Quat,
    pub half_extents: Vec3,
}

/// The 12 outward triangles of a box, in Skate space, tagged.
pub fn box_triangles(b: &HostBox) -> [([[f32; 3]; 3], u32); 12] {
    let corner = |sx: f32, sy: f32, sz: f32| {
        let local = Vec3::new(
            sx * b.half_extents.x,
            sy * b.half_extents.y,
            sz * b.half_extents.z,
        );
        coords::to_skate(b.center + b.rotation * local).to_array()
    };
    let tag = b.tag | DYNAMIC_TAG;
    let mut out = [([[0.0; 3]; 3], tag); 12];
    for (i, q) in box_quads().iter().enumerate() {
        let p = q.map(|(x, y, z)| corner(x, y, z));
        out[i * 2] = ([p[0], p[1], p[2]], tag);
        out[i * 2 + 1] = ([p[0], p[2], p[3]], tag);
    }
    out
}

/// A host box as moving mesh triangles (`box_triangles`) with a closed box's edge data (`box_edges`).
pub fn box_mesh(b: &HostBox) -> impl Iterator<Item = DynTri> {
    box_triangles(b).into_iter().zip(box_edges()).map(|((v, tag), &(edge_cos, flags))| DynTri { v, tag, surface: 0, edge_cos, flags })
}

/// The unit box's faces, each quad counterclockwise seen from outside (GTA space).
fn box_quads() -> [[(f32, f32, f32); 4]; 6] {
    [
        [(-1., -1., 1.), (1., -1., 1.), (1., 1., 1.), (-1., 1., 1.)],     // +z
        [(-1., -1., -1.), (-1., 1., -1.), (1., 1., -1.), (1., -1., -1.)], // -z
        [(1., -1., -1.), (1., 1., -1.), (1., 1., 1.), (1., -1., 1.)],     // +x
        [(-1., -1., -1.), (-1., -1., 1.), (-1., 1., 1.), (-1., 1., -1.)], // -x
        [(-1., 1., -1.), (-1., 1., 1.), (1., 1., 1.), (1., 1., -1.)],     // +y
        [(-1., -1., -1.), (1., -1., -1.), (1., -1., 1.), (-1., -1., 1.)], // -y
    ]
}

/// Boxes that are finite, non-degenerate and not absurdly large.
pub fn usable(b: &HostBox) -> bool {
    b.center.is_finite()
        && b.rotation.is_finite()
        && b.half_extents.is_finite()
        && b.half_extents.min_element() > 0.01
        && b.half_extents.max_element() < 40.0
}

#[cfg(test)]
mod tests {
    use super::*;

    use crate::prop_store::{BAKE_FILE, RUNTIME_FILE};
    use svwc::prop_cache::{encode_cache, read_cache, temp_path, write_cache};

    /// A bake file `name` in `dir` holding `models`, opened as the runtime opens a bake (`reload_bake`'s input).
    fn bake_file(dir: &Path, name: &str, models: &[(u32, PropModel)]) -> Arc<PropFile> {
        let path = dir.join(name);
        write_cache(&path, &file(models), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        Arc::new(PropFile::open(&path).unwrap())
    }
    use svwc::prop_model::build_prop_model;
    use std::collections::BTreeMap;
    use std::path::PathBuf;

    /// A fresh, empty directory standing in for `plugins/skate/cache`.
    fn cache_dir(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("skatev-props-{name}-{}-{}", std::process::id(),
            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        std::fs::create_dir_all(&dir).unwrap();
        dir
    }

    /// Ends a test's session: pending writes are made first (so the IO thread's last write cannot race the
    /// directory's removal), then the directory is removed.
    fn close(mut t: Templates, dir: &Path) {
        t.store.sync();
        drop(t);
        std::fs::remove_dir_all(dir).unwrap();
    }

    /// A one-triangle model (the authored side face at x = `x`) of material `material`.
    fn face(x: f32, material: u8) -> PropModel {
        build_prop_model(vec![], vec![([[x, 0., 0.], [x, 1., 0.], [x, 0., 1.]], material)])
    }

    fn file(models: &[(u32, PropModel)]) -> BTreeMap<u32, PropModel> {
        models.iter().cloned().collect()
    }

    fn body(model: u32) -> HostBody {
        let fallback = HostBox { tag: 19, center: Vec3::ZERO, rotation: Quat::IDENTITY, half_extents: Vec3::ONE };
        HostBody { model, position: Vec3::ZERO, axes: [Vec3::X, Vec3::Y, Vec3::Z], fallback, allow_box: true, velocity: None, grab_point: None, mass_kg: 0.0, held: false, no_reply: false, driven: false }
    }

    /// The models in the runtime cache file (None: missing or invalid).
    fn runtime_file(dir: &Path) -> Option<Vec<u32>> {
        let bytes = std::fs::read(dir.join(RUNTIME_FILE)).ok()?;
        read_cache(bytes).ok().map(|c| c.models().collect())
    }

    /// Templates on `dir` with its caches read.
    fn loaded(dir: &Path) -> Templates {
        let mut t = Templates::new(Some(dir));
        t.store.sync();
        t
    }

    /// One tick, then the IO thread drained (its fetches answered), then another tick: what a body looks like once the
    /// models it asked for have arrived. The messages of both ticks.
    fn settle(t: &mut Templates, bodies: &[HostBody]) -> (Geometry, Vec<String>) {
        let (_, mut messages) = t.geometry(bodies);
        t.store.sync();
        let (g, more) = t.geometry(bodies);
        messages.extend(more);
        (g, messages)
    }

    /// `encode_cache` with model `model`'s first blob float set to NaN (its index stays valid).
    fn with_bad_blob(models: &[(u32, PropModel)], model: u32, generator: u32) -> Vec<u8> {
        let mut bytes = encode_cache(&file(models), generator);
        let count = u32::from_le_bytes(bytes[12..16].try_into().unwrap()) as usize;
        let entry = (0..count).map(|i| 16 + 20 * i).find(|&e| u32::from_le_bytes(bytes[e..e + 4].try_into().unwrap()) == model).unwrap();
        let offset = u64::from_le_bytes(bytes[entry + 4..entry + 12].try_into().unwrap()) as usize;
        bytes[offset..offset + 4].copy_from_slice(&f32::NAN.to_le_bytes());
        bytes
    }

    #[test]
    fn a_baked_model_is_fetched_and_its_body_is_its_box_until_it_arrives() {
        // Arrange: a bake with model 1 (one face)
        let dir = cache_dir("lazy-fetch");
        write_cache(&dir.join(BAKE_FILE), &file(&[(1, face(2., 3))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);

        // Act: the tick that meets the model, the IO thread's answer, the next tick
        let (asked, _) = t.geometry(&[body(1)]);
        t.store.sync();
        let (arrived, messages) = t.geometry(&[body(1)]);

        // Assert: the box while the fetch is out, then the baked face
        assert_eq!(asked.triangles.len(), 12, "the fallback box while the model is read");
        assert!(t.model(1).is_some(), "{messages:?}");
        assert_eq!(arrived.triangles.len(), 1);
        assert!(messages.iter().any(|m| m.contains("00000001") && m.contains("(bake)")), "{messages:?}");
        close(t, &dir);
    }

    #[test]
    fn a_corrupt_baked_model_is_a_miss_logged_once_and_a_live_read_replaces_it() {
        // Arrange: a bake with model 5 (its blob corrupt) and model 6
        let dir = cache_dir("bad-blob");
        let bytes = with_bad_blob(&[(5, face(2., 1)), (6, face(4., 1))], 5, crate::prop_store::RUNTIME_GENERATOR);
        std::fs::write(dir.join(BAKE_FILE), bytes).unwrap();
        let mut t = loaded(&dir);

        // Act
        let (first, mut messages) = settle(&mut t, &[body(5), body(6)]);
        let (again, more) = settle(&mut t, &[body(5), body(6)]);
        messages.extend(more);
        let lines: Vec<String> = messages.iter().filter(|m| m.contains("00000005")).cloned().collect();
        t.live(5, face(3., 1), "test live read", &mut messages);

        // Assert: model 5 is its box (no panic), one line says why (then the miss), model 6 is its face; the live read
        // of 5 is used
        assert_eq!((first.triangles.len(), again.triangles.len()), (12 + 1, 12 + 1));
        assert_eq!(lines.len(), 2, "{messages:?}");
        assert!(lines[0].contains("bad record"), "{lines:?}");
        assert_eq!(t.extent(5).map(|(lo, _)| lo.x), Some(3.0));
        assert_eq!(t.extent(6).map(|(lo, _)| lo.x), Some(4.0));
        close(t, &dir);
    }

    #[test]
    fn a_bake_of_another_translation_is_ignored_with_one_line() {
        // Arrange: a bake of model 5 from the previous translation
        let dir = cache_dir("bake-translation");
        let old = crate::prop_store::RUNTIME_GENERATOR - 1;
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(2., 1))]), old).unwrap();
        let log = crate::prop_store::KeptLines::default();
        let mut t = Templates::open(Some(&dir), Arc::default(), None, log.log());
        t.store.sync();

        // Act
        let (g, _) = settle(&mut t, &[body(5)]);
        let messages = log.all();

        // Assert: the line the bake-on-load starts from, and model 5 is not taken from that bake
        let want = format!(
            "prop cache: bake {} is format 2 / translation {old}, want 2 / {}: ignored",
            dir.join(BAKE_FILE).display(),
            crate::prop_store::RUNTIME_GENERATOR
        );
        assert_eq!(messages.iter().filter(|m| m.starts_with("prop cache: bake")).collect::<Vec<_>>(), vec![&want]);
        assert_eq!(g.triangles.len(), 12);
        assert!(t.model(5).is_none());
        close(t, &dir);
    }

    #[test]
    fn a_bake_of_another_format_is_ignored_with_one_line() {
        // Arrange: a format 1 header (the index had no triangle counts)
        let dir = cache_dir("bake-format");
        let mut bytes = encode_cache(&file(&[(5, face(2., 1))]), 3);
        bytes[4..8].copy_from_slice(&1u32.to_le_bytes());
        std::fs::write(dir.join(BAKE_FILE), bytes).unwrap();
        let log = crate::prop_store::KeptLines::default();
        let mut t = Templates::open(Some(&dir), Arc::default(), None, log.log());

        // Act
        t.store.sync();
        let messages = log.all();

        // Assert
        let want = format!("prop cache: bake {} is format 1 / translation 3, want 2 / {}: ignored", dir.join(BAKE_FILE).display(), crate::prop_store::RUNTIME_GENERATOR);
        assert_eq!(messages.iter().filter(|m| m.starts_with("prop cache: bake")).collect::<Vec<_>>(), vec![&want]);
        assert!(!t.store.has(5));
        close(t, &dir);
    }

    #[test]
    fn a_dead_io_thread_drops_the_bake_and_its_fetches() {
        // Arrange: models 1 and 2 baked; 1 also in the runtime cache (x = 9). The IO thread stalls with the fetch of 1
        // and the live read of 2 (waiting for its bake model, to be compared) out, then ends.
        let dir = cache_dir("dead-io");
        write_cache(&dir.join(BAKE_FILE), &file(&[(1, face(2., 1)), (2, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        write_cache(&dir.join(RUNTIME_FILE), &file(&[(1, face(9., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let counts = Arc::new(crate::prop_store::ShapeCounts::default());
        let mut t = Templates::with_counts(Some(&dir), Arc::clone(&counts));
        t.store.sync();
        let release = t.store.stall_and_end();
        t.geometry(&[body(1)]);
        t.live(2, face(5., 1), "test live read", &mut Vec::new());
        assert!(t.fetching.contains(&1) && t.to_compare.contains_key(&2));

        // Act: the IO thread ends; the next ticks
        drop(release);
        t.store.wait_ended();
        let (_, mut messages) = t.geometry(&[body(1), body(2)]);
        let (g, more) = t.geometry(&[body(1), body(2)]);
        messages.extend(more);

        // Assert: no fetch is waited for; model 1 is the runtime cache's, model 2 its live read; the plugin's counts no
        // longer count the bake (1: the runtime cache's face, 2: none cached)
        assert!(t.fetching.is_empty(), "{messages:?}");
        assert!(t.store.bake.index().is_empty());
        assert_eq!(t.extent(1).map(|(lo, _)| lo.x), Some(9.0), "{messages:?}");
        assert_eq!(t.extent(2).map(|(lo, _)| lo.x), Some(5.0), "{messages:?}");
        assert_eq!(g.triangles.len(), 2);
        assert_eq!([1, 2].map(|m| counts.triangles(m)), [1, 0]);
        drop(t);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn an_io_error_is_asked_again_and_a_bad_record_is_a_miss() {
        // Arrange: models 1 and 2 baked (x = 2), 2 also in the runtime cache (x = 9); the next reads fail: 1 with an IO
        // error, 2 with a bad record
        let dir = cache_dir("io-retry");
        write_cache(&dir.join(BAKE_FILE), &file(&[(1, face(2., 1)), (2, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        write_cache(&dir.join(RUNTIME_FILE), &file(&[(2, face(9., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let counts = Arc::new(crate::prop_store::ShapeCounts::default());
        let mut t = Templates::with_counts(Some(&dir), Arc::clone(&counts));
        t.store.sync();
        t.store.fail_next(1, svwc::prop_cache::FetchError::Io("disk".into()));
        t.store.fail_next(2, svwc::prop_cache::FetchError::BadBlob);

        // Act
        let (_, mut messages) = settle(&mut t, &[body(1), body(2)]);
        let (_, more) = settle(&mut t, &[body(1), body(2)]);
        messages.extend(more);

        // Assert: 1 is read again and is the bake's; 2 is a bake miss, the runtime cache's; the plugin still counts 1
        assert_eq!(t.extent(1).map(|(lo, _)| lo.x), Some(2.0), "{messages:?}");
        assert_eq!(t.extent(2).map(|(lo, _)| lo.x), Some(9.0), "{messages:?}");
        assert!(t.store.in_bake(1) && !t.store.in_bake(2));
        assert_eq!(counts.triangles(1), 1);
        assert_eq!(messages.iter().filter(|m| m.contains("00000001") && m.contains("asked again")).count(), 1, "{messages:?}");
        close(t, &dir);
    }

    #[test]
    fn a_failed_read_with_a_live_read_waiting_installs_the_live_read() {
        // Arrange: model 1 baked; its next read fails with an IO error; a live read of it (x = 5) waits for the bake's
        let dir = cache_dir("retry-live");
        write_cache(&dir.join(BAKE_FILE), &file(&[(1, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);
        t.store.fail_next(1, svwc::prop_cache::FetchError::Io("disk".into()));
        t.live(1, face(5., 1), "test live read", &mut Vec::new());

        // Act
        let (g, messages) = settle(&mut t, &[body(1)]);
        t.store.sync();

        // Assert: the live read is the model (not the box), not kept in the runtime cache (the bake has the model)
        assert_eq!(t.extent(1).map(|(lo, _)| lo.x), Some(5.0), "{messages:?}");
        assert_eq!(g.triangles.len(), 1);
        assert!(t.to_compare.is_empty());
        assert_eq!(runtime_file(&dir), None);
        close(t, &dir);
    }

    #[test]
    fn a_bake_that_does_not_load_is_tried_again_and_logged_once() {
        // Arrange: a fast-polling store with no bake
        let dir = cache_dir("bad-reload");
        let log = crate::prop_store::KeptLines::default();
        let mut t = Templates::with_poll(Some(&dir), Arc::default(), std::time::Duration::from_millis(5), log.log());
        t.store.sync();
        // ticks for `for_ms` or until `until`; the runtime log's lines since `from` (a mark taken before the file
        // changed: the IO thread logs on its own clock)
        let ticks = |t: &mut Templates, from: usize, for_ms: u64, until: &dyn Fn(&Templates) -> bool| -> Vec<String> {
            let deadline = std::time::Instant::now() + std::time::Duration::from_millis(for_ms);
            while std::time::Instant::now() < deadline && !until(t) {
                t.geometry(&[]);
                std::thread::sleep(std::time::Duration::from_millis(1));
            }
            log.all().into_iter().skip(from).collect()
        };

        // Act: a file that is not a bake for about 60 polls; then a good bake written through a handle that shares
        // nothing (the IO thread cannot open it) for about 60 polls, and the handle closed (the file's time and size
        // stay those it had while it was held)
        let not_a_bake = log.all().len();
        std::fs::write(dir.join(BAKE_FILE), b"not a bake").unwrap();
        let messages = ticks(&mut t, not_a_bake, 300, &|_| false);
        let rejected = messages.iter().filter(|m| m.contains("rejected")).count();
        let held_from = log.all().len();
        let held = {
            use std::io::Write;
            use std::os::windows::fs::OpenOptionsExt;
            let mut f = std::fs::OpenOptions::new().write(true).truncate(true).share_mode(0).open(dir.join(BAKE_FILE)).unwrap();
            f.write_all(&encode_cache(&file(&[(5, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR)).unwrap();
            f.sync_all().unwrap();
            f
        };
        let while_held = ticks(&mut t, held_from, 300, &|_| false);
        let loaded_while_held = t.store.in_bake(5);
        drop(held);
        let released = log.all().len();
        let messages: Vec<String> = messages.into_iter().chain(ticks(&mut t, released, 5000, &|t| t.store.in_bake(5))).collect();

        // Assert: each file is logged once (tried again silently); the held one loads once it can be opened
        assert_eq!(rejected, 1, "{messages:?}");
        assert!(!loaded_while_held);
        assert_eq!(while_held.iter().filter(|m| m.contains("unreadable")).count(), 1, "{while_held:?}");
        assert!(t.store.in_bake(5), "{messages:?}");
        close(t, &dir);
    }

    #[test]
    fn a_new_bake_on_disk_is_swapped_in_and_installed_models_stay_until_theirs_arrive() {
        // Arrange: model 5 installed from the bake (x = 2)
        let dir = cache_dir("disk-swap");
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);
        settle(&mut t, &[body(5)]);
        assert_eq!(t.extent(5).map(|(lo, _)| lo.x), Some(2.0));

        // Act: a new bake renamed over the open one (5 at x = 3, and 6); ticks until the IO thread's poll swaps it in
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(3., 1)), (6, face(3., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let deadline = std::time::Instant::now() + 2 * crate::prop_store::BAKE_POLL;
        let mut boxes = 0;
        while std::time::Instant::now() < deadline && t.extent(5).map(|(lo, _)| lo.x) != Some(3.0) {
            let (g, _) = t.geometry(&[body(5)]);
            boxes += usize::from(g.triangles.len() != 1);
            std::thread::sleep(std::time::Duration::from_millis(5));
        }

        // Assert: the new model, and never the box in between
        assert_eq!(t.extent(5).map(|(lo, _)| lo.x), Some(3.0));
        assert_eq!(boxes, 0);
        assert!(t.store.in_bake(6));
        close(t, &dir);
    }

    #[test]
    fn a_live_read_before_the_bake_loads_is_compared_once_it_does() {
        // Arrange: the bake has model 5 at x = 2; the caches are not read yet
        let dir = cache_dir("early-live");
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = Templates::new(Some(&dir));
        let mut messages = Vec::new();

        // Act: model 5 read live at x = 3 before the caches arrive, then the caches and the bake's model
        t.live(5, face(3., 1), "test live read", &mut messages);
        t.store.sync();
        let (_, more) = settle(&mut t, &[]);
        messages.extend(more);
        let (_, later) = settle(&mut t, &[body(5)]);

        // Assert: one comparison line, and the bake's model is the one installed
        let lines: Vec<&String> = messages.iter().chain(&later).filter(|m| m.contains("differs from the bake")).collect();
        assert_eq!(lines.len(), 1, "{messages:?} {later:?}");
        assert!(lines[0].contains("first at mesh triangle 0 vertex 0 (2.0000, 0.0000, 0.0000) / (3.0000, 0.0000, 0.0000)"), "{}", lines[0]);
        assert_eq!(t.extent(5).map(|(lo, _)| lo.x), Some(2.0));
        close(t, &dir);
    }

    #[test]
    fn a_live_read_is_not_compared_with_the_bake_while_comparisons_are_off() {
        // Arrange: the bake has model 5 at x = 2, installed; comparisons off (the verbose log is off)
        let dir = cache_dir("compare-off");
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = Templates::new(Some(&dir));
        t.store.sync();
        settle(&mut t, &[]);
        settle(&mut t, &[body(5)]);
        t.compare_live_reads = false;
        let mut messages = Vec::new();

        // Act: model 5 read live at x = 3
        t.live(5, face(3., 1), "test live read", &mut messages);
        let (_, later) = settle(&mut t, &[body(5)]);

        // Assert: no comparison line, the bake's model stays installed
        assert!(!messages.iter().chain(&later).any(|m| m.contains("differs from the bake")), "{messages:?} {later:?}");
        assert_eq!(t.extent(5).map(|(lo, _)| lo.x), Some(2.0));
        close(t, &dir);
    }

    #[test]
    fn the_plugin_sees_the_triangle_counts_of_baked_and_cached_models() {
        // Arrange: model 5 baked (one face), model 6 in the runtime cache (a sphere: 32), model 7 baked with a bad blob
        let dir = cache_dir("counts");
        let ball = build_prop_model(vec![(Primitive::Sphere { c: [0.0; 3], r: 0.5 }, 1)], vec![]);
        std::fs::write(dir.join(BAKE_FILE), with_bad_blob(&[(5, face(2., 1)), (7, face(2., 1))], 7, crate::prop_store::RUNTIME_GENERATOR)).unwrap();
        write_cache(&dir.join(RUNTIME_FILE), &file(&[(6, ball)]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let counts = Arc::new(crate::prop_store::ShapeCounts::default());
        let mut t = Templates::with_counts(Some(&dir), Arc::clone(&counts));
        assert_eq!(counts.triangles(5), 0, "nothing before the caches are read");
        t.store.sync();

        // Act
        let before = [5, 6, 7, 8].map(|m| counts.triangles(m));
        settle(&mut t, &[body(7)]);
        let after = counts.triangles(7);

        // Assert: counted before any model is read; a bad blob counts nothing once it is found
        assert_eq!(before, [1, 32, 1, 0]);
        assert_eq!(after, 0);
        close(t, &dir);
    }

    #[test]
    fn an_instance_model_is_installed_but_not_kept_in_the_disk_caches() {
        let dir = cache_dir("instance");
        let mut t = loaded(&dir);
        let mut messages = Vec::new();

        t.instance(0x1234_5679, 7, face(2., 0), (1, 2), &mut messages);
        t.store.sync();
        let after_instance = runtime_file(&dir);
        // control: a live read of another model is written, so the file check can see a write
        t.live(9, face(1., 1), "test live read", &mut messages);
        t.store.sync();
        let after_live_read = runtime_file(&dir);

        assert!(t.model(0x1234_5679).is_some(), "{messages:?}");
        assert_eq!(after_instance, None, "nothing written for the key");
        assert_eq!(after_live_read, Some(vec![9]));
        close(t, &dir);
    }

    #[test]
    fn cached_model_wins_over_box_and_follows_entity_transform() {
        // Arrange: a bake with model 1, one authored face of material 3.
        let dir = cache_dir("transform");
        write_cache(&dir.join(BAKE_FILE), &file(&[(1, face(2., 3))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut models = loaded(&dir);
        let mut body = body(1);

        // Act
        let (first, messages) = settle(&mut models, &[body.clone()]);
        body.position = Vec3::new(10., 20., 30.);
        let (moved, again) = models.geometry(&[body.clone()]);

        // Assert
        assert_eq!(first.triangles[0].surface, crate::materials::surface(3).packed());
        assert_eq!(first.triangles[0].tag, 19 | DYNAMIC_TAG);
        assert_eq!(first.triangles.len(), 1, "a model's opening must not be filled by its fallback box");
        assert_eq!(messages.iter().filter(|m| m.contains("00000001")).count(), 1);
        assert_eq!(moved.triangles.len(), 1, "model data is cached independently of moving instances");
        assert!(again.is_empty());
        assert_eq!(moved.triangles[0].v[0], [12., 30., -20.]);
        close(models, &dir);
    }

    #[test]
    fn missing_model_needs_box_permission() {
        let mut models = Templates::new(None);
        let mut body = body(2);
        body.allow_box = false;

        let refused = models.geometry(&[body.clone()]).0;
        body.allow_box = true;
        let boxed = models.geometry(&[body]).0;

        assert!(refused.triangles.is_empty() && refused.volumes.is_empty());
        assert_eq!(boxed.triangles.len(), 12, "missing models need explicit fallback permission");
        assert!(models.geometry(&[]).0.triangles.is_empty(), "removed entities leave no geometry");
    }

    #[test]
    fn bake_wins_over_runtime_cache() {
        // Arrange: model 5 in both files, at x = 2 in the bake and x = 9 in the runtime cache.
        let dir = cache_dir("precedence");
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        write_cache(&dir.join(RUNTIME_FILE), &file(&[(5, face(9., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);

        // Act
        settle(&mut t, &[body(5)]);

        // Assert
        assert_eq!(t.extent(5).map(|(lo, _)| lo.x), Some(2.0));
        close(t, &dir);
    }

    #[test]
    fn runtime_cache_model_is_used_when_the_bake_lacks_it() {
        let dir = cache_dir("runtime-hit");
        write_cache(&dir.join(RUNTIME_FILE), &file(&[(6, face(4., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);

        let (tris, _) = t.geometry(&[body(6)]);

        assert_eq!((tris.triangles.len(), t.extent(6).map(|(lo, _)| lo.x)), (1, Some(4.0)));
        close(t, &dir);
    }

    #[test]
    fn corrupt_cache_is_rebuilt() {
        // Arrange: a runtime cache cut one byte short.
        let dir = cache_dir("corrupt");
        let bytes = encode_cache(&file(&[(5, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR);
        std::fs::write(dir.join(RUNTIME_FILE), &bytes[..bytes.len() - 1]).unwrap();
        let mut t = loaded(&dir);
        let (before, _) = t.geometry(&[body(5)]);

        // Act: the next live read of the model.
        t.live(5, face(3., 1), "test live read", &mut Vec::new());
        t.store.sync();

        // Assert: nothing came from the bad file (the box), and a fresh, valid cache holds the live read.
        assert!(t.store.runtime.is_empty());
        assert_eq!(before.triangles.len(), 12);
        assert_eq!(runtime_file(&dir), Some(vec![5]));
        close(t, &dir);
    }

    #[test]
    fn version_mismatch_is_rebuilt() {
        // Arrange: a runtime cache with format_version 0.
        let dir = cache_dir("version");
        let mut bytes = encode_cache(&file(&[(5, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR);
        bytes[4..8].copy_from_slice(&0u32.to_le_bytes());
        std::fs::write(dir.join(RUNTIME_FILE), &bytes).unwrap();
        let mut t = loaded(&dir);
        let (before, _) = t.geometry(&[body(5)]);

        // Act
        t.live(5, face(3., 1), "test live read", &mut Vec::new());
        t.store.sync();

        // Assert: treated as missing, then rewritten in this format.
        assert_eq!(before.triangles.len(), 12);
        assert_eq!(runtime_file(&dir), Some(vec![5]));
        close(t, &dir);
    }

    #[test]
    fn missing_model_logged_once() {
        let dir = cache_dir("missing");
        let mut t = loaded(&dir);

        let (_, first) = t.geometry(&[body(9)]);
        let (_, second) = t.geometry(&[body(9)]);

        let lines = first.iter().chain(&second).filter(|m| m.contains("00000009")).count();
        assert_eq!(lines, 1, "{first:?} {second:?}");
        close(t, &dir);
    }

    #[test]
    fn live_read_is_kept_in_the_runtime_cache() {
        let dir = cache_dir("live");
        let mut t = loaded(&dir);

        t.live(7, face(1., 1), "test live read", &mut Vec::new());
        t.store.sync();

        assert_eq!(runtime_file(&dir), Some(vec![7]));
        assert!(t.model(7).is_some());
        close(t, &dir);
    }

    #[test]
    fn live_read_does_not_replace_a_cached_model() {
        // Arrange: the bake has model 5 at x = 2.
        let dir = cache_dir("live-cached");
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);

        // Act: a live read of it at x = 3, then the lookup.
        t.live(5, face(3., 1), "test live read", &mut Vec::new());
        settle(&mut t, &[body(5)]);
        t.store.sync();

        // Assert
        assert_eq!(t.extent(5).map(|(lo, _)| lo.x), Some(2.0));
        assert_eq!(runtime_file(&dir), None, "nothing new to keep");
        close(t, &dir);
    }

    #[test]
    fn leftover_runtime_temp_file_is_deleted_at_start() {
        let dir = cache_dir("leftover");
        let leftover = temp_path(&dir.join(RUNTIME_FILE));
        std::fs::write(&leftover, b"cut short").unwrap();

        let t = loaded(&dir);

        assert!(!leftover.exists());
        close(t, &dir);
    }

    #[test]
    fn runtime_never_writes_the_bake_file() {
        let dir = cache_dir("one-writer");
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let bake = std::fs::read(dir.join(BAKE_FILE)).unwrap();
        let mut t = loaded(&dir);

        t.live(8, face(1., 1), "test live read", &mut Vec::new());
        t.reload_bake(Arc::new(PropFile::open(&dir.join(BAKE_FILE)).unwrap()));
        t.store.sync();
        drop(t);

        assert_eq!(std::fs::read(dir.join(BAKE_FILE)).unwrap(), bake);
        assert!(!temp_path(&dir.join(BAKE_FILE)).exists());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn rewrite_drops_models_the_bake_covers() {
        // Arrange: models 5 and 6 in the runtime cache; the bake has 5.
        let dir = cache_dir("drop-covered");
        write_cache(&dir.join(RUNTIME_FILE), &file(&[(5, face(2., 1)), (6, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);

        // Act: a new live read makes the runtime cache rewrite.
        t.live(7, face(1., 1), "test live read", &mut Vec::new());
        t.store.sync();

        // Assert
        assert_eq!(runtime_file(&dir), Some(vec![6, 7]));
        close(t, &dir);
    }

    #[test]
    fn reload_bake_rewrites_the_runtime_cache_without_its_models() {
        // Arrange: models 5 and 6 in the runtime cache, no bake.
        let dir = cache_dir("reload-rewrite");
        write_cache(&dir.join(RUNTIME_FILE), &file(&[(5, face(2., 1)), (6, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);

        // Act: a new bake with model 5, and no new live read.
        t.reload_bake(bake_file(&dir, "new.svpm", &[(5, face(2., 1))]));
        t.store.sync();

        // Assert
        assert_eq!(runtime_file(&dir), Some(vec![6]));
        close(t, &dir);
    }

    #[test]
    fn reload_before_the_caches_arrive_keeps_the_new_bake() {
        // Arrange: the bake on disk has model 5 at x = 9; the caches have not been polled yet.
        let dir = cache_dir("reload-early");
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(9., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = Templates::new(Some(&dir));
        t.standoff = 0.0;

        // Act: a new bake with model 5 at x = 2 before the disk caches arrive.
        t.reload_bake(bake_file(&dir, "new.svpm", &[(5, face(2., 1))]));
        t.store.sync();
        settle(&mut t, &[body(5)]);

        // Assert
        assert_eq!(t.extent(5).map(|(lo, _)| lo.x), Some(2.0));
        close(t, &dir);
    }

    #[test]
    fn dropping_templates_waits_for_the_final_write() {
        // Arrange
        let dir = cache_dir("drop-waits");
        let mut t = loaded(&dir);
        t.live(7, face(1., 1), "test live read", &mut Vec::new());

        // Act
        drop(t);

        // Assert: written when drop returns (no wait in the test).
        assert_eq!(runtime_file(&dir), Some(vec![7]));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    /// The triangles the engine holds for `m` installed on an identity body: its mesh and its volumes' probe triangles.
    fn engine_triangles(m: &PropModel) -> usize {
        let b = body(1);
        let mut probe = Vec::new();
        for (p, _) in &m.prims {
            skate_core::physics::board_world::probe_triangles(b.volume(p, 0).unwrap().primitive, &mut probe);
        }
        m.mesh.len() + probe.len()
    }

    #[test]
    fn triangle_count_matches_the_engine() {
        // Arrange: one primitive of each kind (the cylinder is a rounded box) and two mesh triangles.
        use svwc::prop_model::{box_corners, capsule, cylinder, sphere};
        let prims: Vec<Primitive> = [
            sphere([0., 0., 0.], 1.),
            capsule([0., 0., 0.], [0., 0., 2.], 0.5),
            box_corners([[-1., -1., -1.], [1., 1., -1.], [1., -1., 1.], [-1., 1., 1.]]),
            cylinder([0., 0., 0.], [0., 0., 1.], 0.5),
        ]
        .into_iter()
        .map(|p| p.unwrap())
        .collect();
        let mesh = vec![([[0., 0., 0.], [1., 0., 0.], [0., 1., 0.]], 0), ([[0., 0., 1.], [1., 0., 1.], [0., 1., 1.]], 0)];
        let built = svwc::prop_model::build_prop_model(prims.iter().map(|&p| (p, 0)).collect(), mesh.clone());

        // Act
        let n = triangle_count(&prims, mesh.len());

        // Assert: and the counts the cache index stores (svwc) are the engine's
        assert_eq!(n, engine_triangles(&built));
        use skate_core::physics::board_world::{PROBE_BOX_TRIANGLES, PROBE_CAPSULE_TRIANGLES, PROBE_SPHERE_TRIANGLES};
        use svwc::prop_model::{BOX_TRIANGLES, CAPSULE_TRIANGLES, SPHERE_TRIANGLES};
        assert_eq!((SPHERE_TRIANGLES, CAPSULE_TRIANGLES, BOX_TRIANGLES), (PROBE_SPHERE_TRIANGLES, PROBE_CAPSULE_TRIANGLES, PROBE_BOX_TRIANGLES));
        assert_eq!(built.triangle_count(), n);
    }

    #[test]
    fn a_live_read_that_differs_from_the_bake_is_logged_once_per_model() {
        // Arrange: the bake has model 5 at x = 2 and model 6 at x = 4
        let dir = cache_dir("mismatch");
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(2., 1)), (6, face(4., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);
        let mut messages = Vec::new();

        // Act: model 5 read live at x = 3 (twice), model 6 read live as baked, then the bake's models arrive
        t.live(5, face(3., 1), "test live read", &mut messages);
        t.live(5, face(3., 1), "test live read", &mut messages);
        t.live(6, face(4., 1), "test live read", &mut messages);
        messages.extend(settle(&mut t, &[]).1);
        t.live(5, face(3., 1), "test live read", &mut messages);

        // Assert: one line, for model 5, with what differs; the bake stays installed-from (nothing kept)
        let lines: Vec<&String> = messages.iter().filter(|m| m.contains("differs")).collect();
        assert_eq!(lines.len(), 1, "{messages:?}");
        assert_eq!(t.extent(5).map(|(lo, _)| lo.x), Some(2.0));
        let line = lines[0];
        assert!(line.contains("00000005") && line.contains("differs from the bake"), "{line}");
        assert!(line.contains("first at mesh triangle 0 vertex 0 (2.0000, 0.0000, 0.0000) / (3.0000, 0.0000, 0.0000) (1.0000 apart)"), "{line}");
        close(t, &dir);
    }

    #[test]
    fn the_first_difference_names_the_field_and_both_values() {
        use svwc::prop_model::Primitive;
        // Arrange: a model with a box, a sphere and a face; each case changes one field of a copy
        let ball = |r: f32, material: u8| (Primitive::Sphere { c: [0.0, 0.0, 2.0], r }, material);
        let cube = (Primitive::Box { c: [0.0; 3], basis: [[1., 0., 0.], [0., 1., 0.], [0., 0., 1.]], half: [0.5; 3], r: 0.0 }, 9);
        let tri = |x: f32, material: u8| ([[x, 0., 0.], [x, 1., 0.], [x, 0., 1.]], material);
        let bake = build_prop_model(vec![cube, ball(0.5, 12)], vec![tri(2., 1)]);
        let changed = |f: &dyn Fn(&mut PropModel)| {
            let mut m = bake.clone();
            f(&mut m);
            first_difference(&bake, &m)
        };

        // Act / Assert: the same model, and the same within float noise, have no difference
        assert_eq!(first_difference(&bake, &bake), None);
        assert_eq!(changed(&|m| m.mesh[0].v[1][2] += 1e-5), None);
        assert_eq!(changed(&|m| m.inertia_unit[0] *= 1.0 + 1e-6), None);
        // just past the tolerances: 2 mm on a vertex, 2 % on a small prop's inertia, 5e-4 on an edge cosine
        let past: Vec<(Option<String>, &str)> = vec![
            (changed(&|m| m.mesh[0].v[1][2] += 0.002), "mesh triangle 0 vertex 1 "),
            (changed(&|m| m.inertia_unit[1] *= 1.02), "inertia per kg "),
        ];
        let past: Vec<(Option<String>, &str)> = past.into_iter().chain([(changed(&|m| m.mesh[0].edge_cos[0] -= 5e-4), "mesh triangle 0 edge cosines ")]).collect();
        // and 2 % on a 10 cm ball's inertia (about 0.001 m² per kg)
        let pebble = build_prop_model(vec![ball(0.05, 12)], vec![]);
        let mut drifted = pebble.clone();
        drifted.inertia_unit[0] *= 1.02;
        let past: Vec<(Option<String>, &str)> = past.into_iter().chain([(first_difference(&pebble, &drifted), "inertia per kg ")]).collect();
        let missed: Vec<String> = past.into_iter().map(|(got, want)| (got.unwrap_or_default(), want)).filter(|(got, want)| !got.starts_with(want)).map(|(got, want)| format!("{got:?} does not start with {want:?}")).collect();
        assert!(missed.is_empty(), "{missed:#?}");
        // the counts, then each primitive, then each triangle, then the model's own fields
        let cases: Vec<(Option<String>, String)> = vec![
            (first_difference(&bake, &build_prop_model(vec![cube], vec![tri(2., 1)])), "primitives 2 / 1".into()),
            (first_difference(&bake, &build_prop_model(vec![cube, ball(0.5, 12)], vec![])), "mesh triangles 1 / 0".into()),
            (first_difference(&bake, &build_prop_model(vec![cube, ball(0.5, 40)], vec![tri(2., 1)])), "primitive 1 (sphere) material 12 / 40".into()),
            (first_difference(&bake, &build_prop_model(vec![cube, ball(0.6, 12)], vec![tri(2., 1)])), "primitive 1 (sphere) r 0.5000 / 0.6000".into()),
            (first_difference(&bake, &build_prop_model(vec![ball(0.5, 9), ball(0.5, 12)], vec![tri(2., 1)])), "primitive 0 kind box / sphere".into()),
            (first_difference(&bake, &build_prop_model(vec![cube, ball(0.5, 12)], vec![tri(2., 7)])), "mesh triangle 0 material 1 / 7".into()),
            (changed(&|m| m.mesh[0].v[2] = [2.0, 0.0, 1.5]), "mesh triangle 0 vertex 2 (2.0000, 0.0000, 1.0000) / (2.0000, 0.0000, 1.5000)".into()),
            (changed(&|m| m.mesh[0].edge_cos[1] = 0.25), format!("mesh triangle 0 edge cosines {} / ", floats_text(&bake.mesh[0].edge_cos))),
            (changed(&|m| m.mesh[0].flags ^= 0x10), format!("mesh triangle 0 flags {:#06x} / {:#06x}", bake.mesh[0].flags, bake.mesh[0].flags ^ 0x10)),
            (changed(&|m| m.lo[2] = -1.0), format!("lo {} / ", floats_text(&bake.lo))),
            (changed(&|m| m.hi[0] = 9.0), format!("hi {} / ", floats_text(&bake.hi))),
            (changed(&|m| m.com[1] = 0.5), format!("com {} / ", floats_text(&bake.com))),
            (changed(&|m| m.inertia_unit[2] *= 1.5), format!("inertia per kg {} / ", floats_text(&bake.inertia_unit))),
            (changed(&|m| m.principal_axes = [[0., 1., 0.], [-1., 0., 0.], [0., 0., 1.]]), "principal axis 0 ".into()),
        ];
        for (got, want) in cases {
            let got = got.unwrap_or_default();
            assert!(got.starts_with(&want), "{got:?} does not start with {want:?}");
        }
        // a float difference says how far apart the values are
        let moved = changed(&|m| m.mesh[0].v[2] = [2.0, 0.0, 1.5]).unwrap();
        assert!(moved.ends_with("(0.5000 apart)"), "{moved}");
    }

    #[test]
    fn a_live_read_within_float_noise_of_the_bake_is_not_logged() {
        // Arrange: the bake has model 5 at x = 2; the live read is the same face 10 µm off (an f32 round trip through
        // the object's pose at map coordinates)
        let dir = cache_dir("noise");
        write_cache(&dir.join(BAKE_FILE), &file(&[(5, face(2., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);
        let mut messages = Vec::new();

        // Act
        t.live(5, face(2.00001, 1), "test live read", &mut messages);
        messages.extend(settle(&mut t, &[]).1);

        // Assert
        assert!(!messages.iter().any(|m| m.contains("differs")), "{messages:?}");
        close(t, &dir);
    }

    #[test]
    fn reload_bake_wins_over_an_installed_model() {
        // Arrange: model 5 installed from the runtime cache (x = 9).
        let dir = cache_dir("reload");
        write_cache(&dir.join(RUNTIME_FILE), &file(&[(5, face(9., 1))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);
        t.geometry(&[body(5)]);

        // Act: a new bake with model 5 at x = 2.
        t.reload_bake(bake_file(&dir, "new.svpm", &[(5, face(2., 1))]));
        settle(&mut t, &[body(5)]);

        // Assert
        assert_eq!(t.extent(5).map(|(lo, _)| lo.x), Some(2.0));
        close(t, &dir);
    }

    /// Waits up to 5 s for the runtime cache file to hold `want`.
    fn wait_for(dir: &Path, want: &[u32]) -> bool {
        let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
        while std::time::Instant::now() < deadline {
            if runtime_file(dir).as_deref() == Some(want) {
                return true;
            }
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        false
    }

    #[test]
    fn runtime_cache_is_rewritten_at_most_once_per_gap() {
        // Arrange: the first live read is written at once.
        let dir = cache_dir("gap");
        let mut t = loaded(&dir);
        t.live(7, face(1., 1), "test live read", &mut Vec::new());
        assert!(wait_for(&dir, &[7]));

        // Act: a second one within the gap, then the end of the session.
        t.live(8, face(1., 1), "test live read", &mut Vec::new());
        std::thread::sleep(std::time::Duration::from_millis(300));
        let within_the_gap = runtime_file(&dir);
        drop(t);
        let written_at_the_end = wait_for(&dir, &[7, 8]);

        // Assert: still the first write; the second waits for the gap (or the end of the session).
        assert_eq!(within_the_gap, Some(vec![7]));
        assert!(written_at_the_end, "dropping Templates writes what is pending");
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn exact_bounds_preserve_gaps_and_full_affine_transform() {
        let fallback = HostBox { tag: 0x21234567, center: Vec3::ZERO, rotation: Quat::IDENTITY, half_extents: Vec3::ONE };
        let body = HostBody { model: 1, position: Vec3::new(10.,20.,30.), axes: [Vec3::Y*2., -Vec3::X, Vec3::Z], fallback, allow_box: true, velocity: None, grab_point: None, mass_kg: 0.0, held: false, no_reply: false, driven: false };
        let (points, tag) = body.transform(&[[2.,0.,0.], [2.,1.,0.], [2.,0.,1.]]);
        assert_eq!(tag, 0xA1234567);
        assert_eq!(points, [[10.,30.,-24.], [9.,30.,-24.], [10.,31.,-24.]]);
        // Geometry stays the authored side face; no bounding-box face fills the opening at local x=0.
        assert!(points.iter().all(|p| p[2] == -24.));
    }

    #[test]
    fn grab_line_spans_template_width_at_bone_height_behind_the_body_and_skips_non_vehicles() {
        let mut t = Templates::new(None);
        t.standoff = 0.0;
        t.extents.insert(7, (Vec3::new(-1.0, -2.5, -0.6), Vec3::new(1.0, 2.5, 0.8)));
        let fallback = HostBox { tag: 0x0000_0042, center: Vec3::ZERO, rotation: Quat::IDENTITY, half_extents: Vec3::ONE };
        let body = HostBody { model: 7, position: Vec3::new(10.0, 20.0, 1.0), axes: [Vec3::X, Vec3::Y, Vec3::Z], fallback,
            allow_box: false, velocity: Some((Vec3::new(0.0, 5.0, 0.0), Vec3::ZERO)), grab_point: Some(Vec3::new(10.2, 17.6, 0.7)), mass_kg: 0.0, held: false, no_reply: false, driven: false };
        let lines = t.grab_lines(&[body.clone()]);
        assert_eq!(lines.len(), 1);
        let l = &lines[0];
        assert_eq!(l.tag, 0x42 | DYNAMIC_TAG);
        assert_eq!(l.points[0][0], -1.0);
        assert_eq!(l.points[1][0], 1.0);
        // The bone is 0.1 m inside the body's rear (-2.5): the line is on the rear.
        assert!((l.points[0][1] + 2.5).abs() < 1e-5 && (l.points[0][2] + 0.3).abs() < 1e-5);
        assert_eq!(l.approach, [0.0, -1.0, 0.0, 0.0]);
        // A standoff moves the wall straight back, clear of the bodywork.
        t.standoff = 0.3;
        assert!((t.grab_lines(&[body.clone()])[0].points[1][1] + 2.8).abs() < 1e-5);
        t.standoff = 0.0;
        assert_eq!(l.frame[3], [10.0, 1.0, -20.0, 0.0]);
        assert_eq!(l.velocity, [0.0, 0.0, -5.0, 0.0]);
        let mut ped = body.clone();
        ped.fallback.tag = 1 << 28 | 0x42;
        assert!(t.grab_lines(&[ped]).is_empty());
        // No bone: a line at NO_BONE_HEIGHT above the underside (-0.6 + 0.6).
        let mut no_bone = body.clone();
        no_bone.grab_point = None;
        let l = &t.grab_lines(&[no_bone.clone()])[0];
        assert!((l.points[0][2] - 0.0).abs() < 1e-5 && (l.points[0][1] + 2.5).abs() < 1e-5);
        // No template either: the host box (here 1 x 2.5 x 0.7 half extents, centred 0.1 up) stands in.
        let mut boxed = no_bone;
        boxed.model = 99;
        boxed.fallback.center = Vec3::new(10.0, 20.0, 1.1);
        boxed.fallback.half_extents = Vec3::new(1.0, 2.5, 0.7);
        let l = &t.grab_lines(&[boxed])[0];
        assert!((l.points[0][0] + 1.0).abs() < 1e-5 && (l.points[1][0] - 1.0).abs() < 1e-5);
        assert!((l.points[0][1] + 2.5).abs() < 1e-5 && l.points[0][2].abs() < 1e-5);
    }

    #[test]
    fn dynamic_body_abi_is_stable_and_rejects_singular_transforms() {
        assert_eq!(std::mem::size_of::<crate::SvDynamicBody>(), 152);
        assert!(HostBody::from_abi(&crate::SvDynamicBody::default()).is_none());
        let axis = |x, y, z| crate::SvVec3 { x, y, z };
        let mut b = crate::SvDynamicBody {
            size: 152,
            right: axis(1.0, 0.0, 0.0),
            forward: axis(0.0, 1.0, 0.0),
            up: axis(0.0, 0.0, 1.0),
            linear_velocity: axis(3.0, 0.0, 0.0),
            angular_velocity: axis(0.0, 0.0, 1.0),
            ..Default::default()
        };
        b.fallback.rotation.w = 1.0;
        b.grab_point = axis(0.0, -2.0, 0.5);
        assert_eq!(HostBody::from_abi(&b).unwrap().velocity, Some((Vec3::new(3.0, 0.0, 0.0), Vec3::Z)));
        assert_eq!(HostBody::from_abi(&b).unwrap().grab_point, None, "no grab line without its flag");
        b.grab_flags = 1;
        assert_eq!(HostBody::from_abi(&b).unwrap().grab_point, Some(Vec3::new(0.0, -2.0, 0.5)));
        b.linear_velocity.x = f32::NAN;
        assert_eq!(HostBody::from_abi(&b).unwrap().velocity, None, "non-finite samples are dropped");
    }

    fn mass_body(mass_kg: f32, held: bool) -> HostBody {
        let fallback = HostBox { tag: 9, center: Vec3::new(5.0, 6.0, 1.0), rotation: Quat::IDENTITY, half_extents: Vec3::new(1.0, 2.0, 0.5) };
        HostBody { model: 0xeb70965f, position: Vec3::new(5.0, 6.0, 0.3), axes: [Vec3::X, Vec3::Y, Vec3::Z], fallback,
            allow_box: true, velocity: Some((Vec3::new(0.0, 8.0, 0.0), Vec3::new(0.0, 0.0, 0.5))), grab_point: None,
            mass_kg, held, no_reply: false, driven: false }
    }

    fn bare_templates() -> Templates {
        let mut t = Templates::new(None);
        t.standoff = 0.0;
        t
    }

    #[test]
    fn body_mass_sets_inverse_mass() {
        let t = bare_templates();
        let body = mass_body(12.0, false);
        let mut ped = body.clone();
        ped.fallback.tag = 1 << 28 | 3;

        let p = t.proxies(&[body]);
        let ped_proxies = t.proxies(&[ped]);

        assert_eq!(p.len(), 1);
        assert_eq!(p[0].inverse_mass, 1.0 / 12.0);
        let box_inertia_about_x = 12.0 / 3.0 * (4.0 + 0.25);
        assert!((1.0 / p[0].inverse_inertia[0] - box_inertia_about_x).abs() < 1e-2 * box_inertia_about_x);
        // GTA velocity (0, 8, 0) is Skate (0, 0, -8); spin about GTA z is about Skate y.
        assert_eq!(p[0].linear_velocity, [0.0, 0.0, -8.0]);
        assert_eq!(p[0].angular_velocity, [0.0, 0.5, 0.0]);
        assert!(ped_proxies.is_empty(), "peds never become proxies");
    }

    #[test]
    fn held_body_is_kinematic() {
        let p = bare_templates().proxies(&[mass_body(300.0, true)]);
        assert_eq!(p[0].inverse_mass, 0.0);
        assert_eq!(p[0].inverse_inertia, [0.0; 3]);
    }

    #[test]
    fn zero_mass_body_is_kinematic() {
        let t = bare_templates();
        // a subnormal mass (1e-40) has no finite inverse: kinematic, not an infinite inverse mass
        for kg in [0.0, -1.0, f32::NAN, f32::INFINITY, 1e-40, f32::MIN_POSITIVE / 4.0] {
            let p = t.proxies(&[mass_body(kg, false)]);
            assert_eq!(p[0].inverse_mass, 0.0, "mass {kg}");
            assert_eq!(p[0].inverse_inertia, [0.0; 3], "mass {kg}");
            assert!(p[0].inverse_mass.is_finite() && p[0].inverse_inertia.iter().all(|x| x.is_finite()));
        }
    }

    #[test]
    fn no_reply_body_keeps_its_mass_and_reaches_the_solve_as_no_reply() {
        let mut body = mass_body(10.0, false);
        body.no_reply = true;

        let p = bare_templates().proxies(&[body]);

        assert!(p[0].no_reply);
        assert_eq!(p[0].inverse_mass, 1.0 / 10.0);
    }

    #[test]
    fn abi_carries_mass_and_flags() {
        let axis = |x, y, z| crate::SvVec3 { x, y, z };
        let mut held = crate::SvDynamicBody { right: axis(1.0, 0.0, 0.0), forward: axis(0.0, 1.0, 0.0), up: axis(0.0, 0.0, 1.0), mass_kg: 42.0, body_flags: crate::SV_BODY_HELD, ..Default::default() };
        held.fallback.rotation.w = 1.0;
        let no_reply = crate::SvDynamicBody { body_flags: crate::SV_BODY_NO_REPLY, ..held };

        let (held, no_reply) = (HostBody::from_abi(&held).unwrap(), HostBody::from_abi(&no_reply).unwrap());

        assert_eq!((held.mass_kg, held.held, held.no_reply), (42.0, true, false));
        assert_eq!((no_reply.held, no_reply.no_reply), (false, true));
    }

    #[test]
    fn a_vehicle_someone_drives_reaches_the_solve_as_driven() {
        // Arrange
        let axis = |x, y, z| crate::SvVec3 { x, y, z };
        let mut abi = crate::SvDynamicBody { right: axis(1.0, 0.0, 0.0), forward: axis(0.0, 1.0, 0.0), up: axis(0.0, 0.0, 1.0), mass_kg: 1530.0, body_flags: crate::SV_BODY_DRIVEN, ..Default::default() };
        abi.fallback.rotation.w = 1.0;

        // Act
        let body = HostBody::from_abi(&abi).unwrap();
        let p = bare_templates().proxies(std::slice::from_ref(&body));

        // Assert
        assert!(body.driven && !body.held && !body.no_reply);
        assert!(p[0].driven);
    }

    #[test]
    fn box_faces_point_outward_in_skate_space() {
        let b = HostBox {
            tag: 7,
            center: Vec3::new(10.0, -20.0, 3.0),
            rotation: Quat::from_rotation_z(0.6),
            half_extents: Vec3::new(2.0, 1.0, 0.75),
        };
        let center = coords::to_skate(b.center);
        for (t, tag) in box_triangles(&b) {
            assert_eq!(tag, 7 | DYNAMIC_TAG);
            let [p0, p1, p2] = t.map(Vec3::from_array);
            let n = (p1 - p0).cross(p2 - p0);
            let mid = (p0 + p1 + p2) / 3.0;
            assert!(n.dot(mid - center) > 0.0, "inward face {t:?}");
        }
    }

    #[test]
    fn top_face_is_at_box_top() {
        let b = HostBox {
            tag: 1,
            center: Vec3::new(0.0, 0.0, 1.0),
            rotation: Quat::IDENTITY,
            half_extents: Vec3::splat(0.5),
        };
        let tris = box_triangles(&b);
        // GTA z = 1.5 -> skate y = 1.5 for the first (+z) face.
        assert!(tris[0].0.iter().all(|p| (p[1] - 1.5).abs() < 1e-6));
    }

    #[test]
    fn rejects_degenerate_and_huge_boxes() {
        let ok = HostBox {
            tag: 0,
            center: Vec3::ZERO,
            rotation: Quat::IDENTITY,
            half_extents: Vec3::ONE,
        };
        assert!(usable(&ok));
        assert!(!usable(&HostBox {
            half_extents: Vec3::new(1.0, 1.0, 0.0),
            ..ok
        }));
        assert!(!usable(&HostBox {
            half_extents: Vec3::splat(100.0),
            ..ok
        }));
        assert!(!usable(&HostBox {
            center: Vec3::NAN,
            ..ok
        }));
    }

    // ---- model shapes: volumes, edge data, inertia, static copies ----

    /// Templates with `m` installed as model `model` (a live read, no cache files).
    fn with_model(model: u32, m: PropModel) -> Templates {
        let mut t = bare_templates();
        t.live(model, m, "test", &mut Vec::new());
        t
    }

    fn unit_box(c: [f32; 3], half: [f32; 3]) -> Primitive {
        Primitive::Box { c, basis: [[1., 0., 0.], [0., 1., 0.], [0., 0., 1.]], half, r: 0.0 }
    }

    #[test]
    fn ball_prop_is_a_sphere_volume() {
        // Arrange: a ball of radius 0.3 m centred 0.3 m above its origin, placed at (10, 20, 1).
        let ball = build_prop_model(vec![(svwc::prop_model::sphere([0., 0., 0.3], 0.3).unwrap(), 2)], vec![]);
        let mut t = with_model(4, ball);
        let mut b = body(4);
        b.position = Vec3::new(10., 20., 1.);

        // Act
        let (g, _) = t.geometry(&[b]);

        // Assert
        assert_eq!((g.volumes.len(), g.triangles.len()), (1, 0));
        let ContactPrimitive::Sphere(s) = g.volumes[0].primitive else { panic!("{:?}", g.volumes[0]) };
        assert_eq!(([s.center.x, s.center.y, s.center.z], s.radius), ([10., 1.3, -20.], 0.3));
        assert_eq!((g.volumes[0].tag, g.volumes[0].surface), (19 | DYNAMIC_TAG, crate::materials::surface(2).packed()));
    }

    #[test]
    fn bench_triangle_count_drops() {
        // Arrange: a bench of boxes (a seat on two legs), as GTA builds one.
        let bench = build_prop_model(
            vec![
                (unit_box([0., 0., 0.45], [0.9, 0.2, 0.03]), 0),
                (unit_box([-0.8, 0., 0.21], [0.03, 0.18, 0.21]), 0),
                (unit_box([0.8, 0., 0.21], [0.03, 0.18, 0.21]), 0),
            ],
            vec![],
        );
        let mut t = with_model(5, bench);

        // Act
        let (g, _) = t.geometry(&[body(5)]);

        // Assert
        assert_eq!((g.volumes.len(), g.triangles.len()), (3, 0));
        assert!(g.volumes.iter().all(|v| matches!(v.primitive, ContactPrimitive::RoundedBox { .. })));
    }

    #[test]
    fn mesh_triangles_carry_the_model_edge_data() {
        // Arrange: a 1 m ledge (top meets front at a convex edge).
        let ledge = build_prop_model(vec![], ledge_mesh());
        let expected: Vec<([f32; 3], u16)> = ledge.mesh.iter().map(|t| (t.edge_cos, t.flags)).collect();
        let mut t = with_model(6, ledge);

        // Act
        let (g, _) = t.geometry(&[body(6)]);

        // Assert
        assert_eq!(g.triangles.iter().map(|t| (t.edge_cos, t.flags)).collect::<Vec<_>>(), expected);
    }

    /// A 1 m ledge: a top face (z = 1) meeting a front face (y = 0) at a convex edge, and a side face (x = 0) closing
    /// one end, so edges, convex bits and corner bits differ from triangle to triangle.
    fn ledge_mesh() -> Vec<([[f32; 3]; 3], u8)> {
        vec![
            ([[0., 0., 1.], [1., 0., 1.], [1., 1., 1.]], 0),
            ([[0., 0., 1.], [1., 1., 1.], [0., 1., 1.]], 0),
            ([[0., 0., 0.], [1., 0., 0.], [1., 0., 1.]], 0),
            ([[0., 0., 0.], [1., 0., 1.], [0., 0., 1.]], 0),
            ([[0., 0., 0.], [0., 0., 1.], [0., 1., 1.]], 0),
        ]
    }

    #[test]
    fn mirrored_mesh_permutes_its_edge_data_with_its_vertices() {
        // Arrange: the ledge on a mirrored entity (model x flipped), turned and moved.
        let ledge = build_prop_model(vec![], ledge_mesh());
        let mut t = with_model(6, ledge);
        let mut b = body(6);
        b.position = Vec3::new(3., -2., 1.);
        b.axes = [Vec3::new(0., -1., 0.), Vec3::new(-1., 0., 0.), Vec3::Z];
        assert!(b.mirrored());

        // Act
        let (g, _) = t.geometry(&[b.clone()]);

        // Assert: the edge data the static map's convention gives the posed (rewound) triangles themselves.
        let posed = build_prop_model(vec![], g.triangles.iter().map(|t| (t.v, 0)).collect());
        assert_eq!(posed.mesh.len(), g.triangles.len());
        for (got, want) in g.triangles.iter().zip(&posed.mesh) {
            assert_eq!(got.flags, want.flags, "{got:?}");
            for k in 0..3 {
                assert!((got.edge_cos[k] - want.edge_cos[k]).abs() < 1e-5, "{got:?} vs {want:?}");
            }
        }
    }

    #[test]
    fn mirrored_box_volume_keeps_its_place_and_a_right_handed_basis() {
        // Arrange: an off-centre box on a mirrored entity.
        let m = build_prop_model(vec![(unit_box([1., 0.5, 0.2], [0.5, 0.2, 0.1]), 0)], vec![]);
        let mut t = with_model(7, m);
        let mut b = body(7);
        b.axes = [-Vec3::X, Vec3::Y, Vec3::Z];

        // Act
        let (g, _) = t.geometry(&[b.clone()]);

        // Assert: centred at the mirrored model centre, extents kept, basis right-handed.
        let ContactPrimitive::RoundedBox { center, basis, half_extents, .. } = g.volumes[0].primitive else { panic!() };
        let want = coords::to_skate(b.point([1., 0.5, 0.2]));
        assert!((Vec3::new(center.x, center.y, center.z) - want).length() < 1e-6, "{center:?} vs {want:?}");
        assert_eq!([half_extents.x, half_extents.y, half_extents.z], [0.5, 0.2, 0.1]);
        let col = |k: usize| Vec3::from_array(basis.columns[k]);
        assert!((col(0).cross(col(1)).dot(col(2)) - 1.0).abs() < 1e-5);
    }

    #[test]
    fn mirrored_capsule_volume_follows_its_mirrored_ends() {
        let m = build_prop_model(vec![(svwc::prop_model::capsule([0.5, 0., 0.], [1.5, 0., 1.], 0.1).unwrap(), 0)], vec![]);
        let mut t = with_model(8, m);
        let mut b = body(8);
        b.axes = [-Vec3::X, Vec3::Y, Vec3::Z];

        let (g, _) = t.geometry(&[b.clone()]);

        let ContactPrimitive::Capsule { center, axis, half_length, radius } = g.volumes[0].primitive else { panic!() };
        let (a, e) = (coords::to_skate(b.point([0.5, 0., 0.])), coords::to_skate(b.point([1.5, 0., 1.])));
        let c = Vec3::new(center.x, center.y, center.z);
        let w = Vec3::new(axis.x, axis.y, axis.z);
        assert!((c - (a + e) * 0.5).length() < 1e-6 && ((e - a).normalize() - w).length() < 1e-6);
        assert!((half_length - (e - a).length() * 0.5).abs() < 1e-6 && radius == 0.1);
    }

    #[test]
    fn degenerate_capsule_counts_as_the_sphere_the_engine_holds() {
        // Arrange: a capsule whose segment has no length.
        let p = Primitive::Capsule { a: [1., 2., 3.], b: [1., 2., 3.], r: 0.2 };

        // Act
        let n = triangle_count(&[p], 0);

        // Assert
        let mut probe = Vec::new();
        skate_core::physics::board_world::probe_triangles(body(1).volume(&p, 0).unwrap().primitive, &mut probe);
        assert_eq!((n, probe.len()), (skate_core::physics::board_world::PROBE_SPHERE_TRIANGLES, n));
    }

    /// An L of two boxes: a 1 x 0.2 x 0.2 bar along x and a 0.2 x 0.8 x 0.2 bar along y, meeting at the origin.
    fn l_shape() -> PropModel {
        build_prop_model(vec![(unit_box([0.5, 0.1, 0.1], [0.5, 0.1, 0.1]), 0), (unit_box([0.1, 0.6, 0.1], [0.1, 0.4, 0.1]), 0)], vec![])
    }

    #[test]
    fn l_shaped_world_inverse_inertia_matches_the_direct_tensor() {
        // Arrange: a 20 kg L, turned about an oblique axis.
        let m = l_shape();
        let mut t = with_model(9, m.clone());
        let mut b = mass_body(20.0, false);
        b.model = 9;
        let turn = Mat3::from_quat(Quat::from_axis_angle(Vec3::new(1., 2., 3.).normalize(), 0.7));
        b.axes = [turn.x_axis, turn.y_axis, turn.z_axis];
        t.geometry(&[b.clone()]);

        // Act
        let p = &t.proxies(&[b.clone()])[0];

        // Assert: R diag(I^-1) R^T from the proxy equals R P diag(1/(m inertia_unit)) P^T R^T (Skate space).
        let r = Mat3::from_quat(Quat::from_array(p.orientation));
        let got = r * Mat3::from_diagonal(Vec3::from_array(p.inverse_inertia)) * r.transpose();
        let axes = Mat3::from_cols(coords::to_skate(b.axes[0]), coords::to_skate(b.axes[1]), coords::to_skate(b.axes[2]));
        let principal = Mat3::from_cols(
            Vec3::from_array(m.principal_axes[0]),
            Vec3::from_array(m.principal_axes[1]),
            Vec3::from_array(m.principal_axes[2]),
        );
        let inverse = Vec3::from_array(m.inertia_unit).map(|i| 1.0 / (20.0 * i));
        let want = axes * principal * Mat3::from_diagonal(inverse) * principal.transpose() * axes.transpose();
        let scale = want.to_cols_array().iter().fold(0.0f32, |a, x| a.max(x.abs()));
        for (g, w) in got.to_cols_array().iter().zip(want.to_cols_array()) {
            assert!((g - w).abs() < 1e-4 * scale, "{got:?} vs {want:?}");
        }
        assert!((Vec3::from_array(p.position) - coords::to_skate(b.point(m.com))).length() < 1e-6, "centred on the centre of mass");
    }

    #[test]
    fn mirrored_body_inertia_frame_is_a_rotation() {
        let mut t = with_model(9, l_shape());
        let mut b = mass_body(20.0, false);
        b.model = 9;
        b.axes = [-Vec3::X, Vec3::Y, Vec3::Z];
        t.geometry(&[b.clone()]);

        let p = &t.proxies(&[b])[0];

        let q = Quat::from_array(p.orientation);
        assert!(q.is_finite() && (q.length() - 1.0).abs() < 1e-5);
        assert!((Mat3::from_quat(q).determinant() - 1.0).abs() < 1e-5);
    }

    #[test]
    fn held_model_body_stays_kinematic() {
        let mut t = with_model(9, l_shape());
        let mut b = mass_body(20.0, true);
        b.model = 9;
        t.geometry(&[b.clone()]);

        let p = &t.proxies(&[b])[0];

        assert_eq!((p.inverse_mass, p.inverse_inertia), (0.0, [0.0; 3]));
    }

    #[test]
    fn an_object_people_never_collide_with_gets_no_collision_and_no_box() {
        // Arrange: an object's own shape with no part people collide with (its bound's children all weapon-only)
        let mut t = bare_templates();
        let mut messages = Vec::new();
        let no_collision = build_prop_model(vec![], vec![]);

        // Act
        t.instance(77, 5, no_collision, (1, 2), &mut messages);
        let (g, _) = t.geometry(&[body(77)]);

        // Assert
        assert!(t.model(77).is_some(), "{messages:?}");
        assert!(g.triangles.is_empty() && g.volumes.is_empty(), "{} triangles: the box", g.triangles.len());
    }

    #[test]
    fn a_baked_model_people_never_collide_with_gets_no_collision_and_no_box() {
        // Arrange: a bake with model 8, which has no part people collide with
        let dir = cache_dir("no-collision");
        write_cache(&dir.join(BAKE_FILE), &file(&[(8, build_prop_model(vec![], vec![]))]), crate::prop_store::RUNTIME_GENERATOR).unwrap();
        let mut t = loaded(&dir);

        // Act
        let (g, messages) = settle(&mut t, &[body(8)]);

        // Assert
        assert!(t.model(8).is_some(), "{messages:?}");
        assert!(g.triangles.is_empty() && g.volumes.is_empty(), "{} triangles: the box", g.triangles.len());
        assert!(messages.iter().any(|m| m.contains("00000008") && m.contains("no collision")), "{messages:?}");
        let moving = HostBody { velocity: Some((Vec3::X, Vec3::ZERO)), mass_kg: 5.0, ..body(8) };
        assert!(t.proxies(&[moving]).is_empty(), "nothing to meet, nothing to exchange");
        close(t, &dir);
    }

    #[test]
    fn static_copy_equals_the_dynamic_model_at_its_last_pose() {
        // Arrange: a mover (a mesh leaf with a box hinge block) sent twice; it stopped at the second pose.
        let leaf = build_prop_model(vec![(unit_box([0., 0., -0.2], [0.3, 0.3, 0.2]), 1)], ledge_mesh());
        let mut t = with_model(11, leaf.clone());
        let mut b = body(11);
        b.position = Vec3::new(5., 6., 7.);
        t.geometry(&[b.clone()]);
        let turn = Mat3::from_quat(Quat::from_rotation_x(0.4));
        b.axes = [turn.x_axis, turn.y_axis, turn.z_axis];
        let (g, _) = t.geometry(&[b.clone()]);

        // Act
        let sources = t.static_sources(&[b.clone()]);
        let (model, last) = &sources[&19];
        let copy = static_copy(model, last);

        // Assert: the model's triangles at the last pose; its mesh part is the dynamic mesh exactly.
        let want: Vec<svwc::Tri> = model_triangles(&leaf)
            .into_iter()
            .map(|t| svwc::Tri { v: t.v.map(|p| b.point(p).to_array()), material: t.material })
            .collect();
        assert_eq!(copy, want);
        for (c, d) in copy.iter().zip(&g.triangles) {
            assert_eq!(c.v.map(|p| coords::to_skate(Vec3::from_array(p)).to_array()), d.v);
        }
    }

    // ---- a cube's equal moments: frame and support box ----

    /// A 0.5 m cube as a mesh model (12 triangles, no primitives), centred 0.25 m above its origin.
    fn cube_mesh() -> PropModel {
        let tris = box_quads()
            .iter()
            .flat_map(|q| {
                let p = q.map(|(x, y, z)| [x * 0.25, y * 0.25, z * 0.25 + 0.25]);
                [([p[0], p[1], p[2]], 0), ([p[0], p[2], p[3]], 0)]
            })
            .collect();
        build_prop_model(Vec::new(), tris)
    }

    /// A 20 kg body of model 12 turned 0.7 rad about an oblique axis at (3, 4, 5).
    fn tilted_cube_body() -> HostBody {
        let mut b = mass_body(20.0, false);
        b.model = 12;
        b.position = Vec3::new(3., 4., 5.);
        let turn = Mat3::from_quat(Quat::from_axis_angle(Vec3::new(1., 2., 3.).normalize(), 0.7));
        b.axes = [turn.x_axis, turn.y_axis, turn.z_axis];
        b
    }

    #[test]
    fn tilted_cube_mesh_proxy_frame_is_its_rotation() {
        // Arrange
        let mut t = with_model(12, cube_mesh());
        let b = tilted_cube_body();
        t.geometry(&[b.clone()]);

        // Act
        let p = &t.proxies(&[b.clone()])[0];

        // Assert: the entity's rotation (Skate space), not an arbitrary frame of the cube's equal moments.
        let got = Mat3::from_quat(Quat::from_array(p.orientation));
        let want = Mat3::from_cols(coords::to_skate(b.axes[0]), coords::to_skate(b.axes[1]), coords::to_skate(b.axes[2]));
        for (g, w) in got.to_cols_array().iter().zip(want.to_cols_array()) {
            assert!((g - w).abs() < 1e-4, "{got:?} vs {want:?}");
        }
    }

    #[test]
    fn tilted_cube_mesh_support_box_stays_above_its_lowest_vertex() {
        // Arrange: the cube's moving mesh in a world, and its proxy.
        use skate_core::math::{Basis3, Vector3};
        use skate_core::physics::board_world::{BoardWorld, WorldTriangle};
        let mut t = with_model(12, cube_mesh());
        let b = tilted_cube_body();
        let (g, _) = t.geometry(&[b.clone()]);
        let p = t.proxies(&[b.clone()]).remove(0);
        let material = skate_core::physics::contact::RetailContactMaterial { static_friction: 0.7, dynamic_friction: 0.4, restitution: 0.2 };
        let v3 = |p: [f32; 3]| Vector3::new(p[0], p[1], p[2]);
        let mesh: Vec<WorldTriangle> = g
            .triangles
            .iter()
            .map(|t| WorldTriangle::from_vertices(t.v.map(v3), material, t.surface, u32::from(t.flags), t.edge_cos, 0.).unwrap())
            .collect();
        let lowest = g.triangles.iter().flat_map(|t| t.v).map(|v| v[1]).fold(f32::MAX, f32::min);
        let mut w = BoardWorld::new(Vec::new());
        let n = mesh.len();
        w.set_dynamic(mesh, vec![p.tag; n]);
        let frame = Mat3::from_quat(Quat::from_array(p.orientation) * Quat::from_array(p.shape_orientation));

        // Act
        let support = skate_host::bridge::support_box(&w, p.tag, v3(p.position), Basis3 { columns: frame.to_cols_array_2d() });

        // Assert: the box in the entity's own frame is the cube itself; its lowest corner is the cube's lowest vertex.
        let Some(ContactPrimitive::RoundedBox { center, basis, half_extents, .. }) = support else { panic!("{support:?}") };
        let reach = (0..3).map(|k| basis.columns[k][1].abs() * [half_extents.x, half_extents.y, half_extents.z][k]).sum::<f32>();
        assert!(center.y - reach >= lowest - 1e-4, "the support box reaches {} below the lowest vertex", lowest - (center.y - reach));
        assert!([half_extents.x, half_extents.y, half_extents.z].iter().all(|h| (h - 0.25).abs() < 1e-4), "{half_extents:?}");
    }
}
