// Modified by xdyujx for GTA VI (vise-skate), 2026-12-10: query_dynamic_primitives (moving host geometry only). Apache-2.0, see runtime/NOTICE.
// Modified by worthlessnorms for GTA VI (vise-skate): moving props and vehicles as mesh triangles with edge data plus volumes, through the seam filters at their true relative velocity; ground support queries for host proxies. Apache-2.0, see runtime/NOTICE.
//! Contacts for every board primitive against the host triangle world.
//! Rust owns geometry storage and traversal. Recovered query8277B720,
//! triangle fixup82AD3130, material combine82763078 and contact retention
//! determine the physical result, in world-triangle then moving-volume order.
mod broadphase;
mod query_index;
mod dynamic_queries;
mod normal_prefilter;
pub mod query_metadata;
use crate::math::Vector3;
use broadphase::{conservative_bounds, primitive_bounds};
use query_metadata::{Bounds, QueryMetadata};

use super::{
    board::{
        BodyId, RETAIL_DECK_MID_LENGTH, RETAIL_TRUCK_Y_POSITION, RETAIL_TRUCK_Z_POSITION_BACK,
        RETAIL_TRUCK_Z_POSITION_FRONT, RETAIL_WHEEL_RADIUS,
    },
    board_runtime::BoardRuntime,
    board_step::{BoardCollision, CollisionBody},
    collision::{Sphere, Triangle, TriangleFeature, WorldContactSettings},
    contact::{RetailContactInput, RetailContactMaterial, combine_contact_materials},
    triangle_query::{TriangleLineHit, triangle_segment},
    world_contact::{
        ContactBuffer, ContactPrimitive, ContactRecord, PrimitivePairSettings, primitive_pair_contacts,
        primitive_triangle_world_contacts, triangle_from_volume,
    },
};

