// Modified by xdyujx for GTA VI (vise-skate), 2026-12-09: SK8V overlay patch 0053 (SKATEV_HULK host contacts). Apache-2.0, see runtime/NOTICE.
//! SkateV contact exchange with a foreign host's moving entities (GTA
//! vehicles and props). Shared contacts, separate physics owners: each nearby
//! host entity joins the board/skater solve as an attached proxy body carrying
//! the host's own velocities and mass, like the mashup's remote-player proxies
//! (network.rs). The host keeps simulating the entity; this solve only uses the
//! proxy to compute the contact response, and the impulse the board and
//! skater apply to it is returned to the host. Proxies are rebuilt every tick
//! and never retain solved state.
use skate_core::{
    math::{Basis3, Vector3},
    physics::{
        assembly::BodySnapshot,
        board_step::{ATTACHED_REACTION_BASE, CollisionBody},
        contact_solver::RetailContactJacobian,
        rigid_body::{RetailQuaternion, world_inverse_inertia},
        world_contact::ContactPrimitive,
    },
};

/// One host entity as sampled by the host (Skate space, metres, seconds).
#[derive(Clone, Debug)]
pub struct HostBody {
    /// Host entity tag (the same tag its dynamic triangles carry).
    pub tag: u32,
    /// Centre of mass and orientation (basis columns: local x, y, z).
    pub position: [f32; 3],
    pub orientation: [f32; 4],
    pub linear_velocity: [f32; 3],
    /// World angular velocity, radians per second.
    pub angular_velocity: [f32; 3],
    /// 0 for an entity whose mass the host could not supply: it then moves
    /// kinematically for this solve (infinite mass).
    pub inverse_mass: f32,
    /// Principal inverse inertia in the body frame (0: kinematic).
    pub inverse_inertia: [f32; 3],
    /// Skate collision group the skeleton's collision feedback reports for
    /// this entity: VEHICLE_GROUP for a host vehicle (retail vehicle wipeout
    /// path: Wipeout_GroundVehicleContact/Scalar), 0 (world) otherwise.
    pub collision_group: u32,
    /// The entity's own collision primitives in world space (a GTA ped: its
    /// posed ragdoll capsules and boxes). They meet the board and skeleton
    /// volumes as a remote actor's do; empty for an entity that collides
    /// through its triangles (vehicles, props).
    pub volumes: Vec<ContactPrimitive>,
}

/// Retail collision group of characters (other skaters): SkeletonCollision
/// scales their contact force by SkaterSkeletonScalar and the wipeout's
/// limits by SkaterSkaterThresholdScalar.
pub const CHARACTER_GROUP: u32 = 5;

/// Retail collision group of vehicles: SkeletonCollision records its contact
/// force as the wipeout's vehicle force (maximum_group_8_force).
pub const VEHICLE_GROUP: u32 = 8;

/// Impulse (newton-seconds, Skate space) the board/skater applied to a host
/// entity at a world point during one solve.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct HostImpulse {
    pub tag: u32,
    pub point: [f32; 3],
    pub impulse: [f32; 3],
}

/// One host-driven impact for the runtime log (Skate space).
#[derive(Clone, Copy, Debug)]
pub struct HostImpactLog {
    pub tag: u32,
    pub closing: f32,
    pub impulse: [f32; 3],
    pub assembly_mass: f32,
    pub struck_parts: usize,
}

#[derive(Default)]
pub(crate) struct Proxies {
    pub inputs: Vec<HostBody>,
    pub bodies: Vec<BodySnapshot>,
    /// Attached index of `bodies[0]` in the current solve.
    pub base: usize,
    /// Impulses accumulated since the host last drained them.
    pub impulses: Vec<HostImpulse>,
    /// This solve's host-driven impacts on skeleton parts, as the contact
    /// reports the solve would have produced at first touch (pre-impact
    /// velocities). The solve no longer sees these closing contacts, so the
    /// skeleton's collision feedback (bails) receives them from here.
    pub impact_reports: Vec<skate_core::physics::skeleton_body::SkeletonContactReport>,
    /// Impacts since the host last drained them (diagnostics).
    pub impact_log: Vec<HostImpactLog>,
    /// Host characters this solve has pushed, by tag. The host applies the
    /// push a frame or more later (a GTA ped first has to enter its ragdoll)
    /// and keeps sending the character where it stood until then, which
    /// would make it a wall. Meanwhile the solve moves the character itself:
    /// the velocity its pushes gave it, displaced from the host's report by
    /// the difference, until the host's velocity has taken the push over.
    pub struck: std::collections::HashMap<u32, Struck>,
    /// Launch mode (owner decision 2026-10-03, `SKATEV_PED_LAUNCH`, default
    /// on): host characters do not touch the rider at all; the first contact
    /// launches them instead. Tags launched and still within reach of the
    /// rider (no second launch until they are apart).
    pub launched: std::collections::HashSet<u32>,
    /// SkateV skitching: the towing vehicle (tag) and the solve ticks since
    /// it was let go (0 while held). It is GTA's to drive and the tow holds
    /// the rider to it, so it neither strikes nor props the rider; after the
    /// release it stays out of the solve until it is clear of the rider, at
    /// most `TOW_CLEAR_TICKS` (owner runs 2026-10-04: a car pulling away hit
    /// its own skitcher at 16.9 m/s; releases bailed on the car just let go).
    pub tow: Option<(u32, u32)>,
}

