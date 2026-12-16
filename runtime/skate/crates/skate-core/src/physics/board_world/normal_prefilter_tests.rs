//! SkateV: the normal-axis pre-test (`normal_prefilter`) skips only pairs the narrow phase rejects, so
//! static contacts must match a query without it bit for bit: a faceted bowl, floors, a box and a stair of small
//! facets near the origin and at GTA-sized coordinates, met by every primitive kind the board and skeleton use.
use super::*;
use crate::math::Basis3;
use crate::physics::collision::Sphere;

fn material() -> RetailContactMaterial {
    RetailContactMaterial { static_friction: 0.7, dynamic_friction: 0.4, restitution: 0.2 }
}

fn tri(p: [[f32; 3]; 3], fatness: f32) -> Option<WorldTriangle> {
    WorldTriangle::from_vertices(p.map(|v| Vector3::new(v[0], v[1], v[2])), material(), 3, 0xe0, [1.; 3], fatness)
}

/// A faceted bowl (radius 3 m, small facets), a floor around it, a box and a stair, around `o` (Skate space, y up).
fn park(o: [f32; 3]) -> Vec<WorldTriangle> {
    let mut out = Vec::new();
    let p = |x: f32, y: f32, z: f32| [o[0] + x, o[1] + y, o[2] + z];
    let (rings, segs, r) = (10usize, 36usize, 3.0f32);
    let at = |i: usize, j: usize| {
        let th = std::f32::consts::FRAC_PI_2 * i as f32 / rings as f32;
        let ph = std::f32::consts::TAU * j as f32 / segs as f32;
        p(r * th.sin() * ph.cos(), r - r * th.cos(), r * th.sin() * ph.sin())
    };
    for i in 0..rings {
        for j in 0..segs {
            let (a, b, c, d) = (at(i, j), at(i + 1, j), at(i + 1, j + 1), at(i, j + 1));
            out.extend(tri([a, c, b], 0.0));
            out.extend(tri([a, d, c], 0.0));
        }
    }
    // floor tiles at the bowl's rim height, 0.5 m, outside the bowl
    for i in -10..10 {
        for k in -10..10 {
            let (x, z) = (i as f32 * 0.5, k as f32 * 0.5);
            if (x + 0.25).hypot(z + 0.25) < r + 0.5 {
                continue;
            }
            out.extend(tri([p(x, r, z), p(x, r, z + 0.5), p(x + 0.5, r, z + 0.5)], 0.0));
            out.extend(tri([p(x, r, z), p(x + 0.5, r, z + 0.5), p(x + 0.5, r, z)], 0.0));
        }
    }
    // a 0.3 m box on the floor, slightly fat
    let (bx, bz, h) = (3.6f32, -0.4f32, 0.3f32);
    let c = |sx: f32, sy: f32, sz: f32| p(bx + sx * 0.3, r + sy * h, bz + sz * 0.6);
    for f in [
        [c(0., 0., 0.), c(0., 1., 0.), c(1., 1., 0.), c(1., 0., 0.)],
        [c(0., 0., 1.), c(1., 0., 1.), c(1., 1., 1.), c(0., 1., 1.)],
        [c(0., 0., 0.), c(0., 0., 1.), c(0., 1., 1.), c(0., 1., 0.)],
        [c(1., 0., 0.), c(1., 1., 0.), c(1., 1., 1.), c(1., 0., 1.)],
        [c(0., 1., 0.), c(0., 1., 1.), c(1., 1., 1.), c(1., 1., 0.)],
    ] {
        out.extend(tri([f[0], f[1], f[2]], 0.01));
        out.extend(tri([f[0], f[2], f[3]], 0.01));
    }
    // a stair of 4 cm steps
    for s in 0..8 {
        let (x0, y) = (-4.5 + s as f32 * 0.1, r + s as f32 * 0.04);
        out.extend(tri([p(x0, y, -1.), p(x0, y, 1.), p(x0 + 0.1, y, 1.)], 0.0));
        out.extend(tri([p(x0, y, -1.), p(x0 + 0.1, y, 1.), p(x0 + 0.1, y, -1.)], 0.0));
        out.extend(tri([p(x0 + 0.1, y, -1.), p(x0 + 0.1, y, 1.), p(x0 + 0.1, y + 0.04, 1.)], 0.0));
        out.extend(tri([p(x0 + 0.1, y, -1.), p(x0 + 0.1, y + 0.04, 1.), p(x0 + 0.1, y + 0.04, -1.)], 0.0));
    }
    out
}