#[derive(Clone, Copy, Debug)]
pub struct WorldTriangle {
    pub triangle: Triangle,
    pub material: RetailContactMaterial,
    pub tag: u32,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct WorldLineHit {
    pub geometry: TriangleLineHit,
    pub tag: u32,
}

impl WorldTriangle {
    /// Host geometry preparation, with explicit adjacency and sidedness.
    /// Uses the native Volume constructor and its authored winding. Invalid
    /// host geometry is rejected without substituting a repaired triangle.
    pub fn from_vertices(
        vertices: [Vector3; 3],
        material: RetailContactMaterial,
        tag: u32,
        flags: u32,
        edge_cosines: [f32; 3],
        fatness: f32,
    ) -> Option<Self> {
        if vertices
            .iter()
            .any(|v| !v.x.is_finite() || !v.y.is_finite() || !v.z.is_finite())
        {
            return None;
        }
        let triangle = triangle_from_volume(vertices, fatness, edge_cosines, flags);
        let normal = triangle.feature.normal;
        if triangle
            .edge_lengths
            .iter()
            .any(|&v| !v.is_finite() || v <= 0.0)
            || !normal.x.is_finite()
            || !normal.y.is_finite()
            || !normal.z.is_finite()
            || normal == Vector3::ZERO
        {
            return None;
        }
        Some(Self {
            triangle,
            material,
            tag,
        })
    }
}

/// Caller-resolved TempContactBuffer settings. Retention changes solver rows,
/// so its thresholds/capacity remain explicit instead of using tuned defaults.
#[derive(Clone, Copy, Debug)]
pub struct ContactRetentionSettings {
    pub capacity: u32,
    pub duplicate_distance_squared: f32,
    pub deferred_reduction: bool,
}

#[derive(Clone, Copy, Debug)]
pub struct WheelWorldSettings {
    /// Sphere shared by wheel definitions in82C0AA78.
    pub radius: f32,
    pub material: RetailContactMaterial,
    pub query: WorldContactSettings,
    pub retention: ContactRetentionSettings,
}

/// One enabled moving primitive, with its owning solver body and material.
#[derive(Clone, Copy, Debug)]
pub struct BoardWorldVolume {
    pub body: CollisionBody,
    pub primitive: ContactPrimitive,
    pub linear_velocity: Vector3,
    pub material: RetailContactMaterial,
}

/// SkateV: one contact primitive of a moving host entity (a GTA sphere,
/// capsule or box kept as Skate's own primitive, never tessellated for contacts), world space.
#[derive(Clone, Copy, Debug)]
pub struct DynamicVolume {
    pub primitive: ContactPrimitive,
    /// Host entity (as `set_dynamic`'s entities).
    pub entity: u32,
    /// Packed surface (as a triangle's tag: the wheel surface vote).
    pub tag: u32,
    pub material: RetailContactMaterial,
}

/// `p` moved by `d`.
pub fn translated(p: ContactPrimitive, d: Vector3) -> ContactPrimitive {
    let m = |v: Vector3| Vector3::new(v.x + d.x, v.y + d.y, v.z + d.z);
    match p {
        ContactPrimitive::Sphere(s) => ContactPrimitive::Sphere(Sphere { center: m(s.center), ..s }),
        ContactPrimitive::Capsule { center, axis, half_length, radius } => {
            ContactPrimitive::Capsule { center: m(center), axis, half_length, radius }
        }
        ContactPrimitive::RoundedBox { center, basis, half_extents, radius } => {
            ContactPrimitive::RoundedBox { center: m(center), basis, half_extents, radius }
        }
        ContactPrimitive::Triangle(mut t) => {
            t.vertices = t.vertices.map(m);
            ContactPrimitive::Triangle(t)
        }
    }
}

/// Triangles `probe_triangles` gives a sphere, a capsule (a sphere when its half length is under 5e-5) and a box.
pub const PROBE_SPHERE_TRIANGLES: usize = 32;
pub const PROBE_CAPSULE_TRIANGLES: usize = 40;
pub const PROBE_BOX_TRIANGLES: usize = 12;

/// SkateV: a moving volume as outward-wound triangles (counterclockwise seen from outside) for Skate's line
/// and scene probes, which read triangles only; contacts use the volume itself. A sphere is an octahedron subdivided
/// once (32), a capsule 10-sided walls with pointed caps (40), a rounded box its outer box (12): the same shapes and
/// counts as the static map's tessellation of GTA primitives (svwc `bounds::shapes`). Appends to `out`.
pub fn probe_triangles(p: ContactPrimitive, out: &mut Vec<[Vector3; 3]>) {
    let add = |a: Vector3, b: Vector3| Vector3::new(a.x + b.x, a.y + b.y, a.z + b.z);
    let mul = |a: Vector3, k: f32| Vector3::new(a.x * k, a.y * k, a.z * k);
    let unit = |a: Vector3| {
        let l = dot3(a, a).sqrt();
        if l > 0.0 { mul(a, 1.0 / l) } else { a }
    };
    let cross = |a: Vector3, b: Vector3| Vector3::new(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
    let sphere = |c: Vector3, r: f32, out: &mut Vec<[Vector3; 3]>| {
        let axes = [Vector3::new(1.0, 0.0, 0.0), Vector3::new(0.0, 1.0, 0.0), Vector3::new(0.0, 0.0, 1.0)];
        for sx in [1.0f32, -1.0] {
            for sy in [1.0f32, -1.0] {
                for sz in [1.0f32, -1.0] {
                    let (x, y, z) = (mul(axes[0], sx), mul(axes[1], sy), mul(axes[2], sz));
                    // counterclockwise seen from outside: x, y, z for an even number of negative signs
                    let (a, b, c3) = if sx * sy * sz > 0.0 { (x, y, z) } else { (x, z, y) };
                    let (ab, bc, ca) = (unit(add(a, b)), unit(add(b, c3)), unit(add(c3, a)));
                    for t in [[a, ab, ca], [ab, b, bc], [ca, bc, c3], [ab, bc, ca]] {
                        out.push(t.map(|v| add(c, mul(v, r))));
                    }
                }
            }
        }
    };
    match p {
        ContactPrimitive::Sphere(s) => sphere(s.center, s.radius, out),
        ContactPrimitive::Capsule { center, axis, half_length, radius } => {
            if !(half_length >= 5e-5) {
                return sphere(center, radius, out);
            }
            let w = unit(axis);
            let helper = if w.x.abs() < 0.9 { Vector3::new(1.0, 0.0, 0.0) } else { Vector3::new(0.0, 1.0, 0.0) };
            let u = unit(cross(helper, w));
            let v = cross(w, u);
            let (a, b) = (add(center, mul(w, -half_length)), add(center, mul(w, half_length)));
            const SIDES: usize = 10;
            let ring = |k: usize| {
                let t = std::f32::consts::TAU * k as f32 / SIDES as f32;
                add(mul(u, t.cos() * radius), mul(v, t.sin() * radius))
            };
            let (tip_a, tip_b) = (add(a, mul(w, -radius)), add(b, mul(w, radius)));
            for k in 0..SIDES {
                let (r0, r1) = (ring(k), ring(k + 1));
                out.push([add(a, r0), add(a, r1), add(b, r1)]);
                out.push([add(a, r0), add(b, r1), add(b, r0)]);
                out.push([add(b, r0), add(b, r1), tip_b]);
                out.push([add(a, r1), add(a, r0), tip_a]);
            }
        }
        ContactPrimitive::RoundedBox { center, basis, half_extents, radius } => {
            let e = [half_extents.x + radius, half_extents.y + radius, half_extents.z + radius];
            let axis = |k: usize| Vector3::new(basis.columns[k][0], basis.columns[k][1], basis.columns[k][2]);
            let corner = |s: [f32; 3]| (0..3).fold(center, |p, k| add(p, mul(axis(k), s[k] * e[k])));
            // per face (axis k, side s): the four corners counterclockwise seen from outside (right-handed basis)
            for k in 0..3 {
                let (i, j) = ((k + 1) % 3, (k + 2) % 3);
                for s in [1.0f32, -1.0] {
                    let at = |a: f32, b: f32| {
                        let mut c = [0.0; 3];
                        c[k] = s;
                        c[i] = a;
                        c[j] = b * s;
                        corner(c)
                    };
                    let q = [at(-1.0, -1.0), at(1.0, -1.0), at(1.0, 1.0), at(-1.0, 1.0)];
                    out.push([q[0], q[1], q[2]]);
                    out.push([q[0], q[2], q[3]]);
                }
            }
        }
        ContactPrimitive::Triangle(t) => out.push(t.vertices),
    }
}

/// Consecutive dynamic triangles per filter run (`BoardWorld::dynamic_chunks`).
const DYNAMIC_CHUNK: usize = 8;

/// Union bounds of each run of `n` consecutive `bounds` (n >= 1). Min / max by comparison, so the unbounded stand-in
/// of a non-finite triangle makes its run unbounded (always tested), as the triangle itself is.
fn chunk_bounds(bounds: &[Bounds], n: usize) -> Vec<(usize, usize, Bounds)> {
    let n = n.max(1);
    bounds
        .chunks(n)
        .enumerate()
        .map(|(k, run)| {
            let mut u = run[0];
            for b in &run[1..] {
                u.min = Vector3::new(u.min.x.min(b.min.x), u.min.y.min(b.min.y), u.min.z.min(b.min.z));
                u.max = Vector3::new(u.max.x.max(b.max.x), u.max.y.max(b.max.y), u.max.z.max(b.max.z));
            }
            (k * n, k * n + run.len(), u)
        })
        .collect()
}

/// The triangle indices of the runs `keep` accepts, in order.
fn chunk_indices<'a>(chunks: &'a [(usize, usize, Bounds)], keep: impl Fn(Bounds) -> bool + 'a) -> impl Iterator<Item = usize> + 'a {
    chunks.iter().filter(move |c| keep(c.2)).flat_map(|c| c.0..c.1)
}

/// World geometry remains in supplied order. Each query reuses output storage;
/// the returned contacts are valid until the next mutable call.
pub struct BoardWorld {
    triangles: Vec<WorldTriangle>,
    triangle_bounds: Vec<Bounds>,
    query_metadata: Option<QueryMetadata>,
    query_index: query_index::QueryIndex,
    maximum_fatness: f32,
    maximum_triangle_margin: f32,
    imported_floor_seams: bool,
    contacts: Vec<BoardCollision>,
    buffer: ContactBuffer,
    // SkateV: host-supplied moving geometry, queried after the static world.
    dynamic: Vec<WorldTriangle>,
    dynamic_bounds: Vec<Bounds>,
    /// SkateV: runs of `dynamic_chunk` consecutive dynamic triangles with their union bounds. Queries skip a
    /// run whose union misses them, then test its triangles one by one as before: same candidates, same order (every
    /// triangle's bounds lie in its run's union), without testing every moving triangle in every query.
    dynamic_chunks: Vec<(usize, usize, Bounds)>,
    dynamic_chunk: usize,
    /// SkateV: seam filters get only the walkable candidates within a wheelbase of each contact
    /// (`seam_candidates`); false = every candidate, as before (tests compare the two).
    seam_prefilter: bool,
    /// SkateV: pairs the narrow phase would reject by separation along a face normal or box axis skip it
    /// (`normal_prefilter`); false = every pair, as before (tests compare the two).
    normal_prefilter: bool,
    dynamic_mesh: Option<query_metadata::QueryMesh>,
    dynamic_surfaces: Vec<u16>,
    // Host entity per dynamic triangle. Kept apart from the triangle tag,
    // which Skate reads as the packed surface ID (wheel surface vote).
    dynamic_entities: Vec<u32>,
    /// SkateV (`dynamic_entity_bounds`): runs of consecutive dynamic triangles of one entity
    /// (entity, first, end), built with `dynamic_entities`.
    dynamic_runs: Vec<(u32, usize, usize)>,
    dynamic_hits: Vec<(u32, Vector3, Vector3)>,
    /// SkateV (`shift_dynamic`): the host's moving mesh triangles, their entities and its
    /// moving volumes as the host last supplied them (unshifted), and each shifted entity's offset.
    dynamic_mesh_source: Vec<WorldTriangle>,
    dynamic_mesh_entities: Vec<u32>,
    dynamic_volume_source: Vec<DynamicVolume>,
    dynamic_offsets: std::collections::HashMap<u32, Vector3>,
    /// SkateV: the moving volumes as queried (shifted) and their bounds.
    dynamic_volumes: Vec<DynamicVolume>,
    dynamic_volume_bounds: Vec<Option<Bounds>>,
    /// `dynamic[..dynamic_mesh_count]` are the host's mesh triangles (contacts and probes); the rest are the moving
    /// volumes' probe triangles (`probe_triangles`), which only Skate's line and scene probes see.
    dynamic_mesh_count: usize,
    /// Test builds: `compose_dynamic` calls.
    #[cfg(test)]
    compose_count: u32,
    /// SkateV contact exchange: the solver body standing for a moving host
    /// entity (an attached proxy with the entity's velocity and mass). Contacts
    /// with an unmapped entity keep the static-world body.
    dynamic_bodies: std::collections::HashMap<u32, (CollisionBody, Vector3)>,
    /// SkateV (`query_dynamic_primitives`): the query skips static triangles.
    skip_static: bool,
    /// SkateV (`query_static_primitives`): the query skips the moving host geometry.
    skip_dynamic: bool,
}

/// SkateV: largest gap (metres, along the contact normal) a dynamic contact may have and still count as a hit.
pub const HIT_TOUCH: f32 = 0.02;

impl BoardWorld {
    pub fn new(triangles: Vec<WorldTriangle>) -> Self {
        let triangle_bounds: Vec<_> = triangles
            .iter()
            .map(|t| {
                Bounds::from_points(t.triangle.vertices).unwrap_or(Bounds {
                    min: Vector3::new(f32::NEG_INFINITY, f32::NEG_INFINITY, f32::NEG_INFINITY),
                    max: Vector3::new(f32::INFINITY, f32::INFINITY, f32::INFINITY),
                })
            })
            .collect();
        let maximum_fatness = triangles
            .iter()
            .map(|t| {
                if t.triangle.fatness.is_finite() && t.triangle.fatness >= 0. {
                    t.triangle.fatness
                } else {
                    f32::INFINITY
                }
            })
            .fold(0., f32::max);
        // The current thin-triangle leaf accepts barycentric weights down to
        // -epsilon. Two negative weights can extend an axis by 2*epsilon*span.
        let maximum_triangle_margin = triangle_bounds
            .iter()
            .map(|b| {
                let span = (b.max.x - b.min.x)
                    .max(b.max.y - b.min.y)
                    .max(b.max.z - b.min.z);
                span * (2. * broadphase::THIN_MARGIN)
            })
            .fold(0., f32::max);
        Self {
            triangles,
            triangle_bounds,
            query_metadata: None,
            query_index: query_index::QueryIndex::default(),
            maximum_fatness,
            maximum_triangle_margin,
            imported_floor_seams: false,
            contacts: Vec::new(),
            dynamic: Vec::new(),
            dynamic_bounds: Vec::new(),
            dynamic_chunks: Vec::new(),
            dynamic_chunk: DYNAMIC_CHUNK,
            seam_prefilter: true,
            normal_prefilter: true,
            dynamic_mesh: None,
            dynamic_surfaces: Vec::new(),
            dynamic_entities: Vec::new(),
            dynamic_runs: Vec::new(),
            dynamic_hits: Vec::new(),
            dynamic_mesh_source: Vec::new(),
            dynamic_mesh_entities: Vec::new(),
            dynamic_volume_source: Vec::new(),
            dynamic_offsets: std::collections::HashMap::new(),
            dynamic_volumes: Vec::new(),
            dynamic_volume_bounds: Vec::new(),
            dynamic_mesh_count: 0,
            #[cfg(test)]
            compose_count: 0,
            dynamic_bodies: std::collections::HashMap::new(),
            skip_static: false,
            skip_dynamic: false,
            buffer: ContactBuffer {
                count: 0,
                flushed: 0,
                capacity: 0,
                dropped: 0,
                distance_squared_threshold: 0.0,
                allow_flush: 1,
                deferred_reduction: 0,
                full: 0,
                records: [[0; 64]; 50],
            },
        }
    }

    pub fn with_query_metadata(
        triangles: Vec<WorldTriangle>,
        metadata: QueryMetadata,
    ) -> Result<Self, &'static str> {
        metadata.validate(&triangles)?;
        let mut world = Self::new(triangles);
        world.query_index = query_index::QueryIndex::new(&metadata.meshes);
        world.query_metadata = Some(metadata);
        Ok(world)
    }

    pub fn query_metadata(&self) -> Result<&QueryMetadata, &'static str> {
        self.query_metadata
            .as_ref()
            .ok_or("Canonical world has no authored query metadata")
    }

    pub fn triangles(&self) -> &[WorldTriangle] {
        &self.triangles
    }

    /// SkateV: replaces the host's moving mesh triangles (vehicles, props) for the
    /// next ticks and clears the touch record (the moving volumes stay). Dynamic
    /// triangles go through the same triangle dispatchers after the static world;
    /// static candidate order and results are unchanged.
    /// `entities[i]` names the host entity of `triangles[i]` for `dynamic_hits`.
    pub fn set_dynamic(&mut self, triangles: Vec<WorldTriangle>, entities: Vec<u32>) {
        self.dynamic_mesh_entities = entities;
        self.dynamic_mesh_entities.resize(triangles.len(), 0);
        self.dynamic_mesh_source = triangles;
        self.dynamic_offsets.clear();
        self.compose_dynamic();
        self.dynamic_hits.clear();
    }

    /// SkateV: replaces the host's moving mesh triangles and volumes at once (one
    /// compose, `set_dynamic` and `set_dynamic_volumes` in one) and clears the touch record.
    pub fn set_dynamic_geometry(&mut self, triangles: Vec<WorldTriangle>, entities: Vec<u32>, volumes: Vec<DynamicVolume>) {
        self.dynamic_mesh_entities = entities;
        self.dynamic_mesh_entities.resize(triangles.len(), 0);
        self.dynamic_mesh_source = triangles;
        self.dynamic_volume_source = volumes;
        self.dynamic_offsets.clear();
        self.compose_dynamic();
        self.dynamic_hits.clear();
    }

