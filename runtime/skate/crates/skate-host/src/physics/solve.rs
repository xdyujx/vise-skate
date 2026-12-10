// Modified by xdyujx for GTA VI (vise-skate), 2026-12-09: world-collision diagnostic switches (bridge::WORLD_COLLISION); 2026-12-10: body vs moving host bodies only (bit 2). Apache-2.0, see runtime/NOTICE.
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
    super::bridge::retain_world_collision(&mut board_world_volumes);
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
                for a in board_volumes.iter().chain(&skeleton_volumes) {
                    let (ac, ar) = super::network::bounds(a.primitive);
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
    let (_, momentum_before) = rider_momentum(physics, skater);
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
        },
    );
    for (body, (linear, angular)) in skater.skeleton_drives.targets.bodies.iter_mut().zip(target_rates) {
        body.rates.linear_velocity = linear;
        body.rates.angular_velocity = angular;
    }
    let frequency = physics.settings.step.simulation.frequency;
    let solved = physics.board.solved_contacts().to_vec();
    let (mass, momentum_after) = rider_momentum(physics, skater);
    let change = if mass > 0.0 {
        skate_core::math::Vector3::new(
            (momentum_after[0] - momentum_before[0]) / mass,
            (momentum_after[1] - momentum_before[1]) / mass,
            (momentum_after[2] - momentum_before[2]) / mass,
        )
    } else {
        skate_core::math::Vector3::ZERO
    };
    if std::env::var("SKATEV_EXCHANGE_TRACE").is_ok_and(|x| x == "1") {
        let board: f32 = physics.board.bodies().iter().map(|b| b.inertia.inverse_mass).filter(|i| *i > 0.0).map(|i| 1.0 / i).sum();
        eprintln!("EXCHANGE mass board {board:.2} kg, board+rider {mass:.2} kg, rider dv {:?}", change);
    }
    physics.host_bodies.collect(&solved, frequency, mass, change);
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
fn rider_momentum(physics: &GamePhysics, skater: &SkaterRuntime) -> (f32, [f32; 3]) {
    let (mut mass, mut momentum) = (0.0f32, [0.0f32; 3]);
    for body in physics.board.bodies().iter().chain(skater.skeleton.bodies()) {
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
