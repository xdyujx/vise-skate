//! Skitching104, TU3 vtable82327398: Enter82D47278, Update82D477C0, empty
//! Exit, PredictFutureOfDeck82D34DA8, Fill82D4C078, Post82D4C070 (the shared
//! Ground wipeout check). Ground's skitch detection82D39BB8/82D39D98 is here
//! too because it consumes the same tuning and grab-spline owner.
use super::{GamePhysics, SkaterRuntime, ground_runtime::GroundInputObservations};
use skate_core::{
    math::Vector3,
    physics::{
        board_toolkit::BoardToolkit, force_queue::QueuedPointForce, manual::controller,
        skeleton_animation_record::AnimationPartTransform,
    },
    player::{
        offboard::{
            grab_scene::{self, Query},
            ground_query::QueryContext,
            ground_sync::{BoardLimits, Bounds, skitch_bounds},
        },
        skitch::{HandPose, Observations, PullInput, Settings, Skitch},
    },
    point_graph::PointGraph,
    riding::{anti_flip, ground_correction_math, heading, slide_friction, speed_wobble, steering},
};
use skate_data::collections::Collections;
type V = [f32; 4];
const RADIANS: f32 = f32::from_bits(0x3c8e_fa35);

pub(crate) struct SkitchState {
    pub settings: Settings,
    pub skitch: Skitch,
}
impl SkitchState {
    pub fn load(d: &Collections) -> Result<Self, String> {
        const CLASS: &str = "physics_state_skitching";
        let float = |name: &str| d.float(CLASS, "default", name);
        let vector = |name: &str| -> Result<V, String> {
            Ok(d.words::<4>(CLASS, "default", name)?.map(f32::from_bits))
        };
        let graph = |name: &str| -> Result<PointGraph<8>, String> {
            //PointNegGraphData8: four bounds, then native X/Y arrays.
            let w = d.words::<20>(CLASS, "default", name)?.map(f32::from_bits);
            Ok(PointGraph { x: w[4..12].try_into().unwrap(), y: w[12..20].try_into().unwrap() })
        };
        let settings = Settings {
            enter_delay_cc25: float("Hash_CC257F85657759A1")?,
            reach_margin_6027: float("Hash_60272903AD60FF3B")?,
            moving_speed_1f85: float("Hash_1F85F500908C5E17")?,
            speed_filter_1ea5: float("Hash_1EA52A4BDF8964F7")?,
            fast_speed_30da: float("Hash_30DAD137EE602142")?,
            excess_speed_466f: graph("Hash_466FC01CF6CA2FD2")?,
            speed_limit_7fa1: graph("Hash_7FA1FB6630F75C67")?,
            stick_force_e496: float("Hash_E4965C6A27F1FF96")?,
            relative_bias_6c62: float("Hash_6C62538D99512F75")?,
            reach_delay_81a1: float("Hash_81A1FC1E9C2B44D7")?,
            overrun_time_08fe: float("Hash_08FE14711B1C2BFA")?,
            reach_cancel_d60a: float("Hash_D60A7AE08B00E714")?,
            reach_cooldown_44ee: float("Hash_44EE9C498EE7C3C2")?,
            reach_release_ba19: float("Hash_BA1984761D057860")?,
            reach_exit_f5f9: float("Hash_F5F9D6CF4D6AC6D1")?,
            reach_extra_aed1: float("Hash_AED1D7B20DA7CBBA")?,
            overrun_speed_007c: float("Hash_007CF9EAE1F64C3C")?,
            settle_speed_1f5f: float("Hash_1F5F8C47EF1C7C97")?,
            settle_distance_4cc8: float("Hash_4CC8C0D741C121D4")?,
            chase_distance_8fef: float("Hash_8FEF0AD38542CECD")?,
            chase_time_cfbb: float("Hash_CFBBDDD08082CF69")?,
            hand_gain_ff6b: float("Hash_FF6B65AF360C6707")?,
            hand_step_ea88: float("Hash_EA885312130505B0")?,
            release_left_low_e2dc: float("Hash_E2DC234CA3A588E9")?,
            release_right_low_c6c3: float("Hash_C6C3D74A4A964B3D")?,
            release_left_high_11b7: float("Hash_11B7A22CEE198ED8")?,
            release_right_high_c505: float("Hash_C50525FE8E95D076")?,
            arm_reach_eff7: float("Hash_EFF730F7546C6422")?,
            arm_radius_2c75: float("Hash_2C7533BE2CFAD9B0")?,
            grab_offset_858d: vector("Hash_858D610290DE4F96")?,
            pull_graph_00a1: graph("Hash_00A1B0B33F1BA1BF")?,
            pull_bias_b7a8: float("Hash_B7A817055629EC4B")?,
            pull_bias_reach_95d9: float("Hash_95D9DE65A73BB685")?,
            pull_damping_71a8: float("Hash_71A894F6AD65C859")?,
            turn_rate_0b19: float("Hash_0B199E27AF7B96A8")?,
            turn_time_3f79: graph("Hash_3F79D445A24E12BA")?,
            heading_adjust_vs_speed: graph("HeadingAdjustVsSpeed")?,
            turn_settle_1ff7: graph("Hash_1FF78FAE8AD467FC")?,
            lean_30fd: graph("Hash_30FDFCE185CD3D4F")?,
            exit_cooldown_6595: float("Hash_659537728CE30B02")?,
            release_inner_58b6: float("Hash_58B697CA9FF570E4")?,
            release_outer_8524: float("Hash_8524E22B25D7D0D7")?,
            wheel_gap_40aa: float("Hash_40AAD3FD99B464F4")?,
            wheel_gap_short_f178: float("Hash_F178F963558D24A0")?,
            airborne_time_03a5: float("Hash_03A59CDFA0B0B967")?,
            detect_extents_978b: vector("Hash_978B2A7533B6675D")?,
            detect_offset_8e3c: vector("Hash_8E3C1298E8072745")?,
            detect_distance_bf43: float("Hash_BF433C58D0F12390")?,
            detect_time_424a: float("Hash_424A1C69E0076DBB")?,
        };
        Ok(Self { settings, skitch: Skitch::default() })
    }
}