/// Upper bound on the post-release exemption (solve ticks, 2 s).
pub const TOW_CLEAR_TICKS: u32 = 120;

/// Launch mode for host characters (see `Proxies::launched`).
pub fn launch_mode() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("SKATEV_PED_LAUNCH").map_or(true, |v| v != "0"))
}

/// SkateV 2026-12-09 (overlay 0053, GTA VI "Hulk" debug toggle): SKATEV_HULK=1 in the process
/// environment keeps every host body (GTA vehicles, ped proxies, props) out of the skeleton's
/// collision feedback and skips host-driven impacts on the rider, so no host entity can start a
/// wipeout. Read live on every call (not cached): the host plugin sets and clears it at run time.
pub fn hulk() -> bool {
    std::env::var_os("SKATEV_HULK").is_some_and(|v| v == "1")
}

#[derive(Clone, Copy, Debug)]
pub struct Struck {
    /// Velocity the solve's pushes gave the character (Skate space).
    pub velocity: Vector3,
    pub angular_velocity: Vector3,
    /// The host's velocity when first pushed.
    pub start: Vector3,
    /// Solve position minus host position.
    pub offset: Vector3,
    pub ticks: u32,
}

/// Upper bound on `struck` (solve ticks): the host's own wait for a ragdoll
/// (30 frames) before it drops a push it could not apply.
pub const STRUCK_TICKS: u32 = 30;

fn sub(a: Vector3, b: Vector3) -> Vector3 {
    Vector3::new(a.x - b.x, a.y - b.y, a.z - b.z)
}
fn dot3(a: Vector3, b: Vector3) -> f32 {
    a.x * b.x + a.y * b.y + a.z * b.z
}

impl Proxies {
    /// Rebuild the proxy bodies from the latest host samples, using a board
    /// body only as the field template (every physical field is replaced).
    pub fn build(&mut self, template: &BodySnapshot, base: usize, dt: f32) {
        self.base = base;
        self.bodies.clear();
        // Struck characters: the solve keeps moving them until the host's
        // velocity covers more than half of the change the pushes made.
        let inputs = &self.inputs;
        self.struck.retain(|tag, s| {
            let Some(h) = inputs.iter().find(|h| h.tag == *tag) else { return false };
            let reported = Vector3::new(h.linear_velocity[0], h.linear_velocity[1], h.linear_velocity[2]);
            let change = sub(s.velocity, s.start);
            let taken = dot3(sub(reported, s.start), change) > 0.5 * dot3(change, change);
            s.ticks += 1;
            if taken || s.ticks > STRUCK_TICKS {
                return false;
            }
            let d = sub(s.velocity, reported);
            s.offset = Vector3::new(s.offset.x + d.x * dt, s.offset.y + d.y * dt, s.offset.z + d.z * dt);
            true
        });
        for h in &self.inputs {
            let mut b = *template;
            let q = h.orientation;
            let quat = bevy::math::Quat::from_xyzw(q[0], q[1], q[2], q[3]).normalize();
            b.rates.orientation = RetailQuaternion { x: quat.x, y: quat.y, z: quat.z, w: quat.w };
            b.rates.basis = Basis3 { columns: bevy::math::Mat3::from_quat(quat).to_cols_array_2d() };
            let finite = |v: f32| if v.is_finite() && v > 0.0 { v } else { 0.0 };
            b.inertia.inverse_mass = finite(h.inverse_mass);
            b.inertia.inverse_tensor = if b.inertia.inverse_mass > 0.0 {
                Vector3::new(finite(h.inverse_inertia[0]), finite(h.inverse_inertia[1]), finite(h.inverse_inertia[2]))
            } else {
                Vector3::ZERO
            };
            // The host owns this body's motion limits and damping.
            b.inertia.maximum_linear_velocity = f32::MAX;
            b.inertia.maximum_angular_velocity = f32::MAX;
            b.inertia.linear_drag = 0.0;
            b.inertia.angular_drag = 0.0;
            b.rates.world_inverse_inertia = world_inverse_inertia(b.rates.basis, b.inertia.inverse_tensor);
            b.rates.position = Vector3::new(h.position[0], h.position[1], h.position[2]);
            b.rates.linear_velocity = Vector3::new(h.linear_velocity[0], h.linear_velocity[1], h.linear_velocity[2]);
            b.rates.angular_velocity = Vector3::new(h.angular_velocity[0], h.angular_velocity[1], h.angular_velocity[2]);
            b.rates.force_acceleration = Vector3::ZERO;
            b.rates.torque_acceleration = Vector3::ZERO;
            b.state_flags = 4;
            if let Some(s) = self.struck.get(&h.tag) {
                b.rates.position = Vector3::new(
                    b.rates.position.x + s.offset.x,
                    b.rates.position.y + s.offset.y,
                    b.rates.position.z + s.offset.z,
                );
                b.rates.linear_velocity = s.velocity;
                b.rates.angular_velocity = s.angular_velocity;
            }
            self.bodies.push(b);
        }
    }

