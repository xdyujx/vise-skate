//! Skitching state 104 (TU3 vtable 82327398): the skater holds a moving
//! object's grab spline. This owns the native Skitch state fields and the
//! pure calculations of Update82D477C0; the host supplies observations and
//! performs board forces, IK writes and record requests.
mod math;
#[cfg(test)]
mod tests;
use crate::player::offboard::grab_scene::{Descriptor, Record};
use crate::point_graph::PointGraph;
use math::*;

pub type V = [f32; 4];
pub type Frame = [V; 4];
const IDENTITY: Frame = [
    [1.0, 0.0, 0.0, 0.0],
    [0.0, 1.0, 0.0, 0.0],
    [0.0, 0.0, 1.0, 0.0],
    [0.0, 0.0, 0.0, 0.0],
];

///physics_state_skitching/default, by the hashes the native code reads.
#[derive(Clone, Debug)]
pub struct Settings {
    pub enter_delay_cc25: f32,
    pub reach_margin_6027: f32,
    pub moving_speed_1f85: f32,
    pub speed_filter_1ea5: f32,
    pub fast_speed_30da: f32,
    pub excess_speed_466f: PointGraph<8>,
    pub speed_limit_7fa1: PointGraph<8>,
    pub stick_force_e496: f32,
    pub relative_bias_6c62: f32,
    pub reach_delay_81a1: f32,
    pub overrun_time_08fe: f32,
    pub reach_cancel_d60a: f32,
    pub reach_cooldown_44ee: f32,
    pub reach_release_ba19: f32,
    pub reach_exit_f5f9: f32,
    pub reach_extra_aed1: f32,
    pub overrun_speed_007c: f32,
    pub settle_speed_1f5f: f32,
    pub settle_distance_4cc8: f32,
    pub chase_distance_8fef: f32,
    pub chase_time_cfbb: f32,
    pub hand_gain_ff6b: f32,
    pub hand_step_ea88: f32,
    pub release_left_low_e2dc: f32,
    pub release_right_low_c6c3: f32,
    pub release_left_high_11b7: f32,
    pub release_right_high_c505: f32,
    pub arm_reach_eff7: f32,
    pub arm_radius_2c75: f32,
    pub grab_offset_858d: V,
    pub pull_graph_00a1: PointGraph<8>,
    pub pull_bias_b7a8: f32,
    pub pull_bias_reach_95d9: f32,
    pub pull_damping_71a8: f32,
    pub turn_rate_0b19: f32,
    pub turn_time_3f79: PointGraph<8>,
    pub heading_adjust_vs_speed: PointGraph<8>,
    pub turn_settle_1ff7: PointGraph<8>,
    pub lean_30fd: PointGraph<8>,
    pub exit_cooldown_6595: f32,
    pub release_inner_58b6: f32,
    pub release_outer_8524: f32,
    pub wheel_gap_40aa: f32,
    pub wheel_gap_short_f178: f32,
    pub airborne_time_03a5: f32,
    ///Ground detection82D39BB8/82D39D98.
    pub detect_extents_978b: V,
    pub detect_offset_8e3c: V,
    pub detect_distance_bf43: f32,
    pub detect_time_424a: f32,
}

///Per-update observations (ProcessedPhysIn and board body).
#[derive(Clone, Copy, Debug)]
pub struct Observations {
    ///Processed+128 and +160: effective transform row0/row2.
    pub effective_x: V,
    pub effective_z: V,
    ///Processed+176 effective board position.
    pub board: V,
    ///Processed+464 ground normal.
    pub normal: V,
    ///Processed+2676 turn and +2672 spin.
    pub turn: f32,
    pub spin: f32,
    ///Body856 wheel-line minimum distance and Body7692 time without contact.
    pub wheel_gap: f32,
    pub airborne_time: f32,
}

///Hand IK inputs82D4A378: raw animation globals (positions) of parts
///3/7 (hands) and 5/9 (arms), animation-to-world, and world grab y/z.
#[derive(Clone, Copy, Debug)]
pub struct HandPose {
    pub hands: [V; 2],
    pub arms: [V; 2],
    pub animation_to_world: Frame,
    pub world_grab_y: f32,
    pub world_grab_z: f32,
    pub mirrored: bool,
}
///82BD9728/82BD97D0 FootIk external target for limb 2+i.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct HandTarget {
    pub world_position: V,
    pub blend: f32,
}

