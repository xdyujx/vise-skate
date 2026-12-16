// Modified by xdyujx for GTA VI (vise-skate), 2026-12-09: SK8V overlay patch 0053 (SKATEV_HULK host contacts). Apache-2.0, see runtime/NOTICE.
// Modified by worthlessnorms for GTA VI (vise-skate): every movable host body (props, vehicles) gets struck carry-over, ground support and the bounded contact exchange; no push echo for a driven vehicle. Apache-2.0, see runtime/NOTICE.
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
        board_step::{ATTACHED_REACTION_BASE, BoardCollision, CollisionBody},
        board_world::{BoardWorld, BoardWorldVolume, ContactRetentionSettings},
        collision::WorldContactSettings,
        contact::RetailContactMaterial,
        contact_solver::RetailContactJacobian,
        host_impact::{Approach, ContactEpisodes, Exchange, Push, PushEcho, kinetic_energy, approach_speed, closing_explains, followed_by_skater, ground_after_bound, point_velocity},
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
    /// SkateV: the entity's own frame in the
    /// body frame (a quaternion; identity when they are the same): the frame
    /// its mesh's support box is taken in (`support`), independent of the
    /// principal inertia frame the body turns in.
    pub shape_orientation: [f32; 4],
    /// SkateV: the host never applies a push to it (a GTA mission entity or
    /// script mover): it meets the rider with its mass for each solve and its
    /// host-driven impacts feed the rider's bails, but its impulses are
    /// reported marked `HostImpulse::no_reply` (the host's records of what
    /// struck the rider, not pushes) and the solve does not carry it on, since
    /// nothing will move it where the host keeps it.
    pub no_reply: bool,
    /// SkateV: a vehicle someone drives (the host's driver-seat check): its
    /// motion is its driver's, so none of it is the rider's pushes coming
    /// back (`PushEcho`).
    pub driven: bool,
}

impl HostBody {
    /// The host moves it by the rider's pushes and nothing drives it: its
    /// motion may be those pushes coming back (`Proxies::echo`).
    fn returns_pushes(&self) -> bool {
        !self.no_reply && !self.driven && self.inverse_mass.is_finite() && self.inverse_mass > 0.0
    }
}

