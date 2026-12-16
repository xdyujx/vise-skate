//! A prop model's clean translation, once per model (spec 2026-12-13 prop physics revamp, "Clean translation" and
//! decision 4): GTA's simple shapes stay Skate contact primitives, real meshes keep their edge data, and the model
//! carries its own mass distribution. Shared by the runtime's live read and the Setup bake, so both sources give the
//! same `PropModel` (anti-goal: an object that behaves differently by shape source). Model space, GTA axes (Z up).

use std::collections::HashMap;

use crate::bounds::{add, cross, dot, finite, length, mul, neg, normalize, shapes, sub, Place, V3};

/// A Skate contact primitive in model space.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Primitive {
    Sphere { c: V3, r: f32 },
    /// The segment `a`..`b` grown by `r`.
    Capsule { a: V3, b: V3, r: f32 },
    /// Skate's `RoundedBox`: the box `c ± basis[k] * half[k]` (unit, right-handed `basis`) grown by `r`.
    Box { c: V3, basis: [V3; 3], half: V3, r: f32 },
}

/// A mesh triangle with the static map's edge data: `edge_cos[e]` and the bits of `flags` follow
/// `skate_world::collision_world` (edge `e` runs from `v[e]` to `v[(e + 1) % 3]`).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct MeshTri {
    pub v: [V3; 3],
    pub material: u8,
    pub edge_cos: [f32; 3],
    pub flags: u16,
}

#[derive(Clone, Debug, PartialEq)]
pub struct PropModel {
    /// Primitives with their GTA material.
    pub prims: Vec<(Primitive, u8)>,
    pub mesh: Vec<MeshTri>,
    /// Model-space bounding box of the primitives and the mesh.
    pub lo: V3,
    pub hi: V3,
    /// Uniform-density centre of mass.
    pub com: V3,
    /// Principal moments of inertia per kg about `com`: `inertia_unit[i]` is about `principal_axes[i]`.
    pub inertia_unit: V3,
    /// The principal axes in model space: orthonormal and right-handed, ordered (and signed) so each lies nearest the
    /// model axis of its index; a symmetric prop's are the identity.
    pub principal_axes: [V3; 3],
}

/// The probe triangles Skate holds for each contact volume (skate-core `board_world::PROBE_*_TRIANGLES`; the runtime's
/// `dynamic::triangle_count` test checks they agree with the engine).
pub const SPHERE_TRIANGLES: usize = 32;
pub const CAPSULE_TRIANGLES: usize = 40;
pub const BOX_TRIANGLES: usize = 12;

/// The triangles the engine holds for these primitives and `mesh` mesh triangles, without building them: the mesh, and
/// each usable volume's probe triangles (a capsule shorter than 1e-4 is a sphere). `mesh` counts usable triangles
/// (`usable_triangle`). The plugin's triangle budgets count this, from the cache index before a model is read.
pub fn triangle_count<'a>(prims: impl IntoIterator<Item = &'a Primitive>, mesh: usize) -> usize {
    let one = |p: &Primitive| match *p {
        Primitive::Sphere { .. } => SPHERE_TRIANGLES,
        Primitive::Capsule { a, b, .. } => {
            if length(sub(b, a)) < 1e-4 { SPHERE_TRIANGLES } else { CAPSULE_TRIANGLES }
        }
        Primitive::Box { .. } => BOX_TRIANGLES,
    };
    mesh + prims.into_iter().filter(|p| p.usable()).map(one).sum::<usize>()
}

impl PropModel {
    /// `triangle_count` of the model (its primitives and mesh are usable: `build_prop_model` keeps only those).
    pub fn triangle_count(&self) -> usize {
        triangle_count(self.prims.iter().map(|p| &p.0), self.mesh.len())
    }

    /// Whether it has a part people collide with. A bound whose children are all left out (`zbn::keep_child`: GTA
    /// lets people through them) has none: its entity gets no collision, not a box.
    pub fn has_collision(&self) -> bool {
        !self.prims.is_empty() || !self.mesh.is_empty()
    }
}

/// A GTA cylinder (axis `a`..`b`, rim radius `radius`) as a Skate primitive: a capsule of the rim radius whose caps end
/// where the cylinder ends when its length is at least its diameter, else a box with the cylinder's exact outer size,
/// rounded by 0.3 × the rim radius or, for a disc thinner than that, by its half length. None when it has no length or
/// radius (the tessellated `shapes::cylinder` draws nothing then either).
pub fn cylinder(a: V3, b: V3, radius: f32) -> Option<Primitive> {
    let d = sub(b, a);
    let len = length(d);
    if !(radius > 0.0 && radius.is_finite() && len.is_finite() && len >= 1e-4) {
        return None;
    }
    let (c, axis, half_len) = (mul(add(a, b), 0.5), normalize(d), len * 0.5);
    if len >= 2.0 * radius {
        let half = mul(axis, half_len - radius);
        return Some(Primitive::Capsule { a: sub(c, half), b: add(c, half), r: radius });
    }
    let r = (radius * 0.3).min(half_len);
    let (u, w) = shapes::perpendiculars(axis);
    Some(Primitive::Box { c, basis: [axis, u, w], half: [half_len - r, radius - r, radius - r], r })
}

/// A sphere primitive; None without a positive, finite radius or a finite centre.
pub fn sphere(c: V3, r: f32) -> Option<Primitive> {
    (finite(c) && r.is_finite() && r > 0.0).then_some(Primitive::Sphere { c, r })
}

/// The segment `a`..`b` grown by `r` (a sphere when the segment has no length); None as `sphere`.
pub fn capsule(a: V3, b: V3, r: f32) -> Option<Primitive> {
    if !(finite(a) && finite(b)) {
        return None;
    }
    if !(length(sub(b, a)) >= 1e-4) {
        return sphere(a, r);
    }
    (r.is_finite() && r > 0.0).then_some(Primitive::Capsule { a, b, r })
}

/// RAGE's box polygon (four corners, no two opposite; `shapes::box_from_corners`) as a box primitive. None when its
/// edges are not at right angles (a sheared placement) or it has no extent: the caller keeps such a box as triangles.
pub fn box_corners(v: [V3; 4]) -> Option<Primitive> {
    if !v.iter().all(|p| finite(*p)) {
        return None;
    }
    let c = mul(add(add(add(v[0], v[1]), v[2]), v[3]), 0.25);
    let edges = [
        mul(sub(sub(add(v[1], v[2]), v[0]), v[3]), 0.25),
        mul(sub(sub(add(v[1], v[3]), v[0]), v[2]), 0.25),
        mul(sub(sub(add(v[2], v[3]), v[0]), v[1]), 0.25),
    ];
    let half = edges.map(length);
    if !half.iter().all(|&h| h.is_finite() && h > 1e-6) {
        return None;
    }
    let mut basis: [V3; 3] = std::array::from_fn(|k| mul(edges[k], 1.0 / half[k]));
    if [(0, 1), (0, 2), (1, 2)].iter().any(|&(i, j)| dot(basis[i], basis[j]).abs() > 1e-3) {
        return None;
    }
    if dot(cross(basis[0], basis[1]), basis[2]) < 0.0 {
        basis[2] = neg(basis[2]);
    }
    Some(Primitive::Box { c, basis, half, r: 0.0 })
}

