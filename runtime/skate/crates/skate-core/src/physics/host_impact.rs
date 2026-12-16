// Modified by worthlessnorms for GTA VI (vise-skate): the contact exchange with host bodies: impulses bounded by what the rider brings (exchange_bound), one collision per contact (ContactEpisodes), a pushed body's own motion is no strike (PushEcho). Apache-2.0, see runtime/NOTICE.
//! SkateV: impacts driven by a foreign host's moving bodies (GTA vehicles and
//! props joining the board/skater solve as attached proxies, skate-host
//! `host_bodies`), resolved before the shared solve as a two-body rigid
//! collision between the proxy and the whole board + rider assembly.
//!
//! The shared solve meets a fast host body through whichever limb it touches;
//! its iterations carry only part of that impulse through the skeleton joints
//! while the host body keeps advancing, so a car drove into and through the
//! rider. Here the assembly's mass, centre of mass and composite inertia take
//! the impact at the contact point:
//!
//! j = (1 + e) v_closing / (1/M + n.(I^-1 (r x n)) x r + 1/m + n.(I_h^-1 (r_h x n)) x r_h)
//!
//! with the contacts' own combined restitution `e`. Each body then gains the
//! rigid velocity change of the assembly (internal motion is kept), the proxy
//! loses the opposite impulse for this solve, and the caller returns that
//! impulse to the host like any solved row.
//!
//! Applied only where the host body itself moves into the contact (the
//! host's own surface velocity along the normal > 0) and the assembly closes on it within
//! this step (separation <= closing * dt): a rider skating into a parked car,
//! a platform carrying the board and resting contacts stay entirely with the
//! retail solve. A proxy marked `both_ways` (a host character: a GTA ped) is
//! struck as a whole either way: the rider skating into it hands it the
//! assembly's momentum through the same two-body impulse, where the solve
//! would meet it through one limb and the host, still holding the ped where it
//! stood, would turn it into a wall. The touching points act through their closing-weighted
//! middle (a flat face meeting several points pushes through their middle).
//!
//! The solve no longer sees these contacts closing, so its rows carry no
//! impact and the skeleton's collision feedback (bails) would never hear of
//! it. Each struck skeleton part is therefore reported as the solve would have
//! at first touch, with the host body's velocity expressed in the rider's
//! frame before the impact (the feedback measures against post-solve rider
//! velocity): relative velocity = host - rider before.
use super::{
    assembly::BodySnapshot,
    board_step::{ATTACHED_REACTION_BASE, BoardCollision, CollisionBody},
    skeleton_body::{SkeletonContactBody, SkeletonContactReport},
};
use crate::math::{Basis3, Vector3};

type V = [f64; 3];
type M = [[f64; 3]; 3]; // rows

fn v(a: Vector3) -> V {
    [a.x as f64, a.y as f64, a.z as f64]
}
fn out(a: V) -> Vector3 {
    Vector3::new(a[0] as f32, a[1] as f32, a[2] as f32)
}
fn add(a: V, b: V) -> V {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}
fn sub(a: V, b: V) -> V {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
fn scale(a: V, s: f64) -> V {
    [a[0] * s, a[1] * s, a[2] * s]
}
fn dot(a: V, b: V) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
fn cross(a: V, b: V) -> V {
    [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]]
}
fn mul(m: &M, a: V) -> V {
    [dot(m[0], a), dot(m[1], a), dot(m[2], a)]
}
/// Rows of a basis whose columns are the body axes.
fn rows(b: Basis3) -> M {
    let c = b.columns.map(|c| c.map(|x| x as f64));
    [[c[0][0], c[1][0], c[2][0]], [c[0][1], c[1][1], c[2][1]], [c[0][2], c[1][2], c[2][2]]]
}
fn inverse(m: &M) -> Option<M> {
    let c = [cross(m[1], m[2]), cross(m[2], m[0]), cross(m[0], m[1])];
    let det = dot(m[0], c[0]);
    if !(det.abs() > 1e-12) || !det.is_finite() {
        return None;
    }
    // inverse = adjugate / det; adjugate columns are the row cross products.
    Some([
        [c[0][0] / det, c[1][0] / det, c[2][0] / det],
        [c[0][1] / det, c[1][1] / det, c[2][1] / det],
        [c[0][2] / det, c[1][2] / det, c[2][2] / det],
    ])
}