///Native state fields; names carry the TU3 offsets.
#[derive(Clone, Debug)]
pub struct Skitch {
    ///S.64/128/192: line frames two updates ago, previous and current.
    pub frames: [Frame; 3],
    pub relative_256: Frame,
    pub relative_320: Frame,
    pub relative_384: Frame,
    pub relative_448: Frame,
    pub grab_frame_528: Frame,
    pub board_592: V,
    pub grab_offset_608: V,
    pub grab_direction_624: V,
    pub projection_640: V,
    pub lateral_direction_656: V,
    pub line_offset_672: V,
    pub line_lateral_688: V,
    ///704 right (part9 side), 720 left.
    pub hand_points_704_720: [V; 2],
    pub target_736: V,
    pub line_velocity_752: V,
    pub lateral_velocity_768: V,
    pub pull_direction_784: V,
    pub normal_800: V,
    pub pull_force_816: V,
    pub speed_832: f32,
    pub along_836: f32,
    pub along_velocity_840: f32,
    pub relative_velocity_844: f32,
    pub line_lateral_848: f32,
    pub lateral_852: f32,
    pub lateral_velocity_856: f32,
    pub grab_distance_860: f32,
    pub target_864: f32,
    pub line_speed_868: f32,
    ///876 stick, 880 excess, 884 spring, 888 sum, 892 velocity, 896 step.
    pub dynamics_876_896: [f32; 6],
    pub latched_900: f32,
    pub hand_target_904: f32,
    pub hand_908: f32,
    pub hand_step_912: f32,
    pub arm_distances_916_920: [f32; 2],
    pub stick_924: f32,
    pub half_length_928: f32,
    pub limit_932: f32,
    pub normalized_936: f32,
    pub angle_940: f32,
    pub lean_944: f32,
    pub phase_timer_948: f32,
    pub pull_angle_952: f32,
    pub absorb_956: f32,
    pub overrun_timer_960: f32,
    pub idle_timer_964: f32,
    pub hand_blends_968_972: [f32; 2],
    pub hand_blend_targets_976_980: [f32; 2],
    pub hand_flags_984: u32,
    pub hand_height_988: f32,
    pub time_992: f32,
    pub release_speed_996: f32,
    pub fast_1000: i32,
    pub flag_1004: i32,
    pub exit_cooldown_1016: f32,
    pub timer_1020: f32,
    ///S+1024 copy of the published grab record (ProcessedPhysIn+1888).
    pub record_1024: Option<Record>,
    pub kind_1312: u32,
    pub id_1316: u32,
    pub release_counter_1320: i32,
    pub phase_1324: i32,
    ///1328 left, 1332 right hand released.
    pub released_1328_1332: [i32; 2],
    pub last_released_1336_1340: [i32; 2],
    pub flags_1344: u8,
    pub flags_1345: u8,
}
impl Default for Skitch {
    fn default() -> Self {
        Self {
            frames: [IDENTITY; 3],
            relative_256: IDENTITY,
            relative_320: IDENTITY,
            relative_384: IDENTITY,
            relative_448: IDENTITY,
            grab_frame_528: IDENTITY,
            board_592: [0.0; 4],
            grab_offset_608: [0.0; 4],
            grab_direction_624: [0.0; 4],
            projection_640: [0.0; 4],
            lateral_direction_656: [0.0; 4],
            line_offset_672: [0.0; 4],
            line_lateral_688: [0.0; 4],
            hand_points_704_720: [[0.0; 4]; 2],
            target_736: [0.0; 4],
            line_velocity_752: [0.0; 4],
            lateral_velocity_768: [0.0; 4],
            pull_direction_784: [0.0; 4],
            normal_800: [0.0; 4],
            pull_force_816: [0.0; 4],
            speed_832: 0.0,
            along_836: 0.0,
            along_velocity_840: 0.0,
            relative_velocity_844: 0.0,
            line_lateral_848: 0.0,
            lateral_852: 0.0,
            lateral_velocity_856: 0.0,
            grab_distance_860: 0.0,
            target_864: 0.0,
            line_speed_868: 0.0,
            dynamics_876_896: [0.0; 6],
            latched_900: 0.0,
            hand_target_904: 0.0,
            hand_908: 0.0,
            hand_step_912: 0.0,
            arm_distances_916_920: [0.0; 2],
            stick_924: 0.0,
            half_length_928: 0.0,
            limit_932: 0.0,
            normalized_936: 0.0,
            angle_940: 0.0,
            lean_944: 0.0,
            phase_timer_948: 0.0,
            pull_angle_952: 0.0,
            absorb_956: 0.0,
            overrun_timer_960: 0.0,
            idle_timer_964: 0.0,
            hand_blends_968_972: [0.0; 2],
            hand_blend_targets_976_980: [0.0; 2],
            hand_flags_984: 0,
            hand_height_988: 0.0,
            time_992: 0.0,
            release_speed_996: 0.0,
            fast_1000: 0,
            flag_1004: 0,
            exit_cooldown_1016: 0.0,
            timer_1020: 0.0,
            record_1024: None,
            kind_1312: 0,
            id_1316: 0,
            release_counter_1320: 0,
            phase_1324: 0,
            released_1328_1332: [1; 2],
            last_released_1336_1340: [1; 2],
            flags_1344: 0,
            flags_1345: 0,
        }
    }
}

///Output block of Fill82D4C078 (other than the off-board latch).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Fill {
    ///Off-board +304 latch: held and not exiting.
    pub grabbing_304: bool,
    pub animation_132: f32,
    pub animation_136: f32,
    pub animation_140: u32,
    pub ground_280: f32,
    pub ground_284: f32,
    pub ground_288: f32,
    pub ground_292: f32,
    pub ground_308: f32,
    pub state_36: u32,
    pub state_40: u32,
    pub state_53: bool,
}