/// SkateV diagnostic (HOST replays only): SKATEV_SKITCH_TRACE=1 prints the
/// skitch query and each record's detection result.
fn trace() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("SKATEV_SKITCH_TRACE").is_ok_and(|v| v == "1"))
}

///PhysicsGround Update82D37C88 tail: GrabWorld (Processed2476 bit22) runs
///82D39BB8; otherwise82D749D0 cancels the grab-spline owner's queries.
pub(super) fn ground_query(_physics: &GamePhysics, skater: &mut SkaterRuntime) {
    let p = &skater.player_input.processed;
    if p.flags_2476 & 0x40_0000 == 0 {
        skater.offboard_grab.invalidate();
        return;
    }
    let s = &skater.skitch.settings;
    let frame = p.effective_anim_transform_192.map(|v| v.map(f32::from_bits));
    let bounds = skitch_bounds(frame, s.detect_offset_8e3c, s.detect_extents_978b);
    let position = p.vectors_544_560_592_608[2].map(f32::from_bits);
    if trace() {
        eprintln!("SKITCH_QUERY detect={} validated={} frame3={:?} box={:?} ext={:?}",
            skater.offboard_grab.flags_12836 & 0x40 != 0, skater.offboard_grab.validated().len(),
            frame[3], bounds.frame[3], bounds.extents);
    }
    let context = QueryContext {
        selection_flags_2948: p.actor_query_2948,
        matching_id_2952: p.actor_query_2952 as i32,
    };
    if skater.offboard_grab.flags_12836 & 0x40 != 0 {
        detect(skater, frame, bounds);
    }
    //82D74200: mode255 (vehicles and objects), capacity5, margin0.25 (820991A0).
    skater.offboard_grab.query(Query {
        position,
        sort_position: position,
        bounds,
        limits: BoardLimits { margin: 0.25, angle_a: 60.0 * RADIANS, angle_b: 30.0 * RADIANS },
        mode: 255,
        capacity: 5,
        context,
    });
}