/// One host-driven impact: the impulse the host body receives (Skate space,
/// N s) at `point`, and the skeleton reports for the struck parts.
#[derive(Clone, Debug)]
pub struct HostImpact {
    pub proxy: usize,
    pub point: [f32; 3],
    pub impulse_on_host: [f32; 3],
    pub closing: f32,
    pub restitution: f32,
    pub assembly_mass: f32,
    pub reports: Vec<SkeletonContactReport>,
}

/// One tick's pushes on a host body, summed: the net impulse (N s) and its moment about the body's centre (N m s).
/// The energy a push adds grows with its square, so the rows of one tick count as the one push they make together.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Push {
    impulse: Vector3,
    moment: Vector3,
}

impl Push {
    /// With one more push: `impulse` at world `point` on a body whose centre is at `centre`.
    pub fn add(self, impulse: Vector3, point: Vector3, centre: Vector3) -> Self {
        let moment = cross(sub(v(point), v(centre)), v(impulse));
        let sum = |a: Vector3, b: V| Vector3::new(a.x + b[0] as f32, a.y + b[1] as f32, a.z + b[2] as f32);
        Push { impulse: sum(self.impulse, v(impulse)), moment: sum(self.moment, moment) }
    }

    pub fn is_none(&self) -> bool {
        self.impulse == Vector3::ZERO && self.moment == Vector3::ZERO
    }
}

/// The energy (J) the rider's pushes left in a host body. A body sprung on its ground (a parked car on its suspension)
/// gives back no more than it holds, so its motion toward the rider within what that energy allows along their
/// contact's normal (`along`) may be his pushes returning, not its host driving it.
/// - A push adds the work it does on the body, signed (`with`): one against its motion (the body giving its energy
///   back to him) takes energy out.
/// - What its spring holds is all kinetic at the peak of each swing: once GTA has taken the pushes up, each peak of the
///   kinetic energy it reports is all the body still holds, and a body it reports still holds nothing (`seen`). A push
///   GTA damped or did not apply, and the swings its suspension damps, drain it.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct PushEcho {
    energy: f32,
    /// GTA's last report since it took the pushes up: its kinetic energy, and whether it rose to it.
    last_seen: Option<(f32, bool)>,
    /// GTA reported the body before taking the last pushes up: its first report after is somewhere in the swing they
    /// started, not where they started it.
    taken_up_late: bool,
    /// The host's sample of the body (`Proxies::samples`) last seen, or the one the last pushes were made on: GTA's
    /// reports up to it tell nothing new.
    sample: Option<u64>,
}

impl PushEcho {
    /// With one tick's pushes `push` on `body`, moving as its rates say in the host's `sample` they were made on: the
    /// work they do on it, J.v + L.w + (|J|^2/m + L.I^-1 L)/2, never leaving less than nothing.
    pub fn with(self, push: Push, body: &BodySnapshot, sample: u64) -> Self {
        let inverse_mass = body.inertia.inverse_mass as f64;
        if !(inverse_mass > 0.0 && inverse_mass.is_finite()) || push.is_none() {
            return self;
        }
        let (j, l) = (v(push.impulse), v(push.moment));
        let work = dot(j, v(body.rates.linear_velocity))
            + dot(l, v(body.rates.angular_velocity))
            + 0.5 * (dot(j, j) * inverse_mass + dot(l, mul(&rows(body.rates.world_inverse_inertia), l)));
        PushEcho { energy: (self.energy as f64 + work).max(0.0) as f32, last_seen: None, taken_up_late: false, sample: Some(sample) }
    }

    /// With GTA's report of the body in the host's `sample`: its `kinetic` energy (`kinetic_energy`), and whether GTA
    /// has `taken_up` the pushes (no carry of them is left in the solve). Until it has, the report is from before them.
    pub fn seen(self, kinetic: f32, taken_up: bool, sample: u64) -> Self {
        if self.sample.is_some_and(|known| sample <= known) {
            return self;
        }
        if !taken_up {
            return PushEcho { last_seen: None, taken_up_late: true, sample: Some(sample), ..self };
        }
        let energy = match self.last_seen {
            Some((last, _)) if last == 0.0 && kinetic == 0.0 => 0.0,
            Some((peak, rose_to_it)) if rose_to_it && kinetic <= peak => self.energy.min(peak),
            _ => self.energy,
        };
        // the first report after pushes GTA took up at once is where they started the motion: risen to
        let rising = self.last_seen.map_or(!self.taken_up_late, |(last, _)| kinetic > last);
        PushEcho { energy, last_seen: Some((kinetic, rising)), sample: Some(sample), ..self }
    }