    /// Impacts driven by a host entity's own motion (a car striking the
    /// rider), resolved before the shared solve on the whole board + rider
    /// assembly (skate-core `host_impact`). The host receives each impulse
    /// with the solve's own rows; the struck skeleton parts are reported to
    /// the collision feedback through `impact_reports`. `rider`: every
    /// physical board part followed by the skeleton bodies; `carried`: the
    /// skeleton's drive targets. Returns the number of impacts.
    pub fn impact(
        &mut self,
        contacts: &[skate_core::physics::board_step::BoardCollision],
        rider: &mut [&mut BodySnapshot],
        carried: &mut [BodySnapshot],
        skeleton_parts: usize,
        dt: f32,
    ) -> usize {
        self.impact_reports.clear();
        // HOST A/B diagnostic: SKATEV_HOST_IMPACTS=0 leaves impacts to the solve.
        static OFF: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        if *OFF.get_or_init(|| std::env::var("SKATEV_HOST_IMPACTS").is_ok_and(|v| v == "0")) {
            return 0;
        }
        // SkateV 2026-12-09 (overlay 0053): Hulk: a host entity never drives an impact into the rider.
        if hulk() {
            return 0;
        }
        let both_ways: Vec<bool> = self.inputs.iter().map(|h| h.collision_group == CHARACTER_GROUP).collect();
        let impacts = skate_core::physics::host_impact::resolve(
            &mut self.bodies, self.base, &both_ways, contacts, rider, carried, skeleton_parts, dt,
        );
        for impact in &impacts {
            if std::env::var("SKATEV_EXCHANGE_TRACE").is_ok_and(|x| x == "1") {
                eprintln!("EXCHANGE impact proxy={} closing={:.2} m/s e={:.2} impulse={:?} N s assembly {:.1} kg, {} skeleton reports",
                    impact.proxy, impact.closing, impact.restitution, impact.impulse_on_host, impact.assembly_mass, impact.reports.len());
            }
            self.impulses.push(HostImpulse {
                tag: self.inputs[impact.proxy].tag,
                point: impact.point,
                impulse: impact.impulse_on_host,
            });
            self.strike(impact.proxy);
            let group = self.inputs[impact.proxy].collision_group;
            self.impact_reports.extend(impact.reports.iter().map(|r| {
                let mut r = *r;
                r.other_group = group;
                r
            }));
            if self.impact_log.len() < 256 {
                self.impact_log.push(HostImpactLog {
                    tag: self.inputs[impact.proxy].tag,
                    closing: impact.closing,
                    impulse: impact.impulse_on_host,
                    assembly_mass: impact.assembly_mass,
                    struck_parts: impact.reports.len(),
                });
            }
        }
        impacts.len()
    }

    /// Where the solve has a struck character relative to the host's report.
    pub fn offset(&self, tag: u32) -> Vector3 {
        self.struck.get(&tag).map_or(Vector3::ZERO, |s| s.offset)
    }

    /// Records the velocity the solve's pushes gave a host character.
    fn strike(&mut self, proxy: usize) {
        let h = &self.inputs[proxy];
        if h.collision_group != CHARACTER_GROUP {
            return;
        }
        let b = &self.bodies[proxy];
        let start = Vector3::new(h.linear_velocity[0], h.linear_velocity[1], h.linear_velocity[2]);
        let s = self.struck.entry(h.tag).or_insert(Struck {
            velocity: start,
            angular_velocity: Vector3::ZERO,
            start,
            offset: Vector3::ZERO,
            ticks: 0,
        });
        s.velocity = b.rates.linear_velocity;
        s.angular_velocity = b.rates.angular_velocity;
    }