    /// SkateV: replaces the host's moving volumes (a prop's GTA spheres,
    /// capsules and boxes, kept as Skate primitives) for the next ticks; the mesh triangles stay. A volume meets the
    /// board and skeleton volumes in `query_primitives` after the moving triangles, as body B (the entity's mapped
    /// proxy, `set_dynamic_bodies`, else the static world), with the host's predictive range; Skate's line and scene
    /// probes (wheel lines, deck probe, grind and ground probes, camera, skitch validation) see its `probe_triangles`.
    pub fn set_dynamic_volumes(&mut self, volumes: Vec<DynamicVolume>) {
        self.dynamic_volume_source = volumes;
        self.dynamic_offsets.clear();
        self.compose_dynamic();
    }

    /// The moving volumes as queried (a struck entity's shifted with it).
    pub fn dynamic_volumes(&self) -> &[DynamicVolume] {
        &self.dynamic_volumes
    }

    /// The moving geometry from the host's sources and the current offsets: the mesh triangles, then each volume's
    /// probe triangles (one run per volume's entity); the volumes themselves.
    fn compose_dynamic(&mut self) {
        #[cfg(test)]
        {
            self.compose_count += 1;
        }
        let offsets = &self.dynamic_offsets;
        let shift = |v: Vector3, d: Option<&Vector3>| d.map_or(v, |d| Vector3::new(v.x + d.x, v.y + d.y, v.z + d.z));
        let mut triangles: Vec<WorldTriangle> = self
            .dynamic_mesh_source
            .iter()
            .zip(&self.dynamic_mesh_entities)
            .map(|(t, entity)| {
                let mut t = *t;
                if let Some(d) = offsets.get(entity) {
                    t.triangle.vertices = t.triangle.vertices.map(|v| shift(v, Some(d)));
                }
                t
            })
            .collect();
        let mut entities = self.dynamic_mesh_entities.clone();
        self.dynamic_mesh_count = triangles.len();
        self.dynamic_volumes = self
            .dynamic_volume_source
            .iter()
            .map(|v| match offsets.get(&v.entity) {
                Some(d) => DynamicVolume { primitive: translated(v.primitive, *d), ..*v },
                None => *v,
            })
            .collect();
        self.dynamic_volume_bounds = self.dynamic_volumes.iter().map(|v| primitive_bounds(v.primitive)).collect();
        let mut corners = Vec::new();
        for v in &self.dynamic_volumes {
            corners.clear();
            probe_triangles(v.primitive, &mut corners);
            for vertices in &corners {
                // probes only (never contacts, `dynamic_mesh_count`): the volume's outward faces
                if let Some(t) = WorldTriangle::from_vertices(*vertices, v.material, v.tag, TriangleFeature::ONE_SIDED, [1.0; 3], 0.0) {
                    triangles.push(t);
                    entities.push(v.entity);
                }
            }
        }
        self.dynamic_entities = entities;
        self.dynamic_runs.clear();
        for (i, &e) in self.dynamic_entities.iter().enumerate() {
            match self.dynamic_runs.last_mut() {
                Some(run) if run.0 == e => run.2 = i + 1,
                _ => self.dynamic_runs.push((e, i, i + 1)),
            }
        }
        self.install_dynamic(triangles);
    }

    fn install_dynamic(&mut self, triangles: Vec<WorldTriangle>) {
        self.dynamic_bounds = triangles
            .iter()
            .map(|t| {
                Bounds::from_points(t.triangle.vertices).unwrap_or(Bounds {
                    min: Vector3::new(f32::NEG_INFINITY, f32::NEG_INFINITY, f32::NEG_INFINITY),
                    max: Vector3::new(f32::INFINITY, f32::INFINITY, f32::INFINITY),
                })
            })
            .collect();
        self.dynamic_chunks = chunk_bounds(&self.dynamic_bounds, self.dynamic_chunk);
        self.dynamic = triangles;
        self.refresh_dynamic_query_metadata();
    }

    /// SkateV (contact exchange, struck host bodies): moves each
    /// listed entity's dynamic triangles (and volumes) by its offset
    /// from where the host last supplied them (`set_dynamic`,
    /// `set_dynamic_volumes`), for the next queries; entities not listed are
    /// where the host put them. The host reports a pushed body where it stood
    /// for a few ticks after the push; the solve carries it on and its geometry
    /// has to go with it. Keeps the touch record. The offsets in place already
    /// cost nothing.
    pub fn shift_dynamic(&mut self, offsets: &std::collections::HashMap<u32, Vector3>) {
        let offsets: std::collections::HashMap<u32, Vector3> = offsets
            .iter()
            .filter(|(_, d)| (d.x != 0.0 || d.y != 0.0 || d.z != 0.0) && d.x.is_finite() && d.y.is_finite() && d.z.is_finite())
            .map(|(t, d)| (*t, *d))
            .collect();
        if offsets == self.dynamic_offsets {
            return;
        }
        self.dynamic_offsets = offsets;
        self.compose_dynamic();
    }

    /// Maps host entity tags to the solver bodies that represent them for the
    /// next queries (replaces the previous map).
    /// Each entry carries the entity's linear velocity: predictive contacts
    /// use the velocity relative to it (a car closing on a standing rider).
    pub fn set_dynamic_bodies(&mut self, bodies: std::collections::HashMap<u32, (CollisionBody, Vector3)>) {
        self.dynamic_bodies = bodies;
    }

    pub fn dynamic(&self) -> &[WorldTriangle] {
        &self.dynamic
    }

    /// SkateV: (entity, contact point, normal) of dynamic triangles touched
    /// by board primitives since the last `set_dynamic`, first contact per
    /// entity.
    pub fn dynamic_hits(&self) -> &[(u32, Vector3, Vector3)] {
        &self.dynamic_hits
    }

    /// Imported brush floors can meet at split edges without sharing vertices.
    /// Their continuation is checked at the contact point rather than marking
    /// the entire edge smooth, which would erase a real ledge on an open span.
    pub fn enable_imported_floor_seams(&mut self) {
        self.imported_floor_seams = true;
    }