impl Skitch {
    ///Init82D47318.
    pub fn init(&mut self, s: &Settings) {
        let flags_1344 = self.flags_1344 & 0x04;
        let flags_1345 = (self.flags_1345 & 0x87) | 0x80;
        let record = self.record_1024.take();
        let (kind, id) = (self.kind_1312, self.id_1316);
        *self = Self::default();
        self.record_1024 = record;
        self.kind_1312 = kind;
        self.id_1316 = id;
        self.flags_1344 = flags_1344;
        self.flags_1345 = flags_1345;
        self.timer_1020 = s.enter_delay_cc25;
    }
    ///Enter82D47278 (board animation disable is the host's).
    pub fn enter(&mut self, s: &Settings, record: Record) {
        self.init(s);
        let descriptor = record.descriptor();
        self.record_1024 = Some(record);
        self.flags_1344 &= !0x10;
        self.kind_1312 = descriptor.kind;
        self.id_1316 = descriptor.id;
    }
    pub fn held(&self) -> bool {
        self.flags_1344 & 0x80 != 0
    }
    pub fn phase(&self) -> i32 {
        self.phase_1324
    }
    ///Update82D477C0 first step: 1344 bit7 = ProcessedPhysIn+2480 bit22.
    pub fn begin(&mut self, record_ready: bool) {
        self.flags_1344 = (self.flags_1344 & 0x7f) | if record_ready { 0x80 } else { 0 };
    }
    ///Descriptor re-requested at the end of a held update (S.1212/1216).
    pub fn request(&self) -> Option<Descriptor> {
        self.record_1024.as_ref().map(Record::descriptor)
    }

    ///The held part of Update82D477C0 through 82D49AB8: record copy, wheel
    ///gap82D47FC0, stick, normal, line frame, phase, dynamics, per-phase.
    pub fn track(&mut self, s: &Settings, record: Record, o: &Observations) {
        self.record_1024 = Some(record);
        let airborne = o.wheel_gap > s.wheel_gap_40aa
            || (o.wheel_gap > s.wheel_gap_short_f178 && o.airborne_time > s.airborne_time_03a5);
        self.set_1345(0x20, airborne);
        self.stick_924 = o.turn;
        let opposed = o.turn != 0.0 && o.spin != 0.0 && (o.turn > 0.0) != (o.spin > 0.0);
        if !opposed {
            let side = if o.turn > 0.0 { 1.0 } else { -1.0 };
            let a = side * o.turn;
            let b = side * o.spin;
            self.stick_924 = if a - b >= 0.0 { a } else { b } * side;
        }
        self.normal_800 = o.normal;
        self.line_frame(s, o);
        self.update_phase(s);
        self.dynamics(s, o);
        self.phase_targets(s);
    }

    fn set_1345(&mut self, bit: u8, value: bool) {
        self.flags_1345 = (self.flags_1345 & !bit) | if value { bit } else { 0 };
    }
    fn record(&self) -> &Record {
        self.record_1024.as_ref().expect("Skitch tracking requires its copied record")
    }

    ///82D48148: line frame history, along/lateral measurements, grab offset.
    fn line_frame(&mut self, s: &Settings, o: &Observations) {
        let record = self.record_1024.as_mut().expect("Skitch line requires its record");
        if dot(o.effective_x, record.vector(112)) < 0.0 {
            let [a, b] = record.endpoints();
            record.set_vector(64, b);
            record.set_vector(80, a);
            record.set_vector(112, scale(record.vector(112), -1.0));
            record.0[50] ^= 0x2000_0000; //byte200 bit5.
        }
        self.half_length_928 = record.scalar(180);
        self.limit_932 = self.half_length_928 + s.reach_margin_6027;
        let [a, b] = record.endpoints();
        let direction = record.vector(112);
        let n = self.normal_800;
        self.frames[0] = self.frames[1];
        self.frames[1] = self.frames[2];
        let side = cross(direction, n);
        let side_length = length(side);
        let side = if side_length > f32::from_bits(0x358637bd) {
            scale(side, side_length.recip())
        } else {
            [0.0; 4]
        };
        self.frames[2] = [direction, n, side, scale(add(a, b), 0.5)];
        if self.flags_1345 & 0x80 != 0 {
            self.frames[0] = self.frames[2];
            self.frames[1] = self.frames[2];
        }
        self.relative_256 = relative(&self.frames[1], &self.frames[2]);
        self.relative_320 = relative(&self.frames[2], &self.frames[1]);
        self.relative_384 = relative(&self.frames[2], &self.frames[2]);
        self.relative_448 = self.relative_256;
        self.board_592 = o.board;
        let previous = self.frames[1];
        let along = dot(previous[0], sub(o.board, previous[3]));
        self.along_velocity_840 = (along - self.along_836) * RATE;
        self.along_836 = along;
        let projection = line_point(&previous, along);
        self.projection_640 = sub(projection, o.board);
        let line = if self.along_836.abs() < self.half_length_928 {
            point(&self.relative_320, at_distance(self.record(), self.along_836))
        } else {
            projection
        };
        self.line_offset_672 = sub(line, projection);
        self.relative_velocity_844 = self.along_velocity_840 - self.dynamics_876_896[4];
        self.line_velocity_752 = scale(
            sub(
                line_point(&self.frames[1], self.along_836),
                line_point(&self.frames[0], self.along_836),
            ),
            reciprocal(STEP),
        );
        let lateral = reject(self.projection_640, n);
        self.lateral_direction_656 = normalize(lateral);
        let offset = reject(self.line_offset_672, n);
        self.line_lateral_848 = length(offset);
        if dot(offset, self.frames[1][2]) < 0.0 {
            self.line_lateral_848 = -self.line_lateral_848;
        }
        self.line_lateral_688 = scale(offset, reciprocal(self.line_lateral_848));
        let lateral = length(lateral);
        self.lateral_velocity_856 = (lateral - self.lateral_852) * RATE;
        self.lateral_852 = lateral;
        self.lateral_velocity_768 = scale(
            self.lateral_direction_656,
            dot(self.line_velocity_752, self.lateral_direction_656),
        );
        self.speed_832 = length(self.lateral_velocity_768);
        if self.flags_1345 & 0x80 != 0 {
            self.lateral_velocity_856 = 0.0;
        }
        let mut grab = self.frames[1];
        grab[3] = madd(grab[2], 0.5, grab[3]);
        self.grab_frame_528 = grab;
        self.grab_offset_608 = sub(line_point(&grab, self.along_836), o.board);
        let offset = reject(self.grab_offset_608, n);
        self.grab_direction_624 = normalize(offset);
        self.grab_distance_860 = length(offset);
        self.set_1345(0x40, self.speed_832 >= s.moving_speed_1f85);
    }

