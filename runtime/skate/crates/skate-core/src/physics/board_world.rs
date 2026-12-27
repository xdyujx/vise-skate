// Modified by xdyujx for GTA VI (vise-skate), 2026-12-10: query_dynamic_primitives (moving host geometry only). Apache-2.0, see runtime/NOTICE.
//! Contacts for every board primitive against the host triangle world.
//! Rust owns geometry storage and traversal. Recovered query8277B720,
//! triangle fixup82AD3130, material combine82763078 and contact retention
//! determine the physical result, in world-triangle then moving-volume order.
mod broadphase;
mod query_index;
mod dynamic_queries;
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
    collision::{Sphere, Triangle, WorldContactSettings},
    contact::{RetailContactInput, RetailContactMaterial, combine_contact_materials},
    triangle_query::{TriangleLineHit, triangle_segment},
    world_contact::{
        ContactBuffer, ContactPrimitive, ContactRecord, primitive_triangle_world_contacts,
        triangle_from_volume,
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
    // Groups of consecutive triangle indices. No remapping of entity or material IDs.
    dynamic_blocks: Vec<Bounds>,
    dynamic_mesh: Option<query_metadata::QueryMesh>,
    dynamic_surfaces: Vec<u16>,
    // Host entity per dynamic triangle. Kept apart from the triangle tag,
    // which Skate reads as the packed surface ID (wheel surface vote).
    dynamic_entities: Vec<u32>,
    dynamic_hits: Vec<(u32, Vector3, Vector3)>,
    /// SkateV contact exchange: the solver body standing for a moving host
    /// entity (an attached proxy with the entity's velocity and mass). Contacts
    /// with an unmapped entity keep the static-world body.
    dynamic_bodies: std::collections::HashMap<u32, (CollisionBody, Vector3)>,
    /// SkateV (`query_dynamic_primitives`): the query skips static triangles.
    skip_static: bool,
}

const DYNAMIC_BLOCK: usize = 32;