    /// Board wheel segments use zero query radius; rounded world triangles
    /// still select the native swept branch through their own fatness.
    pub fn query_thin_line(
        &self,
        start: Vector3,
        end: Vector3,
    ) -> Result<Option<WorldLineHit>, &'static str> {
        self.query_swept_line(start, end, 0.0)
    }

    /// Ordered nearest-hit traversal for wheel and camera queries. The host
    /// owns traversal; each candidate uses the complete TU3 triangle dispatcher.
    pub fn query_swept_line(
        &self,
        start: Vector3,
        end: Vector3,
        radius: f32,
    ) -> Result<Option<WorldLineHit>, &'static str> {
        if !radius.is_finite() || radius < 0.0 {
            return Err("line query radius must be finite and nonnegative");
        }
        let direction = Vector3::new(end.x - start.x, end.y - start.y, end.z - start.z);
        let mut nearest: Option<WorldLineHit> = None;
        let reach = radius + 1e-3;
        let segment = Bounds::from_points([start, end]).map(|b| b.expanded(reach));
        let moving = chunk_indices(&self.dynamic_chunks, move |u| segment.is_some_and(|s| s.overlaps(u)))
            .filter(|&i| segment.is_some_and(|s| s.overlaps(self.dynamic_bounds[i])))
            .map(|i| &self.dynamic[i]);
        for entry in self
            .line_candidates(start, end, radius)
            .map(|(_, e)| e)
            .chain(moving)
        {
            let mut geometry = TriangleLineHit {
                position: Vector3::ZERO,
                normal: Vector3::ZERO,
                fraction: 0.0,
                volume_parameter: [0.0; 3],
            };
            if triangle_segment(
                &mut geometry,
                start,
                direction,
                entry.triangle.vertices,
                radius,
                entry.triangle.fatness,
            ) {
                if nearest
                    .as_ref()
                    .is_none_or(|hit| geometry.fraction < hit.geometry.fraction)
                {
                    nearest = Some(WorldLineHit {
                        geometry,
                        tag: entry.tag,
                    });
                }
            }
        }
        Ok(nearest)
    }

    /// Sphere-only convenience for callers querying wheels. The game uses
    /// query_primitives with all enabled deck/truck/wheel children.
    pub fn query(
        &mut self,
        board: &BoardRuntime,
        settings: WheelWorldSettings,
    ) -> &[BoardCollision] {
        let poses = board.part_transforms();
        let volumes: Vec<_> = BodyId::ORDER[..4]
            .iter()
            .filter_map(|&id| {
                let body = &board.bodies()[id.index()];
                (body.state_flags != 1).then_some(BoardWorldVolume {
                    body: CollisionBody::Board(id),
                    primitive: ContactPrimitive::Sphere(Sphere {
                        center: poses[id.index()].translation,
                        radius: settings.radius,
                    }),
                    linear_velocity: body.rates.linear_velocity,
                    material: settings.material,
                })
            })
            .collect();
        self.query_primitives(&volumes, settings.query, settings.retention)
    }

    /// World-space shapes come from the live part poses and authored children.
    /// Cluster bounds include shape radii and the maximum predictive padding.
    /// Candidate pairs retain world-triangle then moving-volume order.
    pub fn query_primitives(
        &mut self,
        volumes: &[BoardWorldVolume],
        query: WorldContactSettings,
        retention: ContactRetentionSettings,
    ) -> &[BoardCollision] {
        self.contacts.clear();
        self.buffer.count = 0;
        self.buffer.flushed = 0;
        self.buffer.dropped = 0;
        self.buffer.full = 0;
        self.buffer.capacity = retention.capacity;
        self.buffer.distance_squared_threshold = retention.duplicate_distance_squared;
        self.buffer.deferred_reduction = u8::from(retention.deferred_reduction);
        // SkateV (park slideshow: 23 ms steps while riding, 3 ms on foot): no volumes, no contacts. The
        // plugin rides with the skater's body off the static world (WORLD_COLLISION 4 / 6), so the solve's skeleton
        // query came here with none; their union bounds were then None, which `candidate_ranges` reads as "unbounded"
        // and answers with every triangle of the area (~450k), scanned below once per step for nothing.
        if volumes.is_empty() {
            return &self.contacts;
        }
        let padding =
            if query.volume_padding.is_finite() && query.maximum_separating_distance.is_finite() {
                query.volume_padding.max(0.) + query.maximum_separating_distance.max(0.)
            } else {
                f32::INFINITY
            };
        let volume_bounds: Vec<_> = volumes
            .iter()
            .map(|v| {
                primitive_bounds(v.primitive)
                    .map(|b| conservative_bounds(b, padding + self.maximum_fatness))
            })
            .collect();
        let bounds: Option<Vec<_>> = volume_bounds.iter().copied().collect();
        let bounds = bounds
            .and_then(|b| Bounds::from_points(b.iter().flat_map(|b| [b.min, b.max])))
            .map(|b| b.expanded(padding));
        let candidates: Vec<_> = if self.skip_static {
            Vec::new()
        } else {
            self.candidate_ranges(bounds).into_iter().flatten().collect()
        };
        let triangles = &self.triangles;
        let triangle_bounds = &self.triangle_bounds;
        let imported_floor_seams = self.imported_floor_seams;
        // The seam filters below scan their candidate list up to ~30 times per contact (coplanar_gap_contact walks a
        // wheelbase in 2.5 cm steps). Each of them only accepts walkable faces (normal y not under
        // IMPORTED_SEAM_MIN_UP) whose plan bounds hold a probe point within SEAM_REACH of the contact, so they get those
        // candidates alone, in candidate order: same answers, a fraction of the scanning in dense areas.
        let prefilter = imported_floor_seams && self.seam_prefilter;
        let walkable: Vec<usize> = if prefilter {
            candidates.iter().copied().filter(|&i| !(triangles[i].triangle.feature.normal.y < IMPORTED_SEAM_MIN_UP)).collect()
        } else {
            Vec::new()
        };
        let mut near_contact: Vec<usize> = Vec::new();
        // the walkable moving mesh triangles within the seam filters' reach of the
        // query (unbounded: all), the moving neighbours of every lateral contact, static or moving (a static floor's
        // edge with a mat beyond it; a prop's own seams)
        let mesh_count = self.dynamic_mesh_count;
        let (dynamic, dynamic_bounds, dynamic_entities) = (&self.dynamic, &self.dynamic_bounds, &self.dynamic_entities);
        let reach = bounds.map(|b| b.expanded(SEAM_REACH));
        let moving_seams = imported_floor_seams && !self.skip_dynamic && mesh_count > 0;
        let dynamic_chunks = &self.dynamic_chunks;
        // built on the first lateral contact that needs it (none: no scan of the moving mesh)
        let mut moving_walkable: Option<Vec<usize>> = None;
        let walkable_moving = |cache: &mut Option<Vec<usize>>| {
            if cache.is_none() {
                *cache = Some(
                    chunk_indices(dynamic_chunks, |u| reach.is_none_or(|r| u.overlaps(r)))
                        .filter(|&j| {
                            j < mesh_count
                                && !(dynamic[j].triangle.feature.normal.y < IMPORTED_SEAM_MIN_UP)
                                && reach.is_none_or(|r| dynamic_bounds[j].overlaps(r))
                        })
                        .collect(),
                );
            }
        };
        let mut near_moving: Vec<usize> = Vec::new();
        let projectors: Vec<normal_prefilter::Projector> = if self.normal_prefilter && (!candidates.is_empty() || !self.dynamic.is_empty()) {
            volumes.iter().map(|v| normal_prefilter::Projector::new(v.primitive)).collect()
        } else {
            Vec::new()
        };
        // The union of the volumes' pair bounds (None when one has none or a non-finite one: it meets every triangle).
        // A triangle missing it misses every volume's bounds, so the pair test below would skip it for each volume.
        let pair_union = volume_bounds.iter().copied().collect::<Option<Vec<Bounds>>>().and_then(|b| {
            let finite = |v: Vector3| v.x.is_finite() && v.y.is_finite() && v.z.is_finite();
            if !b.iter().all(|x| finite(x.min) && finite(x.max)) {
                return None;
            }
            let mut u = *b.first()?;
            for x in &b[1..] {
                u.min = Vector3::new(u.min.x.min(x.min.x), u.min.y.min(x.min.y), u.min.z.min(x.min.z));
                u.max = Vector3::new(u.max.x.max(x.max.x), u.max.y.max(x.max.y), u.max.z.max(x.max.z));
            }
            Some(u)
        });
        let output = &mut self.contacts;
        let mut publish = |records: &[ContactRecord]| {
            output.extend(records.iter().map(collision_from_record));
        };
        for &index in &candidates {
            if pair_union.is_some_and(|u| !triangle_bounds[index].overlaps(u)) {
                continue;
            }
            let entry = &triangles[index];
            for (v, (volume, volume_bounds)) in volumes.iter().zip(&volume_bounds).enumerate() {
                // Canonical metadata selects clusters, not narrow-phase validity.
                // Apply the same conservative pair bounds to unindexed worlds:
                // the recovered predictor assumes a nearby triangle candidate.
                if volume_bounds.is_some_and(|b| !self.triangle_bounds[index].overlaps(b)) {
                    continue;
                }
                if projectors.get(v).is_some_and(|p| normal_prefilter::separated(p, volume.linear_velocity, &entry.triangle, query)) {
                    continue;
                }
                let Some(manifold) = primitive_triangle_world_contacts(
                    volume.primitive,
                    entry.triangle,
                    volume.linear_velocity,
                    query,
                ) else {
                    continue;
                };
                let material = combine_contact_materials(volume.material, entry.material);
                for pair in &manifold.points[..manifold.count] {
                    let candidates: &[usize] = if prefilter {
                        seam_candidates(&walkable, pair.b, triangle_bounds[index], triangle_bounds, &mut near_contact);
                        &near_contact
                    } else {
                        &candidates
                    };
                    // moving neighbours only for a lateral contact (every filter passes the rest) near moving mesh
                    near_moving.clear();
                    if moving_seams && manifold.normal.x.hypot(manifold.normal.z) >= 0.05 {
                        walkable_moving(&mut moving_walkable);
                        if let Some(list) = &moving_walkable {
                            seam_candidates(list, pair.b, triangle_bounds[index], dynamic_bounds, &mut near_moving);
                        }
                    }
                    let near = Near::statics(candidates, triangles, triangle_bounds).with_moving(&near_moving, dynamic, dynamic_bounds);
                    let internal = imported_floor_seams && internal_floor_edge(NearKey::Static(index), entry, pair.b, manifold.normal, near);
                    let gap = imported_floor_seams
                        && !internal
                        && (coplanar_gap(entry, pair.b, manifold.normal, near)
                            || sheet_lip(pair.b, manifold.normal, near)
                            || wheel_step(volume.body, pair.a, pair.b, manifold.normal, near)
                            || deck_clears_face(volume.body, pair.a, manifold.normal, volume.linear_velocity, &entry.triangle.vertices));
                    let internal = internal || gap;
                    // SkateV diagnostic (HOST replays only): SKATEV_CONTACT_TRACE=1
                    // prints non-floor static contacts (2: all) with their source
                    // triangle; `seam` marks contacts the seam filter dropped.
                    let level = contact_trace_level();
                    if level >= 2 || (level == 1 && manifold.normal.y.abs() < 0.9) {
                        eprintln!(
                            "CONTACT{} body={:?} tri={index} a=({:.3},{:.3},{:.3}) b=({:.3},{:.3},{:.3}) n=({:.3},{:.3},{:.3}) v=({:.2},{:.2},{:.2}) face=({:.3},{:.3},{:.3})",
                            if gap { "-gap" } else if internal { "-seam" } else { "" },
                            volume.body, pair.a.x, pair.a.y, pair.a.z, pair.b.x, pair.b.y, pair.b.z,
                            manifold.normal.x, manifold.normal.y, manifold.normal.z,
                            volume.linear_velocity.x, volume.linear_velocity.y, volume.linear_velocity.z,
                            entry.triangle.feature.normal.x, entry.triangle.feature.normal.y,
                            entry.triangle.feature.normal.z,
                        );
                    }
                    if internal {
                        continue;
                    }
                    let contact = RetailContactInput {
                        position_on_a: pair.a,
                        position_on_b: pair.b,
                        normal: manifold.normal,
                        restitution: material.restitution,
                        static_friction: material.static_friction,
                        dynamic_friction: material.dynamic_friction,
                        tag: entry.tag,
                    };
                    let Some(slot) = self.buffer.allocate(&mut publish) else {
                        self.buffer.flush(&mut publish);
                        return &self.contacts;
                    };
                    self.buffer.records[slot] = retention_record(volume.body, contact);
                    //8277C23C removes the most recent record on rejection.
                    if self.buffer.last_is_duplicate() {
                        self.buffer.count -= 1;
                    }
                }
            }
        }
        // SkateV: moving host geometry, after every static candidate.
        let dynamic_hits = &mut self.dynamic_hits;
        let mut dynamic_groups = DynamicGroups::default();
        // a run is skipped only when every volume has bounds and misses its union (the per-triangle test below
        // would skip each of its triangles for each volume)
        let skip_dynamic = self.skip_dynamic;
        let runs = chunk_indices(&self.dynamic_chunks, |u| {
            !skip_dynamic && !volume_bounds.iter().all(|b| b.is_some_and(|b| !u.overlaps(b)))
        });
        // the moving volumes' probe triangles (after the mesh) never make contacts; the volumes do, below
        // moving mesh contacts pass the same imported seam filters as static ones, with
        // their entity's own mesh and the static world near them as neighbours (`Near`)
        let mut near_static = Vec::new();
        for i in runs.filter(|&i| i < mesh_count) {
            let (entry, entry_bounds, &entity) = (&dynamic[i], &dynamic_bounds[i], &dynamic_entities[i]);
            for (v, (volume, volume_bounds)) in volumes.iter().zip(&volume_bounds).enumerate() {
                if volume_bounds.is_some_and(|b| !entry_bounds.overlaps(b)) {
                    continue;
                }
                let mapped = self.dynamic_bodies.get(&entity).copied();
                let relative = match mapped {
                    Some((_, v)) => Vector3::new(
                        volume.linear_velocity.x - v.x,
                        volume.linear_velocity.y - v.y,
                        volume.linear_velocity.z - v.z,
                    ),
                    None => volume.linear_velocity,
                };
                // the seam filters judge the volume's true motion against the prop, as
                // the static path does; the mirror below only feeds the predictive range
                let true_relative = relative;
                // SkateV: host triangles are two-sided, but the query's predictive range (one frame of
                // approach, world_separation_limit) counts only motion against the face normal: a fast volume
                // behind the face (a mirrored prop, the underside of a thin sign or roof) got the padding alone and
                // could pass through in one step. The velocity only feeds that range, so it is mirrored across the
                // face for a volume behind a two-sided triangle: its approach is measured toward the side it is on.
                let relative = match primitive_bounds(volume.primitive) {
                    Some(b) if entry.triangle.feature.flags & TriangleFeature::ONE_SIDED == 0 => {
                        let n = entry.triangle.feature.normal;
                        let p = entry.triangle.vertices[0];
                        let c = Vector3::new((b.min.x + b.max.x) * 0.5, (b.min.y + b.max.y) * 0.5, (b.min.z + b.max.z) * 0.5);
                        // the shape's own centre (its padded query bounds can be unbounded); NaN compares false
                        if dot3(n, Vector3::new(c.x - p.x, c.y - p.y, c.z - p.z)) < 0.0 {
                            let k = 2.0 * dot3(n, relative);
                            Vector3::new(relative.x - k * n.x, relative.y - k * n.y, relative.z - k * n.z)
                        } else {
                            relative
                        }
                    }
                    _ => relative,
                };
                // the same exact pre-test as the static pairs, with the velocity the query gets
                if projectors.get(v).is_some_and(|p| normal_prefilter::separated(p, relative, &entry.triangle, query)) {
                    continue;
                }
                let Some(manifold) = primitive_triangle_world_contacts(
                    volume.primitive,
                    entry.triangle,
                    relative,
                    query,
                ) else {
                    continue;
                };
                // SkateV (props reacted while clearly not touched): the query makes contacts up to
                // the one-frame approach (+ padding, at most 0.55 m) ahead, for the solver; a hit (reactions, knocks)
                // is only a contact whose gap along the normal (B toward A) is at most HIT_TOUCH
                let mut kept = manifold.points.map(|_| true);
                let lateral = manifold.normal.x.hypot(manifold.normal.z);
                if imported_floor_seams && lateral >= 0.05 {
                    for (k, pair) in manifold.points[..manifold.count].iter().enumerate() {
                        let statics: &[usize] = if prefilter {
                            seam_candidates(&walkable, pair.b, *entry_bounds, triangle_bounds, &mut near_static);
                            &near_static
                        } else {
                            &candidates
                        };
                        walkable_moving(&mut moving_walkable);
                        if let Some(list) = &moving_walkable {
                            seam_candidates(list, pair.b, *entry_bounds, dynamic_bounds, &mut near_moving);
                        }
                        near_moving.retain(|&j| dynamic_entities[j] == entity);
                        let near = Near::statics(statics, triangles, triangle_bounds).with_moving(&near_moving, dynamic, dynamic_bounds);
                        kept[k] = !(internal_floor_edge(NearKey::Moving(i), entry, pair.b, manifold.normal, near)
                            || coplanar_gap(entry, pair.b, manifold.normal, near)
                            || sheet_lip(pair.b, manifold.normal, near)
                            || wheel_step(volume.body, pair.a, pair.b, manifold.normal, near)
                            || deck_clears_face(volume.body, pair.a, manifold.normal, true_relative, &entry.triangle.vertices));
                    }
                }
                // SkateV diagnostic: SKATEV_CONTACT_TRACE as for static contacts; `CONTACT-moving`
                // with the entity and its mesh triangle, `-seam` marks points the seam filters dropped
                let level = contact_trace_level();
                if level >= 2 || (level == 1 && manifold.normal.y.abs() < 0.9) {
                    for (pair, &k) in manifold.points[..manifold.count].iter().zip(&kept) {
                        eprintln!(
                            "CONTACT-moving{} body={:?} entity={entity} tri={i} a=({:.3},{:.3},{:.3}) b=({:.3},{:.3},{:.3}) n=({:.3},{:.3},{:.3}) v=({:.2},{:.2},{:.2}) face=({:.3},{:.3},{:.3})",
                            if k { "" } else { "-seam" },
                            volume.body, pair.a.x, pair.a.y, pair.a.z, pair.b.x, pair.b.y, pair.b.z,
                            manifold.normal.x, manifold.normal.y, manifold.normal.z,
                            true_relative.x, true_relative.y, true_relative.z,
                            entry.triangle.feature.normal.x, entry.triangle.feature.normal.y,
                            entry.triangle.feature.normal.z,
                        );
                    }
                }
                // a hit (reactions, knocks) is a kept contact touching
                let touching = manifold.points[..manifold.count].iter().zip(&kept).any(|(p, &k)| {
                    k && (p.a.x - p.b.x) * manifold.normal.x + (p.a.y - p.b.y) * manifold.normal.y + (p.a.z - p.b.z) * manifold.normal.z
                        <= HIT_TOUCH
                });
                if touching && !dynamic_hits.iter().any(|h| h.0 == entity) {
                    dynamic_hits.push((entity, manifold.points[0].b, manifold.normal));
                }
                let material = combine_contact_materials(volume.material, entry.material);
                for pair in manifold.points[..manifold.count].iter().zip(&kept).filter(|p| *p.1).map(|p| p.0) {
                    let contact = RetailContactInput {
                        position_on_a: pair.a,
                        position_on_b: pair.b,
                        normal: manifold.normal,
                        restitution: material.restitution,
                        static_friction: material.static_friction,
                        dynamic_friction: material.dynamic_friction,
                        tag: entry.tag,
                    };
                    let mut record = retention_record(volume.body, contact);
                    if let Some((body, _)) = mapped {
                        record[7] = body.contact_id();
                    }
                    dynamic_groups.add(v, entity, entry.triangle.feature.normal, query.volume_padding, record);
                }
            }
        }
        // SkateV: a moving host mesh is finely tessellated next to the static world (a 1.5k-triangle prop:
        // a body part resting on it touched dozens of its triangles), and each touched triangle gave its own points:
        // 400-1900 contacts a tick against ~20 elsewhere, and the solver ran 5-25x slower (30-50 ms steps in game
        // while the rider lay on or stood against one). Each volume's points on one entity, per facing of the mesh
        // (the triangle's face normal turned toward the contact normal: host triangles are two-sided; facings within
        // DYNAMIC_GROUP_COS), are cut to the retail 4-point manifold (deepest, farthest, widest, fourth:
        // select_contact_points), ranked by each point's own gap. Near face contacts (normal along the facing, gap
        // within the volume padding) and the rest (edge / vertex points of the small triangles around, the predictive
        // halo) are cut separately, so the halo's far-apart points never take the support slots of a resting body:
        // at most 8 per volume, entity and facing. Each kept record keeps its own normal.
        for record in dynamic_groups.reduced() {
            let Some(slot) = self.buffer.allocate(&mut publish) else {
                self.buffer.flush(&mut publish);
                return &self.contacts;
            };
            self.buffer.records[slot] = record;
            if self.buffer.last_is_duplicate() {
                self.buffer.count -= 1;
            }
        }
        // SkateV: the moving volumes, after the moving triangles. Each pair is
        // Skate's own primitive pair query (the one remote actors' and host peds' parts meet the rider with), padded as
        // the world query pads a volume (`volume_padding`) plus the host's predictive range: the approach the
        // relative velocity covers in the world query's literal 1/60 s, up to `maximum_separating_distance` (as
        // `world_separation_limit`, measured along the motion since a pair has no face normal before the query).
        let volume_count = if skip_dynamic { 0 } else { self.dynamic_volumes.len() };
        for d in 0..volume_count {
            let (dynamic, dynamic_bounds) = (self.dynamic_volumes[d], self.dynamic_volume_bounds[d]);
            for (volume, volume_bounds) in volumes.iter().zip(&volume_bounds) {
                if let (Some(a), Some(b)) = (volume_bounds, dynamic_bounds)
                    && !a.overlaps(b)
                {
                    continue;
                }
                let mapped = self.dynamic_bodies.get(&dynamic.entity).copied();
                let relative = match mapped {
                    Some((_, v)) => Vector3::new(
                        volume.linear_velocity.x - v.x,
                        volume.linear_velocity.y - v.y,
                        volume.linear_velocity.z - v.z,
                    ),
                    None => volume.linear_velocity,
                };
                let approach = dot3(relative, relative).sqrt() * f32::from_bits(0x3C88_8889);
                let approach = if approach.is_finite() { approach.min(query.maximum_separating_distance.max(0.0)) } else { 0.0 };
                let settings = PrimitivePairSettings {
                    padding_a: query.volume_padding,
                    padding_b: 0.0,
                    additional_padding: approach,
                    edge_cos_bend_normal_threshold: query.edge_cos_bend_normal_threshold,
                    convexity_epsilon: query.convexity_epsilon,
                };
                let Some(manifold) = primitive_pair_contacts(volume.primitive, dynamic.primitive, settings) else {
                    continue;
                };
                let touching = manifold.points[..manifold.count].iter().any(|p| {
                    (p.a.x - p.b.x) * manifold.normal.x + (p.a.y - p.b.y) * manifold.normal.y + (p.a.z - p.b.z) * manifold.normal.z
                        <= HIT_TOUCH
                });
                if touching && !dynamic_hits.iter().any(|h| h.0 == dynamic.entity) {
                    dynamic_hits.push((dynamic.entity, manifold.points[0].b, manifold.normal));
                }
                let material = combine_contact_materials(volume.material, dynamic.material);
                for pair in &manifold.points[..manifold.count] {
                    let contact = RetailContactInput {
                        position_on_a: pair.a,
                        position_on_b: pair.b,
                        normal: manifold.normal,
                        restitution: material.restitution,
                        static_friction: material.static_friction,
                        dynamic_friction: material.dynamic_friction,
                        tag: dynamic.tag,
                    };
                    let mut record = retention_record(volume.body, contact);
                    if let Some((body, _)) = mapped {
                        record[7] = body.contact_id();
                    }
                    let Some(slot) = self.buffer.allocate(&mut publish) else {
                        self.buffer.flush(&mut publish);
                        return &self.contacts;
                    };
                    self.buffer.records[slot] = record;
                    if self.buffer.last_is_duplicate() {
                        self.buffer.count -= 1;
                    }
                }
            }
        }
        self.buffer.flush(&mut publish);
        &self.contacts
    }

    /// SkateV (GTA VI port, 2026-12-10): as `query_primitives`, moving host
    /// geometry only (cars, props); static triangles never fill its buffer.
    pub fn query_dynamic_primitives(
        &mut self,
        volumes: &[BoardWorldVolume],
        query: WorldContactSettings,
        retention: ContactRetentionSettings,
    ) -> &[BoardCollision] {
        self.skip_static = true;
        let _ = self.query_primitives(volumes, query, retention);
        self.skip_static = false;
        &self.contacts
    }

    /// SkateV (ground support): as `query_primitives`, static triangles only; the
    /// moving host geometry (cars, props) never fills its buffer and the touch record is left as it is.
    pub fn query_static_primitives(
        &mut self,
        volumes: &[BoardWorldVolume],
        query: WorldContactSettings,
        retention: ContactRetentionSettings,
    ) -> &[BoardCollision] {
        self.skip_dynamic = true;
        let _ = self.query_primitives(volumes, query, retention);
        self.skip_dynamic = false;
        &self.contacts
    }

    /// SkateV (ground support): the bounds of one host entity's dynamic mesh triangles (not its volumes' probe
    /// triangles) as installed (a struck body's shifted with it), in the frame at `origin` with axes `basis`
    /// (columns): the lowest and highest local coordinates of its vertices. None when the entity has no triangles, or
    /// when the frame or a bound is not finite (a NaN box has no primitive bounds, which the query reads as unbounded:
    /// it would meet every static triangle of the area).
    pub fn dynamic_entity_bounds(&self, entity: u32, origin: Vector3, basis: crate::math::Basis3) -> Option<(Vector3, Vector3)> {
        let finite = |v: Vector3| v.x.is_finite() && v.y.is_finite() && v.z.is_finite();
        if !finite(origin) || !basis.columns.iter().flatten().all(|c| c.is_finite()) {
            return None;
        }
        let axes = basis.columns.map(|c| Vector3::new(c[0], c[1], c[2]));
        let mut out: Option<(Vector3, Vector3)> = None;
        let mesh = self.dynamic_mesh_count;
        let runs = self.dynamic_runs.iter().filter(|run| run.0 == entity && run.1 < mesh);
        for t in runs.flat_map(|run| &self.dynamic[run.1..run.2.min(mesh)]) {
            for v in t.triangle.vertices {
                let d = Vector3::new(v.x - origin.x, v.y - origin.y, v.z - origin.z);
                let l = Vector3::new(dot3(d, axes[0]), dot3(d, axes[1]), dot3(d, axes[2]));
                out = Some(match out {
                    None => (l, l),
                    Some((lo, hi)) => (
                        Vector3::new(lo.x.min(l.x), lo.y.min(l.y), lo.z.min(l.z)),
                        Vector3::new(hi.x.max(l.x), hi.y.max(l.y), hi.z.max(l.z)),
                    ),
                });
            }
        }
        out.filter(|&(lo, hi)| finite(lo) && finite(hi))
    }

    /// SkateV: one host entity's moving volumes as queried (a struck body's
    /// shifted with it).
    pub fn dynamic_entity_volumes(&self, entity: u32) -> impl Iterator<Item = &DynamicVolume> + '_ {
        self.dynamic_volumes.iter().filter(move |v| v.entity == entity)
    }

    pub fn contacts(&self) -> &[BoardCollision] {
        &self.contacts
    }

    pub fn dropped_contacts(&self) -> u32 {
        self.buffer.dropped
    }
}