///82D39D98 over the validated grab-spline records.
fn detect(skater: &mut SkaterRuntime, frame: [V; 4], bounds: Bounds) {
    let p = &skater.player_input.processed;
    let g = &mut skater.ground.state;
    g.flag_2729 = false;
    g.word_2560 = 0;
    g.word_2564 = 0;
    g.scalar_2668 = 0.0;
    //Kind2 records use bounds shrunk by0.75 on x/z (821814A0), front face kept.
    let mut inner = bounds;
    inner.extents[0] *= 0.75;
    inner.extents[2] *= 0.75;
    inner.frame[3] = madd(bounds.frame[2], inner.extents[2] - bounds.extents[2], bounds.frame[3]);
    let position = p.vectors_544_560_592_608[2].map(f32::from_bits);
    let board = skater.player_input.toolkit.as_ref().map_or([0.0; 4], |t| t.effective[3]);
    let velocity = p.vectors_400_416[0].map(f32::from_bits);
    let limits = BoardLimits { margin: 0.0, angle_a: 60.0 * RADIANS, angle_b: 40.0 * RADIANS };
    let s = &skater.skitch.settings;
    let records = skater.offboard_grab.validated().to_vec();
    for record in records {
        let [mut a, mut b] = record.endpoints();
        if 0.0 > dot(sub(b, a), bounds.frame[0]) {
            std::mem::swap(&mut a, &mut b);
        }
        let descriptor = record.descriptor();
        let box_ = if descriptor.kind == 2 { inner } else { bounds };
        if !grab_scene::qualify(&record, position, box_, limits) {
            if trace() {
                eprintln!("SKITCH_REJECT id={:08x} kind={} a={a:?} b={b:?}", descriptor.id, descriptor.kind);
            }
            continue;
        }
        if p.ground_timer_2848 > 0.0
            && (descriptor.kind != 1 || p.skitch_value_2592 == descriptor.id)
        {
            continue;
        }
        //Where the ordered chord crosses the box's local x=0 plane.
        let la = local(&box_.frame, a);
        let lb = local(&box_.frame, b);
        let t = reciprocal(la[0] - lb[0]) * la[0];
        let w = madd(sub(lb, la), t, la);
        let world = madd(box_.frame[2], w[2], madd(box_.frame[1], w[1], madd(box_.frame[0], w[0], box_.frame[3])));
        g.scalar_2668 = world[1] - board[1];
        let closing = dot(sub(velocity, record.vector(128)), frame[2]).max(0.5);
        let time = (dot(sub(world, frame[3]), frame[2]) - s.detect_distance_bf43) * reciprocal(closing);
        let time = if time >= 0.0 { time } else { 0.0 };
        g.scalar_2664 = time;
        if trace() {
            eprintln!("SKITCH_QUALIFY id={:08x} time={time:.3} limit={:.3}", descriptor.id, s.detect_time_424a);
        }
        skater.offboard_grab.request_primary(descriptor);
        if time < s.detect_time_424a {
            g.flag_2729 = true;
            g.skitch_id_2736 = descriptor.id;
            g.word_2560 = descriptor.kind;
            g.word_2564 = descriptor.id;
            skater.offboard_grab.request_primary(descriptor);
            skater.skeleton_collision.disable_handplant_contacts(2);
            return;
        }
    }
}

