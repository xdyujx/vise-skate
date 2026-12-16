// Written by worthlessnorms for GTA VI (vise-skate): exact separation pre-test for static and dynamic contact queries. Apache-2.0, see runtime/NOTICE.
//! SkateV (perf, dense skatepark: 6,000 narrow-phase calls per query, ~90% rejected by separation): a
//! cheap pre-test that skips `primitive_triangle_world_contacts` for a pair it would reject anyway.
//!
//! That query returns None when the best separating distance its SAT finds exceeds `(fat_b + limit) + fat_a`. The
//! SAT takes the maximum over its candidate axes (its first axis is a face normal, finite for finite inputs, so the
//! maximum is at least every other candidate's separation). Among the candidates, always: the world triangle's own
//! normal (index 0 of the triangle/box entry; for spheres and capsules index 0, as they have no face normals; for a
//! triangle volume right after its own normal), a box volume's three axes (indices 1-3 of the triangle/box entry) and
//! a triangle volume's normal (index 0). Here the separation along those axes is computed exactly (f64 over the same
//! f32 inputs); the query's f32 evaluation differs from it by at most a few ulps of the coordinates' magnitude, ~2e-6
//! of it. A pair is skipped only when an exact separation clears the threshold by 1e-4 + 1e-5 of that magnitude: the
//! query would have rejected it. Non-finite inputs (and coordinates past 1e6) are never skipped.
//! Moving host geometry gets the same test with the velocity its query uses (relative to the host body, mirrored
//! for a volume behind a two-sided face).
use super::super::{
    collision::{Triangle, WorldContactSettings, world_separation_limit},
    world_contact::ContactPrimitive,
};
use crate::math::Vector3;

type D3 = [f64; 3];

fn d3(v: Vector3) -> D3 {
    [v.x as f64, v.y as f64, v.z as f64]
}

fn dot(a: D3, b: D3) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}

/// A moving primitive's core shape (no radius / fatness), as the SAT projects it.
pub(super) struct Projector {
    shape: Shape,
    /// The volume's own SAT candidate axes (box axes, a triangle's normal), exactly as the query packs them.
    axes: Vec<D3>,
    /// The primitive's radius (fat_a in the query).
    fat: f32,
    /// Largest coordinate magnitude the projections read (for the rounding margin).
    magnitude: f64,
    finite: bool,
}

enum Shape {
    Point(D3),
    Segment(D3, D3, f64),
    Box(D3, [D3; 3], D3),
    Triangle([D3; 3]),
}

impl Projector {
    pub(super) fn new(primitive: ContactPrimitive) -> Self {
        let (shape, fat, values): (Shape, f32, Vec<f32>) = match primitive {
            ContactPrimitive::Sphere(s) => (Shape::Point(d3(s.center)), s.radius, vec![s.center.x, s.center.y, s.center.z]),
            ContactPrimitive::Capsule { center, axis, half_length, radius } => (
                Shape::Segment(d3(center), d3(axis), half_length as f64),
                radius,
                vec![center.x, center.y, center.z, axis.x, axis.y, axis.z, half_length],
            ),
            ContactPrimitive::RoundedBox { center, basis, half_extents, radius } => {
                let cols = basis.columns.map(|c| [c[0] as f64, c[1] as f64, c[2] as f64]);
                let mut values = vec![center.x, center.y, center.z, half_extents.x, half_extents.y, half_extents.z];
                values.extend(basis.columns.iter().flatten());
                (Shape::Box(d3(center), cols, d3(half_extents)), radius, values)
            }
            ContactPrimitive::Triangle(t) => (
                Shape::Triangle(t.vertices.map(d3)),
                t.fatness,
                t.vertices.iter().flat_map(|v| [v.x, v.y, v.z]).collect(),
            ),
        };
        let axes = match primitive {
            ContactPrimitive::RoundedBox { basis, .. } => basis.columns.iter().map(|c| [c[0] as f64, c[1] as f64, c[2] as f64]).collect(),
            ContactPrimitive::Triangle(t) => vec![d3(t.feature.normal)],
            _ => Vec::new(),
        };
        let finite = fat.is_finite()
            && values.iter().all(|v| v.is_finite())
            && axes.iter().all(|a: &D3| a.iter().all(|v| v.is_finite()));
        let magnitude = values.iter().fold(0.0f64, |m, v| m.max(v.abs() as f64))
            + match &shape {
                Shape::Box(_, _, h) => h[0].abs() + h[1].abs() + h[2].abs(),
                Shape::Segment(_, _, h) => h.abs(),
                _ => 0.0,
            };
        Self { shape, axes, fat, magnitude, finite }
    }

    fn interval(&self, n: D3) -> (f64, f64) {
        match &self.shape {
            Shape::Point(c) => {
                let p = dot(*c, n);
                (p, p)
            }
            Shape::Segment(c, axis, half) => {
                let (p, r) = (dot(*c, n), dot(*axis, n).abs() * half);
                (p - r, p + r)
            }
            Shape::Box(c, cols, half) => {
                let p = dot(*c, n);
                let r = (0..3).map(|i| (dot(cols[i], n) * half[i]).abs()).sum::<f64>();
                (p - r, p + r)
            }
            Shape::Triangle(v) => {
                let p = v.map(|q| dot(q, n));
                (p[0].min(p[1]).min(p[2]), p[0].max(p[1]).max(p[2]))
            }
        }
    }
}

/// True when `primitive_triangle_world_contacts(volume, triangle, velocity, query)` certainly returns None: the
/// separation along the triangle's normal alone exceeds the query's threshold (see the module note).
pub(super) fn separated(volume: &Projector, velocity: Vector3, triangle: &Triangle, query: WorldContactSettings) -> bool {
    if !volume.finite {
        return false;
    }
    let n = triangle.feature.normal;
    // the query's own threshold, in its own f32 order
    let limit = world_separation_limit(velocity, n, query.volume_padding, query.maximum_separating_distance);
    let threshold = (triangle.fatness + limit) + volume.fat;
    let magnitude = triangle
        .vertices
        .iter()
        .flat_map(|v| [v.x, v.y, v.z])
        .fold(volume.magnitude, |m, v| m.max(v.abs() as f64));
    if !(n.x.is_finite() && n.y.is_finite() && n.z.is_finite() && threshold.is_finite() && magnitude < 1e6) {
        return false;
    }
    let clear = threshold as f64 + 1e-4 + 1e-5 * magnitude;
    let vertices = triangle.vertices.map(d3);
    let beyond = |axis: D3| {
        let (amin, amax) = volume.interval(axis);
        let p = vertices.map(|v| dot(v, axis));
        let (bmin, bmax) = (p[0].min(p[1]).min(p[2]), p[0].max(p[1]).max(p[2]));
        let separation = (amin - bmax).max(bmin - amax);
        separation.is_finite() && separation > clear
    };
    beyond(d3(n)) || volume.axes.iter().any(|&a| beyond(a))
}