    ///82D4C180: stick pushes back toward the middle of the line.
    fn inward(&self) -> bool {
        self.stick_924.abs() > 0.01 && (self.stick_924 > 0.0) == (self.along_836 < 0.0)
    }
    ///82D4C1F0: stick pushes past the end the skater is on.
    fn outward(&self) -> bool {
        self.stick_924.abs() > 0.5 && (self.stick_924 > 0.0) == (self.along_836 > 0.0)
    }
    ///82D471A8: just past an end, within the reach margin.
    fn overhanging(&self, s: &Settings) -> bool {
        self.along_836.abs() > self.half_length_928
            && self.along_836.abs() <= self.half_length_928 + s.reach_margin_6027
    }
    fn inside(&self) -> bool {
        self.along_836.abs() <= self.half_length_928
    }

    ///82D49580 phase machine.
    fn update_phase(&mut self, s: &Settings) {
        match self.phase_1324 {
            0 => {
                self.flags_1344 &= !0x60;
                if !(self.phase_timer_948 > s.enter_delay_cc25
                    || self.released_1328_1332[0] == 0
                    || self.released_1328_1332[1] == 0)
                {
                    return;
                }
                self.hand_908 = self.along_836;
                self.target_864 = self.along_836;
                self.phase_timer_948 = 0.0;
                self.phase_1324 = if self.inside() { 1 } else { 2 };
                self.flags_1344 |= 8;
            }
            1 => {
                self.flags_1344 = (self.flags_1344 & !0x60) | 0x40;
                if self.inside() || self.inward() {
                    return;
                }
                self.phase_1324 = 2;
                self.flags_1344 |= 8;
                self.phase_timer_948 = 0.0;
            }
            2 => {
                self.flags_1344 = (self.flags_1344 & !0x60) | 0x20;
                if self.phase_timer_948 <= s.reach_delay_81a1 {
                    return;
                }
                let against = self.fast_1000 != 0
                    && self.along_836 != 0.0
                    && (self.fast_1000 > 0) != (self.along_836 > 0.0);
                if self.overhanging(s) && self.outward() && !against {
                    self.phase_1324 = 3;
                    self.flags_1344 |= 8;
                    self.phase_timer_948 = 0.0;
                } else if self.inside() || self.inward() {
                    self.phase_1324 = 1;
                    self.flags_1344 |= 8;
                    self.phase_timer_948 = 0.0;
                } else if self.overrun_timer_960 > s.overrun_time_08fe {
                    self.flags_1344 = (self.flags_1344 & 0x97) | 8;
                    self.phase_1324 = 4;
                    self.phase_timer_948 = 0.0;
                }
                if self.phase_1324 != 2 {
                    self.overrun_timer_960 = 0.0;
                    self.flags_1344 &= !3;
                }
            }
            3 => {
                self.flags_1344 = (self.flags_1344 & !0x60) | 0x20;
                if self.phase_timer_948 < s.reach_cancel_d60a && !self.outward() {
                    self.phase_1324 = 2;
                    self.flags_1344 |= 8;
                    self.phase_timer_948 = 0.0;
                    self.timer_1020 = s.reach_cooldown_44ee;
                }
                if self.phase_1324 != 3 {
                    self.flags_1344 &= !3;
                }
                if self.phase_timer_948 > s.reach_release_ba19 {
                    self.exit_cooldown_1016 = s.reach_exit_f5f9;
                    self.phase_1324 = 4;
                }
            }
            _ => {}
        }
    }

    ///82D4BC58: wrapped angle from the effective forward to the grab direction.
    fn grab_angle(&self, o: &Observations) -> f32 {
        wrap(signed_angle(o.effective_z, self.grab_direction_624, self.normal_800))
    }