fn basis(yaw: f32, roll: f32) -> Basis3 {
    let (sy, cy, sr, cr) = (yaw.sin(), yaw.cos(), roll.sin(), roll.cos());
    // yaw about y, then roll about the yawed x axis
    let x = [cy, 0., -sy];
    let y = [sy * sr, cr, cy * sr];
    let z = [sy * cr, -sr, cy * cr];
    Basis3 { columns: [x, y, z] }
}

/// Board- and skeleton-like volumes at `c`, the k-th variation.
fn volumes(c: Vector3, k: usize) -> Vec<BoardWorldVolume> {
    let f = k as f32;
    let v = Vector3::new(4.0 * (f * 0.37).sin(), -3.0 * (f * 0.21).cos().abs() + 1.0, 4.0 * (f * 0.53).cos());
    let at = |dx: f32, dy: f32, dz: f32| Vector3::new(c.x + dx, c.y + dy, c.z + dz);
    let mut out = Vec::new();
    for (i, (dx, dz)) in [(0.1f32, 0.25f32), (-0.1, 0.25), (0.1, -0.25), (-0.1, -0.25)].into_iter().enumerate() {
        out.push(BoardWorldVolume {
            body: CollisionBody::Board(BodyId::ORDER[i]),
            primitive: ContactPrimitive::Sphere(Sphere { center: at(dx, 0.0, dz), radius: RETAIL_WHEEL_RADIUS }),
            linear_velocity: v,
            material: material(),
        });
    }
    out.push(BoardWorldVolume {
        body: CollisionBody::Board(BodyId::Deck),
        primitive: ContactPrimitive::RoundedBox {
            center: at(0.0, 0.08, 0.0),
            basis: basis(f * 0.7, (f * 0.3).sin() * 0.6),
            half_extents: Vector3::new(0.1, 0.006, 0.4),
            radius: 0.005,
        },
        linear_velocity: v,
        material: material(),
    });
    let ax = basis(f * 1.3, f * 0.9).columns[1];
    out.push(BoardWorldVolume {
        body: CollisionBody::Attached(1),
        primitive: ContactPrimitive::Capsule { center: at(0.0, 0.5, 0.0), axis: Vector3::new(ax[0], ax[1], ax[2]), half_length: 0.25, radius: 0.07 },
        linear_velocity: v,
        material: material(),
    });
    let t = WorldTriangle::from_vertices([at(-0.2, 0.02, 0.0), at(0.2, 0.05, 0.1), at(0.0, 0.3, -0.2)], material(), 0, 0xe0, [1.; 3], 0.02);
    if let Some(t) = t {
        out.push(BoardWorldVolume { body: CollisionBody::Attached(2), primitive: ContactPrimitive::Triangle(t.triangle), linear_velocity: v, material: material() });
    }
    out
}