impl Primitive {
    /// The primitive under a rigid placement: points take the full transform, a box's axes the rotation (re-normalised,
    /// a scaled axis scaling its half extent; a mirrored frame keeps a right-handed basis).
    pub fn placed(self, place: &Place) -> Primitive {
        let turn = |d: V3| {
            if place.identity {
                return d;
            }
            add(add(mul(place.rows[0], d[0]), mul(place.rows[1], d[1])), mul(place.rows[2], d[2]))
        };
        match self {
            Primitive::Sphere { c, r } => Primitive::Sphere { c: place.apply(c), r },
            Primitive::Capsule { a, b, r } => Primitive::Capsule { a: place.apply(a), b: place.apply(b), r },
            Primitive::Box { c, basis, half, r } => {
                let mut axes = basis.map(turn);
                let mut half = half;
                for k in 0..3 {
                    let l = length(axes[k]);
                    axes[k] = mul(axes[k], 1.0 / l);
                    half[k] *= l;
                }
                if dot(cross(axes[0], axes[1]), axes[2]) < 0.0 {
                    axes[2] = neg(axes[2]);
                }
                Primitive::Box { c: place.apply(c), basis: axes, half, r }
            }
        }
    }

    /// Model-space bounding box.
    fn bounds(&self) -> (V3, V3) {
        match *self {
            Primitive::Sphere { c, r } => (sub(c, [r; 3]), add(c, [r; 3])),
            Primitive::Capsule { a, b, r } => {
                (std::array::from_fn(|k| a[k].min(b[k]) - r), std::array::from_fn(|k| a[k].max(b[k]) + r))
            }
            Primitive::Box { c, basis, half, r } => {
                let reach: V3 = std::array::from_fn(|k| (0..3).map(|j| basis[j][k].abs() * half[j]).sum::<f32>() + r);
                (sub(c, reach), add(c, reach))
            }
        }
    }

    /// Finite, with a positive radius (sphere, capsule) or non-negative extents (box): `build_prop_model` keeps only these.
    pub fn usable(&self) -> bool {
        match *self {
            Primitive::Sphere { c, r } => finite(c) && r.is_finite() && r > 0.0,
            Primitive::Capsule { a, b, r } => finite(a) && finite(b) && r.is_finite() && r > 0.0,
            Primitive::Box { c, basis, half, r } => {
                finite(c) && basis.iter().all(|b| finite(*b)) && finite(half) && half.iter().all(|&h| h >= 0.0) && r.is_finite() && r >= 0.0
            }
        }
    }

    /// Uniform-density volume moments about the model origin.
    fn moments(&self) -> Moments {
        match *self {
            Primitive::Sphere { c, r } => Moments::ball(f64::from(r)).about(wide(c)),
            Primitive::Capsule { a, b, r } => {
                let (a, b, r) = (wide(a), wide(b), f64::from(r));
                let d = [b[0] - a[0], b[1] - a[1], b[2] - a[2]];
                let h = (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt();
                let axis = if h > 0.0 { d.map(|v| v / h) } else { [1.0, 0.0, 0.0] };
                // The hemispheres' flat faces sit at ±h/2 on the axis.
                let (cylinder_volume, hemispheres_volume) = (PI * r * r * h, 4.0 / 3.0 * PI * r.powi(3));
                let along = cylinder_volume * h * h / 12.0
                    + hemispheres_volume * h * h / 4.0
                    + PI * h * r.powi(4) / 2.0
                    + 4.0 * PI * r.powi(5) / 15.0;
                let across = cylinder_volume * r * r / 4.0 + hemispheres_volume * r * r / 5.0;
                let mut s = [[0.0; 3]; 3];
                for i in 0..3 {
                    for j in 0..3 {
                        s[i][j] = (along - across) * axis[i] * axis[j] + if i == j { across } else { 0.0 };
                    }
                }
                Moments { m: cylinder_volume + hemispheres_volume, f: [0.0; 3], s }.about(std::array::from_fn(|k| (a[k] + b[k]) * 0.5))
            }
            Primitive::Box { c, basis, half, r } => {
                Moments::rounded_box(wide(half), f64::from(r)).turned(basis.map(wide)).about(wide(c))
            }
        }
    }
}

/// Volume (or area) moments of a uniform body: mass `m`, first moment `f = ∫p`, second moment `s = ∫p pᵀ`.
#[derive(Clone, Copy, Debug, Default)]
struct Moments {
    m: f64,
    f: [f64; 3],
    s: [[f64; 3]; 3],
}

const PI: f64 = std::f64::consts::PI;

fn wide(v: V3) -> [f64; 3] {
    v.map(f64::from)
}

impl Moments {
    fn add(&mut self, o: &Moments) {
        self.m += o.m;
        for i in 0..3 {
            self.f[i] += o.f[i];
            for j in 0..3 {
                self.s[i][j] += o.s[i][j];
            }
        }
    }

    fn scaled(mut self, k: f64) -> Moments {
        self.m *= k;
        self.f = self.f.map(|v| v * k);
        self.s = self.s.map(|row| row.map(|v| v * k));
        self
    }

    /// These moments, taken about the point `o`, about the origin instead.
    fn about(mut self, o: [f64; 3]) -> Moments {
        for i in 0..3 {
            for j in 0..3 {
                self.s[i][j] += o[i] * self.f[j] + self.f[i] * o[j] + self.m * o[i] * o[j];
            }
        }
        for i in 0..3 {
            self.f[i] += self.m * o[i];
        }
        self
    }

    /// These moments in a frame whose axes are `basis` (`p = Σ basis[k] p_k`).
    fn turned(self, basis: [[f64; 3]; 3]) -> Moments {
        let r = |i: usize, k: usize| basis[k][i];
        let f = std::array::from_fn(|i| (0..3).map(|k| r(i, k) * self.f[k]).sum());
        let s = std::array::from_fn(|i| {
            std::array::from_fn(|j| (0..3).flat_map(|k| (0..3).map(move |l| (k, l))).map(|(k, l)| r(i, k) * self.s[k][l] * r(j, l)).sum())
        });
        Moments { m: self.m, f, s }
    }

    /// A box of half extents `e` centred at `o`.
    fn cuboid(o: [f64; 3], e: [f64; 3]) -> Moments {
        let m = 8.0 * e[0] * e[1] * e[2];
        let mut s = [[0.0; 3]; 3];
        for k in 0..3 {
            s[k][k] = m * e[k] * e[k] / 3.0;
        }
        Moments { m, f: [0.0; 3], s }.about(o)
    }

    /// A ball of radius `r` centred at the origin.
    fn ball(r: f64) -> Moments {
        let m = 4.0 / 3.0 * PI * r.powi(3);
        let mut s = [[0.0; 3]; 3];
        for k in 0..3 {
            s[k][k] = m * r * r / 5.0;
        }
        Moments { m, f: [0.0; 3], s }
    }

    /// A box of half extents `e` grown by `r`, centred at the origin: the core, six face slabs, twelve quarter cylinders
    /// along the edges and eight ball octants at the corners.
    fn rounded_box(e: [f64; 3], r: f64) -> Moments {
        let mut out = Moments::cuboid([0.0; 3], e);
        if r <= 0.0 {
            return out;
        }
        for k in 0..3 {
            for sign in [-1.0, 1.0] {
                out.add(&Moments::face_slab(e, r, k, sign));
            }
        }
        for (k, i, j) in [(0, 1, 2), (1, 0, 2), (2, 0, 1)] {
            for (si, sj) in [(-1.0, -1.0), (-1.0, 1.0), (1.0, -1.0), (1.0, 1.0)] {
                out.add(&Moments::edge_quarter_cylinder(e, r, (k, i, j), (si, sj)));
            }
        }
        for corner in 0..8 {
            out.add(&Moments::corner_ball_octant(e, r, corner));
        }
        out
    }