    ///82D48C98 along-line dynamics: target, filtered line speed, stick and
    ///spring forces, clamped velocity and integration of the target.
    fn dynamics(&mut self, s: &Settings, o: &Observations) {
        let stick = if self.stick_924.abs() > 0.01 { self.stick_924 } else { 0.0 };
        let direction = if stick > 0.0 { 1.0 } else if stick >= 0.0 { 0.0 } else { -1.0 };
        if self.flags_1345 & 0x80 != 0 || self.flags_1345 & 0x40 == 0 {
            let angle = self.grab_angle(o);
            let reach = clamp(self.grab_distance_860, 0.001, 1e9);
            let tangent =
                crate::player::offboard::contact_toolkit::analyzer_math::tangent(-angle);
            self.target_864 =
                clamp(tangent.mul_add(reach, self.along_836), -self.limit_932, self.limit_932);
        }
        let mut speed = 7200.0
            * dot(
                sub(
                    line_point(&self.frames[1], self.along_836),
                    line_point(&self.frames[0], self.along_836),
                ),
                self.frames[1][0],
            );
        let k = s.speed_filter_1ea5;
        self.fast_1000 = 0;
        self.line_speed_868 = (1.0 - k) * self.line_speed_868 + k * speed;
        if self.line_speed_868.abs() > s.fast_speed_30da {
            self.fast_1000 = if self.line_speed_868 > 0.0 { 1 } else { -1 };
        }
        let speed_sign = sign(self.line_speed_868);
        let magnitude = self.line_speed_868 * speed_sign;
        self.dynamics_876_896[1] =
            -((magnitude - s.excess_speed_466f.evaluate(magnitude)).max(0.0) * speed_sign);
        let steering = self.stick_924.abs() > 0.01 || self.fast_1000 != 0;
        let latched = !steering && self.flags_1344 & 2 != 0;
        if !latched {
            self.flags_1344 &= !3;
        }
        if matches!(self.phase_1324, 0 | 4) || self.flags_1345 & 0x40 == 0 {
            self.dynamics_876_896[0] = 0.0;
            self.line_speed_868 *= 1.0 - k;
            for v in &mut self.dynamics_876_896[1..] {
                *v = 0.0;
            }
            return;
        }
        if self.flags_1344 & 3 == 3 {
            self.dynamics_876_896[0] = 0.0;
            self.target_864 = self.latched_900;
            self.line_speed_868 = (1.0 - k) * self.line_speed_868 + k * speed;
            for v in &mut self.dynamics_876_896[1..] {
                *v = 0.0;
            }
            return;
        }
        let opposed = self.fast_1000 != 0
            && stick != 0.0
            && self.line_speed_868 != 0.0
            && (stick > 0.0) != (self.line_speed_868 > 0.0);
        speed = if self.stick_924.abs() > 0.01 {
            let at = if opposed { self.line_speed_868.abs() } else { 0.0 };
            (s.speed_limit_7fa1.evaluate(at) * stick).abs()
        } else {
            0.0
        };
        let force = s.stick_force_e496;
        let d = &mut self.dynamics_876_896;
        d[0] = force * direction;
        let moving = self.line_speed_868 + d[1];
        d[2] = 0.0;
        if !steering {
            let spring = if self.flags_1344 & 2 != 0 {
                clamp((self.latched_900 - self.along_836) * RATE, -force, force)
            } else {
                0.0
            };
            d[2] = clamp((spring - moving.mul_add(STEP, d[4])) * RATE, -force, force);
        }
        if d[0] != 0.0 && d[2] != 0.0 && (d[0] > 0.0) == (d[2] > 0.0) {
            let reduced = d[0] - d[2];
            //Native tests |876| (always nonzero here), not its sign.
            d[0] = if d[0].abs() > 0.0 { reduced.max(0.0) } else { reduced.min(0.0) };
        }
        d[3] = ((d[2] + self.line_speed_868) + d[1]) + d[0];
        let mut high = if latched { s.speed_limit_7fa1.evaluate(0.0) } else { speed };
        let mut low = -high;
        if self.fast_1000 == 1 {
            high = f32::MAX;
        }
        if self.fast_1000 == -1 {
            low = -f32::MAX;
        }
        let velocity = clamp(d[3].mul_add(STEP, d[4]), low, high);
        let a = clamp(self.speed_832, 0.01, 1e9);
        let b = clamp(self.grab_distance_860, 0.01, 1e9);
        let c = clamp(self.speed_832, 0.0, 1e9);
        let (inverse_a, inverse_b) = (1.0 / a, 1.0 / b);
        d[4] = (((velocity * inverse_a) * b) * inverse_b) * c;
        if !steering && !latched {
            self.flag_1004 = 1;
            return;
        }
        let relative = (-self.relative_velocity_844).mul_add(s.relative_bias_6c62, d[4]);
        let next = if self.fast_1000 != 0 {
            self.flag_1004 = 1;
            relative.mul_add(STEP, self.target_864)
        } else {
            self.flag_1004 = 0;
            (inverse_a * relative).mul_add(b, self.along_836)
        };
        let next = clamp(next, -self.limit_932, self.limit_932);
        let d = &mut self.dynamics_876_896;
        d[5] = ((next - self.along_836) * inverse_b) * c;
        let target = (d[5] * inverse_a).mul_add(b, self.along_836);
        let to_latched = self.latched_900 - self.target_864;
        let past = target - self.latched_900;
        if latched && to_latched != 0.0 && past != 0.0 && (to_latched > 0.0) == (past > 0.0) {
            self.target_864 = self.latched_900;
            self.flags_1344 |= 1;
            return;
        }
        self.target_864 = target;
    }

