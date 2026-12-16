//! SkateV: a board grinding down a narrow sloped wall top (a 7.6 cm stair-wall top made of two long sliver
//! triangles sharing a full-length diagonal) fell straight through it. These tests build that top the way the host
//! builds imported collision (welded adjacency, convex-edge and vertex flags, imported seam filters) and query the
//! stock board's deck, truck and wheel volumes posed for grinds on it.
use super::*;
use crate::math::Basis3;
use crate::physics::mass::{DeckGeometry, DeckGeometrySettings, DeckShape, MassShape, TruckMassSettings, truck_mass_input};
use crate::physics::world_contact::transform_triangle_volume;

type V = [f32; 3];
fn sub(a: V, b: V) -> V {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
fn add(a: V, b: V) -> V {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}
fn scale(a: V, s: f32) -> V {
    [a[0] * s, a[1] * s, a[2] * s]
}
fn dot(a: V, b: V) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
fn cross(a: V, b: V) -> V {
    [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}
fn unit(a: V) -> V {
    scale(a, 1.0 / dot(a, a).sqrt())
}
fn v3(a: V) -> Vector3 {
    Vector3::new(a[0], a[1], a[2])
}

fn material() -> RetailContactMaterial {
    RetailContactMaterial { static_friction: 0.0, dynamic_friction: 0.0, restitution: 0.0 }
}

/// A quad a b c d (counterclockwise seen from `outward`) as two triangles split along a-c.
fn quad(out: &mut Vec<[V; 3]>, a: V, b: V, c: V, d: V, outward: V) {
    for t in [[a, b, c], [a, c, d]] {
        let n = cross(sub(t[1], t[0]), sub(t[2], t[0]));
        out.push(if dot(n, outward) < 0.0 { [t[0], t[2], t[1]] } else { t });
    }
}

/// The host's imported-collision preparation (skate-host skate_world.rs `collision_world`, maps without native edge
/// data): welded adjacency, edge cosines, convex-edge flags cleared on coplanar or concave edges, and the vertex
/// flags (0x200 << corner) on vertices that are no convex corner.
fn imported(tris: &[[V; 3]]) -> Vec<WorldTriangle> {
    let key = |p: V| p.map(|v| (v * 1000.0).round() as i64);
    let mut ids: Vec<[i64; 3]> = Vec::new();
    let vertices: Vec<[usize; 3]> = tris
        .iter()
        .map(|t| {
            t.map(|p| {
                let k = key(p);
                ids.iter().position(|&q| q == k).unwrap_or_else(|| {
                    ids.push(k);
                    ids.len() - 1
                })
            })
        })
        .collect();
    let positions: Vec<V> = (0..ids.len())
        .map(|i| {
            let (t, c) = vertices.iter().enumerate().find_map(|(t, v)| v.iter().position(|&x| x == i).map(|c| (t, c))).unwrap();
            tris[t][c]
        })
        .collect();
    let normals: Vec<V> = tris.iter().map(|t| unit(cross(sub(t[1], t[0]), sub(t[2], t[0])))).collect();
    let mut cosines = vec![[1f32; 3]; tris.len()];
    let mut flags = vec![TriangleFeature::ONE_SIDED | TriangleFeature::USE_EDGE_COSINES | 0xe0; tris.len()];
    let mut concave = vec![[false; 3]; tris.len()];
    for (i, v) in vertices.iter().enumerate() {
        for edge in 0..3 {
            let (a, b) = (v[edge], v[(edge + 1) % 3]);
            let other = (0..tris.len())
                .filter(|&j| j != i && (0..3).any(|e| vertices[j][e] == b && vertices[j][(e + 1) % 3] == a))
                .max_by(|&l, &r| dot(normals[i], normals[l]).total_cmp(&dot(normals[i], normals[r])));
            let Some(other) = other else { continue };
            let cosine = dot(normals[i], normals[other]).clamp(-1., 1.);
            let orientation = dot(sub(positions[b], positions[a]), cross(normals[i], normals[other]));
            cosines[i][edge] = cosine;
            concave[i][edge] = orientation <= -1.0e-6 && cosine < 1. - 1.0e-5;
            if orientation <= -1.0e-6 || cosine >= 1. - 1.0e-5 {
                flags[i] &= !(0x20 << edge);
            }
        }
    }
    for v in 0..positions.len() {
        let faces: Vec<usize> = (0..tris.len()).filter(|&i| vertices[i].contains(&v)).collect();
        let reference = normals[faces[0]];
        let coplanar = |n: V, m: V| (dot(n, m) - 1.).abs() <= 0.01;
        let other = faces.iter().map(|&i| normals[i]).find(|&n| !coplanar(reference, n));
        let on_concave = faces.iter().any(|&i| {
            (0..3).any(|c| vertices[i][c] == v && (concave[i][c] || concave[i][(c + 2) % 3]))
        });
        if on_concave || faces.iter().all(|&i| coplanar(reference, normals[i]) || other.is_some_and(|o| coplanar(o, normals[i]))) {
            for &i in &faces {
                for c in 0..3 {
                    if vertices[i][c] == v {
                        flags[i] |= 0x200 << c;
                    }
                }
            }
        }
    }
    tris.iter()
        .enumerate()
        .map(|(i, t)| WorldTriangle::from_vertices(t.map(v3), material(), 0, flags[i], cosines[i], 0.).unwrap())
        .collect()
}

const LENGTH: f32 = 4.6;
const DROP: f32 = 1.09;
const TOP: f32 = 1.6;

/// The wall top's height at z (it runs down along +z).
fn top_at(z: f32) -> f32 {
    TOP - DROP * z / LENGTH
}

/// A wall `width` wide (x), LENGTH long (z), its top sloping down along +z, standing on a ground plane at y 0. The top
/// is one quad: two long triangles sharing the full-length diagonal.
fn wall(width: f32) -> Vec<WorldTriangle> {
    let h = width * 0.5;
    let (z0, z1) = (0.0, LENGTH);
    let t = |x: f32, z: f32| [x, top_at(z), z];
    let g = |x: f32, z: f32| [x, 0.0, z];
    let mut out = Vec::new();
    quad(&mut out, t(-h, z0), t(-h, z1), t(h, z1), t(h, z0), [0., 1., 0.]);
    quad(&mut out, g(-h, z0), g(-h, z1), t(-h, z1), t(-h, z0), [-1., 0., 0.]);
    quad(&mut out, g(h, z1), g(h, z0), t(h, z0), t(h, z1), [1., 0., 0.]);
    quad(&mut out, g(h, z0), g(-h, z0), t(-h, z0), t(h, z0), [0., 0., -1.]);
    quad(&mut out, g(-h, z1), g(h, z1), t(h, z1), t(-h, z1), [0., 0., 1.]);
    // ground around the wall (its edges meet the sides' feet)
    quad(&mut out, g(-6., -2.), g(-6., 7.), g(-h, 7.), g(-h, -2.), [0., 1., 0.]);
    quad(&mut out, g(h, -2.), g(h, 7.), g(6., 7.), g(6., -2.), [0., 1., 0.]);
    let world = imported(&out);
    assert!(world[0].triangle.feature.normal.y > 0.97 && world[1].triangle.feature.normal.y > 0.97);
    world
}

/// Board frame: columns right (x), up (y), forward (z).
fn basis(right: V, up: V, forward: V) -> Basis3 {
    Basis3 { columns: [right, up, forward] }
}
fn apply(b: Basis3, p: V) -> V {
    let c = b.columns;
    [
        c[0][0] * p[0] + c[1][0] * p[1] + c[2][0] * p[2],
        c[0][1] * p[0] + c[1][1] * p[1] + c[2][1] * p[2],
        c[0][2] * p[0] + c[1][2] * p[1] + c[2][2] * p[2],
    ]
}
fn mul(a: Basis3, b: Basis3) -> Basis3 {
    Basis3 { columns: b.columns.map(|c| apply(a, c)) }
}

/// The stock board's world volumes (skate-host colliders.rs `world_volumes`) for a deck at `centre` with frame `b`.
fn board_volumes(centre: V, b: Basis3, velocity: V) -> Vec<BoardWorldVolume> {
    let deck = DeckGeometry::new(DeckGeometrySettings::STOCK);
    let mut volumes = Vec::new();
    let mut push = |body: BodyId, primitive| {
        volumes.push(BoardWorldVolume { body: CollisionBody::Board(body), primitive, material: material(), linear_velocity: v3(velocity) })
    };
    for child in &deck.children {
        if !child.collision_enabled {
            continue;
        }
        let t = child.transform.translation;
        let at = add(centre, apply(b, [t.x, t.y, t.z]));
        let basis = mul(b, child.transform.basis);
        let primitive = match child.shape {
            DeckShape::Sphere { radius } => ContactPrimitive::Sphere(Sphere { center: v3(at), radius }),
            DeckShape::Capsule { radius, half_length } => {
                ContactPrimitive::Capsule { center: v3(at), axis: v3(basis.columns[2]), half_length, radius }
            }
            DeckShape::RoundedBox { half_extents, radius } => {
                ContactPrimitive::RoundedBox { center: v3(at), basis, half_extents, radius }
            }
            DeckShape::Triangle { vertices, fatness, edge_cosines, volume_flags } => ContactPrimitive::Triangle(
                transform_triangle_volume(vertices, fatness, edge_cosines, volume_flags, basis, v3(at)),
            ),
        };
        push(BodyId::Deck, primitive);
    }
    let MassShape::Capsule { radius, half_length } = truck_mass_input(TruckMassSettings::STOCK).shape else { unreachable!() };
    let front = RETAIL_DECK_MID_LENGTH * 0.5 + RETAIL_TRUCK_Z_POSITION_FRONT;
    let back = -(RETAIL_DECK_MID_LENGTH * 0.5 + RETAIL_TRUCK_Z_POSITION_BACK);
    let y = RETAIL_TRUCK_Y_POSITION;
    let x = TruckMassSettings::STOCK.wheel_x_distance;
    for (body, z) in [(BodyId::FrontTruck, front), (BodyId::BackTruck, back)] {
        // truck capsules lie across the board (authored 90 degree turn about up)
        push(body, ContactPrimitive::Capsule { center: v3(add(centre, apply(b, [0., y, z]))), axis: v3(b.columns[0]), half_length, radius });
    }
    for (body, p) in [
        (BodyId::RightFrontWheel, [-x, y, front]),
        (BodyId::LeftFrontWheel, [x, y, front]),
        (BodyId::RightBackWheel, [-x, y, back]),
        (BodyId::LeftBackWheel, [x, y, back]),
    ] {
        push(body, ContactPrimitive::Sphere(Sphere { center: v3(add(centre, apply(b, p))), radius: RETAIL_WHEEL_RADIUS }));
    }
    volumes
}

/// Grind poses on the wall top's centre line, 2 m down it.
#[derive(Clone, Copy, Debug)]
enum Grind {
    /// deck across the top, its underside on it
    Boardslide,
    /// board along the top, both trucks on it
    FiftyFifty,
    /// board along the top, back truck on it, nose down
    FiveO,
}

fn slope_frame() -> (V, V, V) {
    let along = unit([0., -DROP, LENGTH]); // down the slope
    let up = unit([0., LENGTH, DROP]); // the top's normal
    (cross(up, along), up, along)
}

/// Deck centre and frame with the touching body's lowest point `gap` above the top's centre line at z = 2.
fn pose(grind: Grind, gap: f32) -> (V, Basis3) {
    let (right, up, along) = slope_frame();
    let rail = [0., top_at(2.0), 2.0];
    let MassShape::Capsule { radius, .. } = truck_mass_input(TruckMassSettings::STOCK).shape else { unreachable!() };
    let thickness = DeckGeometrySettings::STOCK.thickness;
    let back = -(RETAIL_DECK_MID_LENGTH * 0.5 + RETAIL_TRUCK_Z_POSITION_BACK);
    match grind {
        Grind::Boardslide => {
            // forward across the top (+x), right = up x forward
            let b = basis(cross(up, [1., 0., 0.]), up, [1., 0., 0.]);
            (add(rail, scale(up, thickness * 0.5 + gap)), b)
        }
        Grind::FiftyFifty => {
            let b = basis(right, up, along);
            (add(rail, scale(up, radius - RETAIL_TRUCK_Y_POSITION + gap)), b)
        }
        Grind::FiveO => {
            // back truck on the top, board pitched 8 degrees nose down about the truck
            let (s, c) = 8f32.to_radians().sin_cos();
            let f = unit(add(scale(along, c), scale(up, -s)));
            let u = unit(add(scale(up, c), scale(along, s)));
            let b = basis(cross(u, f), u, f);
            let truck = add(rail, scale(up, radius + gap));
            (sub(truck, apply(b, [0., RETAIL_TRUCK_Y_POSITION, back])), b)
        }
    }
}

fn query_settings() -> (WorldContactSettings, ContactRetentionSettings) {
    // skate-host ground.rs `query_settings`
    (
        WorldContactSettings {
            volume_padding: 0.05,
            maximum_separating_distance: 0.5,
            edge_cos_bend_normal_threshold: 0.999,
            convexity_epsilon: 0.01,
            is_object: false,
        },
        ContactRetentionSettings { capacity: u32::MAX, duplicate_distance_squared: -1.0, deferred_reduction: true },
    )
}

/// Contacts the static query keeps for the board posed for `grind`: (body, normal, on the top?).
fn contacts(width: f32, grind: Grind, gap: f32, velocity: V, seams: bool) -> Vec<(CollisionBody, Vector3, Vector3)> {
    let mut world = BoardWorld::new(wall(width));
    if seams {
        world.enable_imported_floor_seams();
    }
    let (centre, b) = pose(grind, gap);
    let volumes = board_volumes(centre, b, velocity);
    let (query, retention) = query_settings();
    world.query_primitives(&volumes, query, retention).iter().map(|c| (c.body_a, c.contact.normal, c.contact.position_on_b)).collect()
}

/// Upward support from the wall top for `bodies`: contacts on the top (above 1 m) whose normal points up (>= 0.7).
fn support(found: &[(CollisionBody, Vector3, Vector3)], bodies: &[BodyId]) -> usize {
    found.iter().filter(|(body, n, b)| n.y >= 0.7 && b.y > 1.0 && bodies.iter().any(|&id| *body == CollisionBody::Board(id))).count()
}

const GRINDS: [Grind; 3] = [Grind::Boardslide, Grind::FiftyFifty, Grind::FiveO];
/// Resting, and the in-game grind: 4.5 m/s down the top and 2 m/s more down (3 m/s down in all).
fn velocities() -> [V; 2] {
    let (_, _, along) = slope_frame();
    [[0., 0., 0.], add(scale(along, 4.5), [0., -2.0, 0.])]
}

/// The bodies a grind rests on the top with (on a wide top the wheels reach it before the trucks).
fn touching(grind: Grind) -> &'static [BodyId] {
    const WHEELS: [BodyId; 4] = [BodyId::RightFrontWheel, BodyId::LeftFrontWheel, BodyId::RightBackWheel, BodyId::LeftBackWheel];
    match grind {
        Grind::Boardslide => &[BodyId::Deck],
        Grind::FiftyFifty => &[BodyId::FrontTruck, BodyId::BackTruck, WHEELS[0], WHEELS[1], WHEELS[2], WHEELS[3]],
        Grind::FiveO => &[BodyId::BackTruck, WHEELS[2], WHEELS[3]],
    }
}

/// Every grind keeps upward contacts from the top for the body it rests on, at rest and moving down the slope, touching
/// the top or sunk up to 2 cm into it (the deck's or truck's centre under the top's one-sided plane: only the side
/// faces' top edges still give contacts, their normals bent up onto the top). Regression: the imported seam filter
/// (`imported_internal_floor_edge`, buried brush side) probed along those contact normals, which a sloped top tilts
/// along the edge, found the top on both sides and dropped every one: the board fell through the wall top.
#[test]
fn narrow_sloped_wall_top_supports_every_grind() {
    for width in [0.3, 0.076] {
        for grind in GRINDS {
            for gap in [0.01, 0.0, -0.005, -0.01, -0.02] {
                // Under the wide top's one-sided plane a truck (radius 8 mm) or wheel centre gets no contact from it
                // and no edge lies under it: retail behaviour, nothing for the filters to keep.
                if width > 0.1 && !matches!(grind, Grind::Boardslide) && gap < -0.005 {
                    continue;
                }
                for velocity in velocities() {
                    let all = contacts(width, grind, gap, velocity, false);
                    let kept = contacts(width, grind, gap, velocity, true);
                    let bodies = touching(grind);
                    if std::env::var("NARROW_TOP_DUMP").is_ok() {
                        eprintln!(
                            "width {width} {grind:?} gap {gap} v {velocity:?}: support {} of {} unfiltered, {} of {} kept",
                            support(&all, bodies),
                            all.len(),
                            support(&kept, bodies),
                            kept.len()
                        );
                        for (body, n, p) in &kept {
                            eprintln!("    {body:?} n=({:.3},{:.3},{:.3}) b=({:.3},{:.3},{:.3})", n.x, n.y, n.z, p.x, p.y, p.z);
                        }
                    }
                    let case = format!("width {width} {grind:?} gap {gap} v {velocity:?}");
                    assert!(support(&all, bodies) > 0, "{case}: no support even unfiltered");
                    assert!(support(&kept, bodies) > 0, "{case}: the seam filters drop every supporting contact ({} unfiltered)", support(&all, bodies));
                }
            }
        }
    }
}


/// The filter itself: a contact on a wall side's top edge whose normal is the sloped top's (bent up onto the top) is
/// support, not a buried brush side: across the side there is no floor outside the wall.
#[test]
fn sloped_wall_top_edge_support_is_not_a_buried_side() {
    for width in [0.3, 0.076] {
        let world = wall(width);
        let bounds: Vec<Bounds> = world.iter().map(|t| Bounds::from_points(t.triangle.vertices).unwrap()).collect();
        let candidates: Vec<usize> = (0..world.len()).collect();
        let (_, up, _) = slope_frame();
        // the long sides' triangles holding the whole top edge (two vertices up on the top)
        let sides = world.iter().enumerate().filter(|(_, t)| {
            t.triangle.feature.normal.x.abs() > 0.99 && t.triangle.vertices.iter().filter(|v| v.y > 0.1).count() == 2
        });
        let mut checked = 0;
        for (i, t) in sides {
            let x = t.triangle.feature.normal.x.signum() * width * 0.5;
            for z in [0.5, 2.0, 4.0] {
                let contact = Vector3::new(x, top_at(z), z);
                checked += 1;
                assert!(
                    !imported_internal_floor_edge(i, t, contact, v3(up), &candidates, &world, &bounds),
                    "width {width} side {i} z {z}: upward edge contact dropped as a buried side"
                );
            }
        }
        assert_eq!(checked, 6);
    }
}