/// SkateV: one volume's contacts on one moving entity whose triangles face within this cosine (~25 degrees)
/// share one reduced manifold; a corner or edge the body part touches keeps a manifold per face.
const DYNAMIC_GROUP_COS: f32 = 0.9;

fn dot3(a: Vector3, b: Vector3) -> f32 {
    a.x * b.x + a.y * b.y + a.z * b.z
}

/// SkateV: moving host geometry's contact records grouped per (volume, entity, facing, near face or halo),
/// in first-seen order, each with its gap along its own normal, for the reduction in `query_primitives`.
#[derive(Default)]
struct DynamicGroups {
    groups: Vec<DynamicGroup>,
}

struct DynamicGroup {
    volume: usize,
    entity: u32,
    /// the face normal turned toward the contacts (B to A)
    facing: Vector3,
    near: bool,
    records: Vec<(ContactRecord, f32)>,
}

impl DynamicGroups {
    fn add(&mut self, volume: usize, entity: u32, face: Vector3, padding: f32, record: ContactRecord) {
        let at = |o: usize| Vector3::new(f32::from_bits(record[o]), f32::from_bits(record[o + 1]), f32::from_bits(record[o + 2]));
        let (a, b, n) = (at(0), at(4), at(8));
        let gap = dot3(n, Vector3::new(a.x - b.x, a.y - b.y, a.z - b.z));
        // two-sided host triangles: a volume behind the face gets contact normals against the winding
        let facing = if dot3(face, n) < 0.0 { Vector3::new(-face.x, -face.y, -face.z) } else { face };
        let near = dot3(n, facing) > DYNAMIC_GROUP_COS && gap <= padding.max(0.0);
        let same = |g: &&mut DynamicGroup| {
            g.volume == volume && g.entity == entity && g.near == near && dot3(g.facing, facing) > DYNAMIC_GROUP_COS
        };
        match self.groups.iter_mut().find(same) {
            Some(g) => g.records.push((record, gap)),
            None => self.groups.push(DynamicGroup { volume, entity, facing, near, records: vec![(record, gap)] }),
        }
    }