    /// What it holds (J).
    pub fn energy(&self) -> f32 {
        self.energy
    }

    /// The fastest the body's point at `offset` from its centre can move along `normal` with that energy:
    /// sqrt(2 E n.K n), K the body's compliance at that point (1/m + (r x n).I^-1 (r x n)).
    fn along(&self, offset: V, normal: V, body: &BodySnapshot) -> f64 {
        let turn = cross(offset, normal);
        let compliance = body.inertia.inverse_mass as f64 + dot(turn, mul(&rows(body.rates.world_inverse_inertia), turn));
        (2.0 * self.energy as f64 * compliance / dot(normal, normal)).max(0.0).sqrt()
    }
}

/// A body's kinetic energy (J) as its rates say: (m |v|^2 + w.I w) / 2. An axis it does not turn about adds none.
pub fn kinetic_energy(body: &BodySnapshot) -> f32 {
    let inverse_mass = body.inertia.inverse_mass as f64;
    if !(inverse_mass > 0.0 && inverse_mass.is_finite()) {
        return 0.0;
    }
    let linear = v(body.rates.linear_velocity);
    let w = v(body.rates.angular_velocity);
    let axes = rows(body.rates.basis);
    let t = v(body.inertia.inverse_tensor);
    let turning: f64 = (0..3)
        .map(|k| {
            let about = (0..3).map(|i| axes[i][k] * w[i]).sum::<f64>();
            if t[k] > 0.0 && t[k].is_finite() { about * about / t[k] } else { 0.0 }
        })
        .sum();
    (0.5 * (dot(linear, linear) / inverse_mass + turning)) as f32
}

