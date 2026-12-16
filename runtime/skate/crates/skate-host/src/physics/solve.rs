// Modified by xdyujx for GTA VI (vise-skate), 2026-12-09: world-collision diagnostic switches (bridge::WORLD_COLLISION); 2026-12-10: body vs moving host bodies only (bit 2). Apache-2.0, see runtime/NOTICE.
// Modified by worthlessnorms for GTA VI (vise-skate): struck host bodies move with their carry-over; touched props rest on the static world; the rider's approach goes to host_bodies. Apache-2.0, see runtime/NOTICE.
//! One physical solve for the board, skater and original animation targets.
//! The caller publishes forces and drive targets before entering this phase.
mod assembly_contacts;
mod diagnostics;
use super::{GamePhysics, SkaterRuntime, colliders, skeleton_colliders};
use skate_core::physics::{
    board::BodyId,
    board_step::{ATTACHED_REACTION_BASE, AttachedStep},
    skeleton_animation_record::{AnimationPartTransform, IDENTITY},
    skeleton_body::PART_COUNT,
};

pub(super) fn advance(
    physics: &mut GamePhysics,
    skater: &mut SkaterRuntime,
    truck_targets: [f32; 2],
) -> Result<(), String> {
    let before = diagnostics::snapshot(physics, skater);
    diagnostics::validate(&before, "before shared solve").map_err(|error| format!(
        "{error}; com_frame={:?}; lifted_com_frame={:?}; animation_root={:?}; biped_position={:?}; biped_surface={:?}",
        skater.animated_skeleton.board_frames.com_frame,
        skater.animated_skeleton.board_frames.lifted_com_frame,
        skater.animated_skeleton.roots.animation_to_world,
        skater.biped_ground.controller.state.position_368,
        skater.biped_ground.controller.state.surface,
    ))?;
    // SkateV: host entity proxies follow the skeleton, its drive targets and
    // remote actors; their dynamic contacts name them as body B.
    let host_base = skater.skeleton.bodies().len()
        + skater.skeleton_drives.targets.bodies.len()
        + physics.network_proxies.bodies.len();
    let template = physics.board.bodies()[BodyId::Deck.index()];
    physics.host_bodies.build(&template, host_base, physics.settings.step.simulation.time_step);
    // A struck body's triangles go where the solve carries it (the host still reports it where it stood).
    physics.world.shift_dynamic(&physics.host_bodies.offsets());
    physics.world.set_dynamic_bodies(physics.host_bodies.body_map());
    let mut board_volumes = colliders::world_volumes(&physics.board, &physics.settings);
    board_volumes.retain(|volume| skater.board_possession_live.volume_enabled(volume.body));
    let skeleton_volumes =
        skeleton_colliders::enabled_volumes(&skater.skeleton, &skater.skeleton_collision)?;
    // Each native assembly has its own query record and retention buffer.
    // Skeleton82BE5094 passes false to82768728: its edge threshold is -1,
    // whereas the board requests .999. GroundPipeline supplies the remaining
    // shared values. Do not let the second query overwrite the first's rows.
    // SkateV diagnostics: the switched-off volumes skip only the world query.
    let mut board_world_volumes = board_volumes.clone();
    // a grind keeps the deck and trucks on the world (they rest on the rail).
    super::bridge::retain_board_world_collision(&mut board_world_volumes, skater.player_state.current().is_grind());
    let mut contacts = physics
        .world
        .query_primitives(&board_world_volumes, physics.query, physics.retention)
        .to_vec();
    let mut skeleton_query = physics.query;
    skeleton_query.edge_cos_bend_normal_threshold = -1.0;
    let mut skeleton_world_volumes = skeleton_volumes.clone();
    skeleton_colliders::retain_world_volumes(
        &mut skeleton_world_volumes,
        &skater.skeleton_collision,
    );
    let mut skeleton_dynamic_volumes = skeleton_world_volumes.clone();
    super::bridge::retain_world_collision(&mut skeleton_world_volumes);
    contacts.extend_from_slice(physics.world.query_primitives(
        &skeleton_world_volumes,
        skeleton_query,
        physics.retention,
    ));
    // SkateV 2026-12-10 (bit 2): body parts kept off the static world still meet cars.
    super::bridge::retain_dynamic_only(&mut skeleton_dynamic_volumes);
    if !skeleton_dynamic_volumes.is_empty() {
        contacts.extend_from_slice(physics.world.query_dynamic_primitives(
            &skeleton_dynamic_volumes,
            skeleton_query,
            physics.retention,
        ));
    }
    // Skitching: the towing vehicle's contacts are left out (see
    // `Proxies::tow`); a let-go tow rejoins once clear of the rider.
    let towing = (skater.player_state.current() == skate_core::player::state::PhysicalStateId::Skitching)
        .then_some(skater.skitch.skitch.id_1316)
        .filter(|tag| *tag != 0);
    physics.host_bodies.tow = match (towing, physics.host_bodies.tow) {
        (Some(tag), _) => Some((tag, 0)),
        (None, Some((tag, ticks))) if ticks < super::host_bodies::TOW_CLEAR_TICKS => Some((tag, ticks + 1)),
        _ => None,
    };
    if let Some((tag, ticks)) = physics.host_bodies.tow {
        let tow = physics.host_bodies.inputs.iter().position(|h| h.tag == tag)
            .map(|i| skate_core::physics::board_step::CollisionBody::Attached(host_base + i));
        let before = contacts.len();
        contacts.retain(|c| Some(c.body_b) != tow);
        if ticks > 0 && contacts.len() == before {
            physics.host_bodies.tow = None;
        }
    }
    assembly_contacts::append(
        &mut contacts,
        &board_volumes,
        &skeleton_volumes,
        physics.board.collision_group(),
        &skater.skeleton_collision,
    )?;
    // Remote actors use separate reaction indices after skeleton and targets.
    // Never apply the single-skater self-culling bitmap to another player.
    let before_remote = contacts.len();
    for a in board_volumes.iter().chain(&skeleton_volumes) {
        for b in &physics.network_proxies.volumes {
            let (ac, ar) = super::network::bounds(a.primitive);
            let (bc, br) = super::network::bounds(b.primitive);
            if ac.distance_squared(bc) <= (ar + br + 0.05).powi(2) {
                assembly_contacts::append_pair(&mut contacts, a, b);
            }
        }
    }
    physics.network_contacts = contacts.len() - before_remote;
    // SkateV: host bodies with their own primitives (GTA peds: posed ragdoll
    // parts) meet the local volumes as remote actors do, as body B, with the
    // skater's own material (a person meeting a person).
    let mut launch_contacts = Vec::new();
    let mut near = std::collections::HashSet::new();
    // SkateV (perf): the local volumes' bounds once per tick, and one sphere around all of them. A host
    // part that cannot reach that sphere cannot pass the per-pair test below, so it is skipped before the pairs:
    // 56 peds of 16 parts each against ~30 local volumes cost ~0.65 ms a tick, near or far. Same pairs, same order.
    let local: Vec<(&skate_core::physics::board_world::BoardWorldVolume, bevy::math::Vec3, f32)> = board_volumes
        .iter()
        .chain(&skeleton_volumes)
        .map(|a| {
            let (c, r) = super::network::bounds(a.primitive);
            (a, c, r)
        })
        .collect();
    let (local_centre, local_radius) = if local.is_empty() {
        (bevy::math::Vec3::ZERO, -1.0)
    } else {
        let c = local.iter().map(|l| l.1).sum::<bevy::math::Vec3>() / local.len() as f32;
        (c, local.iter().map(|l| l.1.distance(c) + l.2).fold(0.0f32, f32::max))
    };
    if let Some(material) = skeleton_volumes.first().map(|v| v.material) {
        for (i, h) in physics.host_bodies.inputs.iter().enumerate() {
            // The proxy body carries the solve's own motion of a struck character.
            let body = physics.host_bodies.bodies[i];
            let (v, w) = (body.rates.linear_velocity, body.rates.angular_velocity);
            let (v, w, x) = ([v.x, v.y, v.z], [w.x, w.y, w.z], {
                let p = body.rates.position;
                [p.x, p.y, p.z]
            });
            let offset = physics.host_bodies.offset(h.tag);
            for &primitive in &h.volumes {
                let primitive = super::network::translated(primitive, offset);
                let (bc, br) = super::network::bounds(primitive);
                // conservative: |bc - a| <= ar + br + 0.05 implies this (10 mm slack for rounding)
                if !(bc.distance(local_centre) <= local_radius + br + 0.06) {
                    continue;
                }
                let r = bc - bevy::math::Vec3::from_array(x);
                let point = bevy::math::Vec3::from_array(v) + bevy::math::Vec3::from_array(w).cross(r);
                let b = skate_core::physics::board_world::BoardWorldVolume {
                    body: skate_core::physics::board_step::CollisionBody::Attached(host_base + i),
                    primitive,
                    linear_velocity: skate_core::math::Vector3::new(point.x, point.y, point.z),
                    material,
                };
                let launch = h.collision_group == super::host_bodies::CHARACTER_GROUP
                    && super::host_bodies::launch_mode();
                for &(a, ac, ar) in &local {
                    if ac.distance_squared(bc) <= (ar + br + 0.05).powi(2) {
                        if launch {
                            assembly_contacts::append_pair(&mut launch_contacts, a, &b);
                            near.insert(h.tag);
                        } else {
                            assembly_contacts::append_pair(&mut contacts, a, &b);
                        }
                    }
                }
            }
        }
    }
    // Launch mode: a character's contacts never enter the solve (the rider
    // keeps all his motion and no wipeout hears of them). The first contact
    // of an encounter that closes on the character launches it as if struck
    // by something that does not give: an elastic hit off an unstoppable
    // rider, twice the closing speed along the contact normal. The host
    // scales and lifts it (PedLaunchScale, PedLaunchLift).
    physics.host_bodies.launched.retain(|tag| near.contains(tag));
    {
        let mut best: std::collections::HashMap<usize, (f32, skate_core::math::Vector3, skate_core::math::Vector3)> =
            std::collections::HashMap::new();
        for c in &launch_contacts {
            let skate_core::physics::board_step::CollisionBody::Attached(index) = c.body_b else { continue };
            let Some(proxy) = index.checked_sub(host_base) else { continue };
            let Some(h) = physics.host_bodies.inputs.get(proxy) else { continue };
            if physics.host_bodies.launched.contains(&h.tag) {
                continue;
            }
            let own = match c.body_a {
                skate_core::physics::board_step::CollisionBody::Board(id) => physics.board.bodies()[id.index()].rates.linear_velocity,
                skate_core::physics::board_step::CollisionBody::Attached(part) if part < skater.skeleton.bodies().len() => {
                    skater.skeleton.bodies()[part].rates.linear_velocity
                }
                _ => continue,
            };
            let host = physics.host_bodies.bodies[proxy].rates.linear_velocity;
            // The normal points from the character (B) to the rider (A).
            let n = c.contact.normal;
            let closing = (host.x - own.x) * n.x + (host.y - own.y) * n.y + (host.z - own.z) * n.z;
            if closing > best.get(&proxy).map_or(0.0, |b| b.0) {
                best.insert(proxy, (closing, n, c.contact.position_on_b));
            }
        }
        for (proxy, (closing, n, point)) in best {
            let h = &physics.host_bodies.inputs[proxy];
            let mass = if h.inverse_mass > 0.0 { 1.0 / h.inverse_mass } else { continue };
            let j = -2.0 * closing * mass;
            physics.host_bodies.impulses.push(super::host_bodies::HostImpulse {
                tag: h.tag,
                point: [point.x, point.y, point.z],
                impulse: [n.x * j, n.y * j, n.z * j],
                no_reply: h.no_reply,
            });
            physics.host_bodies.launched.insert(h.tag);
        }
    }
    physics.contact_count = contacts.len();
    let dt = physics.settings.step.simulation.time_step;
    // SkateV: host-driven impacts take the whole assembly first (see
    // host_bodies::impact); the third-law bound below then covers only the
    // solve's own rows. The drive targets carry the impact's velocity for this
    // solve only: they are static bodies (retail rates stay zero) and nothing
    // else clears them, so a kept velocity would drag the skeleton for good.
    let target_rates = skater
        .skeleton_drives
        .targets
        .bodies
        .map(|b| (b.rates.linear_velocity, b.rates.angular_velocity));
    {
        let skeleton_parts = skater.skeleton.bodies().len();
        let mut rider: Vec<_> = physics
            .board
            .bodies_mut()
            .iter_mut()
            .chain(skater.skeleton.bodies_mut().iter_mut())
            .collect();
        physics.host_bodies.impact(
            &contacts,
            &mut rider,
            &mut skater.skeleton_drives.targets.bodies,
            skeleton_parts,
            dt,
        );
    }
    // SkateV (decision 9): a prop the rider touches rests on the static world in
    // this solve, under gravity (see host_bodies::support).
    let (board, skeleton) = (physics.board.bodies(), skater.skeleton.bodies());
    // A rider body's velocity at a point (None: not a board or skater part).
    let rider = |body: skate_core::physics::board_step::CollisionBody, p: skate_core::math::Vector3| {
        use skate_core::physics::board_step::CollisionBody;
        let b = match body {
            CollisionBody::Board(id) => board.get(id.index()),
            CollisionBody::Attached(part) if part < PART_COUNT => skeleton.get(part),
            _ => None,
        }?;
        let (v, w, x) = (b.rates.linear_velocity, b.rates.angular_velocity, b.rates.position);
        let r = skate_core::math::Vector3::new(p.x - x.x, p.y - x.y, p.z - x.z);
        Some(skate_core::math::Vector3::new(v.x + w.y * r.z - w.z * r.y, v.y + w.z * r.x - w.x * r.z, v.z + w.x * r.y - w.y * r.x))
    };
    let support = physics.host_bodies.support(
        &contacts,
        &rider,
        dt,
        &mut physics.world,
        physics.query,
        physics.retention,
        skater.board_possession_live.released_material(),
        physics.settings.step.simulation.gravity_acceleration,
    );
    physics.host_bodies.note_approach(&contacts, &rider, dt);
    contacts.extend(support);
    #[cfg(feature = "test-hooks")]
    {
        physics.host_bodies.solve_contacts = contacts.clone();
    }
    let (_, momentum_before) = rider_momentum(physics, skater);
    // On the board the skater's assembly moves with the board: it meets a host
    // body with the assembly's mass (`AttachedStep::host_contact_scale`).
    let rides = rides_the_board(physics, skater);
    let host_contact_scale = physics.host_bodies.board_shares(if rides { assembly_share_of_board(physics, skater) } else { 1.0 });
    let mut joints =
        skater
            .skeleton_joints
            .build(skater.skeleton.bodies(), ATTACHED_REACTION_BASE, dt);
    let mut drives = skater.skeleton_drives.build(
        skater.skeleton.bodies(),
        ATTACHED_REACTION_BASE,
        ATTACHED_REACTION_BASE + PART_COUNT,
        dt,
    );
    let skeleton_drive_count = drives.rows.len();
    //82D74FD8: persistent hand drives share the deck and skeleton reactions.
    skater.board_possession.append_drives(
        physics.board.bodies()[BodyId::Deck.index()],
        [skater.skeleton.bodies()[3], skater.skeleton.bodies()[7]],
        BodyId::Deck.index(),
        [ATTACHED_REACTION_BASE + 3, ATTACHED_REACTION_BASE + 7],
        dt,
        &mut drives.rows,
    );
    physics.host_bodies.before_solve();
    let bodies = skater
        .skeleton
        .bodies_mut()
        .iter_mut()
        .chain(skater.skeleton_drives.targets.bodies.iter_mut())
        .chain(physics.network_proxies.bodies.iter_mut())
        .chain(physics.host_bodies.bodies.iter_mut())
        .collect();
    physics.board.advance_attached(
        &contacts,
        truck_targets,
        physics.settings.step,
        AttachedStep {
            bodies,
            contacts: &mut [],
            joints: &mut joints,
            drives: &mut drives.rows,
            external_from: host_base,
            host_contact_scale: &host_contact_scale,
        },
    );
    for (body, (linear, angular)) in skater.skeleton_drives.targets.bodies.iter_mut().zip(target_rates) {
        body.rates.linear_velocity = linear;
        body.rates.angular_velocity = angular;
    }
    let frequency = physics.settings.step.simulation.frequency;
    let solved = physics.board.solved_contacts().to_vec();
    let (mass, momentum_after) = rider_momentum(physics, skater);
    // The rider's momentum change in the solve: the assembly's own, and what
    // the skater takes with the board from the host contacts it met with his
    // mass (no more than his closing on each explains).
    let followed = physics.host_bodies.skater_follow(&solved, frequency, &host_contact_scale, mass);
    let change = if mass > 0.0 {
        skate_core::math::Vector3::new(
            (momentum_after[0] - momentum_before[0] + followed.x) / mass,
            (momentum_after[1] - momentum_before[1] + followed.y) / mass,
            (momentum_after[2] - momentum_before[2] + followed.z) / mass,
        )
    } else {
        skate_core::math::Vector3::ZERO
    };
    let gravity = physics.settings.step.simulation.gravity_acceleration;
    physics.host_bodies.collect(&solved, frequency, mass, change, gravity, physics.ticks);
    if let Err(error) = diagnostics::validate(
        &diagnostics::snapshot(physics, skater),
        "after shared solve",
    ) {
        return Err(format!(
            "{error}; input_bodies={before:?}; contacts={contacts:?}; joints={joints:?}; drives={:?}",
            drives.rows
        ));
    }
    skater
        .skeleton
        .publish_physical_record(deck_frame(&physics.board));
    // These solved rows are consumed by the actual collision/drive feedback
    // phase; keep their identity and impulses after the shared solve.
    // Possession drives have no skeleton spy identity. They participate in the
    // same solve above, but must not enter the skeleton-only feedback batch.
    drives.rows.truncate(skeleton_drive_count);
    skater.solved_drives = Some(drives);
    Ok(())
}