    /// Host entity tag -> the proxy solver body standing for it, with the
    /// entity's linear velocity.
    pub fn body_map(&self) -> std::collections::HashMap<u32, (CollisionBody, Vector3)> {
        self.inputs
            .iter()
            .enumerate()
            .map(|(i, h)| {
                let v = h.linear_velocity;
                (h.tag, (CollisionBody::Attached(self.base + i), Vector3::new(v[0], v[1], v[2])))
            })
            .collect()
    }

    /// Accumulate, from the solved rows, the impulse every contact applied to
    /// each proxy. A row's accumulated values are force * dt^2 (board reports
    /// publish force as value * frequency^2), so the impulse is value *
    /// frequency, along the row's normal and two tangents. Body A's normal
    /// force is +normal, so a proxy on side B receives the negative.
    ///
    /// Newton's third law bounds what all proxies together receive in one
    /// solve: the momentum the physical rider and board (`mass`) gained in it
    /// (`velocity_change` of their centre of mass) plus their weight for the
    /// tick (support). Larger row sums come from overlap recovery against
    /// animation-driven parts (a car driving into the rider between samples,
    /// a pinned ragdoll), which carries no physical momentum and must not
    /// launch the host entity.
    pub fn collect(&mut self, contacts: &[RetailContactJacobian], frequency: f32, mass: f32, velocity_change: Vector3) {
        let start = self.impulses.len();
        let first = ATTACHED_REACTION_BASE + self.base;
        let range = first..first + self.bodies.len();
        for c in contacts {
            let (proxy, sign, offset) = if range.contains(&c.reaction_index_b) {
                (c.reaction_index_b - first, -1.0, 4)
            } else if range.contains(&c.reaction_index_a) {
                (c.reaction_index_a - first, 1.0, 0)
            } else {
                continue;
            };
            let w = c.words();
            let lambda = c.accumulated_impulse();
            let v = |o: usize| Vector3::new(f32::from_bits(w[o]), f32::from_bits(w[o + 1]), f32::from_bits(w[o + 2]));
            let (n, t0, t1) = (v(28), v(40), v(52));
            let scale = sign * frequency;
            let impulse = [0, 1, 2].map(|k| {
                let pick = |u: Vector3| [u.x, u.y, u.z][k];
                (pick(n) * lambda[0] + pick(t0) * lambda[1] + pick(t1) * lambda[2]) * scale
            });
            if impulse.iter().all(|x| *x == 0.0) || impulse.iter().any(|x| !x.is_finite()) {
                continue;
            }
            if std::env::var("SKATEV_EXCHANGE_TRACE").is_ok_and(|x| x == "1") {
                eprintln!("EXCHANGE row a={} b={} ids=({},{}) proxy={proxy} sign={sign} lambda={lambda:?} n={:?} t0={:?} t1={:?} impulse={impulse:?}",
                    c.reaction_index_a, c.reaction_index_b, w[31], w[43], n, t0, t1);
            }
            let centre = self.bodies[proxy].rates.position;
            let r = v(offset);
            self.impulses.push(HostImpulse {
                tag: self.inputs[proxy].tag,
                point: [centre.x + r.x, centre.y + r.y, centre.z + r.z],
                impulse,
            });
        }
        // Third-law bound over this solve's impulses on all proxies.
        let rows = start..self.impulses.len();
        if rows.is_empty() {
            return;
        }
        let total = self.impulses[rows.clone()].iter().fold([0.0f32; 3], |s, i| {
            [s[0] + i.impulse[0], s[1] + i.impulse[1], s[2] + i.impulse[2]]
        });
        let magnitude = (total[0] * total[0] + total[1] * total[1] + total[2] * total[2]).sqrt();
        let dv = (velocity_change.x.powi(2) + velocity_change.y.powi(2) + velocity_change.z.powi(2)).sqrt();
        let bound = mass * (dv + 9.81 / frequency);
        if magnitude > bound && magnitude > 0.0 {
            let k = bound / magnitude;
            for i in &mut self.impulses[rows.clone()] {
                i.impulse = [i.impulse[0] * k, i.impulse[1] * k, i.impulse[2] * k];
            }
        }
        // The rows' pushes move a struck character in the solve as well.
        for k in rows {
            let i = self.impulses[k];
            let Some(proxy) = self.inputs.iter().position(|h| h.tag == i.tag) else { continue };
            if self.inputs[proxy].collision_group != CHARACTER_GROUP {
                continue;
            }
            let inverse_mass = self.bodies[proxy].inertia.inverse_mass;
            let b = &mut self.bodies[proxy];
            b.rates.linear_velocity = Vector3::new(
                b.rates.linear_velocity.x + i.impulse[0] * inverse_mass,
                b.rates.linear_velocity.y + i.impulse[1] * inverse_mass,
                b.rates.linear_velocity.z + i.impulse[2] * inverse_mass,
            );
            self.strike(proxy);
        }
    }
}