/// `proxies`: the host bodies of this solve, Attached(`proxy_base` + i) in
/// the contacts. `rider`: every physical board part followed by the
/// `skeleton_parts` skeleton bodies (Attached(part) in the contacts).
/// `carried`: the skeleton's animation drive targets, moved with the rider.
/// `both_ways[i]`: proxy i is also struck when only the rider moves.
/// `own[i]`: proxy i's own linear velocity, as its host reports it (none:
/// the proxy's). The proxy may carry more (skate-host's struck carry: the
/// solve's prediction of its pushes, or a prop's ground holding it a hair
/// out of the floor); only the host's own motion into a contact makes it a
/// host-driven impact (a rider landing on a resting crate was
/// resolved as the crate ramming him, off a 2 mm/s ground residual).
/// `echo[i]`: what of proxy i's own motion the rider's recent pushes on it
/// explain (none: nothing).
pub fn resolve(
    proxies: &mut [BodySnapshot],
    proxy_base: usize,
    both_ways: &[bool],
    own: &[Vector3],
    echo: &[PushEcho],
    contacts: &[BoardCollision],
    rider: &mut [&mut BodySnapshot],
    carried: &mut [BodySnapshot],
    skeleton_parts: usize,
    dt: f32,
) -> Vec<HostImpact> {
    let mut impacts = Vec::new();
    if proxies.is_empty() || rider.is_empty() || skeleton_parts > rider.len() {
        return impacts;
    }
    let physical = |b: &BodySnapshot| b.inertia.inverse_mass > 0.0 && b.inertia.inverse_mass.is_finite();
    // Composite rigid body of the assembly.
    let (mut mass, mut com, mut momentum) = (0.0f64, [0.0; 3], [0.0; 3]);
    for b in rider.iter().filter(|b| physical(b)) {
        let m = 1.0 / b.inertia.inverse_mass as f64;
        mass += m;
        com = add(com, scale(v(b.rates.position), m));
        momentum = add(momentum, scale(v(b.rates.linear_velocity), m));
    }
    if !(mass > 0.0) {
        return impacts;
    }
    com = scale(com, 1.0 / mass);
    let (mut inertia, mut angular) = ([[0.0f64; 3]; 3], [0.0; 3]);
    for b in rider.iter().filter(|b| physical(b)) {
        let m = 1.0 / b.inertia.inverse_mass as f64;
        let r = sub(v(b.rates.position), com);
        // Own principal inertia in world axes (an unbounded axis adds none).
        let t = v(b.inertia.inverse_tensor).map(|i| if i > 0.0 && i.is_finite() { 1.0 / i } else { 0.0 });
        let axes = rows(b.rates.basis);
        let mut own = [[0.0f64; 3]; 3];
        for (i, row) in own.iter_mut().enumerate() {
            for (j, cell) in row.iter_mut().enumerate() {
                *cell = (0..3).map(|k| axes[i][k] * t[k] * axes[j][k]).sum::<f64>();
                // Parallel axis.
                *cell += m * (if i == j { dot(r, r) } else { 0.0 } - r[i] * r[j]);
            }
        }
        for i in 0..3 {
            for j in 0..3 {
                inertia[i][j] += own[i][j];
            }
        }
        // Spin about own centre uses the own (not parallel) part only.
        let mut spin_part = [0.0; 3];
        let w = v(b.rates.angular_velocity);
        for (i, s) in spin_part.iter_mut().enumerate() {
            *s = (0..3).map(|j| (0..3).map(|k| axes[i][k] * t[k] * axes[j][k]).sum::<f64>() * w[j]).sum();
        }
        angular = add(angular, add(spin_part, scale(cross(r, v(b.rates.linear_velocity)), m)));
    }
    let Some(inverse_inertia) = inverse(&inertia) else {
        return impacts;
    };
    let mut velocity = scale(momentum, 1.0 / mass);
    let mut spin = mul(&inverse_inertia, angular);
    let board_parts = rider.len() - skeleton_parts;
    for proxy in 0..proxies.len() {
        let body = proxies[proxy];
        let x = v(body.rates.position);
        let host_inverse_mass = body.inertia.inverse_mass as f64;
        let host_inverse_inertia = rows(body.rates.world_inverse_inertia);
        let (mut weight, mut sum_n, mut sum_a, mut sum_b, mut sum_e) = (0.0f64, [0.0; 3], [0.0; 3], [0.0; 3], 0.0f64);
        let mut struck = Vec::new();
        for c in contacts {
            if c.body_b != CollisionBody::Attached(proxy_base + proxy) {
                continue;
            }
            let part = match c.body_a {
                CollisionBody::Board(_) => None,
                CollisionBody::Attached(part) if part < skeleton_parts => Some(part),
                _ => continue,
            };
            let n = v(c.contact.normal);
            if !(dot(n, n) > 0.5) {
                continue;
            }
            let (pa, pb) = (v(c.contact.position_on_a), v(c.contact.position_on_b));
            let host = add(v(body.rates.linear_velocity), cross(v(body.rates.angular_velocity), sub(pb, x)));
            let driven = add(
                own.get(proxy).map_or(v(body.rates.linear_velocity), |o| v(*o)),
                cross(v(body.rates.angular_velocity), sub(pb, x)),
            );
            let rider_point = add(velocity, cross(spin, sub(pa, com)));
            let closing = dot(sub(host, rider_point), n);
            let separation = dot(sub(pa, pb), n);
            let returning = echo.get(proxy).map_or(0.0, |e| e.along(sub(pb, x), n, &body));
            let hit = both_ways.get(proxy).copied().unwrap_or(false) || dot(driven, n) > returning;
            if !(hit && closing > 0.0 && separation <= closing * dt as f64) {
                continue;
            }
            weight += closing;
            sum_n = add(sum_n, scale(n, closing));
            sum_a = add(sum_a, scale(pa, closing));
            sum_b = add(sum_b, scale(pb, closing));
            sum_e += c.contact.restitution.clamp(0.0, 1.0) as f64 * closing;
            if let Some(part) = part {
                let own_body = &rider[board_parts + part];
                let lv = |a: Vector3| [a.x, a.y, a.z, 0.0];
                struck.push((
                    v(own_body.rates.position),
                    SkeletonContactReport {
                        part,
                        normal: [n[0] as f32, n[1] as f32, n[2] as f32, 0.0],
                        point: [((pa[0] + pb[0]) * 0.5) as f32, ((pa[1] + pb[1]) * 0.5) as f32, ((pa[2] + pb[2]) * 0.5) as f32, 0.0],
                        tag: c.contact.tag & 0xffff,
                        other_group: 0,
                        other_entity: None,
                        body_a: SkeletonContactBody {
                            state_flags: own_body.state_flags,
                            inverse_mass: own_body.inertia.inverse_mass,
                            linear_velocity: lv(own_body.rates.linear_velocity),
                        },
                        body_b: SkeletonContactBody {
                            state_flags: body.state_flags,
                            inverse_mass: body.inertia.inverse_mass,
                            linear_velocity: lv(body.rates.linear_velocity),
                        },
                        side_a: true,
                        solved_vector: [0.0; 4],
                    },
                ));
            }
        }
        let length = dot(sum_n, sum_n).sqrt();
        if !(weight > 0.0) || !(length > 0.0) {
            continue;
        }
        let (n, pa, pb, e) = (scale(sum_n, 1.0 / length), scale(sum_a, 1.0 / weight), scale(sum_b, 1.0 / weight), sum_e / weight);
        let host = add(v(body.rates.linear_velocity), cross(v(body.rates.angular_velocity), sub(pb, x)));
        let closing = dot(sub(host, add(velocity, cross(spin, sub(pa, com)))), n);
        if !(closing > 0.0) {
            continue;
        }
        let (r, rh) = (sub(pa, com), sub(pb, x));
        let denominator = 1.0 / mass
            + dot(n, cross(mul(&inverse_inertia, cross(r, n)), r))
            + host_inverse_mass
            + dot(n, cross(mul(&host_inverse_inertia, cross(rh, n)), rh));
        if !(denominator > 0.0 && denominator.is_finite()) {
            continue;
        }
        let j = scale(n, (1.0 + e) * closing / denominator);
        let (dv, dw) = (scale(j, 1.0 / mass), mul(&inverse_inertia, cross(r, j)));
        let kick = |b: &mut BodySnapshot| {
            let lever = sub(v(b.rates.position), com);
            b.rates.linear_velocity = out(add(add(v(b.rates.linear_velocity), dv), cross(dw, lever)));
            b.rates.angular_velocity = out(add(v(b.rates.angular_velocity), dw));
        };
        for b in rider.iter_mut().filter(|b| physical(b)) {
            kick(b);
        }
        // The skeleton's animation drive targets ride in the same frame.
        for b in carried.iter_mut() {
            kick(b);
        }
        let reports = struck
            .into_iter()
            .map(|(position, mut report)| {
                let shift = add(dv, cross(dw, sub(position, com)));
                for k in 0..3 {
                    report.body_b.linear_velocity[k] += shift[k] as f32;
                }
                report
            })
            .collect();
        velocity = add(velocity, dv);
        spin = add(spin, dw);
        let host_body = &mut proxies[proxy];
        host_body.rates.linear_velocity = out(sub(v(host_body.rates.linear_velocity), scale(j, host_inverse_mass)));
        host_body.rates.angular_velocity =
            out(sub(v(host_body.rates.angular_velocity), mul(&host_inverse_inertia, cross(rh, j))));
        impacts.push(HostImpact {
            proxy,
            point: [pb[0] as f32, pb[1] as f32, pb[2] as f32],
            impulse_on_host: [-j[0] as f32, -j[1] as f32, -j[2] as f32],
            closing: closing as f32,
            restitution: e as f32,
            assembly_mass: mass as f32,
            reports,
        });
    }
    impacts
}