    /// Each group's records, cut to at most 4 by the retail point selection on their own gaps, in candidate order.
    fn reduced(self) -> impl Iterator<Item = ContactRecord> {
        self.groups.into_iter().flat_map(|g| {
            if g.records.len() <= 4 {
                return g.records.into_iter().map(|(r, _)| r).collect::<Vec<_>>();
            }
            let f = g.facing;
            let a: Vec<[f32; 3]> =
                g.records.iter().map(|(r, _)| [f32::from_bits(r[0]), f32::from_bits(r[1]), f32::from_bits(r[2])]).collect();
            // B placed along the facing at each point's own gap, so the selection's depth dot(facing, a - b) is that gap
            let b: Vec<[f32; 3]> = a
                .iter()
                .zip(&g.records)
                .map(|(p, (_, gap))| [p[0] - f.x * gap, p[1] - f.y * gap, p[2] - f.z * gap])
                .collect();
            let mut pick = [0u32; 4];
            let n = super::world_contact::select_contact_points(&a, &b, [f.x, f.y, f.z], &mut pick);
            let mut keep: Vec<usize> = pick[..n].iter().map(|&i| i as usize).filter(|&i| i < g.records.len()).collect();
            keep.sort_unstable();
            keep.dedup();
            keep.into_iter().map(|i| g.records[i].0).collect()
        })
    }
}

/// Up component of a walkable face for SkateV's imported seam filter
/// (cos 25.8 degrees, the curb-bevel walkable top limit in skatev-runtime).
const IMPORTED_SEAM_MIN_UP: f32 = 0.9;

/// How far from a contact (plan distance) the seam filters probe: coplanar_gap_contact walks one wheelbase (rounded up
/// to its 2.5 cm step) away from the contact; the other probes reach 3 cm. 10 cm spare.
const SEAM_REACH: f32 = RETAIL_DECK_MID_LENGTH + RETAIL_TRUCK_Z_POSITION_FRONT + RETAIL_TRUCK_Z_POSITION_BACK + 0.1;

/// The `walkable` candidates whose plan bounds reach the seam filters' probe region, in order, into `out`. Every probe
/// rejects a face whose plan bounds (+1 mm) miss its point, and every probe point lies within SEAM_REACH of the contact
/// or is a corner of the source triangle (`walkable_above` in imported_internal_floor_edge), so the region is the
/// contact square united with the source's bounds (+2 mm): the filters see every face they could accept. Non-finite
/// values make the region unbounded (every face kept).
fn seam_candidates(walkable: &[usize], contact: Vector3, source: Bounds, bounds: &[Bounds], out: &mut Vec<usize>) {
    out.clear();
    let r = SEAM_REACH;
    let (x0, x1) = ((contact.x - r).min(source.min.x - 0.002), (contact.x + r).max(source.max.x + 0.002));
    let (z0, z1) = ((contact.z - r).min(source.min.z - 0.002), (contact.z + r).max(source.max.z + 0.002));
    let open = !(x0.is_finite() && x1.is_finite() && z0.is_finite() && z1.is_finite());
    out.extend(walkable.iter().copied().filter(|&i| {
        let b = bounds[i];
        open || !(b.max.x < x0 || b.min.x > x1 || b.max.z < z0 || b.min.z > z1)
    }));
}

fn contact_trace_level() -> u8 {
    static LEVEL: std::sync::OnceLock<u8> = std::sync::OnceLock::new();
    *LEVEL.get_or_init(|| std::env::var("SKATEV_CONTACT_TRACE").ok().and_then(|v| v.parse().ok()).unwrap_or(0))
}

fn imported_internal_floor_edge(
    source_index: usize,
    source: &WorldTriangle,
    contact: Vector3,
    contact_normal: Vector3,
    candidates: &[usize],
    triangles: &[WorldTriangle],
    bounds: &[Bounds],
) -> bool {
    internal_floor_edge(NearKey::Static(source_index), source, contact, contact_normal, Near::statics(candidates, triangles, bounds))
}