// Visit possible matches in source order. The same overlap predicate and
// padding apply at both levels, including inclusive boundary comparisons.
fn moving_candidates<'a>(
    blocks: &'a [Bounds],
    leaves: &'a [Bounds],
    bounds: Option<Bounds>,
    margin: f32,
) -> impl Iterator<Item = usize> + 'a {
    let overlaps = move |b: Bounds| bounds.is_none_or(|q| q.overlaps(b.expanded(margin)));
    blocks.iter().enumerate()
        .filter(move |(_, b)| overlaps(**b))
        .flat_map(move |(block, _)| {
            let first = block * DYNAMIC_BLOCK;
            first..(first + DYNAMIC_BLOCK).min(leaves.len())
        })
        .filter(move |&i| overlaps(leaves[i]))
}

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
            dynamic_blocks: Vec::new(),
            dynamic_mesh: None,
            dynamic_surfaces: Vec::new(),
            dynamic_entities: Vec::new(),
            dynamic_hits: Vec::new(),
            dynamic_bodies: std::collections::HashMap::new(),
            skip_static: false,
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

    /// SkateV: replaces the host's moving geometry (vehicles, props) for the
    /// next ticks and clears the touch record. Dynamic triangles go through
    /// the same triangle dispatchers after the static world; static candidate
    /// order and results are unchanged.
    /// `entities[i]` names the host entity of `triangles[i]` for `dynamic_hits`.
    pub fn set_dynamic(&mut self, triangles: Vec<WorldTriangle>, entities: Vec<u32>) {
        self.dynamic_bounds = triangles
            .iter()
            .map(|t| {
                Bounds::from_points(t.triangle.vertices).unwrap_or(Bounds {
                    min: Vector3::new(f32::NEG_INFINITY, f32::NEG_INFINITY, f32::NEG_INFINITY),
                    max: Vector3::new(f32::INFINITY, f32::INFINITY, f32::INFINITY),
                })
            })
            .collect();
        self.dynamic_blocks.clear();
        self.dynamic_blocks.extend(self.dynamic_bounds.chunks(DYNAMIC_BLOCK).map(|block| {
            let mut u = block[0];
            for b in &block[1..] {
                u.min.x = u.min.x.min(b.min.x);
                u.min.y = u.min.y.min(b.min.y);
                u.min.z = u.min.z.min(b.min.z);
                u.max.x = u.max.x.max(b.max.x);
                u.max.y = u.max.y.max(b.max.y);
                u.max.z = u.max.z.max(b.max.z);
            }
            u
        }));
        self.dynamic = triangles;
        self.dynamic_entities = entities;
        self.dynamic_entities.resize(self.dynamic.len(), 0);
        self.dynamic_hits.clear();
        self.refresh_dynamic_query_metadata();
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
        let moving = moving_candidates(&self.dynamic_blocks, &self.dynamic_bounds, segment, 0.)
            .filter(move |_| segment.is_some())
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
        let output = &mut self.contacts;
        let mut publish = |records: &[ContactRecord]| {
            output.extend(records.iter().map(collision_from_record));
        };
        for &index in &candidates {
            let entry = &triangles[index];
            for (volume, volume_bounds) in volumes.iter().zip(&volume_bounds) {
                // Canonical metadata selects clusters, not narrow-phase validity.
                // Apply the same conservative pair bounds to unindexed worlds:
                // the recovered predictor assumes a nearby triangle candidate.
                if volume_bounds.is_some_and(|b| !self.triangle_bounds[index].overlaps(b)) {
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
                    let internal = imported_floor_seams
                        && imported_internal_floor_edge(
                            index,
                            entry,
                            pair.b,
                            manifold.normal,
                            &candidates,
                            triangles,
                            triangle_bounds,
                        );
                    let gap = imported_floor_seams
                        && !internal
                        && (coplanar_gap_contact(entry, pair.b, manifold.normal, &candidates, triangles, triangle_bounds)
                            || stacked_sheet_lip(pair.b, manifold.normal, &candidates, triangles, triangle_bounds)
                            || wheel_scale_step(volume.body, pair.a, pair.b, manifold.normal, &candidates, triangles, triangle_bounds)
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
        // The union contains all the original primitive bounds. Any
        // unbounded volume disables union culling for the entire query.
        for index in moving_candidates(&self.dynamic_blocks, &self.dynamic_bounds, bounds, 0.) {
            let entry = &self.dynamic[index];
            let entry_bounds = &self.dynamic_bounds[index];
            let entity = self.dynamic_entities[index];
            for (volume, volume_bounds) in volumes.iter().zip(&volume_bounds) {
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
                let Some(manifold) = primitive_triangle_world_contacts(
                    volume.primitive,
                    entry.triangle,
                    relative,
                    query,
                ) else {
                    continue;
                };
                if manifold.count > 0 && !dynamic_hits.iter().any(|h| h.0 == entity) {
                    dynamic_hits.push((entity, manifold.points[0].b, manifold.normal));
                }
                let material = combine_contact_materials(volume.material, entry.material);
                for pair in &manifold.points[..manifold.count] {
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
                    let mut record = retention_record(volume.body, contact);
                    if let Some((body, _)) = mapped {
                        record[7] = body.contact_id();
                    }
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

    pub fn contacts(&self) -> &[BoardCollision] {
        &self.contacts
    }

    pub fn dropped_contacts(&self) -> u32 {
        self.buffer.dropped
    }
}

/// Up component of a walkable face for SkateV's imported seam filter
/// (cos 25.8 degrees, the curb-bevel walkable top limit in skatev-runtime).
const IMPORTED_SEAM_MIN_UP: f32 = 0.9;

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
        return !point_in_floor_triangle(beyond, source.triangle.vertices)
            && floor_at(
                beyond,
                Some(source_index),
                Some(face),
                candidates,
                triangles,
                bounds,
            );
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
            .any(|&p| p.y > contact.y + 0.01 && !walkable_above(p, candidates, triangles, bounds))
    {
        return false;
    }
    floor_at(probe(-1.), None, None, candidates, triangles, bounds)
        && floor_at(probe(1.), None, None, candidates, triangles, bounds)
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
    let far = walkable_surfaces(beyond.0, beyond.1, candidates, triangles, bounds)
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
        for (h, n, _) in walkable_surfaces(x, z, candidates, triangles, bounds) {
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
    let clearance = RETAIL_WHEEL_RADIUS - RETAIL_TRUCK_Y_POSITION;
    let lateral = contact_normal.x.hypot(contact_normal.z);
    if lateral < 0.5 {
        return false;
    }
    let (dx, dz) = (contact_normal.x / lateral, contact_normal.z / lateral);
    let front = (contact.x + dx * 0.03, contact.z + dz * 0.03);
    // A lower sheet's edge under the sheet the board rides: a walkable sheet
    // passes over the contact on the board's side, within the clearance.
    if walkable_surfaces(front.0, front.1, candidates, triangles, bounds)
        .any(|(h, _, _)| h > contact.y + 0.005 && h <= contact.y + clearance)
    {
        return true;
    }
    // The surface the board rides, just in front of the edge, at or below it.
    let Some((near_h, near_n, _)) = walkable_surfaces(front.0, front.1, candidates, triangles, bounds)
        .filter(|(h, _, _)| *h <= contact.y + 0.01 && *h >= contact.y - clearance)
        .max_by(|a, b| a.0.total_cmp(&b.0))
    else {
        return false;
    };
    let near_at = |x: f32, z: f32| near_h - (near_n.x * (x - front.0) + near_n.z * (z - front.1)) / near_n.y;
    // The upper sheet just beyond the edge, above the riding surface.
    let beyond = (contact.x - dx * 0.03, contact.z - dz * 0.03);
    let under = near_at(beyond.0, beyond.1);
    let surfaces: Vec<_> = walkable_surfaces(beyond.0, beyond.1, candidates, triangles, bounds).collect();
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
    let Some(top) = walkable_surfaces(beyond.0, beyond.1, candidates, triangles, bounds)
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

/// Walkable faces over (x, z): height there, normal, index.
fn walkable_surfaces<'a>(
    x: f32,
    z: f32,
    candidates: &'a [usize],
    triangles: &'a [WorldTriangle],
    bounds: &'a [Bounds],
) -> impl Iterator<Item = (f32, Vector3, usize)> + 'a {
    candidates.iter().filter_map(move |&i| {
        let other = &triangles[i];
        let n = other.triangle.feature.normal;
        if n.y < IMPORTED_SEAM_MIN_UP {
            return None;
        }
        let b = bounds[i];
        if x < b.min.x - 0.001 || x > b.max.x + 0.001 || z < b.min.z - 0.001 || z > b.max.z + 0.001 {
            return None;
        }
        let p = other.triangle.vertices;
        let h = p[0].y - (n.x * (x - p[0].x) + n.z * (z - p[0].z)) / n.y;
        point_in_floor_triangle(Vector3::new(x, h, z), p).then_some((h, n, i))
    })
}

/// A walkable face passes over `point` at or above it (1 cm tolerance).
fn walkable_above(point: Vector3, candidates: &[usize], triangles: &[WorldTriangle], bounds: &[Bounds]) -> bool {
    candidates.iter().any(|&i| {
        let other = &triangles[i];
        let n = other.triangle.feature.normal;
        if n.y < IMPORTED_SEAM_MIN_UP {
            return false;
        }
        let b = bounds[i];
        if point.x < b.min.x - 0.001 || point.x > b.max.x + 0.001 || point.z < b.min.z - 0.001 || point.z > b.max.z + 0.001 {
            return false;
        }
        let p = other.triangle.vertices;
        let height = p[0].y - (n.x * (point.x - p[0].x) + n.z * (point.z - p[0].z)) / n.y;
        height >= point.y - 0.01 && point_in_floor_triangle(point, p)
    })
}

fn floor_at(
    probe: Vector3,
    excluded: Option<usize>,
    reference: Option<Vector3>,
    candidates: &[usize],
    triangles: &[WorldTriangle],
    bounds: &[Bounds],
) -> bool {
    candidates.iter().any(|&other_index| {
        if excluded == Some(other_index) {
            return false;
        }
        let other = &triangles[other_index];
        let normal = other.triangle.feature.normal;
        if normal.y < IMPORTED_SEAM_MIN_UP
            || reference.is_some_and(|face| {
                face.x * normal.x + face.y * normal.y + face.z * normal.z < 0.999
            })
        {
            return false;
        }
        let b = bounds[other_index];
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