    ///82D49AB8 per-phase targets, hand target smoothing and timers.
    fn phase_targets(&mut self, s: &Settings) {
        match self.phase_1324 {
            0 => {
                self.hand_target_904 =
                    clamp(self.target_864, -self.half_length_928, self.half_length_928);
            }
            1 => self.released_1328_1332 = [0, 0],
            2 | 3 => {
                let reach = if self.phase_1324 == 2 {
                    self.limit_932
                } else {
                    self.half_length_928 + s.reach_extra_aed1
                };
                let target = if self.along_836 > 0.0 { reach } else { -reach };
                if self.flags_1344 & 2 == 0 {
                    self.latched_900 = target;
                    self.flags_1344 = (self.flags_1344 & 0xfc) | 2;
                }
                if self.flags_1344 & 1 != 0 {
                    self.target_864 = target;
                }
                if self.phase_1324 == 2 {
                    let running = self.line_speed_868 != 0.0
                        && self.along_836 != 0.0
                        && (self.line_speed_868 > 0.0) == (self.along_836 > 0.0)
                        && self.line_speed_868.abs() > s.overrun_speed_007c;
                    if running {
                        self.overrun_timer_960 += STEP;
                    } else {
                        self.overrun_timer_960 = 0.0;
                    }
                    self.released_1328_1332 =
                        if self.along_836 > 0.0 { [1, 0] } else { [0, 1] };
                } else {
                    self.released_1328_1332 = [1, 1];
                }
            }
            _ => {}
        }
        self.hand_target(s);
        self.normalized_936 = clamp(self.along_836 / self.half_length_928, -1.0, 1.0);
        if self.timer_1020 > 0.0 {
            self.timer_1020 -= STEP;
        }
        self.phase_timer_948 += STEP;
    }

    ///82D49D70 hand target and hand position smoothing.
    fn hand_target(&mut self, s: &Settings) {
        if self.flags_1344 & 8 != 0 {
            let stick = if self.stick_924.abs() > 0.01 { self.stick_924 } else { 0.0 };
            let mut target = clamp(self.along_836, -self.limit_932, self.limit_932);
            if (stick > 0.5 && target < self.hand_target_904)
                || (stick < -0.5 && target > self.hand_target_904)
            {
                target = self.hand_target_904;
            }
            self.hand_target_904 = target;
            if self.along_velocity_840.abs() < s.settle_speed_1f5f
                && (self.along_836 - self.hand_908).abs() < s.settle_distance_4cc8
            {
                self.flags_1344 &= !8;
            }
            self.idle_timer_964 = 0.0;
        } else {
            self.idle_timer_964 += STEP;
            if (self.along_836 - self.hand_908).abs() > s.chase_distance_8fef
                || self.idle_timer_964 > s.chase_time_cfbb
            {
                self.flags_1344 |= 8;
            }
        }
        self.hand_step_912 = clamp(
            (self.hand_target_904 - self.hand_908) * s.hand_gain_ff6b,
            self.hand_step_912 - s.hand_step_ea88,
            self.hand_step_912 + s.hand_step_ea88,
        );
        self.hand_908 += self.hand_step_912;
    }

    ///82D4A378: hand release flags, hand height, arm reach and the two
    ///FootIk external hand targets (82BD9728 left / 82BD97D0 right).
    pub fn hands(&mut self, s: &Settings, pose: &HandPose) -> [Option<HandTarget>; 2] {
        let degrees = self.angle_940 * f32::from_bits(0x4265_2ee1);
        if self.phase_1324 == 0 {
            self.released_1328_1332 = [0, 0];
        }
        if degrees > s.release_left_high_11b7 || !(degrees >= s.release_left_low_e2dc) {
            self.released_1328_1332[0] = 1;
        }
        if degrees > s.release_right_high_c505 || !(degrees >= s.release_right_low_c6c3) {
            self.released_1328_1332[1] = 1;
        }
        let a2w = pose.animation_to_world;
        let hand_point = at_distance(self.record(), self.hand_908);
        let hand_point = point(&self.relative_384, hand_point);
        let grab = point(&a2w, [0.0, pose.world_grab_y, pose.world_grab_z, 0.0]);
        let height = (grab[1] - hand_point[1]) * 0.1 + self.hand_height_988;
        self.hand_height_988 = height.max(0.0).min(0.8);
        let offset = add([0.0, pose.world_grab_y, pose.world_grab_z, 0.0], s.grab_offset_858d);
        let mut hands = pose.hands;
        if pose.mirrored {
            for h in &mut hands {
                h[0] = -h[0];
                h[2] = -h[2];
            }
        }
        let limit = self.half_length_928;
        let along = hands.map(|h| clamp(self.hand_908 + sub(h, offset)[0], -limit, limit));
        let points = along.map(|d| point(&self.relative_384, at_distance(self.record(), d)));
        let carry = compose(&self.relative_448, &a2w);
        let reach = s.arm_reach_eff7 + s.arm_radius_2c75;
        for i in 0..2 {
            let arm = point(&carry, pose.arms[i]);
            self.arm_distances_916_920[i] = length(sub(arm, points[i]));
            if self.arm_distances_916_920[i] > reach {
                self.released_1328_1332[i] = 1;
            }
        }
        for i in 0..2 {
            if self.released_1328_1332[i] != self.last_released_1336_1340[i] {
                self.last_released_1336_1340[i] = self.released_1328_1332[i];
                self.hand_blend_targets_976_980[i] =
                    if self.released_1328_1332[i] == 1 { 0.0 } else { 1.0 };
            }
        }
        for i in 0..2 {
            let blend = self.hand_blends_968_972[i];
            self.hand_blends_968_972[i] =
                clamp(self.hand_blend_targets_976_980[i], blend - 0.2, blend + 0.03);
        }
        self.hand_flags_984 = 0;
        let velocity = scale(self.line_velocity_752, STEP);
        let mut out = [None; 2];
        for i in 0..2 {
            if self.hand_blends_968_972[i] > 0.0 {
                self.hand_points_704_720[1 - i] = points[i];
                let origin = point(&a2w, pose.arms[i]);
                out[i] = Some(HandTarget {
                    world_position: clamp_point(add(points[i], velocity), origin, s.arm_radius_2c75),
                    blend: self.hand_blends_968_972[i],
                });
                self.hand_flags_984 |= 1 << i;
            }
        }
        out
    }