/// A collision at most reverses the closing velocity: restitution is at most 1.
const MAX_REVERSAL: f32 = 2.0;

/// The velocity of a rigid body's material point `at`: its centre's
/// `linear` velocity plus `angular` x (`at` - `centre`).
pub fn point_velocity(linear: Vector3, angular: Vector3, centre: Vector3, at: Vector3) -> Vector3 {
    let r = Vector3::new(at.x - centre.x, at.y - centre.y, at.z - centre.z);
    Vector3::new(
        linear.x + angular.y * r.z - angular.z * r.y,
        linear.y + angular.z * r.x - angular.x * r.z,
        linear.z + angular.x * r.y - angular.y * r.x,
    )
}

/// How fast two touching points close on each other along a contact's
/// `normal` (from body B to body A), from their velocities: > 0 closing.
pub fn approach_speed(velocity_a: Vector3, velocity_b: Vector3, normal: Vector3) -> f32 {
    (velocity_b.x - velocity_a.x) * normal.x + (velocity_b.y - velocity_a.y) * normal.y + (velocity_b.z - velocity_a.z) * normal.z
}

/// The two sides of the rider's exchange with one host body in a solve.
#[derive(Clone, Copy, Debug)]
pub struct Exchange {
    /// The rider and board assembly's mass and its centre's speed change in the solve.
    pub rider_mass: f32,
    pub rider_velocity_change: f32,
    /// The host body's mass (0: immovable, a held body).
    pub body_mass: f32,
    /// The impulse the body's own ground (the static world, host_bodies
    /// `support`) gave it in the solve.
    pub ground: Vector3,
    pub gravity: Vector3,
    pub dt: f32,
}

