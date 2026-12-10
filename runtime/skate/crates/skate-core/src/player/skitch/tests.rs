//! Synthetic geometry and tuning only; no retail-derived values.
use super::*;
use crate::player::offboard::grab_scene::{Descriptor, Geometry, RecordInput};
use std::sync::Arc;

fn flat(y: f32) -> PointGraph<8> {
    PointGraph { x: [0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0], y: [y; 8] }
}
fn settings() -> Settings {
    Settings {
        enter_delay_cc25: 0.25,
        reach_margin_6027: 0.3,
        moving_speed_1f85: 2.0,
        speed_filter_1ea5: 0.2,
        fast_speed_30da: 30.0,
        excess_speed_466f: flat(100.0),
        speed_limit_7fa1: flat(4.0),
        stick_force_e496: 8.0,
        relative_bias_6c62: 0.0,
        reach_delay_81a1: 0.25,
        overrun_time_08fe: 0.3,
        reach_cancel_d60a: 0.25,
        reach_cooldown_44ee: 0.25,
        reach_release_ba19: 0.25,
        reach_exit_f5f9: 0.25,
        reach_extra_aed1: 0.5,
        overrun_speed_007c: 40.0,
        settle_speed_1f5f: 0.03,
        settle_distance_4cc8: 0.05,
        chase_distance_8fef: 0.3,
        chase_time_cfbb: 1.5,
        hand_gain_ff6b: 0.5,
        hand_step_ea88: 0.05,
        release_left_low_e2dc: -50.0,
        release_right_low_c6c3: -30.0,
        release_left_high_11b7: 30.0,
        release_right_high_c505: 50.0,
        arm_reach_eff7: 0.6,
        arm_radius_2c75: 0.8,
        grab_offset_858d: [0.0, -0.05, 0.02, 0.0],
        pull_graph_00a1: flat(1.0),
        pull_bias_b7a8: 0.05,
        pull_bias_reach_95d9: 0.05,
        pull_damping_71a8: 0.1,
        turn_rate_0b19: 90.0,
        turn_time_3f79: flat(1.0),
        heading_adjust_vs_speed: flat(1.0),
        turn_settle_1ff7: flat(1.0),
        lean_30fd: flat(5.0),
        exit_cooldown_6595: 0.25,
        release_inner_58b6: -1.0,
        release_outer_8524: 1.0,
        wheel_gap_40aa: 0.2,
        wheel_gap_short_f178: 0.1,
        airborne_time_03a5: 0.2,
        detect_extents_978b: [0.5, 0.5, 1.5, 0.0],
        detect_offset_8e3c: [0.0, 0.8, 0.0, 0.0],
        detect_distance_bf43: 0.5,
        detect_time_424a: 0.2,
    }
}
///A 2 m bar across +x at height 1, z = `z`, moving with the record frame.
fn record(z: f32) -> Record {
    let geometry = Arc::new(Geometry {
        id: 7,
        points: vec![[-1.0, 0.0, 0.0, 0.0], [0.0, 0.0, 0.0, 0.0], [1.0, 0.0, 0.0, 0.0]],
        approach_vectors: vec![[0.0, 0.0, -1.0, 0.0]],
        word_60: 0,
    });
    Record::from_geometry(RecordInput {
        descriptor: Descriptor { kind: 1, id: 0x8000_0005 },
        geometry,
        frame: [[1.0, 0.0, 0.0, 0.0], [0.0, 1.0, 0.0, 0.0], [0.0, 0.0, 1.0, 0.0], [0.0, 1.0, z, 0.0]],
        object_vector_128: [0.0, 0.0, 5.0, 0.0],
        assembly: None,
        word_272: 0,
    })
    .unwrap()
}
fn observations(board_z: f32) -> Observations {
    Observations {
        effective_x: [1.0, 0.0, 0.0, 0.0],
        effective_z: [0.0, 0.0, 1.0, 0.0],
        board: [0.1, 0.0, board_z, 0.0],
        normal: [0.0, 1.0, 0.0, 0.0],
        turn: 0.0,
        spin: 0.0,
        wheel_gap: 0.0,
        airborne_time: 0.0,
    }
}