/// The box an entity's moving mesh triangles span in the frame `basis` about `origin` (Skate space;
/// `dynamic_entity_bounds`): the shape a prop's mesh rests on the static world with (`Proxies::support`). None without
/// mesh triangles or for a non-finite box.
pub fn support_box(world: &BoardWorld, tag: u32, origin: Vector3, basis: Basis3) -> Option<ContactPrimitive> {
    let finite = |v: Vector3| v.x.is_finite() && v.y.is_finite() && v.z.is_finite();
    let (lo, hi) = world.dynamic_entity_bounds(tag, origin, basis)?;
    let middle = [(lo.x + hi.x) * 0.5, (lo.y + hi.y) * 0.5, (lo.z + hi.z) * 0.5];
    let axis = |k: usize| Vector3::new(basis.columns[k][0], basis.columns[k][1], basis.columns[k][2]);
    let centre = (0..3).fold(origin, |c, k| {
        let a = axis(k);
        Vector3::new(c.x + a.x * middle[k], c.y + a.y * middle[k], c.z + a.z * middle[k])
    });
    let half_extents = Vector3::new((hi.x - lo.x) * 0.5, (hi.y - lo.y) * 0.5, (hi.z - lo.z) * 0.5);
    (finite(centre) && finite(half_extents)).then_some(ContactPrimitive::RoundedBox { center: centre, basis, half_extents, radius: 0.0 })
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
    /// The host never applies it (`HostBody::no_reply`).
    pub no_reply: bool,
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
    /// The host's samples of `inputs` so far (`set_host_bodies`): the solve runs as many ticks on one as fit in its
    /// frame, and only a new one is new motion from GTA.
    pub samples: u64,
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
    /// Movable host bodies (inverse mass > 0: characters, props, vehicles)
    /// this solve has pushed, by tag. The host applies the push a frame or
    /// more later (a GTA ped first has to enter its ragdoll; GTA's new state
    /// of a prop or car arrives a few ticks after the push) and keeps sending
    /// the body where it stood until then, which would make it a wall pushed
    /// again every tick. Meanwhile the solve moves the body itself: the
    /// velocity its pushes gave it, displaced from the host's report by the
    /// difference, until the host's velocity has taken the push over.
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
    /// Each proxy's linear velocity going into the shared solve
    /// (`before_solve`). The solve moves the proxies by its own contact
    /// impulses; `collect` puts back this velocity plus the impulses the host
    /// is told of, so a push is not counted twice (the carry of a
    /// struck prop was twice its push).
    pub presolve: Vec<Vector3>,
    /// Per proxy, the acceleration this solve applies to it: gravity for a
    /// prop resting on the static world or a carried prop in the air above
    /// GTA's pose (`support`), zero otherwise.
    pub support: Vec<Vector3>,
    /// Per proxy: it met the static world in this solve (`support`).
    pub grounded: Vec<bool>,
    /// Per proxy, how the rider's parts meet it going into this solve
    /// (`note_approach`; `impact` marks one a host-driven impact struck): what
    /// `collect` credits him with bringing to it.
    pub approach: Vec<Approach>,
    /// The rider's contacts with host bodies across solves (`collect`).
    pub episodes: ContactEpisodes,
    /// Per body that returns pushes (`HostBody::returns_pushes`), by tag: the energy the pushes the host was told to
    /// apply left in it, drained by GTA's reports of its motion (`PushEcho`). Its own motion within what that
    /// energy allows may be those pushes coming back (a parked car rocking on its suspension), not a strike.
    pub echo: std::collections::HashMap<u32, PushEcho>,
    /// Per proxy: this tick's pushes the host is told to apply to it (host-driven impacts and reported rows), summed;
    /// `collect` adds their work to its echo once, from its velocities going into the tick (`before_tick`: linear,
    /// angular).
    pub pushes: Vec<Push>,
    pub before_tick: Vec<(Vector3, Vector3)>,
    /// Test builds only (`Session::set_host_support`): no ground support.
    #[cfg(feature = "test-hooks")]
    pub unsupported: bool,
    /// Test builds only (`Session::solve_contacts`): the last shared solve's contacts.
    #[cfg(feature = "test-hooks")]
    pub solve_contacts: Vec<BoardCollision>,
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

/// A struck body's carry-over. The push is kept as a change on top of the
/// host's own motion (`velocity - start`): a car GTA drives on, brakes or
/// steers after the push keeps that motion in the solve, with the push's
/// change added until the host's velocity has taken it over.
#[derive(Clone, Copy, Debug)]
pub struct Struck {
    /// The proxy's velocity right after the solve's last push (Skate space).
    pub velocity: Vector3,
    pub angular_velocity: Vector3,
    /// The host's reported velocities at that push.
    pub start: Vector3,
    pub angular_start: Vector3,
    /// This solve's carried velocity: the host's report plus the part of the
    /// push's change it has not taken over yet.
    pub carried: Vector3,
    /// Solve position minus host position.
    pub offset: Vector3,
    /// Solve ticks since the first push.
    pub ticks: u32,
    /// The share of the change this solve carries (1 - the share the host covers, `Proxies::build`).
    pub rest: f32,
}

/// Upper bound on `struck` (solve ticks, 0.5 s at the 60 Hz solve): the end
/// of a prediction the host never takes up. A ped waits up to 30 frames for
/// its ragdoll before the host drops a push it could not apply; a prop GTA
/// holds in place (a fixture not yet flagged held) never reports the motion
/// at all, so the carry would otherwise predict it moving for good.
pub const STRUCK_TICKS: u32 = 30;

/// A struck body's carry as the last solve built it (Skate space), for
/// diagnostics and tests.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct HostCarry {
    /// The proxy's carried velocity: the host's report plus the part of the
    /// push it has not taken over.
    pub velocity: [f32; 3],
    /// Angular velocity added on top of the host's report.
    pub spin: [f32; 3],
    /// The host's velocity at the last push and the change that push left
    /// (the proxy's velocity right after it, less that start).
    pub start: [f32; 3],
    pub change: [f32; 3],
    /// Solve position minus host position.
    pub offset: [f32; 3],
    /// Solve ticks since the first push.
    pub ticks: u32,
}

fn sub(a: Vector3, b: Vector3) -> Vector3 {
    Vector3::new(a.x - b.x, a.y - b.y, a.z - b.z)
}
fn dot3(a: Vector3, b: Vector3) -> f32 {
    a.x * b.x + a.y * b.y + a.z * b.z
}

/// A solved row between a host proxy and another body.
struct ProxyRow {
    proxy: usize,
    /// The other body's reaction index: the rider's parts (the board's first)
    /// precede the proxies, the static world follows them.
    other: usize,
    /// The contact point's offset from the proxy's centre.
    arm: Vector3,
    /// The impulse on the proxy (N s).
    impulse: [f32; 3],
}


/// Contact `c` between the rider (a board or skater part: `rider` gives its
/// velocity at a point) and `proxy` (`body`): its gap and how fast the two
/// close where they touch (`approach_speed`). None for any other contact.
fn rider_contact(
    c: &BoardCollision,
    proxy: CollisionBody,
    body: &BodySnapshot,
    rider: &dyn Fn(CollisionBody, Vector3) -> Option<Vector3>,
) -> Option<(f32, f32)> {
    let (other, point) = if c.body_b == proxy {
        (c.body_a, c.contact.position_on_a)
    } else if c.body_a == proxy {
        (c.body_b, c.contact.position_on_b)
    } else {
        return None;
    };
    let v_other = rider(other, point)?;
    let (pa, pb, n) = (c.contact.position_on_a, c.contact.position_on_b, c.contact.normal);
    let gap = dot3(sub(pa, pb), n);
    let at = if c.body_a == proxy { pa } else { pb };
    let v_proxy = point_velocity(body.rates.linear_velocity, body.rates.angular_velocity, body.rates.position, at);
    let (va, vb) = if c.body_a == proxy { (v_proxy, v_other) } else { (v_other, v_proxy) };
    Some((gap, approach_speed(va, vb, n)))
}