/// The most momentum (N s) the rider can have given one host body in a solve,
/// along `impulse` (the solve's sum of the rider's pushes on it):
/// - what he brought to it, as a two-body collision: at most reversing his
///   `approach` on it (the fastest any of his parts closed on it where they
///   touch, going into the solve) through the pair's reduced mass, plus his
///   share of what the body's ground resisted along the push (pushing a prop
///   across its floor); never more than his assembly lost in the solve. With
///   his part's effective mass M' <= M and the ground's resistance G, the
///   pair's relative change J / M' + (J - G) / m stays within the reversal
///   2 a, so J <= 2 a M m / (M + m) + G M / (M + m); an immovable body takes
///   the whole 2 a M;
/// - plus his weight for the solve along gravity: what a body he stands on
///   carries;
/// - plus the part of the body's own weight its ground did not carry, against
///   gravity: what he holds up of a body resting on him.
///
/// A rider placed inside a body closes on it at no speed: the solve pushes
/// the two apart, but that is overlap recovery, not exchanged momentum.
pub fn exchange_bound(impulse: Vector3, approach: f32, exchange: &Exchange) -> f32 {
    let parts = ExchangeParts::of(impulse, closing_explains(exchange.rider_mass, exchange.body_mass, approach), exchange);
    parts.collision + parts.per_solve
}

/// `exchange_bound` in two parts, with the collision's share given as momentum (`collision`, N s): what the rider's
/// closing brings (`collision`, within what his assembly lost), and what every solve of a contact brings anew (his
/// share of what the body's ground resisted, the weights).
#[derive(Clone, Copy, Debug)]
struct ExchangeParts {
    collision: f32,
    per_solve: f32,
}

impl ExchangeParts {
    fn of(impulse: Vector3, collision: f32, exchange: &Exchange) -> Self {
        let dot = |a: Vector3, b: Vector3| a.x * b.x + a.y * b.y + a.z * b.z;
        let magnitude = dot(impulse, impulse).sqrt();
        if !(magnitude > 0.0) {
            return Self { collision: 0.0, per_solve: 0.0 };
        }
        let along = Vector3::new(impulse.x / magnitude, impulse.y / magnitude, impulse.z / magnitude);
        let g = dot(exchange.gravity, exchange.gravity).sqrt();
        let down = if g > 0.0 { dot(exchange.gravity, along) / g } else { 0.0 };
        let rider = exchange.rider_mass;
        let body = if exchange.body_mass.is_finite() && exchange.body_mass > 0.0 { exchange.body_mass } else { 0.0 };
        let ground_share = if body > 0.0 { rider / (rider + body) } else { 0.0 };
        let resisted = (-dot(exchange.ground, along)).max(0.0);
        let lost = rider * exchange.rider_velocity_change;
        let pushed_across_its_ground = lost.min(ground_share * resisted);
        let collision = (lost - pushed_across_its_ground).min(collision.max(0.0));
        let carried = if g > 0.0 { (-dot(exchange.ground, exchange.gravity) / g).max(0.0) } else { 0.0 };
        let held_up = (body * g * exchange.dt - carried).max(0.0);
        let weights = rider * g * exchange.dt * down.max(0.0) + held_up * (-down).max(0.0);
        Self { collision, per_solve: pushed_across_its_ground + weights }
    }
}

/// The most momentum (N s) the rider's closing on a body explains as a
/// two-body collision: reversing his `approach` on it through the pair's
/// reduced mass (an immovable body, `body_mass` 0, takes his whole mass).
pub fn closing_explains(rider_mass: f32, body_mass: f32, approach: f32) -> f32 {
    let body = if body_mass.is_finite() && body_mass > 0.0 { body_mass } else { 0.0 };
    let reduced = if body > 0.0 { rider_mass * body / (rider_mass + body) } else { rider_mass };
    MAX_REVERSAL * reduced * approach.max(0.0)
}