    /// The slab of thickness `r` on the box face at `sign * e[k]` along axis `k`.
    fn face_slab(e: [f64; 3], r: f64, k: usize, sign: f64) -> Moments {
        let mut o = [0.0; 3];
        o[k] = sign * (e[k] + r * 0.5);
        let mut half = e;
        half[k] = r * 0.5;
        Moments::cuboid(o, half)
    }

    /// The quarter cylinder of radius `r` along axis `k` at the box edge (si e_i, sj e_j), bulging towards (si, sj),
    /// of length 2 e_k.
    fn edge_quarter_cylinder(e: [f64; 3], r: f64, (k, i, j): (usize, usize, usize), (si, sj): (f64, f64)) -> Moments {
        let len = 2.0 * e[k];
        let mut q = Moments { m: PI * r * r / 4.0 * len, ..Moments::default() };
        q.f[i] = si * r.powi(3) / 3.0 * len;
        q.f[j] = sj * r.powi(3) / 3.0 * len;
        q.s[i][i] = PI * r.powi(4) / 16.0 * len;
        q.s[j][j] = q.s[i][i];
        q.s[i][j] = si * sj * r.powi(4) / 8.0 * len;
        q.s[j][i] = q.s[i][j];
        q.s[k][k] = q.m * e[k] * e[k] / 3.0;
        let mut o = [0.0; 3];
        o[i] = si * e[i];
        o[j] = sj * e[j];
        q.about(o)
    }

    /// The ball octant of radius `r` at box corner `corner` (bit `d` set: the +e[d] side).
    fn corner_ball_octant(e: [f64; 3], r: f64, corner: usize) -> Moments {
        let sign: [f64; 3] = std::array::from_fn(|d| if corner >> d & 1 == 0 { -1.0 } else { 1.0 });
        let mut q = Moments { m: PI * r.powi(3) / 6.0, ..Moments::default() };
        for d in 0..3 {
            q.f[d] = sign[d] * PI * r.powi(4) / 16.0;
            for g in 0..3 {
                q.s[d][g] = if d == g { PI * r.powi(5) / 30.0 } else { sign[d] * sign[g] * r.powi(5) / 15.0 };
            }
        }
        q.about(std::array::from_fn(|d| sign[d] * e[d]))
    }

    /// The signed solid a closed triangle set bounds (tetrahedra from `g`), about the origin.
    fn solid(tris: &[[V3; 3]], g: [f64; 3]) -> Moments {
        let mut out = Moments::default();
        for t in tris {
            let [a, b, c] = t.map(|p| std::array::from_fn::<f64, 3, _>(|k| f64::from(p[k]) - g[k]));
            let det = a[0] * (b[1] * c[2] - b[2] * c[1]) + a[1] * (b[2] * c[0] - b[0] * c[2]) + a[2] * (b[0] * c[1] - b[1] * c[0]);
            let sum: [f64; 3] = std::array::from_fn(|k| a[k] + b[k] + c[k]);
            out.m += det / 6.0;
            for i in 0..3 {
                out.f[i] += det / 24.0 * sum[i];
                for j in 0..3 {
                    out.s[i][j] += det / 120.0 * (a[i] * a[j] + b[i] * b[j] + c[i] * c[j] + sum[i] * sum[j]);
                }
            }
        }
        out.about(g)
    }

    /// A triangle set as a thin shell of unit surface density, about the origin.
    fn shell(tris: &[[V3; 3]], g: [f64; 3]) -> Moments {
        let mut out = Moments::default();
        for t in tris {
            let [a, b, c] = t.map(|p| std::array::from_fn::<f64, 3, _>(|k| f64::from(p[k]) - g[k]));
            let (u, v) = (std::array::from_fn::<f64, 3, _>(|k| b[k] - a[k]), std::array::from_fn::<f64, 3, _>(|k| c[k] - a[k]));
            let n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
            let area = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt() * 0.5;
            let sum: [f64; 3] = std::array::from_fn(|k| a[k] + b[k] + c[k]);
            out.m += area;
            for i in 0..3 {
                out.f[i] += area / 3.0 * sum[i];
                for j in 0..3 {
                    out.s[i][j] += area / 12.0 * (a[i] * a[j] + b[i] * b[j] + c[i] * c[j] + sum[i] * sum[j]);
                }
            }
        }
        out.about(g)
    }
}

/// Eigenvalues and eigenvectors (columns of the second result) of a symmetric 3×3 matrix (cyclic Jacobi).
pub fn principal(mut a: [[f64; 3]; 3]) -> ([f64; 3], [[f64; 3]; 3]) {
    let mut v = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]];
    let scale: f64 = a.iter().flatten().map(|x| x * x).sum();
    for _ in 0..64 {
        let off = a[0][1] * a[0][1] + a[0][2] * a[0][2] + a[1][2] * a[1][2];
        if off <= 1e-30 * scale {
            break;
        }
        for (p, q) in [(0, 1), (0, 2), (1, 2)] {
            if a[p][q] == 0.0 {
                continue;
            }
            let theta = (a[q][q] - a[p][p]) / (2.0 * a[p][q]);
            let t = theta.signum() / (theta.abs() + (theta * theta + 1.0).sqrt());
            let c = 1.0 / (t * t + 1.0).sqrt();
            let s = t * c;
            for k in 0..3 {
                let (kp, kq) = (a[k][p], a[k][q]);
                a[k][p] = c * kp - s * kq;
                a[k][q] = s * kp + c * kq;
            }
            for k in 0..3 {
                let (pk, qk) = (a[p][k], a[q][k]);
                a[p][k] = c * pk - s * qk;
                a[q][k] = s * pk + c * qk;
            }
            for row in &mut v {
                let (kp, kq) = (row[p], row[q]);
                row[p] = c * kp - s * kq;
                row[q] = s * kp + c * kq;
            }
        }
    }
    ([a[0][0], a[1][1], a[2][2]], v)
}

/// The centre of mass, the per-kg principal moments about it and their axes (`moments[i]` about `axes[i]`). The axes
/// are ordered and signed so each lies nearest the model axis of its index (a diagonal tensor gives the identity), then
/// made right-handed by flipping the least aligned one.
fn inertia_per_kg(total: &Moments) -> ([f64; 3], [f64; 3], [[f64; 3]; 3]) {
    let com = total.f.map(|v| v / total.m);
    let mut cov = [[0.0; 3]; 3];
    for i in 0..3 {
        for j in 0..3 {
            cov[i][j] = total.s[i][j] / total.m - com[i] * com[j];
        }
    }
    let trace = cov[0][0] + cov[1][1] + cov[2][2];
    let tensor = std::array::from_fn(|i| std::array::from_fn(|j| if i == j { trace } else { 0.0 } - cov[i][j]));
    let (moments, axes) = principal(tensor);
    const ORDERS: [[usize; 3]; 6] = [[0, 1, 2], [0, 2, 1], [1, 0, 2], [1, 2, 0], [2, 0, 1], [2, 1, 0]];
    let score = |o: &[usize; 3]| (0..3).map(|j| axes[j][o[j]].abs()).sum::<f64>();
    let mut best = ORDERS[0];
    for o in ORDERS {
        if score(&o) > score(&best) {
            best = o;
        }
    }
    let mut principal: [[f64; 3]; 3] = std::array::from_fn(|j| {
        let column: [f64; 3] = std::array::from_fn(|i| axes[i][best[j]]);
        if column[j] < 0.0 { column.map(|v| -v) } else { column }
    });
    let [a, b, c] = principal;
    let triple_product = (a[1] * b[2] - a[2] * b[1]) * c[0] + (a[2] * b[0] - a[0] * b[2]) * c[1] + (a[0] * b[1] - a[1] * b[0]) * c[2];
    if triple_product < 0.0 {
        let least = (0..3).min_by(|&p, &q| principal[p][p].abs().total_cmp(&principal[q][q].abs())).unwrap_or(2);
        principal[least] = principal[least].map(|v| -v);
    }
    (com, std::array::from_fn(|j| moments[best[j]].max(0.0)), principal)
}