/// SkateV: the seam filters' neighbours around one contact, static and moving alike:
/// static candidates (indices into the static triangles) and moving mesh triangles (indices into `dynamic`), told
/// apart by `NearKey`. A moving mesh contact's neighbours are its entity's own mesh and the static world near it (a
/// prop's internal seams; a mat's edge on a floor's edge); a static contact's are the static world's, as before.
#[derive(Clone, Copy)]
struct Near<'a> {
    statics: (&'a [usize], &'a [WorldTriangle], &'a [Bounds]),
    moving: (&'a [usize], &'a [WorldTriangle], &'a [Bounds]),
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum NearKey {
    Static(usize),
    Moving(usize),
}

impl<'a> Near<'a> {
    fn statics(candidates: &'a [usize], triangles: &'a [WorldTriangle], bounds: &'a [Bounds]) -> Self {
        Self { statics: (candidates, triangles, bounds), moving: (&[], &[], &[]) }
    }

    fn with_moving(self, candidates: &'a [usize], triangles: &'a [WorldTriangle], bounds: &'a [Bounds]) -> Self {
        Self { moving: (candidates, triangles, bounds), ..self }
    }

    fn iter(self) -> impl Iterator<Item = (NearKey, &'a WorldTriangle, &'a Bounds)> + 'a {
        let ((c, t, b), (mc, mt, mb)) = (self.statics, self.moving);
        c.iter()
            .map(move |&i| (NearKey::Static(i), &t[i], &b[i]))
            .chain(mc.iter().map(move |&i| (NearKey::Moving(i), &mt[i], &mb[i])))
    }
}

fn internal_floor_edge(source_key: NearKey, source: &WorldTriangle, contact: Vector3, contact_normal: Vector3, near: Near<'_>) -> bool {
    let face = source.triangle.feature.normal;
    let lateral = contact_normal.x.hypot(contact_normal.z);
    if lateral < 0.05 {
        return false;
    }
    let probe = |sign: f32| {
        Vector3::new(
            contact.x + sign * 0.005 * contact_normal.x / lateral,
            contact.y,
            contact.z + sign * 0.005 * contact_normal.z / lateral,
        )
    };
    if face.y >= IMPORTED_SEAM_MIN_UP && contact_normal.y > -0.5 {
        // A walkable triangle's exposed edge is internal only where another
        // coplanar walkable face covers the point immediately beyond it. This
        // includes sloped faces (ramp plies, curb-bevel toes coplanar with a
        // ramp) and edge contacts whose normal is nearly horizontal: at a
        // coplanar seam those are ghosts that stop the board dead. A body
        // under the face (normal pointing down) is never filtered.
        let mut beyond = probe(1.);
        let origin = source.triangle.vertices[0];
        beyond.y =
            origin.y - (face.x * (beyond.x - origin.x) + face.z * (beyond.z - origin.z)) / face.y;
        return !point_in_floor_triangle(beyond, source.triangle.vertices) && floor_at(beyond, Some(source_key), Some(face), near);
    }
    // A brush side ending at floor height is also internal when the same
    // floor spans both sides. This catches buried sides of overlapping brush
    // boxes without removing a true curb or a wall rising above the floor.
    // A vertex higher than the contact still makes a wall, unless a walkable
    // face covers it from above (a riser buried under a ramp lip whose edge
    // is not level, beneath a coplanar curb-bevel toe).
    if face.y.abs() > 0.2
        || source
            .triangle
            .vertices
            .iter()
            .any(|&p| p.y > contact.y + 0.01 && !walkable_above(p, near))
    {
        return false;
    }
    // "Both sides" means across the side face: probe along its own horizontal
    // normal. SkateV: the probes followed the contact normal, so an
    // upward contact on a sloped wall top's edge (normal tilted along the
    // slope) probed along the edge, found the top on both sides and dropped
    // the support; a board sunk under the one-sided top fell through it.
    let across = face.x.hypot(face.z);
    let side = |sign: f32| {
        Vector3::new(contact.x + sign * 0.005 * face.x / across, contact.y, contact.z + sign * 0.005 * face.z / across)
    };
    floor_at(side(-1.), None, None, near) && floor_at(side(1.), None, None, near)
}

/// SkateV near-coplanar gap rule (owner direction 2026-10-02): a seam, crack
/// or narrow gap across which the riding surface continues in the same plane
/// must neither snag nor kick the board; a real curb, ledge or wall must stay
/// an obstacle. Board scale comes from retail data: the gap must be narrower
/// than the wheelbase (truck centres, `authored_body_transforms`) and no
/// deeper than the board's ground clearance under the deck (wheel radius
/// below the truck, `drive_frames`). A contact pushing the board back
/// horizontally against the far side of such a gap is dropped; the
/// continuing surface's own contacts then lift the wheel along that
/// surface's normal, so the dip and rise remain.
fn coplanar_gap_contact(
    source: &WorldTriangle,
    contact: Vector3,
    contact_normal: Vector3,
    candidates: &[usize],
    triangles: &[WorldTriangle],
    bounds: &[Bounds],
) -> bool {
    coplanar_gap(source, contact, contact_normal, Near::statics(candidates, triangles, bounds))
}

fn coplanar_gap(source: &WorldTriangle, contact: Vector3, contact_normal: Vector3, near: Near<'_>) -> bool {
    let wheelbase = RETAIL_DECK_MID_LENGTH
        + RETAIL_TRUCK_Z_POSITION_FRONT
        + RETAIL_TRUCK_Z_POSITION_BACK;
    let clearance = RETAIL_WHEEL_RADIUS - RETAIL_TRUCK_Y_POSITION;
    // Only a lateral push is an artifact; vertical response always stays.
    let lateral = contact_normal.x.hypot(contact_normal.z);
    if lateral < 0.5 {
        return false;
    }
    let (dx, dz) = (contact_normal.x / lateral, contact_normal.z / lateral);
    let face = source.triangle.feature.normal;
    // The far side: the walkable surface just beyond the contact (away from
    // the board), at or above it and within the clearance.
    let beyond = (contact.x - dx * 0.03, contact.z - dz * 0.03);
    let top = source.triangle.vertices.iter().map(|v| v.y).fold(contact.y, f32::max);
    let far = walkable_surfaces(beyond.0, beyond.1, near)
        .filter(|(h, _, _)| *h >= contact.y - 0.01 && *h <= top + 0.02 && *h <= contact.y + clearance)
        .max_by(|a, b| a.0.total_cmp(&b.0));
    let Some((far_h, far_n, _)) = far else { return false };
    if face.y >= IMPORTED_SEAM_MIN_UP && face.x * far_n.x + face.y * far_n.y + face.z * far_n.z < 0.9986 {
        return false;
    }
    let far_point = Vector3::new(beyond.0, far_h, beyond.1);
    let plane_at = |x: f32, z: f32| far_point.y - (far_n.x * (x - far_point.x) + far_n.z * (z - far_point.z)) / far_n.y;
    // The near side: the same plane must carry on within a wheelbase, and
    // the gap between must be no deeper than the clearance.
    let mut deepest = (plane_at(contact.x, contact.z) - contact.y).max(0.0);
    let steps = (wheelbase / 0.025).ceil() as usize;
    for k in 0..=steps {
        let s = k as f32 * 0.025;
        let (x, z) = (contact.x + dx * s, contact.z + dz * s);
        let plane = plane_at(x, z);
        let mut level = false;
        for (h, n, _) in walkable_surfaces(x, z, near) {
            if h > plane + 0.01 {
                continue;
            }
            if (h - plane).abs() <= 0.01 && n.x * far_n.x + n.y * far_n.y + n.z * far_n.z >= 0.9986 {
                level = true;
            } else if plane - h <= clearance + 0.25 {
                deepest = deepest.max(plane - h);
            }
        }
        if level && s > 0.0 {
            return deepest <= clearance;
        }
    }
    false
}

/// SkateV stacked-sheet rule (owner direction 2026-10-02: "make the plank
/// lips passable"). GTA builds piles of plywood sheets (Del Perro parking
/// roof kicker, visual and collision identical) as overlapping boxes whose
/// edges stand proud of the sheet below. A lateral contact is dropped at
/// the edge of an upper sheet lying on the surface the board rides (that
/// surface continues underneath the upper sheet, within 1.5 cm and 5
/// degrees), and at a lower sheet's edge tucked under the sheet the board
/// rides (a walkable sheet overhangs it on the board's side). Steps are
/// limited to the board's clearance. A curb or a deck riser has neither a
/// riding surface underneath its top nor a sheet over its face, so it stays
/// an obstacle.
fn stacked_sheet_lip(
    contact: Vector3,
    contact_normal: Vector3,
    candidates: &[usize],
    triangles: &[WorldTriangle],
    bounds: &[Bounds],
) -> bool {
    sheet_lip(contact, contact_normal, Near::statics(candidates, triangles, bounds))
}

fn sheet_lip(contact: Vector3, contact_normal: Vector3, near: Near<'_>) -> bool {
    let clearance = RETAIL_WHEEL_RADIUS - RETAIL_TRUCK_Y_POSITION;
    let lateral = contact_normal.x.hypot(contact_normal.z);
    if lateral < 0.5 {
        return false;
    }
    let (dx, dz) = (contact_normal.x / lateral, contact_normal.z / lateral);
    let front = (contact.x + dx * 0.03, contact.z + dz * 0.03);
    // A lower sheet's edge under the sheet the board rides: a walkable sheet
    // passes over the contact on the board's side, within the clearance.
    if walkable_surfaces(front.0, front.1, near)
        .any(|(h, _, _)| h > contact.y + 0.005 && h <= contact.y + clearance)
    {
        return true;
    }
    // The surface the board rides, just in front of the edge, at or below it.
    let Some((near_h, near_n, _)) = walkable_surfaces(front.0, front.1, near)
        .filter(|(h, _, _)| *h <= contact.y + 0.01 && *h >= contact.y - clearance)
        .max_by(|a, b| a.0.total_cmp(&b.0))
    else {
        return false;
    };
    let near_at = |x: f32, z: f32| near_h - (near_n.x * (x - front.0) + near_n.z * (z - front.1)) / near_n.y;
    // The upper sheet just beyond the edge, above the riding surface.
    let beyond = (contact.x - dx * 0.03, contact.z - dz * 0.03);
    let under = near_at(beyond.0, beyond.1);
    let surfaces: Vec<_> = walkable_surfaces(beyond.0, beyond.1, near).collect();
    let Some(&(_top, _, _)) = surfaces
        .iter()
        .filter(|(h, _, _)| *h > under + 0.015 && *h <= under + clearance && *h >= contact.y - 0.01)
        .min_by(|a, b| a.0.total_cmp(&b.0))
    else {
        return false;
    };
    // The riding surface carries on underneath the upper sheet.
    surfaces.iter().any(|(h, n, _)| {
        (h - under).abs() <= 0.015 && n.x * near_n.x + n.y * near_n.y + n.z * near_n.z >= 0.9962
    })
}

/// SkateV wheel-scale steps (owner runs 2026-10-02: snags on lips that read
/// as 1..2 mm by the pagoda grass bed, whose collision stands 1.8 cm proud;
/// wheels stuck at skate-park ramp tops, whose decks stand 5..20 mm above
/// the ramps). Skate's contact answer for a step is a sideways push from its
/// edge, so a wheel stops dead at any lip. Board wheels are spheres of the
/// retail radius (3.1 cm): a step whose top lies below the wheel centre is
/// one the wheel rolls over with speed. Its lateral contact is dropped; the
/// step top's own contacts lift the wheel, so the bump stays. A step above
/// the wheel centre (curbs, ledges, risers of 3.1 cm and more) keeps its
/// contact and remains an obstacle. Trucks and deck, touching with their
/// underside, ignore a nearly horizontal push from a lip that is no higher
/// than the touching point (less r(1 - 0.9) = 3.1 mm, the height a retail
/// wheel climbs as a walkable slope). Walls and anything without a walkable
/// top in reach keep their contacts.
fn wheel_scale_step(
    body: CollisionBody,
    board_point: Vector3,
    contact: Vector3,
    contact_normal: Vector3,
    candidates: &[usize],
    triangles: &[WorldTriangle],
    bounds: &[Bounds],
) -> bool {
    wheel_step(body, board_point, contact, contact_normal, Near::statics(candidates, triangles, bounds))
}

fn wheel_step(body: CollisionBody, board_point: Vector3, contact: Vector3, contact_normal: Vector3, near: Near<'_>) -> bool {
    // HOST A/B diagnostic: SKATEV_WHEEL_STEPS=0 disables the rule.
    static OFF: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    if *OFF.get_or_init(|| std::env::var("SKATEV_WHEEL_STEPS").is_ok_and(|v| v == "0")) {
        return false;
    }
    let lateral = contact_normal.x.hypot(contact_normal.z);
    if lateral < 0.5 {
        return false;
    }
    let r = RETAIL_WHEEL_RADIUS;
    let (dx, dz) = (contact_normal.x / lateral, contact_normal.z / lateral);
    let wheel = matches!(
        body,
        CollisionBody::Board(BodyId::RightFrontWheel | BodyId::LeftFrontWheel | BodyId::RightBackWheel | BodyId::LeftBackWheel)
    );
    // The step's walkable top just beyond the contact (away from the board).
    // Trucks and deck (patch 0034): the contact Skate reports for an
    // underside meeting a lip's edge can sit centimetres above the lip's top
    // (owner park, a half pipe's 3 cm floor slab on the asphalt stopped the
    // board dead through the deck alone), so their lip top is searched down
    // to the board's ground clearance below the touching point.
    let lowest = if wheel {
        contact.y - 0.01
    } else {
        contact.y.min(board_point.y) - (RETAIL_WHEEL_RADIUS - RETAIL_TRUCK_Y_POSITION)
    };
    let beyond = (contact.x - dx * 0.01, contact.z - dz * 0.01);
    let Some(top) = walkable_surfaces(beyond.0, beyond.1, near)
        .map(|(h, _, _)| h)
        .filter(|h| *h >= lowest && *h <= contact.y + 0.05)
        .max_by(f32::total_cmp)
    else {
        return false;
    };
    match body {
        _ if wheel => {
            // The wheel sphere's centre: the touching point one radius back
            // along the contact normal.
            let centre = board_point.y + contact_normal.y * r;
            top < centre
        }
        _ => board_point.y >= top - r * (1.0 - IMPORTED_SEAM_MIN_UP) && contact_normal.y < 0.25,
    }
}

/// SkateV deck clearance (patch 0034; owner park, 2026-10-04: a half pipe's
/// 2 cm coping bump, met by the deck at 43 degrees, stopped a 4.7 m/s drop-in
/// dead). The deck stands the wheel clearance above the ground the wheels roll
/// on, yet its fat triangles and Skate's one-tick contact prediction still
/// report faces lying wholly below it. A face whose highest point is a wheel
/// radius or more under the deck's touching point is passed over while the
/// deck moves more sideways than down; support from below (normals within 30
/// degrees of up, the lateral gate) and landings keep their contacts.
fn deck_clears_face(body: CollisionBody, board_point: Vector3, contact_normal: Vector3, velocity: Vector3, face: &[Vector3; 3]) -> bool {
    if !matches!(body, CollisionBody::Board(BodyId::Deck)) || contact_normal.x.hypot(contact_normal.z) < 0.5 {
        return false;
    }
    let highest = face[0].y.max(face[1].y).max(face[2].y);
    highest <= board_point.y - RETAIL_WHEEL_RADIUS && velocity.y >= -velocity.x.hypot(velocity.z)
}

/// Walkable faces over (x, z): height there, normal, key.
fn walkable_surfaces<'a>(x: f32, z: f32, near: Near<'a>) -> impl Iterator<Item = (f32, Vector3, NearKey)> + 'a {
    near.iter().filter_map(move |(i, other, b)| {
        let n = other.triangle.feature.normal;
        if n.y < IMPORTED_SEAM_MIN_UP {
            return None;
        }
        if x < b.min.x - 0.001 || x > b.max.x + 0.001 || z < b.min.z - 0.001 || z > b.max.z + 0.001 {
            return None;
        }
        let p = other.triangle.vertices;
        let h = p[0].y - (n.x * (x - p[0].x) + n.z * (z - p[0].z)) / n.y;
        point_in_floor_triangle(Vector3::new(x, h, z), p).then_some((h, n, i))
    })
}