#[test]
fn normal_prefilter_matches_every_narrow_phase_call() {
    let retention = ContactRetentionSettings { capacity: 50, duplicate_distance_squared: 0.000001, deferred_reduction: false };
    let snap = |hits: &[BoardCollision]| hits.iter().map(|h| retention_record(h.body_a, h.contact)).collect::<Vec<_>>();
    let (mut contacts, mut skipped, mut pairs) = (0usize, 0usize, 0usize);
    for o in [[0.0f32, 0.0, 0.0], [-914.0, 23.0, -169.0], [1830.0, -40.0, 2410.0]] {
        let w = park(o);
        let make = |pre: bool| {
            let mut b = BoardWorld::new(w.clone());
            b.normal_prefilter = pre;
            b.enable_imported_floor_seams();
            b
        };
        let (mut full, mut pre) = (make(false), make(true));
        for k in 0..400 {
            // positions over the bowl wall, its rim, the floor, the box and the stair, at and just off the surface
            let a = k as f32 * 0.61;
            let rad = (k % 9) as f32 * 0.5;
            let (x, z) = (rad * a.cos(), rad * a.sin());
            let y = if rad >= 3.0 { 3.0 } else { 3.0 - (9.0 - rad * rad).max(0.0).sqrt() } + 0.03 * ((k % 5) as f32 - 1.0);
            let c = Vector3::new(o[0] + x, o[1] + y, o[2] + z);
            for query in [
                WorldContactSettings { volume_padding: 0.05, maximum_separating_distance: 0.5, edge_cos_bend_normal_threshold: 0.999, convexity_epsilon: 0., is_object: false },
                WorldContactSettings { volume_padding: 0.05, maximum_separating_distance: 0.5, edge_cos_bend_normal_threshold: -1., convexity_epsilon: 0., is_object: false },
            ] {
                let vs = volumes(c, k);
                let a = snap(full.query_primitives(&vs, query, retention));
                let b = snap(pre.query_primitives(&vs, query, retention));
                assert_eq!(a, b, "origin {o:?} set {k}");
                contacts += a.len();
                for v in &vs {
                    let p = normal_prefilter::Projector::new(v.primitive);
                    for t in &w {
                        pairs += 1;
                        if normal_prefilter::separated(&p, v.linear_velocity, &t.triangle, query) {
                            skipped += 1;
                            assert!(
                                primitive_triangle_world_contacts(v.primitive, t.triangle, v.linear_velocity, query).is_none(),
                                "a skipped pair has a contact: origin {o:?} set {k}"
                            );
                        }
                    }
                }
            }
        }
    }
    println!("{contacts} contacts, {skipped} of {pairs} pairs skipped");
    // the same world as moving host geometry (two-sided and one-sided faces, per-entity bodies), queried both ways
    let mut dynamic_contacts = 0usize;
    for o in [[0.0f32, 0.0, 0.0], [-914.0, 23.0, -169.0]] {
        let mut w = park(o);
        for (i, t) in w.iter_mut().enumerate() {
            if i % 3 == 0 {
                t.triangle.feature.flags |= crate::physics::collision::TriangleFeature::ONE_SIDED;
            }
        }
        let entities: Vec<u32> = (0..w.len() as u32).map(|i| 0x4000_0000 | (i / 50)).collect();
        let make = |pre: bool| {
            let mut b = BoardWorld::new(Vec::new());
            b.normal_prefilter = pre;
            b.set_dynamic(w.clone(), entities.clone());
            let mut bodies = std::collections::HashMap::new();
            bodies.insert(0x4000_0001, (CollisionBody::Attached(9), Vector3::new(1.0, 0.0, -2.0)));
            b.set_dynamic_bodies(bodies);
            b
        };
        let (mut full, mut pre) = (make(false), make(true));
        let query = WorldContactSettings { volume_padding: 0.05, maximum_separating_distance: 0.5, edge_cos_bend_normal_threshold: -1., convexity_epsilon: 0., is_object: false };
        for k in 0..300 {
            let a = k as f32 * 0.61;
            let rad = (k % 9) as f32 * 0.5;
            let y = if rad >= 3.0 { 3.0 } else { 3.0 - (9.0 - rad * rad).max(0.0).sqrt() } + 0.03 * ((k % 5) as f32 - 1.0);
            let c = Vector3::new(o[0] + rad * a.cos(), o[1] + y, o[2] + rad * a.sin());
            let vs = volumes(c, k);
            let a = snap(full.query_primitives(&vs, query, retention));
            let b = snap(pre.query_primitives(&vs, query, retention));
            assert_eq!(a, b, "dynamic: origin {o:?} set {k}");
            assert_eq!(full.dynamic_hits(), pre.dynamic_hits(), "dynamic hits: origin {o:?} set {k}");
            dynamic_contacts += a.len();
        }
    }
    println!("{dynamic_contacts} dynamic contacts");
    assert!(dynamic_contacts > 1000, "{dynamic_contacts} dynamic contacts");
    assert!(contacts > 2000 && skipped * 2 > pairs, "{contacts} contacts, {skipped} of {pairs} pairs skipped");
}