pub(super) fn enter(physics: &mut GamePhysics, skater: &mut SkaterRuntime) -> Result<(), String> {
    //82D47278: board290=0 and board12+960..988 animation reset, then Init82D47318.
    physics
        .board
        .hook_mut()
        .drive
        .disable_animation(&mut skater.ground_lifecycle.board_animated_290);
    let record = skater
        .offboard_grab
        .published()
        .cloned()
        .ok_or("Skitch Enter requires the published grab record (Processed1888)")?;
    let k = &mut skater.skitch;
    k.skitch.enter(&k.settings, record);
    bevy::log::info!(tick = physics.ticks, kind = k.skitch.kind_1312,
        id = format!("{:08x}", k.skitch.id_1316), "SKITCH_ENTER");
    Ok(())
}

pub(super) fn update(physics: &mut GamePhysics, skater: &mut SkaterRuntime) -> Result<(), String> {
    let p = &skater.player_input.processed;
    let held = p.flags_2480 & 0x40_0000 != 0;
    skater.skitch.skitch.begin(held);
    skater.skeleton_collision.disable_handplant_contacts(5);
    if skater.skitch.skitch.held() {
        held_update(physics, skater)?;
    }
    let p = &skater.player_input.processed;
    let t = toolkit(skater)?;
    let k = &mut skater.skitch;
    let forces = k.skitch.exit(&k.settings, p.flags_2476 & 0x40_0000 != 0, t.total_mass);
    for force in forces.into_iter().flatten() {
        physics.board.forces_mut().append(QueuedPointForce {
            tag: 6,
            force_world: xyz(force),
            point_body: Vector3::ZERO,
        });
    }
    //82D8E5C0 snapshot, Processed528/96 into1136/1200, then82D8C8F0.
    physics.riding.update_slide_reckoning(
        p,
        &t,
        skater.animation_input.extra.physical_body_spin,
        skater.animation_input.fields.balance,
    );
    super::input_phase::update_ground_skeleton(physics, skater)?;
    skater.skitch.skitch.finish();
    if skater.skitch.skitch.flags_1344 & 0x10 != 0 && physics.ticks % 30 == 0 {
        bevy::log::info!(tick = physics.ticks, phase = skater.skitch.skitch.phase(), "SKITCH_RELEASED");
    }
    Ok(())
}

fn held_update(physics: &mut GamePhysics, skater: &mut SkaterRuntime) -> Result<(), String> {
    let record = skater
        .offboard_grab
        .published()
        .cloned()
        .ok_or("Skitch update requires the published grab record (Processed1888)")?;
    let p = &skater.player_input.processed;
    let t = toolkit(skater)?;
    let f = &skater.animation_input.fields;
    let observations = Observations {
        effective_x: t.effective[0],
        effective_z: t.effective[2],
        board: t.effective[3],
        normal: p.vectors_464_480_496_512_528[0].map(f32::from_bits),
        turn: f.turn,
        spin: f.spin,
        wheel_gap: physics.riding.wheel_lines.minimum_distance,
        airborne_time: physics.riding.ground.time_without_wheel_contact,
    };
    let k = &mut skater.skitch;
    k.skitch.track(&k.settings, record, &observations);
    //82D4A378: hands are raw animation globals of parts3/7, arms5/9.
    let mirrored = p.flags_2476 & 4 != 0;
    let raw = raw_parts(skater)?;
    let pose = HandPose {
        hands: [raw[3][3], raw[7][3]],
        arms: [raw[5][3], raw[9][3]],
        animation_to_world: skater.animated_skeleton.roots.animation_to_world,
        world_grab_y: skater.animation_input.extra.world_grab_y,
        world_grab_z: skater.animation_input.extra.world_grab_z,
        mirrored,
    };
    let k = &mut skater.skitch;
    let hands = k.skitch.hands(&k.settings, &pose);
    for (i, hand) in hands.into_iter().enumerate() {
        if let Some(hand) = hand {
            let limb = 2 + i;
            skater.foot_ik.state.external_targets[limb].world_position = hand.world_position;
            skater.foot_ik.state.limbs[limb].external_target_set = true;
            skater.foot_ik.state.limbs[limb].target_blend = hand.blend;
        }
    }
    board_forces(physics, skater, raw[0][3][2], mirrored)?;
    let p = &skater.player_input.processed;
    let k = &mut skater.skitch;
    if let Some(rows) = k.skitch.lean(&k.settings, p.flags_2488 & (1 << 23) != 0) {
        skater.animated_skeleton.board_offset.refresh_orientation(rows);
    }
    k.skitch.release_speed(p.flags_2488 & (1 << 29) != 0);
    k.skitch.brake(skater.animation_input.fields.brake);
    if let Some(descriptor) = k.skitch.request() {
        skater.offboard_grab.request_primary(descriptor);
    }
    Ok(())
}