    ///82D4B500 pull toward the line (force tag 6 at body point 0). `root_z`
    ///is the raw animation part0 global z, `world_grab_z` Processed+2820.
    pub fn pull(&mut self, s: &Settings, p: PullInput) -> V {
        let c = clamp(dot(self.grab_direction_624, self.pull_direction_784), 0.5, 1.0);
        //82D4B5E8: f10 = (832 - 2612) + 832, f7 = f10/60 + 852.
        let x = ((self.speed_832 - p.signed_speed) + self.speed_832)
            .mul_add(STEP, self.lateral_852)
            + self.line_lateral_848;
        let z = if p.mirrored { -p.root_z } else { p.root_z };
        let bias = if self.phase_1324 == 2 { s.pull_bias_reach_95d9 } else { s.pull_bias_b7a8 };
        let g = s.pull_graph_00a1.evaluate(x - ((p.world_grab_z - z) + bias));
        self.absorb_956 = -self.lateral_velocity_856;
        let inverse_c = reciprocal(c);
        let force = madd(
            scale(self.pull_direction_784, g),
            inverse_c,
            scale(scale(self.pull_direction_784, -(s.pull_damping_71a8 * self.absorb_956)), inverse_c),
        );
        clamp_length(scale(scale(force, p.mass), reciprocal(STEP)), 500.0)
    }

    ///82D4B8C0 with 82D4BAC0/82D4BCF8: pull direction, body angle and the
    ///requested deck angular displacement (applied only while moving).
    pub fn steer(&mut self, s: &Settings, effective_z: V) -> V {
        let n = self.normal_800;
        self.target_736 = line_point(&self.grab_frame_528, self.target_864);
        let toward = sub(self.target_736, self.board_592);
        let along = sub(line_point(&self.grab_frame_528, self.along_836), self.board_592);
        self.pull_direction_784 = normalize(reject(toward, n));
        let along = normalize(reject(along, n));
        self.pull_angle_952 = wrap(signed_angle(along, self.pull_direction_784, n));
        let angle = wrap(signed_angle(effective_z, self.pull_direction_784, n));
        let grab = wrap(signed_angle(effective_z, self.grab_direction_624, n));
        let difference = wrap(angle - grab);
        let angular = self.turn(s, angle, difference);
        self.angle_940 = if self.flags_1345 & 0x40 != 0 { difference } else { -grab };
        angular
    }
    ///82D4BCF8 rate-limited turn about the up-facing normal.
    fn turn(&self, s: &Settings, angle: f32, difference: f32) -> V {
        let rate = (s.turn_rate_0b19 * f32::from_bits(0x3c8e_fa35)) * STEP;
        let step = clamp(angle, -rate, rate);
        let n = self.normal_800;
        let up = if 0.0 > n[1] { scale(n, -1.0) } else { n };
        let v = scale(up, crate::trigonometry::sin(step));
        let time = s.turn_time_3f79.evaluate(self.time_992);
        let speed = s.heading_adjust_vs_speed.evaluate(self.speed_832);
        let degrees = difference * 180.0 * f32::from_bits(0x3ea2_f983);
        let settle = if self.flag_1004 == 1 && degrees.abs() < 1.0 {
            s.turn_settle_1ff7.evaluate(degrees)
        } else {
            1.0
        };
        let product = settle * speed;
        scale(v, if time - product >= 0.0 { time } else { product })
    }