#[test]
fn point_at_distance_walks_local_points_and_respects_reverse() {
    let r = record(3.0);
    assert_eq!(math::at_distance(&r, -5.0), [-1.0, 1.0, 3.0, 0.0]);
    assert_eq!(math::at_distance(&r, 5.0), [1.0, 1.0, 3.0, 0.0]);
    let p = math::at_distance(&r, 0.5);
    assert!((p[0] - 0.5).abs() < 1e-5 && p[2] == 3.0);
    let mut reversed = r.clone();
    reversed.0[50] ^= 0x2000_0000;
    let p = math::at_distance(&reversed, 0.5);
    assert!((p[0] + 0.5).abs() < 1e-5);
}

#[test]
fn held_line_settles_into_phase_one_and_latches_grab() {
    let s = settings();
    let mut k = Skitch::default();
    k.enter(&s, record(3.0));
    assert_eq!((k.kind_1312, k.id_1316), (1, 0x8000_0005));
    let mut z = 3.0 - 1.2;
    for tick in 0..30 {
        z += 5.0 / 60.0;
        k.begin(true);
        k.track(&s, record(3.0 + 5.0 * (tick + 1) as f32 / 60.0), &observations(z));
        k.steer(&s, [0.0, 0.0, 1.0, 0.0]);
        assert!(k.exit(&s, true, 70.0).iter().all(Option::is_none));
        k.finish();
    }
    assert_eq!(k.phase(), 1);
    assert!(k.flags_1345 & 0x80 == 0);
    assert!((k.half_length_928 - 1.0).abs() < 1e-5);
    assert!((k.along_836 - 0.1).abs() < 1e-3);
    //Board trails the bar along +z: the pull points forward.
    assert!(k.pull_direction_784[2] > 0.99);
    let fill = k.fill(0.0);
    assert!(fill.grabbing_304);
    assert_eq!((fill.state_36, fill.state_40), (1, 0x8000_0005));
    let pull = k.pull(&s, PullInput { signed_speed: 5.0, mass: 70.0, root_z: 0.0,
        mirrored: false, world_grab_z: 0.0 });
    assert!(math::length(pull) <= 500.0 + 1e-3);
}

#[test]
fn losing_the_record_releases_after_three_updates() {
    let s = settings();
    let mut k = Skitch::default();
    k.enter(&s, record(3.0));
    k.begin(true);
    k.track(&s, record(3.0), &observations(1.8));
    k.finish();
    for _ in 0..4 {
        k.begin(false);
        k.exit(&s, false, 70.0);
        k.finish();
    }
    assert_eq!(k.phase(), 4);
    assert!(k.flags_1344 & 0x10 != 0);
    assert!(!k.fill(0.0).grabbing_304);
}

#[test]
fn stick_selection_prefers_the_larger_same_side_input() {
    let s = settings();
    let mut k = Skitch::default();
    k.enter(&s, record(3.0));
    let mut o = observations(1.8);
    o.turn = 0.3;
    o.spin = 0.7;
    k.begin(true);
    k.track(&s, record(3.0), &o);
    assert_eq!(k.stick_924, 0.7);
    o.spin = -0.9;
    k.track(&s, record(3.0), &o);
    assert_eq!(k.stick_924, 0.3);
}

#[test]
fn lean_rows_follow_the_native_layout() {
    let s = settings();
    let mut k = Skitch::default();
    k.angle_940 = 1.0;
    let mut rows = None;
    for _ in 0..20 {
        rows = k.lean(&s, false).or(rows);
    }
    let rows = rows.expect("lean beyond two degrees");
    let (sin, cos) = crate::trigonometry::sin_cos(k.lean_944);
    assert_eq!(rows[0], [cos, 0.0, -sin, cos]);
    assert_eq!(rows[2], [sin, 0.0, cos, sin]);
    assert_eq!(k.lean(&s, true).is_some(), k.lean_944.abs() > 2.0 * 0.0174533);
}