/// Whether `build_prop_model` keeps this mesh triangle: finite, with a normal (Skate's `WorldTriangle::from_vertices`
/// rejects the others). The game thread counts a shape's usable triangles with it before any model is built.
pub fn usable_triangle(v: &[V3; 3]) -> bool {
    v.iter().all(|p| finite(*p)) && try_normalize(cross(sub(v[1], v[0]), sub(v[2], v[0]))).is_some()
}

/// glam `Vec3::try_normalize`, in `bounds`' operation order.
fn try_normalize(v: V3) -> Option<V3> {
    let rcp = 1.0 / length(v);
    (rcp.is_finite() && rcp > 0.0).then(|| mul(v, rcp))
}

/// TU3 `TriangleFeature::ONE_SIDED | USE_EDGE_COSINES` and the three convex-edge bits.
const IMPORTED_FLAGS: u32 = 0x10 | 0x100 | 0xe0;
/// Shifted left by the edge index.
const CONVEX_EDGE_BIT: u32 = 0x20;
/// Shifted left by the corner index.
const CORNER_VERTEX_BIT: u32 = 0x200;
const WELD_STEP_M: f32 = 0.001;

/// A triangle set's edge data in the static map's convention.
struct Edges {
    cosines: Vec<[f32; 3]>,
    flags: Vec<u32>,
    /// Whether each edge found a reversed neighbour.
    paired: Vec<[bool; 3]>,
    /// Faces joined through a shared (welded) edge, by representative.
    component: Vec<usize>,
}

/// Port of skate-host `skate_world.rs` `collision_world` (imported triangles without native edges; svwc must build
/// without the engine): 1 mm vertex welding; each edge pairs with the reversed edge of the most coplanar other face
/// (`max_by`, ties to the last); a paired edge takes that neighbour's normal cosine, and loses its convex bit when the
/// neighbour folds back (concave) or is coplanar; a vertex where at most two planes meet, or on a concave crease, gets
/// its corner bit `0x200 << corner` (the default `SKATEV_SADDLE_VERTICES` / `SKATEV_CREASE_VERTICES` rule). Same
/// order of operations, so results equal the engine's up to the axis map's rounding
/// (`skatev-runtime` `prop_edge_tests`).
fn edges(tris: &[[V3; 3]], normals: &[V3]) -> Edges {
    let mut welded = HashMap::<[i64; 3], usize>::new();
    let mut positions = Vec::<V3>::new();
    let vertices: Vec<[usize; 3]> = tris
        .iter()
        .map(|t| {
            t.map(|p| {
                let inverse = 1.0 / f64::from(WELD_STEP_M);
                let key = p.map(|v| (f64::from(v) * inverse).round() as i64);
                *welded.entry(key).or_insert_with(|| {
                    positions.push(p);
                    positions.len() - 1
                })
            })
        })
        .collect();
    let mut cosines = vec![[1.0f32; 3]; vertices.len()];
    let mut flags = vec![IMPORTED_FLAGS; vertices.len()];
    let mut paired = vec![[false; 3]; vertices.len()];
    let mut concave = vec![[false; 3]; vertices.len()];
    let mut parent: Vec<usize> = (0..vertices.len()).collect();
    fn root(parent: &mut [usize], mut i: usize) -> usize {
        while parent[i] != i {
            parent[i] = parent[parent[i]];
            i = parent[i];
        }
        i
    }
    let mut edge_groups = Vec::<((usize, usize), (usize, usize, usize, usize))>::with_capacity(vertices.len() * 3);
    for (i, ids) in vertices.iter().enumerate() {
        for edge in 0..3 {
            let (a, b) = (ids[edge], ids[(edge + 1) % 3]);
            edge_groups.push(((a.min(b), a.max(b)), (i, edge, a, b)));
        }
    }
    edge_groups.sort_unstable_by_key(|&(key, (i, edge, _, _))| (key, i, edge));
    for group in edge_groups.chunk_by(|x, y| x.0 == y.0) {
        let first = root(&mut parent, group[0].1 .0);
        for &(_, (i, ..)) in group {
            let r = root(&mut parent, i);
            parent[r] = first;
        }
        let group = group.iter().map(|&(_, face)| face);
        for (i, edge, a, b) in group.clone() {
            let Some((other, _, _, _)) = group
                .clone()
                .filter(|&(candidate, _, ca, cb)| candidate != i && ca == b && cb == a)
                .max_by(|&(left, _, _, _), &(right, _, _, _)| dot(normals[i], normals[left]).total_cmp(&dot(normals[i], normals[right])))
            else {
                continue;
            };
            paired[i][edge] = true;
            let cosine = dot(normals[i], normals[other]).clamp(-1., 1.);
            let orientation = dot(sub(positions[b], positions[a]), cross(normals[i], normals[other]));
            let (folds_back, coplanar) = (orientation <= -1.0e-6, cosine >= 1. - 1.0e-5);
            cosines[i][edge] = cosine;
            concave[i][edge] = folds_back && !coplanar;
            if folds_back || coplanar {
                flags[i] &= !(CONVEX_EDGE_BIT << edge);
            }
        }
    }
    let mut adjacent = vec![Vec::new(); positions.len()];
    for (i, ids) in vertices.iter().enumerate() {
        for &v in ids {
            adjacent[v].push(i);
        }
    }
    for (v, faces) in adjacent.iter().enumerate() {
        let reference = normals[faces[0]];
        let coplanar = |n: V3, m: V3| (dot(n, m) - 1.).abs() <= 0.01;
        let other = faces.iter().map(|&i| normals[i]).find(|&n| !coplanar(reference, n));
        let on_concave = faces.iter().any(|&i| {
            (0..3).any(|corner| vertices[i][corner] == v && (concave[i][corner] || concave[i][(corner + 2) % 3]))
        });
        if on_concave || faces.iter().all(|&i| coplanar(reference, normals[i]) || other.is_some_and(|o| coplanar(o, normals[i]))) {
            for &i in faces {
                for corner in 0..3 {
                    if vertices[i][corner] == v {
                        flags[i] |= CORNER_VERTEX_BIT << corner;
                    }
                }
            }
        }
    }
    let component = (0..vertices.len()).map(|i| root(&mut parent, i)).collect();
    Edges { cosines, flags, paired, component }
}