/// Total mass and linear momentum of the physical board and rider.
pub(super) fn rider_momentum(physics: &GamePhysics, skater: &SkaterRuntime) -> (f32, [f32; 3]) {
    mass_and_momentum(physics.board.bodies().iter().chain(skater.skeleton.bodies()))
}

/// Total mass and linear momentum of the physical board's parts alone.
pub(super) fn board_momentum(physics: &GamePhysics) -> (f32, [f32; 3]) {
    mass_and_momentum(physics.board.bodies().iter())
}

fn mass_and_momentum<'a>(bodies: impl Iterator<Item = &'a skate_core::physics::assembly::BodySnapshot>) -> (f32, [f32; 3]) {
    let (mut mass, mut momentum) = (0.0f32, [0.0f32; 3]);
    for body in bodies {
        let inverse = body.inertia.inverse_mass;
        if inverse > 0.0 && inverse.is_finite() {
            let m = 1.0 / inverse;
            let v = body.rates.linear_velocity;
            mass += m;
            momentum = [momentum[0] + m * v.x, momentum[1] + m * v.y, momentum[2] + m * v.z];
        }
    }
    (mass, momentum)
}

/// The skater stands on the board (riding on the ground, in the air or on a
/// grind, and the board is not wiping out): his animation, and with it his
/// skeleton's drive targets, follows the board, so the whole assembly moves
/// with it.
fn rides_the_board(physics: &GamePhysics, skater: &SkaterRuntime) -> bool {
    const GROUND: u32 = 100;
    const AIR: u32 = 200;
    const GRIND: u32 = 400;
    !physics.board_wiping_out && matches!(skater.player_state.current().category(), GROUND | AIR | GRIND)
}

/// The board's share of the board and skater assembly's mass (1 without a
/// physical rider).
fn assembly_share_of_board(physics: &GamePhysics, skater: &SkaterRuntime) -> f32 {
    let (board, _) = board_momentum(physics);
    let (assembly, _) = rider_momentum(physics, skater);
    if board > 0.0 && assembly >= board { board / assembly } else { 1.0 }
}

pub(super) fn deck_frame(
    board: &skate_core::physics::board_runtime::BoardRuntime,
) -> AnimationPartTransform {
    let deck = board.part_transforms()[BodyId::Deck.index()];
    let mut frame = IDENTITY;
    for (axis, column) in deck.basis.columns.iter().enumerate() {
        frame[axis][..3].copy_from_slice(column);
    }
    frame[3] = [
        deck.translation.x,
        deck.translation.y,
        deck.translation.z,
        0.0,
    ];
    frame
}