/// The momentum the skater takes with the board from the host contacts the
/// board met with the assembly's mass (`shares`, per proxy: the board's share
/// of the assembly, `AttachedStep::host_contact_scale`). Each row: the proxy,
/// the other body's reaction index (the board's parts come first, below
/// `ATTACHED_REACTION_BASE`) and the impulse on the proxy. The board's own
/// velocity took `share` of such rows' impulse; the skater, hanging on drive
/// targets that follow the board, takes the rest, of no more per proxy than
/// his closing on it explains (`explained`, per proxy: `closing_explains`).
/// The solve's rows cannot tell a collision from overlap recovery (a prop
/// jammed against its ground pushes back as hard as the ground holds it), and
/// crediting the skater with the recovery would lift the third-law bounds the
/// exchange checks its reports against.
pub fn followed_by_skater(rows: impl IntoIterator<Item = (usize, usize, [f32; 3])>, shares: &[f32], explained: &[f32]) -> Vector3 {
    let mut per_proxy = std::collections::BTreeMap::<usize, Vector3>::new();
    for (proxy, _, impulse) in rows.into_iter().filter(|(_, other, _)| *other < ATTACHED_REACTION_BASE) {
        let sum = per_proxy.entry(proxy).or_insert(Vector3::ZERO);
        *sum = Vector3::new(sum.x + impulse[0], sum.y + impulse[1], sum.z + impulse[2]);
    }
    per_proxy.into_iter().fold(Vector3::ZERO, |sum, (proxy, impulse)| {
        let rest = 1.0 - shares.get(proxy).copied().unwrap_or(1.0);
        let magnitude = (impulse.x * impulse.x + impulse.y * impulse.y + impulse.z * impulse.z).sqrt();
        let most = explained.get(proxy).copied().unwrap_or(0.0).max(0.0);
        let k = rest * if magnitude > most { most / magnitude } else { 1.0 };
        Vector3::new(sum.x - impulse.x * k, sum.y - impulse.y * k, sum.z - impulse.z * k)
    })
}

/// The ground's impulse on a body (`ground`: its static-world contacts in the
/// solve) once the push the rider's rows gave it (`pushed`) is cut to what is
/// reported (`reported`). The ground resisted the whole push in the solve; it
/// resists no more of it than was reported, or its floor friction would carry
/// the body back into the rider. What it opposed beyond the push (the body's
/// weight under a push into the floor) stays. Along gravity (the floor's
/// normal) and across it (its friction) apart: a floor answers the downward
/// part of a slanted push across the push's own direction.
pub fn ground_after_bound(ground: Vector3, pushed: Vector3, reported: Vector3, gravity: Vector3) -> Vector3 {
    let dot = |a: Vector3, b: Vector3| a.x * b.x + a.y * b.y + a.z * b.z;
    let scale = |a: Vector3, k: f32| Vector3::new(a.x * k, a.y * k, a.z * k);
    let minus = |a: Vector3, b: Vector3| Vector3::new(a.x - b.x, a.y - b.y, a.z - b.z);
    let g = dot(gravity, gravity).sqrt();
    let vertical = |v: Vector3| if g > 0.0 { scale(gravity, dot(v, gravity) / (g * g)) } else { Vector3::ZERO };
    let mut out = ground;
    for along_gravity in [true, false] {
        let part = |v: Vector3| if along_gravity { vertical(v) } else { minus(v, vertical(v)) };
        let raw = part(pushed);
        let magnitude = dot(raw, raw).sqrt();
        if !(magnitude > 0.0) {
            continue;
        }
        let along = scale(raw, 1.0 / magnitude);
        let opposed = -dot(part(ground), along);
        let against_the_push = opposed - (opposed - magnitude).max(0.0);
        let against_the_report = against_the_push.min(dot(part(reported), along).max(0.0));
        if against_the_report < against_the_push {
            out = minus(out, scale(along, against_the_report - against_the_push));
        }
    }
    out
}

/// How the rider's parts meet one host body going into a solve.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Approach {
    /// The fastest any of his contacts with it closes where the two touch
    /// (`approach_speed`): what `exchange_bound` credits him with bringing.
    pub speed: f32,
    /// One of those contacts is deeper inside it than touching
    /// (`board_world::HIT_TOUCH`) and one solve of its own closing explain: the
    /// two were put into each other.
    pub put_inside: bool,
    /// A host-driven impact struck the two before the solve
    /// (`resolve`): a collision, whatever the rows show after it. The impact
    /// spent its closing; `speed` is the rows' own.
    pub struck: bool,
}

impl Approach {
    /// An approach at `speed` with nothing put inside.
    pub fn closing(speed: f32) -> Self {
        Self { speed, ..Self::default() }
    }

    /// Adds one contact: its `gap` along the normal (< 0 overlapping) and how
    /// fast it closes (`speed`), over a solve of `dt`.
    pub fn row(&mut self, gap: f32, speed: f32, dt: f32) {
        self.speed = self.speed.max(speed);
        self.put_inside |= -gap > super::board_world::HIT_TOUCH + speed.max(0.0) * dt;
    }
}