/// Whether a rider contact (`rider_contact`: `gap`, `approach`) acts in this
/// solve: its gap is within the hit tolerance (`HIT_TOUCH`, the touch of
/// `BoardWorld::dynamic_hits`), or the two close on each other fast enough to
/// meet within `dt`. The world query makes predictive rows ahead of the rider
/// up to ~0.55 m away; rows he cannot reach in this tick carry no impulse
/// (interaction-driven: the ground support runs where he acts).
fn reaches(gap: f32, approach: f32, dt: f32) -> bool {
    gap <= skate_core::physics::board_world::HIT_TOUCH + approach.max(0.0) * dt
}

impl Proxies {
    /// Rebuild the proxy bodies from the latest host samples, using a board
    /// body only as the field template (every physical field is replaced).
    pub fn build(&mut self, template: &BodySnapshot, base: usize, dt: f32) {
        self.base = base;
        self.bodies.clear();
        // Struck bodies: the solve keeps moving them until the host's
        // velocity covers more than half of the change the pushes made. A body
        // the host now reports immovable (held, or no mass) never moved: GTA
        // kept it in place (a fixture until uprooted), so its carry ends at once.
        let inputs = &self.inputs;
        self.struck.retain(|tag, s| {
            let Some(h) = inputs.iter().find(|h| h.tag == *tag) else { return false };
            if !(h.inverse_mass.is_finite() && h.inverse_mass > 0.0) {
                return false;
            }
            let reported = Vector3::new(h.linear_velocity[0], h.linear_velocity[1], h.linear_velocity[2]);
            let change = sub(s.velocity, s.start);
            let size = dot3(change, change);
            let share_covered_by_host = if size > 0.0 { (dot3(sub(reported, s.start), change) / size).clamp(0.0, 1.0) } else { 0.0 };
            s.ticks += 1;
            if share_covered_by_host > 0.5 || s.ticks > STRUCK_TICKS {
                return false;
            }
            let rest = 1.0 - share_covered_by_host;
            s.rest = rest;
            let d = Vector3::new(change.x * rest, change.y * rest, change.z * rest);
            s.carried = Vector3::new(reported.x + d.x, reported.y + d.y, reported.z + d.z);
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
                b.rates.linear_velocity = s.carried;
                let spin = sub(s.angular_velocity, s.angular_start);
                b.rates.angular_velocity = Vector3::new(
                    b.rates.angular_velocity.x + spin.x,
                    b.rates.angular_velocity.y + spin.y,
                    b.rates.angular_velocity.z + spin.z,
                );
            }
            self.bodies.push(b);
        }
        // GTA's report of each body drains its echo (`PushEcho::seen`); a body that no longer returns pushes or that
        // the host no longer sends keeps none.
        let mut echo = std::mem::take(&mut self.echo);
        for (h, b) in self.inputs.iter().zip(&self.bodies) {
            let Some(e) = echo.remove(&h.tag) else { continue };
            if !h.returns_pushes() {
                continue;
            }
            let mut reported = *b;
            reported.rates.linear_velocity = Vector3::new(h.linear_velocity[0], h.linear_velocity[1], h.linear_velocity[2]);
            reported.rates.angular_velocity = Vector3::new(h.angular_velocity[0], h.angular_velocity[1], h.angular_velocity[2]);
            self.echo.insert(h.tag, e.seen(kinetic_energy(&reported), !self.struck.contains_key(&h.tag), self.samples));
        }
        self.pushes.clear();
        self.pushes.resize(self.bodies.len(), Push::default());
        self.before_tick = self.bodies.iter().map(|b| (b.rates.linear_velocity, b.rates.angular_velocity)).collect();
        self.approach.clear();
        self.approach.resize(self.bodies.len(), Approach::default());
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
        // SkateV 2026-12-09 (overlay 0053): Hulk: a host entity never drives an impact into the rider.
        if hulk() {
            return 0;
        }
        let both_ways: Vec<bool> = self.inputs.iter().map(|h| h.collision_group == CHARACTER_GROUP).collect();
        // The host's own motion, not the carry (a prediction of the solve's
        // pushes, and for a prop on its ground a residual of that ground).
        let own: Vec<Vector3> = self
            .inputs
            .iter()
            .map(|h| Vector3::new(h.linear_velocity[0], h.linear_velocity[1], h.linear_velocity[2]))
            .collect();
        let echo: Vec<PushEcho> = self.inputs.iter().map(|h| self.echo.get(&h.tag).copied().unwrap_or_default()).collect();
        let impacts = skate_core::physics::host_impact::resolve(
            &mut self.bodies, self.base, &both_ways, &own, &echo, contacts, rider, carried, skeleton_parts, dt,
        );
        for impact in &impacts {
            self.approach[impact.proxy].struck = true;
            // The point in the host's frame: GTA applies the push to the body
            // where it reports it, not where this solve carries it.
            let tag = self.inputs[impact.proxy].tag;
            let no_reply = self.inputs[impact.proxy].no_reply;
            let o = self.offset(tag);
            self.impulses.push(HostImpulse {
                tag,
                point: [impact.point[0] - o.x, impact.point[1] - o.y, impact.point[2] - o.z],
                impulse: impact.impulse_on_host,
                no_reply,
            });
            let point = Vector3::new(impact.point[0], impact.point[1], impact.point[2]);
            let impulse = Vector3::new(impact.impulse_on_host[0], impact.impulse_on_host[1], impact.impulse_on_host[2]);
            self.pushes[impact.proxy] = self.pushes[impact.proxy].add(impulse, point, self.bodies[impact.proxy].rates.position);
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

    /// Where the solve has a struck body relative to the host's report.
    pub fn offset(&self, tag: u32) -> Vector3 {
        self.struck.get(&tag).map_or(Vector3::ZERO, |s| s.offset)
    }

    /// The carry of a struck body, if it has one.
    pub fn carry(&self, tag: u32) -> Option<HostCarry> {
        self.struck.get(&tag).map(|s| {
            let a = |v: Vector3| [v.x, v.y, v.z];
            HostCarry {
                velocity: a(s.carried),
                spin: a(sub(s.angular_velocity, s.angular_start)),
                start: a(s.start),
                change: a(sub(s.velocity, s.start)),
                offset: a(s.offset),
                ticks: s.ticks,
            }
        })
    }

    /// Ground support (prop physics revamp, decision 9). A GTA prop rests on
    /// its ground, and in GTA that ground holds it: a rider landing on a light
    /// crate does not push it through the floor, and a push across the floor
    /// meets its friction. Each prop proxy the rider reaches this solve (a
    /// row with a board or skater part in `contacts` that touches it or closes
    /// on it within `dt`: `reaches`; or one the solve carries, `struck`, which
    /// includes one a host-driven impact struck this tick) meets the static
    /// world in the solve, under gravity:
    /// - its shapes are its own volumes (a GTA sphere, capsule or
    ///   box kept as a Skate primitive) and the box its own dynamic mesh
    ///   triangles span in its frame (as installed: a carried body's moved with
    ///   it);
    /// - the static world is queried with those shapes alone, bounded to them
    ///   (no moving geometry), as the board's own volumes are queried;
    /// - its contacts are Skate's: the floor's material combined with
    ///   `material` (Skate's loose-object material), restitution and friction
    ///   from that combine;
    /// - a proxy with contacts gets gravity (`gravity`) for the solve, the load
    ///   its contacts carry, and is immovable into the ground along their
    ///   normals but free to slide (Coulomb friction) and tip;
    /// - a carried proxy without contacts, lifted above GTA's pose by its
    ///   carry, gets gravity alone (in the air); one at or below that pose is
    ///   held at GTA's height (it stands on something the static world lacks):
    ///   its carry neither takes it below nor moves it down; `collect` keeps
    ///   what gravity and the ground did to a carried proxy in its carry.
    /// Other proxies the rider does not reach get no rows from the solve
    /// either, so they are left as they are. Characters keep their own path
    /// (launch mode or free bodies); vehicles stand on wheels the solve does
    /// not have (a box on the ground would give them a sliding friction their
    /// rolling wheels lack), so they stay free bodies. Returns the support
    /// contacts, for the shared solve.
    #[allow(clippy::too_many_arguments)]
    pub fn support(
        &mut self,
        contacts: &[BoardCollision],
        rider: &dyn Fn(CollisionBody, Vector3) -> Option<Vector3>,
        dt: f32,
        world: &mut BoardWorld,
        query: WorldContactSettings,
        retention: ContactRetentionSettings,
        material: RetailContactMaterial,
        gravity: Vector3,
    ) -> Vec<BoardCollision> {
        self.support.clear();
        self.support.resize(self.bodies.len(), Vector3::ZERO);
        self.grounded.clear();
        self.grounded.resize(self.bodies.len(), false);
        let mut out = Vec::new();
        #[cfg(feature = "test-hooks")]
        if self.unsupported {
            return out;
        }
        let finite = |v: Vector3| v.x.is_finite() && v.y.is_finite() && v.z.is_finite();
        for (i, h) in self.inputs.iter().enumerate() {
            if h.collision_group == CHARACTER_GROUP || h.collision_group == VEHICLE_GROUP {
                continue;
            }
            let body = CollisionBody::Attached(self.base + i);
            let b = &mut self.bodies[i];
            // Reached by the rider, or carried: a prop the solve carries
            // (struck, `STRUCK_TICKS` at most; a host-driven impact strikes it
            // before this, so one struck from a predictive gap, no longer
            // closing on the rider, is carried too) moves in the solve on every
            // tick of its carry, so gravity and its floor act on it on each of
            // them (without them a carry left with an
            // upward velocity climbed 0.27 m in 27 ticks while GTA kept the box
            // on its floor).
            let carried = self.struck.contains_key(&h.tag);
            let reached = carried
                || contacts.iter().any(|c| rider_contact(c, body, b, rider).is_some_and(|(gap, approach)| reaches(gap, approach, dt)));
            if !(b.inertia.inverse_mass > 0.0) || !reached {
                continue;
            }
            let (origin, basis) = (b.rates.position, b.rates.basis);
            // A NaN or infinite pose has no bounds: its box would meet every
            // static triangle of the area (the query reads it as unbounded).
            if !finite(origin) || !basis.columns.iter().flatten().all(|c| c.is_finite()) {
                continue;
            }
            // its real shapes: each of its volumes (a ball rests on its sphere, a bench on its
            // boxes), and the box its mesh triangles span in its frame
            let mut volumes: Vec<BoardWorldVolume> = world
                .dynamic_entity_volumes(h.tag)
                .map(|v| BoardWorldVolume { body, primitive: v.primitive, linear_velocity: b.rates.linear_velocity, material })
                .collect();
            // the entity's own frame (its mesh's box), turned with the body
            let shape = bevy::math::Quat::from_array(h.shape_orientation).normalize();
            let shape = if shape.is_finite() { shape } else { bevy::math::Quat::IDENTITY };
            let frame = bevy::math::Mat3::from_cols_array_2d(&basis.columns) * bevy::math::Mat3::from_quat(shape);
            if let Some(primitive) = support_box(world, h.tag, origin, Basis3 { columns: frame.to_cols_array_2d() }) {
                volumes.push(BoardWorldVolume { body, primitive, linear_velocity: b.rates.linear_velocity, material });
            }
            if volumes.is_empty() {
                continue;
            }
            let found = world.query_static_primitives(&volumes, query, retention);
            if found.is_empty() {
                // No floor in reach. A carry that has lifted the prop above the
                // pose GTA reports leaves it in the air: it falls. A prop at or
                // below that pose stands, in GTA, on something the static world
                // lacks (a car roof, another prop): it is held at GTA's height.
                // The carry may not take it below that pose (its offset along
                // gravity is cut) nor move it down (the downward part of its
                // change is cut, here and for this solve); its horizontal carry
                // stays.
                let Some(s) = self.struck.get_mut(&h.tag) else { continue };
                if dot3(s.offset, gravity) < 0.0 {
                    b.rates.force_acceleration = gravity;
                    self.support[i] = gravity;
                    continue;
                }
                let size = dot3(gravity, gravity).sqrt();
                if !(size > 0.0) {
                    continue;
                }
                let down = Vector3::new(gravity.x / size, gravity.y / size, gravity.z / size);
                let cut = |v: Vector3, along: f32| {
                    let k = along.max(0.0);
                    Vector3::new(v.x - down.x * k, v.y - down.y * k, v.z - down.z * k)
                };
                let sunk = dot3(s.offset, down);
                s.offset = cut(s.offset, sunk);
                b.rates.position = cut(b.rates.position, sunk);
                s.velocity = cut(s.velocity, dot3(sub(s.velocity, s.start), down));
                let reported = Vector3::new(h.linear_velocity[0], h.linear_velocity[1], h.linear_velocity[2]);
                b.rates.linear_velocity = cut(b.rates.linear_velocity, dot3(sub(b.rates.linear_velocity, reported), down));
                continue;
            }
            out.extend_from_slice(found);
            self.grounded[i] = true;
            b.rates.force_acceleration = gravity;
            self.support[i] = gravity;
        }
        out
    }

    /// Notes, per proxy, how the rider's contacts that act in this solve
    /// (`reaches`) meet it where the two touch (`approach`), for `collect`. A spinning board or a
    /// swinging limb closes on a prop the rider's centre only passes.
    pub fn note_approach(&mut self, contacts: &[BoardCollision], rider: &dyn Fn(CollisionBody, Vector3) -> Option<Vector3>, dt: f32) {
        for (i, b) in self.bodies.iter().enumerate() {
            let body = CollisionBody::Attached(self.base + i);
            for c in contacts {
                let Some((gap, approach)) = rider_contact(c, body, b, rider) else { continue };
                if reaches(gap, approach, dt) {
                    self.approach[i].row(gap, approach, dt);
                }
            }
        }
    }

    /// Notes the proxies' velocities going into the shared solve (after the
    /// host-driven impacts), for `collect`.
    pub fn before_solve(&mut self) {
        self.presolve = self.bodies.iter().map(|b| b.rates.linear_velocity).collect();
    }

    /// Per proxy, the share of a board part's response it is met with in a
    /// contact (`AttachedStep::host_contact_scale`): `share` for a prop, 1 (the
    /// board as it is) for a vehicle or a character. A vehicle stands on wheels
    /// this solve does not have, so it is a free body here (`support`): the
    /// assembly's weight resting on one would carry it down for as long as the
    /// rider stands on it. A character meets the whole assembly through its
    /// host-driven impact (`impact`) or launch, not the rows. A prop the rider
    /// was placed inside (`ContactEpisodes::is_placed`) is met by the board as
    /// it is too: the solve only pushes the two apart, and nothing of that is
    /// the assembly's momentum.
    pub fn board_shares(&self, share: f32) -> Vec<f32> {
        self.inputs
            .iter()
            .map(|h| {
                let whole_assembly = h.collision_group != CHARACTER_GROUP
                    && h.collision_group != VEHICLE_GROUP
                    && !self.episodes.is_placed(h.tag);
                if whole_assembly { share } else { 1.0 }
            })
            .collect()
    }

    /// The solved rows between a proxy and another body, with an impulse.
    fn proxy_rows(&self, contacts: &[RetailContactJacobian], frequency: f32) -> Vec<ProxyRow> {
        let first = ATTACHED_REACTION_BASE + self.base;
        let range = first..first + self.bodies.len();
        contacts
            .iter()
            .filter_map(|c| {
                let (proxy, sign, offset, other) = if range.contains(&c.reaction_index_b) {
                    (c.reaction_index_b - first, -1.0, 4, c.reaction_index_a)
                } else if range.contains(&c.reaction_index_a) {
                    (c.reaction_index_a - first, 1.0, 0, c.reaction_index_b)
                } else {
                    return None;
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
                let pushes = impulse.iter().any(|x| *x != 0.0) && impulse.iter().all(|x| x.is_finite());
                pushes.then(|| ProxyRow { proxy, other, arm: v(offset), impulse })
            })
            .collect()
    }

    /// The momentum the skater on the board takes from this solve's host
    /// contacts (`followed_by_skater`), of no more per proxy than the rider and
    /// board assembly (`rider_mass`) closing on it explains (`approach`).
    pub fn skater_follow(&self, contacts: &[RetailContactJacobian], frequency: f32, shares: &[f32], rider_mass: f32) -> Vector3 {
        let explained: Vec<f32> = self
            .bodies
            .iter()
            .zip(&self.approach)
            .map(|(b, a)| {
                let inverse_mass = b.inertia.inverse_mass;
                closing_explains(rider_mass, if inverse_mass > 0.0 { 1.0 / inverse_mass } else { 0.0 }, a.speed)
            })
            .collect();
        followed_by_skater(self.proxy_rows(contacts, frequency).iter().map(|row| (row.proxy, row.other, row.impulse)), shares, &explained)
    }

    /// Every struck body's offset (tag -> solve position minus host
    /// position): its dynamic triangles move with it (`BoardWorld::shift_dynamic`).
    pub fn offsets(&self) -> std::collections::HashMap<u32, Vector3> {
        self.struck.iter().map(|(tag, s)| (*tag, s.offset)).collect()
    }

    /// Records the velocity the solve's pushes gave a movable host body the
    /// host applies them to (not a `no_reply` one).
    fn strike(&mut self, proxy: usize) {
        let h = &self.inputs[proxy];
        let b = &self.bodies[proxy];
        if !(b.inertia.inverse_mass > 0.0) || h.no_reply {
            return;
        }
        let start = Vector3::new(h.linear_velocity[0], h.linear_velocity[1], h.linear_velocity[2]);
        let angular_start = Vector3::new(h.angular_velocity[0], h.angular_velocity[1], h.angular_velocity[2]);
        let s = self.struck.entry(h.tag).or_insert(Struck {
            velocity: start,
            angular_velocity: angular_start,
            start,
            angular_start,
            carried: start,
            offset: Vector3::ZERO,
            ticks: 0,
            rest: 1.0,
        });
        // Re-based on the host's report now: what the host has taken over of
        // an earlier push is in it, the rest is in the proxy's velocity.
        s.velocity = b.rates.linear_velocity;
        // A prop or vehicle carries no spin (host-driven impacts give the
        // proxy I^-1 (r x J) for their solve): the proxy has no ground under
        // it here, and a free-body spin is not what GTA's floor and wheels
        // make of the push (see `collect`). Characters keep theirs.
        s.angular_velocity = if h.collision_group == CHARACTER_GROUP { b.rates.angular_velocity } else { angular_start };
        s.start = start;
        s.angular_start = angular_start;
        // Re-based: the solve carries the whole change from here.
        s.rest = 1.0;
    }

    /// Host entity tag -> the proxy solver body standing for it, with the
    /// proxy's linear velocity (a struck body's carried velocity).
    pub fn body_map(&self) -> std::collections::HashMap<u32, (CollisionBody, Vector3)> {
        self.inputs
            .iter()
            .zip(&self.bodies)
            .enumerate()
            .map(|(i, (h, b))| (h.tag, (CollisionBody::Attached(self.base + i), b.rates.linear_velocity)))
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
    ///
    /// Each proxy is bounded by what the rider brought to it as well
    /// (`ContactEpisodes::allowed`, from his parts' `approach`): the rows
    /// cannot tell a collision from overlap recovery, because the solve couples
    /// them (a wheel row holds the board's and the skater's weight, a part held
    /// inside the prop by its drive pushes through its neighbours' rows). A
    /// contact that begins without the rider closing on the prop is a
    /// placement: the solve pushes him out, at times through the prop and back,
    /// and until the two part the prop is credited the weights alone. The
    /// ground's resistance to the part of a push not reported goes with it.
    /// `solve` numbers the solves: a contact lasts only between consecutive ones.
    #[allow(clippy::too_many_arguments)]
    pub fn collect(
        &mut self,
        contacts: &[RetailContactJacobian],
        frequency: f32,
        mass: f32,
        velocity_change: Vector3,
        gravity: Vector3,
        solve: u64,
    ) {
        let start = self.impulses.len();
        let first = ATTACHED_REACTION_BASE + self.base;
        // Per proxy, the impulse its ground contacts (`support`) gave it: the
        // ground's, not the rider's, so never reported to the host.
        let mut ground = vec![Vector3::ZERO; self.bodies.len()];
        for ProxyRow { proxy, other, arm: r, impulse } in self.proxy_rows(contacts, frequency) {
            if other >= first {
                let g = &mut ground[proxy];
                *g = Vector3::new(g.x + impulse[0], g.y + impulse[1], g.z + impulse[2]);
                continue;
            }
            // The point in the host's frame (the proxy's centre less the carry
            // offset): the host's lever arm is measured from the pose it
            // reports, which lags the carried proxy.
            let tag = self.inputs[proxy].tag;
            let centre = sub(self.bodies[proxy].rates.position, self.offset(tag));
            self.impulses.push(HostImpulse {
                tag,
                point: [centre.x + r.x, centre.y + r.y, centre.z + r.z],
                impulse,
                no_reply: self.inputs[proxy].no_reply,
            });
        }
        // Third-law bound over this solve's impulses on all proxies.
        let rows = start..self.impulses.len();
        let pushed = |impulses: &[HostImpulse], proxy: usize| {
            let tag = self.inputs[proxy].tag;
            impulses.iter().filter(|i| i.tag == tag).fold(Vector3::ZERO, |s, i| {
                Vector3::new(s.x + i.impulse[0], s.y + i.impulse[1], s.z + i.impulse[2])
            })
        };
        let touched: Vec<bool> =
            (0..self.bodies.len()).map(|p| self.impulses[rows.clone()].iter().any(|i| i.tag == self.inputs[p].tag)).collect();
        let solved: Vec<Vector3> = (0..self.bodies.len()).map(|p| pushed(&self.impulses[rows.clone()], p)).collect();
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
        let dt = 1.0 / frequency;
        self.episodes.begin_solve(solve);
        for proxy in (0..self.bodies.len()).filter(|p| touched[*p]) {
            let tag = self.inputs[proxy].tag;
            let total = pushed(&self.impulses[rows.clone()], proxy);
            let approach = self.approach.get(proxy).copied().unwrap_or_default();
            let inverse_mass = self.bodies[proxy].inertia.inverse_mass;
            let body_mass = if inverse_mass > 0.0 { 1.0 / inverse_mass } else { 0.0 };
            let exchange = Exchange { rider_mass: mass, rider_velocity_change: dv, body_mass, ground: ground[proxy], gravity, dt };
            let allowed = self.episodes.allowed(tag, total, approach, &exchange);
            let magnitude = dot3(total, total).sqrt();
            if magnitude > allowed && magnitude > 0.0 {
                let k = allowed / magnitude;
                for i in self.impulses[rows.clone()].iter_mut().filter(|i| i.tag == tag) {
                    i.impulse = [i.impulse[0] * k, i.impulse[1] * k, i.impulse[2] * k];
                }
            }
        }
        // the two part when no row of his pushed it and no host-driven impact struck it (a predictive row that does not
        // reach it is no contact)
        let approach = &self.approach;
        self.episodes.end_solve(
            (0..self.bodies.len()).filter(|p| touched[*p] || approach.get(*p).is_some_and(|a| a.struck)).map(|p| self.inputs[p].tag),
        );
        // The ground resists no more of the rows' push than was reported (`ground_after_bound`).
        let reported: Vec<Vector3> = (0..self.bodies.len()).map(|p| pushed(&self.impulses[rows.clone()], p)).collect();
        for proxy in 0..self.bodies.len() {
            ground[proxy] = ground_after_bound(ground[proxy], solved[proxy], reported[proxy], gravity);
        }
        // A push bounded to nothing tells the host nothing.
        let mut k = start;
        self.impulses.retain(|i| {
            let keep = k < start || i.impulse.iter().any(|x| *x != 0.0);
            k += 1;
            keep
        });
        for i in start..self.impulses.len() {
            let HostImpulse { tag, point, impulse, .. } = self.impulses[i];
            let Some(proxy) = self.inputs.iter().position(|h| h.tag == tag) else { continue };
            // the row's point is in the host's frame: its lever arm from the pose the host reports
            let centre = sub(self.bodies[proxy].rates.position, self.offset(tag));
            let (impulse, point) = (Vector3::new(impulse[0], impulse[1], impulse[2]), Vector3::new(point[0], point[1], point[2]));
            self.pushes[proxy] = self.pushes[proxy].add(impulse, point, centre);
        }
        for (proxy, push) in self.pushes.iter().enumerate() {
            let h = &self.inputs[proxy];
            if push.is_none() || !h.returns_pushes() {
                continue;
            }
            let mut before = self.bodies[proxy];
            (before.rates.linear_velocity, before.rates.angular_velocity) = self.before_tick[proxy];
            let echo = self.echo.entry(h.tag).or_default();
            *echo = echo.with(*push, &before, self.samples);
        }
        // The rows' pushes move a struck movable body in the solve as well.
        // Linear only, as for characters: the proxy has no ground under it in
        // this solve, so the spin an off-centre push gives a free body is not
        // what GTA's floor contact makes of it (a 10 kg crate struck at wheel
        // height: the predicted spin swung its top into the rider's shins as a
        // host-driven impact and the board bounced back). The solve has already
        // moved each proxy by its own (unbounded) rows: a proxy the rider
        // pushed restarts from its velocity going into the solve and gains the
        // impulses the host is told of, which the host applies. A prop resting
        // on the static world (`support`) also keeps what its ground did in the
        // solve: its contacts' impulses and the gravity they carried, so a push
        // into the floor or across it leaves the velocity the floor allows
        // (GTA's own floor does the same to the host's body).
        for proxy in (0..self.bodies.len()).filter(|p| touched[*p]) {
            let b = &mut self.bodies[proxy];
            let inverse_mass = b.inertia.inverse_mass;
            if !(inverse_mass > 0.0) {
                continue;
            }
            if let Some(v) = self.presolve.get(proxy) {
                let (g, a) = (ground[proxy], self.support.get(proxy).copied().unwrap_or(Vector3::ZERO));
                b.rates.linear_velocity = Vector3::new(
                    v.x + g.x * inverse_mass + a.x * dt,
                    v.y + g.y * inverse_mass + a.y * dt,
                    v.z + g.z * inverse_mass + a.z * dt,
                );
            }
            let j = reported[proxy];
            if j == Vector3::ZERO {
                continue;
            }
            b.rates.linear_velocity = Vector3::new(
                b.rates.linear_velocity.x + j.x * inverse_mass,
                b.rates.linear_velocity.y + j.y * inverse_mass,
                b.rates.linear_velocity.z + j.z * inverse_mass,
            );
            self.strike(proxy);
        }
        // A carried prop the rider did not push this solve keeps what gravity
        // and its ground did to it (`support`) in its carry: the change on top
        // of the host's report grows by that velocity change, over the share
        // of the change the solve carried (`Struck::rest`), so the next tick
        // carries exactly it while the host has not taken the push over.
        for (proxy, pushed) in reported.iter().map(|j| *j != Vector3::ZERO).enumerate() {
            let (g, a) = (ground[proxy], self.support.get(proxy).copied().unwrap_or(Vector3::ZERO));
            let inverse_mass = self.bodies[proxy].inertia.inverse_mass;
            if pushed || (g == Vector3::ZERO && a == Vector3::ZERO) || !(inverse_mass > 0.0) {
                continue;
            }
            let Some(s) = self.struck.get_mut(&self.inputs[proxy].tag) else { continue };
            let k = 1.0 / s.rest.max(f32::EPSILON);
            let d = Vector3::new(g.x * inverse_mass + a.x * dt, g.y * inverse_mass + a.y * dt, g.z * inverse_mass + a.z * dt);
            s.velocity = Vector3::new(s.velocity.x + d.x * k, s.velocity.y + d.y * k, s.velocity.z + d.z * k);
        }
    }
}