/// A walkable face passes over `point` at or above it (1 cm tolerance).
fn walkable_above(point: Vector3, near: Near<'_>) -> bool {
    near.iter().any(|(_, other, b)| {
        let n = other.triangle.feature.normal;
        if n.y < IMPORTED_SEAM_MIN_UP {
            return false;
        }
        if point.x < b.min.x - 0.001 || point.x > b.max.x + 0.001 || point.z < b.min.z - 0.001 || point.z > b.max.z + 0.001 {
            return false;
        }
        let p = other.triangle.vertices;
        let height = p[0].y - (n.x * (point.x - p[0].x) + n.z * (point.z - p[0].z)) / n.y;
        height >= point.y - 0.01 && point_in_floor_triangle(point, p)
    })
}

fn floor_at(probe: Vector3, excluded: Option<NearKey>, reference: Option<Vector3>, near: Near<'_>) -> bool {
    near.iter().any(|(other_index, other, b)| {
        if excluded == Some(other_index) {
            return false;
        }
        let normal = other.triangle.feature.normal;
        if normal.y < IMPORTED_SEAM_MIN_UP
            || reference.is_some_and(|face| {
                face.x * normal.x + face.y * normal.y + face.z * normal.z < 0.999
            })
        {
            return false;
        }
        if probe.x < b.min.x - 0.001
            || probe.x > b.max.x + 0.001
            || probe.z < b.min.z - 0.001
            || probe.z > b.max.z + 0.001
        {
            return false;
        }
        let p = other.triangle.vertices;
        let plane_gap = (other.triangle.feature.normal.x * (probe.x - p[0].x)
            + other.triangle.feature.normal.y * (probe.y - p[0].y)
            + other.triangle.feature.normal.z * (probe.z - p[0].z))
            .abs();
        plane_gap <= 0.002 && point_in_floor_triangle(probe, p)
    })
}

fn point_in_floor_triangle(point: Vector3, vertices: [Vector3; 3]) -> bool {
    let cross =
        |a: Vector3, b: Vector3, p: Vector3| (b.x - a.x) * (p.z - a.z) - (b.z - a.z) * (p.x - a.x);
    let winding = cross(vertices[0], vertices[1], vertices[2]).signum();
    (0..3).all(|i| {
        let a = vertices[i];
        let b = vertices[(i + 1) % 3];
        winding * cross(a, b, point) >= -0.001 * (b.x - a.x).hypot(b.z - a.z)
    })
}

/// Retention reads only contact header geometry, body IDs and material/tag.
/// BoardStep builds the actual body workspaces after this frame's force queue
/// has been applied, preventing stale acceleration copies in solver contacts.
fn retention_record(id: CollisionBody, contact: RetailContactInput) -> ContactRecord {
    let mut record = [0; 64];
    for (offset, v) in [
        (0, contact.position_on_a),
        (4, contact.position_on_b),
        (8, contact.normal),
    ] {
        record[offset..offset + 3].copy_from_slice(&[v.x, v.y, v.z].map(f32::to_bits));
    }
    record[3] = id.contact_id();
    record[7] = u32::MAX;
    record[11] = contact.restitution.to_bits();
    record[15] = contact.static_friction.to_bits();
    record[19] = contact.dynamic_friction.to_bits();
    record[23] = contact.tag;
    record
}

fn collision_from_record(record: &ContactRecord) -> BoardCollision {
    let f = |i| f32::from_bits(record[i]);
    let vector = |i| Vector3::new(f(i), f(i + 1), f(i + 2));
    BoardCollision {
        body_a: CollisionBody::from_contact_id(record[3]),
        // SkateV: a moving host entity's proxy body, else the static world.
        body_b: CollisionBody::from_contact_id(record[7]),
        contact: RetailContactInput {
            position_on_a: vector(0),
            position_on_b: vector(4),
            normal: vector(8),
            restitution: f(11),
            static_friction: f(15),
            dynamic_friction: f(19),
            tag: record[23],
        },
    }
}

#[cfg(test)]
#[path = "tests/board_world.rs"]
mod tests;

#[cfg(test)]
#[path = "board_world/tests.rs"]
mod broadphase_tests;

#[cfg(test)]
#[path = "board_world/narrow_top_tests.rs"]
mod narrow_top_tests;

#[cfg(test)]
#[path = "board_world/normal_prefilter_tests.rs"]
mod normal_prefilter_tests;