/// A closed mesh part with less volume than this (m³) is a surface, e.g. a double-sided panel.
const MIN_SOLID_M3: f64 = 1e-9;

/// The model from its placed primitives and mesh triangles. Triangles Skate's `WorldTriangle::from_vertices` would
/// reject (not finite, no normal) are dropped. Mass is uniform density: the primitives' volumes and the volume each
/// closed mesh part bounds (every edge paired), where an open part counts as a thin shell: its weight vanishes beside
/// any volume (the zero-thickness limit), and it alone gives the distribution when the model has no volume.
/// Overlapping primitives (and parts) add their volumes rather than taking their union, so an overlap counts twice. A
/// closed part counts as solid whichever way it is wound (an inward-wound part's negative volume is flipped).
pub fn build_prop_model(prims: Vec<(Primitive, u8)>, mesh: Vec<([V3; 3], u8)>) -> PropModel {
    let prims: Vec<_> = prims.into_iter().filter(|(p, _)| p.usable()).collect();
    let (mut tris, mut normals, mut materials) = (Vec::new(), Vec::new(), Vec::new());
    for (v, material) in mesh {
        if !usable_triangle(&v) {
            continue;
        }
        if let Some(n) = try_normalize(cross(sub(v[1], v[0]), sub(v[2], v[0]))) {
            tris.push(v);
            normals.push(n);
            materials.push(material);
        }
    }
    let edges = edges(&tris, &normals);

    let (mut lo, mut hi) = ([f32::MAX; 3], [f32::MIN; 3]);
    let mut grow = |a: V3, b: V3| {
        for k in 0..3 {
            lo[k] = lo[k].min(a[k]);
            hi[k] = hi[k].max(b[k]);
        }
    };
    for (p, _) in &prims {
        let (a, b) = p.bounds();
        grow(a, b);
    }
    for p in tris.iter().flatten() {
        grow(*p, *p);
    }
    if prims.is_empty() && tris.is_empty() {
        (lo, hi) = ([0.0; 3], [0.0; 3]);
    }

    let (mut solid, mut shell) = (Moments::default(), Moments::default());
    for (p, _) in &prims {
        solid.add(&p.moments());
    }
    let mut parts = std::collections::BTreeMap::<usize, Vec<usize>>::new();
    for (i, &c) in edges.component.iter().enumerate() {
        parts.entry(c).or_default().push(i);
    }
    for faces in parts.values() {
        let part: Vec<[V3; 3]> = faces.iter().map(|&i| tris[i]).collect();
        let vertex_count = (part.len() * 3) as f64;
        let centroid = std::array::from_fn(|k| part.iter().flatten().map(|p| f64::from(p[k])).sum::<f64>() / vertex_count);
        let closed = faces.iter().all(|&i| edges.paired[i].iter().all(|&p| p));
        let volume = if closed { Moments::solid(&part, centroid) } else { Moments::default() };
        if volume.m.abs() > MIN_SOLID_M3 {
            solid.add(&volume.scaled(volume.m.signum()));
        } else {
            shell.add(&Moments::shell(&part, centroid));
        }
    }
    let total = if solid.m > 0.0 { solid } else { shell };
    let (com, inertia_unit, principal_axes) = if total.m > 0.0 {
        let (com, inertia, axes) = inertia_per_kg(&total);
        (com.map(|v| v as f32), inertia.map(|v| v as f32), axes.map(|a| a.map(|v| v as f32)))
    } else {
        (std::array::from_fn(|k| (lo[k] + hi[k]) * 0.5), [0.0; 3], [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]])
    };

    let mesh = (0..tris.len())
        .map(|i| MeshTri { v: tris[i], material: materials[i], edge_cos: edges.cosines[i], flags: u16::try_from(edges.flags[i]).expect("edge flags fit 0xff0") })
        .collect();
    PropModel { prims, mesh, lo, hi, com, inertia_unit, principal_axes }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::bounds::{shapes, Place};

    const AXES: [V3; 3] = [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]];

    fn close(a: V3, b: V3, eps: f32) -> bool {
        (0..3).all(|k| (a[k] - b[k]).abs() <= eps)
    }

    fn mesh(tris: &[[V3; 3]]) -> Vec<([V3; 3], u8)> {
        tris.iter().map(|&t| (t, 7)).collect()
    }

    /// The 1 m square in z = 0 as two triangles sharing the (0,0)-(1,1) diagonal: edge 2 of the first, edge 0 of the second.
    fn flat_quad() -> Vec<[V3; 3]> {
        vec![
            [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [1.0, 1.0, 0.0]],
            [[0.0, 0.0, 0.0], [1.0, 1.0, 0.0], [0.0, 1.0, 0.0]],
        ]
    }

    /// A 1 m ledge: a top face (z = 1, normal +Z) meets a front face (y = 0, normal -Y) at a 90° convex edge, edge 0 of
    /// the first top triangle.
    fn ledge() -> Vec<[V3; 3]> {
        vec![
            [[0.0, 0.0, 1.0], [1.0, 0.0, 1.0], [1.0, 1.0, 1.0]],
            [[0.0, 0.0, 1.0], [1.0, 1.0, 1.0], [0.0, 1.0, 1.0]],
            [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [1.0, 0.0, 1.0]],
            [[0.0, 0.0, 0.0], [1.0, 0.0, 1.0], [0.0, 0.0, 1.0]],
        ]
    }

    /// A closed, outward-wound 1×2×3 box mesh with its low corner at `lo`.
    fn box_mesh(lo: V3) -> Vec<[V3; 3]> {
        let hi = [lo[0] + 1.0, lo[1] + 2.0, lo[2] + 3.0];
        let mut out = Vec::new();
        shapes::box_from_corners([lo, [hi[0], hi[1], lo[2]], [hi[0], lo[1], hi[2]], [lo[0], hi[1], hi[2]]], &mut out);
        out
    }

    #[test]
    fn cylinder_short_becomes_box() {
        // a y cylinder of rim radius 0.5 and length 0.4.
        let (a, b) = ([0.0, -0.2, 0.0], [0.0, 0.2, 0.0]);

        let shape = cylinder(a, b, 0.5);

        // a box rounded by 0.3 × the rim radius, as long and as wide as the cylinder.
        let Some(Primitive::Box { c, basis, half, r }) = shape else { panic!("{shape:?}") };
        assert!((r - 0.15).abs() < 1e-6, "r {r}");
        assert!(close(c, [0.0; 3], 1e-6));
        let reach = |d: V3| (0..3).map(|k| (basis[k][0] * d[0] + basis[k][1] * d[1] + basis[k][2] * d[2]).abs() * half[k]).sum::<f32>() + r;
        assert!((reach([0.0, 1.0, 0.0]) - 0.2).abs() < 1e-6, "half length {}", reach([0.0, 1.0, 0.0]));
        assert!((reach([1.0, 0.0, 0.0]) - 0.5).abs() < 1e-6, "rim x {}", reach([1.0, 0.0, 0.0]));
        assert!((reach([0.0, 0.0, 1.0]) - 0.5).abs() < 1e-6, "rim z {}", reach([0.0, 0.0, 1.0]));
    }

    #[test]
    fn cylinder_long_becomes_capsule() {
        // a y cylinder of rim radius 0.5 and length 3.
        let (a, b) = ([0.0, -1.5, 2.0], [0.0, 1.5, 2.0]);

        let shape = cylinder(a, b, 0.5);

        // a capsule of the rim radius whose caps end where the cylinder ends.
        assert_eq!(shape, Some(Primitive::Capsule { a: [0.0, -1.0, 2.0], b: [0.0, 1.0, 2.0], r: 0.5 }));
    }

    #[test]
    fn disc_lies_along_its_x_axis() {
        // a disc of radius 0.4 and width 0.1 along x (a vehicle wheel's reading).
        let (a, b) = ([-0.05, 0.0, 0.0], [0.05, 0.0, 0.0]);

        let shape = cylinder(a, b, 0.4);

        // a rounded box whose first axis is the disc's x axis, rounded by no more than its half width, so it keeps
        // the disc's 0.1 m thickness.
        let Some(Primitive::Box { basis, half, r, .. }) = shape else { panic!("{shape:?}") };
        assert!(close(basis[0], [1.0, 0.0, 0.0], 1e-6) || close(basis[0], [-1.0, 0.0, 0.0], 1e-6), "{basis:?}");
        assert!((r - 0.05).abs() < 1e-6, "r {r}");
        assert!((2.0 * (half[0] + r) - 0.1).abs() < 1e-5, "thickness {}", 2.0 * (half[0] + r));
    }

    #[test]
    fn box_corners_give_a_box_with_its_centre_and_half_extents() {
        // RAGE's four corners of a box turned 90 degrees about Z (x 1 m, y 2 m, z 3 m before the turn).
        let corners = [[1.0, -0.5, -1.5], [-1.0, 0.5, -1.5], [1.0, 0.5, 1.5], [-1.0, -0.5, 1.5]];

        let shape = box_corners(corners);

        // right-handed unit axes along the box edges.
        let Some(Primitive::Box { c, basis, half, r }) = shape else { panic!("{shape:?}") };
        assert_eq!((c, r), ([0.0; 3], 0.0));
        for k in 0..3 {
            let reach = [0, 1, 2].map(|d| basis[k][d] * half[k]);
            assert!(reach.iter().filter(|v| v.abs() > 1e-6).count() == 1, "{basis:?} {half:?}");
        }
        assert!((dot(cross(basis[0], basis[1]), basis[2]) - 1.0).abs() < 1e-6);
        let mut h = half;
        h.sort_by(f32::total_cmp);
        assert_eq!(h, [0.5, 1.0, 1.5]);
    }

    #[test]
    fn sheared_box_corners_are_not_a_box() {
        let corners = [[0.0, 0.0, 0.0], [2.0, 1.0, 0.0], [1.5, 0.0, 1.0], [0.5, 1.0, 1.0]];

        assert_eq!(box_corners(corners), None);
    }

    #[test]
    fn capsule_of_one_point_is_a_sphere() {
        assert_eq!(capsule([1.0, 2.0, 3.0], [1.0, 2.0, 3.0], 0.5), Some(Primitive::Sphere { c: [1.0, 2.0, 3.0], r: 0.5 }));
    }

    #[test]
    fn primitive_without_radius_is_none() {
        assert_eq!((sphere([0.0; 3], 0.0), capsule([0.0; 3], [1.0, 0.0, 0.0], f32::NAN)), (None, None));
    }

    #[test]
    fn placement_moves_and_turns_the_primitive() {
        // a box turned 90° about Z (x -> y, y -> -x) and moved to (10, 0, 0).
        let shape = Primitive::Box { c: [0.0; 3], basis: AXES, half: [0.5, 1.0, 1.5], r: 0.0 };
        let place = Place { rows: [[0.0, 1.0, 0.0], [-1.0, 0.0, 0.0], [0.0, 0.0, 1.0], [10.0, 0.0, 0.0]], identity: false };

        let placed = shape.placed(&place);

        assert_eq!(placed, Primitive::Box { c: [10.0, 0.0, 0.0], basis: [[0.0, 1.0, 0.0], [-1.0, 0.0, 0.0], [0.0, 0.0, 1.0]], half: [0.5, 1.0, 1.5], r: 0.0 });
    }

    #[test]
    fn flat_quad_internal_edge_is_coplanar() {
        let model = build_prop_model(vec![], mesh(&flat_quad()));

        // the shared diagonal has cosine 1 and is not a convex edge on either side.
        let (first, second) = (model.mesh[0], model.mesh[1]);
        assert_eq!((first.edge_cos[2], second.edge_cos[0]), (1.0, 1.0));
        assert_eq!(first.flags & (0x20 << 2), 0, "flags {:#x}", first.flags);
        assert_eq!(second.flags & 0x20, 0, "flags {:#x}", second.flags);
    }

    #[test]
    fn right_angle_ledge_edge_has_zero_cosine_and_stays_convex() {
        let model = build_prop_model(vec![], mesh(&ledge()));

        let top = model.mesh[0];
        assert!(top.edge_cos[0].abs() < 1e-6, "cos {}", top.edge_cos[0]);
        assert_ne!(top.flags & 0x20, 0, "flags {:#x}", top.flags);
    }

    #[test]
    fn mesh_triangles_keep_their_material() {
        let model = build_prop_model(vec![], vec![(flat_quad()[0], 9)]);

        assert_eq!(model.mesh[0].material, 9);
    }

    #[test]
    fn degenerate_mesh_triangle_is_dropped() {
        // a zero-area triangle between two good ones.
        let quad = flat_quad();
        let tris = vec![(quad[0], 1), ([[0.0; 3], [1.0, 0.0, 0.0], [2.0, 0.0, 0.0]], 1), (quad[1], 1)];

        let model = build_prop_model(vec![], tris);

        assert_eq!(model.mesh.iter().map(|t| t.v).collect::<Vec<_>>(), quad);
    }

    #[test]
    fn box_prop_com_and_inertia() {
        // a 1×2×3 box centred at (1, 2, 3).
        let prims = vec![(Primitive::Box { c: [1.0, 2.0, 3.0], basis: AXES, half: [0.5, 1.0, 1.5], r: 0.0 }, 1)];

        let model = build_prop_model(prims, vec![]);

        assert!(close(model.com, [1.0, 2.0, 3.0], 1e-5), "com {:?}", model.com);
        assert!(close(model.inertia_unit, [13.0 / 12.0, 10.0 / 12.0, 5.0 / 12.0], 1e-5), "{:?}", model.inertia_unit);
    }

    #[test]
    fn sphere_inertia() {
        let model = build_prop_model(vec![(Primitive::Sphere { c: [0.0, 0.0, 1.0], r: 0.5 }, 1)], vec![]);

        assert!(close(model.com, [0.0, 0.0, 1.0], 1e-6), "com {:?}", model.com);
        assert!(close(model.inertia_unit, [0.1; 3], 1e-6), "{:?}", model.inertia_unit);
    }

    #[test]
    fn rounded_box_with_a_point_core_is_a_sphere() {
        let model = build_prop_model(vec![(Primitive::Box { c: [0.0; 3], basis: AXES, half: [0.0; 3], r: 0.5 }, 1)], vec![]);

        assert!(close(model.inertia_unit, [0.1; 3], 1e-6), "{:?}", model.inertia_unit);
    }

    #[test]
    fn rounded_box_with_a_line_core_is_a_capsule() {
        // the same solid two ways: a box with only an x core rounded by 0.5, and the capsule it equals.
        let rounded = Primitive::Box { c: [0.0; 3], basis: AXES, half: [1.0, 0.0, 0.0], r: 0.5 };
        let capsule = Primitive::Capsule { a: [-1.0, 0.0, 0.0], b: [1.0, 0.0, 0.0], r: 0.5 };

        let (a, b) = (build_prop_model(vec![(rounded, 1)], vec![]), build_prop_model(vec![(capsule, 1)], vec![]));

        assert!(close(a.inertia_unit, b.inertia_unit, 1e-5), "{:?} vs {:?}", a.inertia_unit, b.inertia_unit);
    }

    #[test]
    fn rounded_box_inertia_grows_with_its_rounding() {
        // a unit-core cube rounded by 0.1 against the plain cube with the same outer size.
        let rounded = Primitive::Box { c: [0.0; 3], basis: AXES, half: [0.5; 3], r: 0.1 };
        let outer = Primitive::Box { c: [0.0; 3], basis: AXES, half: [0.6; 3], r: 0.0 };

        let (a, b) = (build_prop_model(vec![(rounded, 1)], vec![]), build_prop_model(vec![(outer, 1)], vec![]));

        // rounding removes corner mass, so the moment per kg sits between the core's and the outer cube's.
        let core = 2.0 * 0.25 / 3.0;
        assert!(a.inertia_unit[0] > core && a.inertia_unit[0] < b.inertia_unit[0], "{:?} vs {:?}", a.inertia_unit, b.inertia_unit);
    }

    #[test]
    fn rounded_box_inertia_matches_a_grid_integration() {
        // a rounded box with a core on all three axes, and the same solid sampled on a 200³ grid of cell centres.
        let (e, r) = ([0.3f64, 0.2, 0.1], 0.15f64);
        let shape = Primitive::Box { c: [0.0; 3], basis: AXES, half: e.map(|v| v as f32), r: r as f32 };
        let n = 200;
        let (mut volume, mut second) = (0.0f64, [0.0f64; 3]);
        let reach = e.map(|v| v + r);
        let step = reach.map(|v| 2.0 * v / n as f64);
        for i in 0..n {
            for j in 0..n {
                for k in 0..n {
                    let p = [i, j, k].map(|q| q as f64 + 0.5);
                    let p: [f64; 3] = std::array::from_fn(|a| -reach[a] + p[a] * step[a]);
                    let d: [f64; 3] = std::array::from_fn(|a| (p[a].abs() - e[a]).max(0.0));
                    if d[0] * d[0] + d[1] * d[1] + d[2] * d[2] <= r * r {
                        volume += 1.0;
                        for a in 0..3 {
                            second[a] += p[a] * p[a];
                        }
                    }
                }
            }
        }
        let want = [second[1] + second[2], second[0] + second[2], second[0] + second[1]].map(|v| (v / volume) as f32);

        let model = build_prop_model(vec![(shape, 1)], vec![]);

        // within 0.5% of the sampled solid.
        for a in 0..3 {
            assert!((model.inertia_unit[a] - want[a]).abs() <= 5e-3 * want[a], "{:?} vs {want:?}", model.inertia_unit);
        }
    }

    #[test]
    fn capsule_inertia_matches_the_textbook_formula() {
        // segment length h = 2, radius r = 0.5.
        let (h, r) = (2.0f64, 0.5f64);

        let model = build_prop_model(vec![(Primitive::Capsule { a: [0.0, 0.0, -1.0], b: [0.0, 0.0, 1.0], r: r as f32 }, 1)], vec![]);

        // cylinder + hemispheres (axial m_c r²/2 + m_s 2r²/5; transverse adds the h terms).
        let pi = std::f64::consts::PI;
        let (mc, ms) = (pi * r * r * h, 4.0 / 3.0 * pi * r.powi(3));
        let axial = (mc * r * r / 2.0 + ms * 2.0 * r * r / 5.0) / (mc + ms);
        let across = (mc * (r * r / 4.0 + h * h / 12.0) + ms * (2.0 * r * r / 5.0 + h * h / 4.0 + 3.0 * h * r / 8.0)) / (mc + ms);
        let want = [across as f32, across as f32, axial as f32];
        assert!(close(model.inertia_unit, want, 1e-5), "{:?} vs {want:?}", model.inertia_unit);
    }

    #[test]
    fn rotated_box_inertia_follows_the_model_axes() {
        // the 1×2×3 box turned 90° about Z, so it is 2 m along model x and 1 m along model y.
        let basis = [[0.0, 1.0, 0.0], [-1.0, 0.0, 0.0], [0.0, 0.0, 1.0]];

        let model = build_prop_model(vec![(Primitive::Box { c: [0.0; 3], basis, half: [0.5, 1.0, 1.5], r: 0.0 }, 1)], vec![]);

        assert!(close(model.inertia_unit, [10.0 / 12.0, 13.0 / 12.0, 5.0 / 12.0], 1e-5), "{:?}", model.inertia_unit);
    }

    #[test]
    fn tilted_box_keeps_its_principal_moments_on_the_nearest_axes() {
        // the 1×2×3 box turned 30° about Z.
        let (s, c) = (0.5f32, 0.75f32.sqrt());
        let basis = [[c, s, 0.0], [-s, c, 0.0], [0.0, 0.0, 1.0]];

        let model = build_prop_model(vec![(Primitive::Box { c: [0.0; 3], basis, half: [0.5, 1.0, 1.5], r: 0.0 }, 1)], vec![]);

        assert!(close(model.inertia_unit, [13.0 / 12.0, 10.0 / 12.0, 5.0 / 12.0], 1e-5), "{:?}", model.inertia_unit);
    }

    /// An L of two boxes: 1 m along x and 0.8 m along y, meeting at the corner (0, 0, 0)..(0.2, 0.2, 0.2).
    fn l_shape() -> Vec<(Primitive, u8)> {
        vec![
            (Primitive::Box { c: [0.5, 0.1, 0.1], basis: AXES, half: [0.5, 0.1, 0.1], r: 0.0 }, 1),
            (Primitive::Box { c: [0.1, 0.6, 0.1], basis: AXES, half: [0.1, 0.4, 0.1], r: 0.0 }, 1),
        ]
    }

    #[test]
    fn symmetric_box_has_identity_principal_axes() {
        let model = build_prop_model(vec![(Primitive::Box { c: [1.0, 2.0, 3.0], basis: AXES, half: [0.5, 1.0, 1.5], r: 0.0 }, 1)], vec![]);

        assert_eq!(model.principal_axes, AXES);
    }

    #[test]
    fn principal_axes_are_orthonormal_and_right_handed() {
        let model = build_prop_model(l_shape(), vec![]);

        let a = model.principal_axes.map(|v| v.map(f64::from));
        let d = |u: [f64; 3], v: [f64; 3]| u[0] * v[0] + u[1] * v[1] + u[2] * v[2];
        for i in 0..3 {
            for j in 0..3 {
                assert!((d(a[i], a[j]) - if i == j { 1.0 } else { 0.0 }).abs() < 1e-6, "{a:?}");
            }
        }
        let x = [a[0][1] * a[1][2] - a[0][2] * a[1][1], a[0][2] * a[1][0] - a[0][0] * a[1][2], a[0][0] * a[1][1] - a[0][1] * a[1][0]];
        assert!((d(x, a[2]) - 1.0).abs() < 1e-6, "{a:?}");
    }

    #[test]
    fn l_shaped_composite_tensor_is_rebuilt_from_its_principal_axes() {
        // the L's full per-kg inertia tensor about its centre of mass, integrated directly (each box's own
        // tensor plus the parallel-axis term), which has products of inertia.
        let boxes = [([0.5f64, 0.1, 0.1], [0.5f64, 0.1, 0.1]), ([0.1, 0.6, 0.1], [0.1, 0.4, 0.1])];
        let mass = |e: [f64; 3]| 8.0 * e[0] * e[1] * e[2];
        let total: f64 = boxes.iter().map(|&(_, e)| mass(e)).sum();
        let com: [f64; 3] = std::array::from_fn(|k| boxes.iter().map(|&(c, e)| mass(e) * c[k]).sum::<f64>() / total);
        let mut want = [[0.0f64; 3]; 3];
        for (c, e) in boxes {
            let m = mass(e);
            let own = [e[1] * e[1] + e[2] * e[2], e[0] * e[0] + e[2] * e[2], e[0] * e[0] + e[1] * e[1]].map(|v| m * v / 3.0);
            let d: [f64; 3] = std::array::from_fn(|k| c[k] - com[k]);
            let dd = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
            for i in 0..3 {
                for j in 0..3 {
                    want[i][j] += (if i == j { own[i] + m * dd } else { 0.0 } - m * d[i] * d[j]) / total;
                }
            }
        }
        assert!(want[0][1].abs() > 1e-3, "the L has a product of inertia: {want:?}");

        let model = build_prop_model(l_shape(), vec![]);

        // Σ inertia_unit[k] · axis_k axis_kᵀ is the integrated tensor.
        let (a, m) = (model.principal_axes.map(|v| v.map(f64::from)), model.inertia_unit.map(f64::from));
        for i in 0..3 {
            for j in 0..3 {
                let got: f64 = (0..3).map(|k| m[k] * a[k][i] * a[k][j]).sum();
                assert!((got - want[i][j]).abs() < 1e-5, "[{i}][{j}] {got} vs {}: {a:?} {m:?}", want[i][j]);
            }
        }
    }

    #[test]
    fn two_spheres_combine_about_their_common_centre() {
        // equal spheres at x = ±1.
        let sphere = |x: f32| (Primitive::Sphere { c: [x, 0.0, 0.0], r: 0.5 }, 1);

        let model = build_prop_model(vec![sphere(-1.0), sphere(1.0)], vec![]);

        // parallel axis: 0.4 r² + d² across the pair, 0.4 r² along it.
        assert!(close(model.com, [0.0; 3], 1e-6), "com {:?}", model.com);
        assert!(close(model.inertia_unit, [0.1, 1.1, 1.1], 1e-5), "{:?}", model.inertia_unit);
    }

    #[test]
    fn closed_box_mesh_has_the_solid_box_inertia() {
        let model = build_prop_model(vec![], mesh(&box_mesh([2.0, 3.0, 4.0])));

        assert!(close(model.com, [2.5, 4.0, 5.5], 1e-5), "com {:?}", model.com);
        assert!(close(model.inertia_unit, [13.0 / 12.0, 10.0 / 12.0, 5.0 / 12.0], 1e-5), "{:?}", model.inertia_unit);
    }

    #[test]
    fn inward_wound_closed_mesh_is_still_solid() {
        let inward: Vec<_> = box_mesh([0.0; 3]).into_iter().map(|[a, b, c]| [a, c, b]).collect();

        let model = build_prop_model(vec![], mesh(&inward));

        assert!(close(model.inertia_unit, [13.0 / 12.0, 10.0 / 12.0, 5.0 / 12.0], 1e-5), "{:?}", model.inertia_unit);
    }

    #[test]
    fn open_plate_mesh_is_a_thin_shell() {
        let model = build_prop_model(vec![], mesh(&flat_quad()));

        // Thin square plate: b²/12 about each edge axis, (a² + b²)/12 about its normal.
        assert!(close(model.com, [0.5, 0.5, 0.0], 1e-6), "com {:?}", model.com);
        assert!(close(model.inertia_unit, [1.0 / 12.0, 1.0 / 12.0, 2.0 / 12.0], 1e-6), "{:?}", model.inertia_unit);
    }

    #[test]
    fn open_mesh_has_no_weight_beside_a_solid() {
        // a sphere at the origin and a plate far away.
        let plate: Vec<_> = flat_quad().into_iter().map(|t| t.map(|p| [p[0] + 10.0, p[1], p[2]])).collect();

        let model = build_prop_model(vec![(Primitive::Sphere { c: [0.0; 3], r: 0.5 }, 1)], mesh(&plate));

        assert!(close(model.com, [0.0; 3], 1e-6), "com {:?}", model.com);
    }

    #[test]
    fn bounds_cover_primitives_and_mesh() {
        let model = build_prop_model(
            vec![(Primitive::Capsule { a: [0.0, 0.0, 0.0], b: [0.0, 0.0, 2.0], r: 0.5 }, 1)],
            mesh(&[[[3.0, 0.0, 0.0], [4.0, 0.0, 0.0], [4.0, 1.0, 0.0]]]),
        );

        assert_eq!((model.lo, model.hi), ([-0.5, -0.5, -0.5], [4.0, 1.0, 2.5]));
    }

    #[test]
    fn rotated_rounded_box_bounds_include_its_rounding() {
        let (s, c) = (0.5f32.sqrt(), 0.5f32.sqrt());
        let basis = [[c, s, 0.0], [-s, c, 0.0], [0.0, 0.0, 1.0]];

        let model = build_prop_model(vec![(Primitive::Box { c: [0.0; 3], basis, half: [1.0, 1.0, 1.0], r: 0.1 }, 1)], vec![]);

        let reach = 2.0 * c + 0.1;
        assert!(close(model.hi, [reach, reach, 1.1], 1e-5) && close(model.lo, [-reach, -reach, -1.1], 1e-5), "{:?} {:?}", model.lo, model.hi);
    }

    #[test]
    fn empty_model_has_no_inertia() {
        let model = build_prop_model(vec![], vec![]);

        assert_eq!((model.lo, model.hi, model.com, model.inertia_unit), ([0.0; 3], [0.0; 3], [0.0; 3], [0.0; 3]));
    }

    #[test]
    fn triangle_count_is_the_mesh_and_each_primitives_probe_triangles() {
        // a sphere, a capsule, a capsule of no length (the engine holds a sphere), a box and two mesh triangles
        let prims = vec![
            (Primitive::Sphere { c: [0.0; 3], r: 1.0 }, 0),
            (Primitive::Capsule { a: [0.0; 3], b: [0.0, 0.0, 2.0], r: 0.5 }, 0),
            (Primitive::Capsule { a: [1.0; 3], b: [1.0; 3], r: 0.5 }, 0),
            (Primitive::Box { c: [0.0; 3], basis: AXES, half: [1.0; 3], r: 0.0 }, 0),
        ];
        let model = build_prop_model(prims.clone(), mesh(&flat_quad()));

        let n = model.triangle_count();

        assert_eq!(n, 2 + SPHERE_TRIANGLES + CAPSULE_TRIANGLES + SPHERE_TRIANGLES + BOX_TRIANGLES);
        assert_eq!(triangle_count(prims.iter().map(|p| &p.0), 2), n);
        assert_eq!((SPHERE_TRIANGLES, CAPSULE_TRIANGLES, BOX_TRIANGLES), (32, 40, 12));
    }
}