///82D4AC38: physics-error capture, then pull/friction/steering forces.
fn board_forces(
    physics: &mut GamePhysics,
    skater: &mut SkaterRuntime,
    root_z: f32,
    mirrored: bool,
) -> Result<(), String> {
    let target = skater.animated_skeleton.board_frames.animation_target;
    skater.skeleton_air.capture_physics_error(&physics.board, &target);
    let p = &skater.player_input.processed;
    let t = toolkit(skater)?;
    let k = &mut skater.skitch;
    k.skitch.pull_force_816 = [0.0; 4];
    let airborne = k.skitch.flags_1345 & 0x20 != 0;
    let settings = skater.ground_settings.board();
    let input = skater.ground_settings.input(
        &t,
        p,
        &skater.animation_input,
        &skater.ground.pumping,
        skater.ground.pumping_settings.mode(p.state_variant_index_2528)?.unintentional_scalar,
        &physics.riding,
        &skater.animated_skeleton,
        physics.settings.step.base_truck_transforms,
        GroundInputObservations {
            manual_drag_2724: skater.ground_lifecycle.manual_drag_2724,
            trajectory_state_bits: p.external_physics_1616.flags,
            edge_flags: 0,
            edge_point: [0.0; 4],
        },
    );
    let height =
        ground_correction_math::center_of_mass_height(skater.animated_skeleton.record.com_to_deck_world);
    let tilt = |wobble: &mut speed_wobble::SpeedWobbleState| {
        if airborne {
            return 0.0;
        }
        let tilt = steering::calculate_tilt(settings.steering, input.steering, None, None);
        let mut w = input.speed_wobble;
        w.tilt = tilt;
        w.center_of_mass_height = height;
        speed_wobble::calculate(wobble, settings.speed_wobble, w)
    };
    if k.skitch.phase() == 4 {
        let value = tilt(&mut skater.ground.wobble);
        skater.ground.steering.update(value, settings.steering.tilt_blending, p.flags_2468, p.flags_2472);
        return Ok(());
    }
    let pull = k.skitch.pull(&k.settings, PullInput {
        signed_speed: p.scalar_2612,
        mass: t.total_mass,
        root_z,
        mirrored,
        world_grab_z: skater.animation_input.extra.world_grab_z,
    });
    let mut friction_input = input.slide_friction;
    friction_input.heading_time = k.skitch.phase_timer_948;
    let friction = slide_friction::calculate(settings.slide_friction, &friction_input);
    let steer = k.skitch.steer(&k.settings, t.effective[2]);
    let value = tilt(&mut skater.ground.wobble);
    let anti_flip = anti_flip::calculate(settings.anti_flip, &input.anti_flip);
    skater.ground.steering.update(value, settings.steering.tilt_blending, p.flags_2468, p.flags_2472);
    let f = &skater.animation_input.fields;
    if f.balance != 0.0 && f.spin != 0.0 {
        let target = heading::calculate(settings.heading, &input.heading, &mut skater.ground.heading_previous);
        skater.ground_runtime.apply_angular_target(&mut physics.board, target);
    }
    let mut manual_input = input.manual;
    manual_input.powersliding = false;
    let manual = controller::calculate(
        &mut skater.ground.manual,
        settings.manual,
        settings.manual_mode,
        &manual_input,
        &mut skater.ground_runtime,
    )
    .map_err(|e| format!("Skitch manual: {e:?}"))?;
    skater.ground_runtime.apply_angular_displacement(&mut physics.board, manual.angular_displacement);
    skater.ground_runtime.apply_angular_displacement(&mut physics.board, anti_flip);
    let k = &mut skater.skitch.skitch;
    if k.flags_1345 & 0x40 != 0 && k.phase() != 4 {
        skate_core::physics::deck_angular_correction::apply_axis_displacement(
            &mut physics.board.bodies_mut()[skate_core::physics::board::BodyId::Deck.index()].rates,
            xyz(steer),
        );
    }
    k.pull_force_816 = pull;
    physics.board.forces_mut().append(QueuedPointForce {
        tag: 6,
        force_world: xyz(pull),
        point_body: Vector3::ZERO,
    });
    physics.board.forces_mut().append(QueuedPointForce {
        tag: 1,
        force_world: Vector3::new(friction[0], friction[1], friction[2]),
        point_body: Vector3::new(friction[4], friction[5], friction[6]),
    });
    k.time_992 += f32::from_bits(0x3c88_8889);
    Ok(())
}