/// Whether a contact with a host body that begins as `approach` is a
/// placement, not a collision: the rider did not close on the body, or he was
/// already deeper inside it than his closing explains (a teleport, a prop
/// streamed in around him). The solve pushes the two apart, possibly through
/// the body, and nothing of that is a collision until they part.
pub fn begins_placed(approach: Approach) -> bool {
    !approach.struck && (approach.put_inside || !(approach.speed > 0.0))
}

/// The rider's contacts with host bodies (by tag) across consecutive solves.
/// One lasts while every solve has the two touching (`end_solve`); it is judged
/// at its first push, and one that began as a placement (`begins_placed`) is
/// credited the weights alone until it ends. A hit is one collision however
/// many solves it spans: the body gets no more over them than his fastest
/// closing in it explains (`Collision`). It also ends in a solve where he no
/// longer closes on the body (he bounced off it): his next push into it is a
/// collision of its own.
#[derive(Clone, Debug, Default)]
pub struct ContactEpisodes {
    placed: std::collections::HashSet<u32>,
    hit: std::collections::HashMap<u32, Collision>,
    /// Hits he no longer closes on in this solve: they end with it.
    parting: std::collections::HashSet<u32>,
    last_solve: Option<u64>,
}

/// One hit's collision across its solves (N s). His parts hang on drive targets
/// that keep them closing at their own speed after the solve gave the body his
/// momentum (the skater does not lose it with the board), so each solve's
/// approach would explain the same collision again.
#[derive(Clone, Copy, Debug, Default)]
struct Collision {
    /// The most his closing explained in any solve of the contact (`closing_explains`).
    explained: f32,
    /// What the solves reported of it so far.
    delivered: f32,
}

impl ContactEpisodes {
    /// Starts solve number `solve`. A contact lasts only from one solve to the
    /// next: after a gap, every contact ends.
    pub fn begin_solve(&mut self, solve: u64) {
        if self.last_solve.and_then(|last| last.checked_add(1)) != Some(solve) {
            self.forget();
        }
        self.last_solve = Some(solve);
    }

    /// Ends every contact (the rider was moved).
    pub fn forget(&mut self) {
        self.placed.clear();
        self.hit.clear();
        self.parting.clear();
        self.last_solve = None;
    }

    /// The most of `impulse` this solve may report for body `tag`
    /// (`exchange_bound`), the rider's parts meeting it as `approach`.
    pub fn allowed(&mut self, tag: u32, impulse: Vector3, approach: Approach, exchange: &Exchange) -> f32 {
        if approach.struck {
            self.placed.remove(&tag);
        }
        if !self.placed.contains(&tag) && !self.hit.contains_key(&tag) {
            if begins_placed(approach) {
                self.placed.insert(tag);
            } else {
                self.hit.insert(tag, Collision::default());
            }
        }
        if self.placed.contains(&tag) {
            // the weights alone: nothing brought, closing or pushing against its ground
            let weights = Exchange { rider_velocity_change: 0.0, ..*exchange };
            return exchange_bound(impulse, 0.0, &weights);
        }
        if !(approach.speed > 0.0) && !approach.struck {
            self.parting.insert(tag);
        }
        let collision = self.hit.entry(tag).or_default();
        let closing = closing_explains(exchange.rider_mass, exchange.body_mass, approach.speed);
        collision.explained = collision.explained.max(closing);
        let left = closing.min(collision.explained - collision.delivered).max(0.0);
        let parts = ExchangeParts::of(impulse, left, exchange);
        let allowed = parts.collision + parts.per_solve;
        let reported = (impulse.x * impulse.x + impulse.y * impulse.y + impulse.z * impulse.z).sqrt().min(allowed);
        collision.delivered += (reported - parts.per_solve).clamp(0.0, parts.collision);
        allowed
    }

    /// Ends the solve: the bodies the rider touched in it (`in_contact`: a row
    /// that pushed, or a host-driven impact) stay in contact, every other
    /// contact ends, and so does every hit he no longer closes on.
    pub fn end_solve(&mut self, in_contact: impl IntoIterator<Item = u32>) {
        let in_contact: std::collections::HashSet<u32> = in_contact.into_iter().collect();
        let parting = std::mem::take(&mut self.parting);
        self.placed.retain(|tag| in_contact.contains(tag));
        self.hit.retain(|tag, _| in_contact.contains(tag) && !parting.contains(tag));
    }

    pub fn is_placed(&self, tag: u32) -> bool {
        self.placed.contains(&tag)
    }
}

#[cfg(test)]
#[path = "tests/host_impact.rs"]
mod tests;