    ///82D4A0C0 body lean. Returns the skateboard offset rows when the lean
    ///exceeds two degrees (orientation refreshed for 15 updates).
    pub fn lean(&mut self, s: &Settings, push_speed: bool) -> Option<Frame> {
        let side = if self.angle_940 >= 0.0 { 1.0 } else { -1.0 };
        let degrees = (self.angle_940 * side) * f32::from_bits(0x4265_2ee1);
        let radians = f32::from_bits(0x3c8e_fa35);
        let mut target = s.lean_30fd.evaluate(degrees) * radians * side;
        if push_speed {
            target = 0.0;
        }
        let limit = 10.0 * radians;
        self.lean_944 += clamp((target - self.lean_944) * 0.25, -limit, limit);
        if !(self.lean_944.abs() > 2.0 * radians) {
            return None;
        }
        let (sin, cos) = crate::trigonometry::sin_cos(self.lean_944);
        Some([[cos, 0.0, -sin, cos], [0.0, 1.0, 0.0, 0.0], [sin, 0.0, cos, sin], [0.0; 4]])
    }

    ///82D47BD8 release speed and push-contact latch. The vehicle reaction
    ///impulses of this function have no GTA counterpart and are not applied.
    pub fn release_speed(&mut self, push_contact: bool) {
        if self.flags_1345 & 0x10 == 0 {
            let record_scale = self.record().scalar(240);
            let boost = (200.0 / (1.0 / record_scale)).min(3.5);
            self.release_speed_996 = (8.0 - self.speed_832).max(0.0).min(boost) + self.speed_832;
            if push_contact {
                self.flags_1345 |= 0x10;
            }
        } else if !push_contact {
            self.flags_1345 &= !0x10;
        }
    }
    ///82D479C8 brake latch (vehicle brake impulse not applied in GTA).
    pub fn brake(&mut self, brake: f32) {
        self.flags_1345 &= !8;
        if brake != 0.0 && length(self.line_velocity_752) > f32::from_bits(0x3780_0000) {
            self.flags_1345 |= 8;
        }
    }

    ///82D4AFB8 exit sequencing; returns the release forces (tag 6, point 0).
    pub fn exit(&mut self, s: &Settings, grab_held: bool, mass: f32) -> [Option<V>; 2] {
        if !grab_held {
            self.phase_1324 = 4;
        }
        if !matches!(self.phase_1324, 0 | 3 | 4)
            && self.released_1328_1332 == [1, 1]
            && self.timer_1020 <= 0.0
        {
            self.phase_1324 = 4;
            self.flags_1344 = (self.flags_1344 & !0x70) | 0x10;
        }
        let mut force = [None; 2];
        if self.phase_1324 == 4 {
            if self.exit_cooldown_1016 <= 0.0 {
                self.exit_cooldown_1016 = s.exit_cooldown_6595;
            }
            if self.release_counter_1320 == 1 {
                if self.flags_1344 & 0x40 != 0 {
                    let f = (-self.speed_832)
                        .max(self.lateral_velocity_856 + s.release_inner_58b6)
                        .min(0.0);
                    force[0] = Some(self.release_force(f, mass));
                }
                if self.flags_1344 & 0x20 != 0 {
                    let f = self.lateral_velocity_856 + s.release_outer_8524;
                    force[1] = Some(self.release_force(f, mass));
                }
            }
            self.release_counter_1320 += 1;
            if self.release_counter_1320 > 3 {
                self.flags_1344 |= 0x10;
            }
        } else {
            self.release_counter_1320 = 0;
        }
        if self.kind_1312 == 2 {
            let rates = self.record_1024.as_ref().map_or([0.0; 4], |r| r.vector(144));
            if rates[0] * rates[0] + rates[2] * rates[2] > 1.0 {
                self.flags_1344 |= 0x10;
            }
        }
        force
    }
    fn release_force(&self, f: f32, mass: f32) -> V {
        scale(scale(scale(self.grab_direction_624, f), mass), reciprocal(STEP))
    }
    ///End of Update82D477C0.
    pub fn finish(&mut self) {
        self.flags_1345 &= 0x7f;
    }

    ///Fill82D4C078. `board_y` is Processed+176 y.
    pub fn fill(&self, board_y: f32) -> Fill {
        let hand = line_point(&self.frames[1], self.hand_908);
        Fill {
            grabbing_304: self.flags_1344 & 0x10 == 0 && self.flags_1344 & 0x80 != 0,
            animation_132: self.hand_height_988,
            animation_136: self.hand_step_912 * RATE,
            animation_140: self.hand_flags_984,
            ground_280: hand[1] - board_y,
            ground_284: self.absorb_956,
            ground_288: self.normalized_936,
            ground_292: self.exit_cooldown_1016,
            ground_308: self.release_speed_996,
            state_36: self.kind_1312,
            state_40: self.id_1316,
            state_53: (self.flags_1345 >> 3) & 1 != 0,
        }
    }
}
#[derive(Clone, Copy, Debug)]
pub struct PullInput {
    ///Processed+2612 signed speed and +2660 total mass.
    pub signed_speed: f32,
    pub mass: f32,
    pub root_z: f32,
    pub mirrored: bool,
    pub world_grab_z: f32,
}
///Apply `inner` first, then `outer`.
fn compose(outer: &Frame, inner: &Frame) -> Frame {
    let rotate = |v: V| madd(outer[2], v[2], madd(outer[1], v[1], scale(outer[0], v[0])));
    [rotate(inner[0]), rotate(inner[1]), rotate(inner[2]), point(outer, inner[3])]
}