///Fill82D4C078.
pub(super) fn fill(
    state: &SkitchState,
    toolkit: Option<&BoardToolkit>,
    physical: &mut skate_core::player::input_phase::PhysicalPlayerInput,
) -> Result<(), String> {
    let board_y = toolkit.ok_or("Skitch Fill requires current BoardToolkit")?.effective[3][1];
    let out = state.skitch.fill(board_y);
    physical.off_board.flag_304 = u8::from(out.grabbing_304);
    physical.animation.scalar_132 = out.animation_132;
    physical.animation.scalar_136 = out.animation_136;
    physical.animation.word_140 = out.animation_140;
    physical.ground.scalar_280 = out.ground_280;
    physical.ground.scalar_284 = out.ground_284;
    physical.ground.scalar_288 = out.ground_288;
    physical.ground.scalar_292 = out.ground_292;
    physical.ground.scalar_308 = out.ground_308;
    physical.state.counter_36 = out.state_36;
    physical.state.skitch_value_40 = out.state_40;
    physical.state.flag_53 = u8::from(out.state_53);
    Ok(())
}

///Skeleton14160+64*part: raw animation globals, before physics-frame mapping.
fn raw_parts(skater: &SkaterRuntime) -> Result<[AnimationPartTransform; 10], String> {
    let globals = &skater.animation.packet.hierarchy;
    let indices = &skater.animated_skeleton.bone_indices;
    let mut out = [[[0.0; 4]; 4]; 10];
    for (part, slot) in out.iter_mut().enumerate() {
        *slot = *globals
            .get(indices[part])
            .ok_or("Skitch requires the raw animation global of each physics part")?;
    }
    Ok(out)
}
fn toolkit(skater: &SkaterRuntime) -> Result<BoardToolkit, String> {
    skater
        .player_input
        .toolkit
        .ok_or_else(|| "Skitch requires current BoardToolkit".into())
}
///Bounds-local coordinates: dot with each row after removing the position.
fn local(frame: &[V; 4], v: V) -> V {
    let d = sub(v, frame[3]);
    [dot(d, frame[0]), dot(d, frame[1]), dot(d, frame[2]), 0.0]
}
fn dot(a: V, b: V) -> f32 {
    a[2].mul_add(b[2], a[1].mul_add(b[1], a[0] * b[0]))
}
fn sub(a: V, b: V) -> V {
    std::array::from_fn(|i| a[i] - b[i])
}
fn madd(a: V, k: f32, b: V) -> V {
    std::array::from_fn(|i| a[i].mul_add(k, b[i]))
}
///vrefp with two Newton refinements.
fn reciprocal(v: f32) -> f32 {
    let mut r = v.recip();
    for _ in 0..2 {
        r = r.mul_add((-r).mul_add(v, 1.0), r);
    }
    r
}
fn xyz(v: V) -> Vector3 {
    Vector3::new(v[0], v[1], v[2])
}
