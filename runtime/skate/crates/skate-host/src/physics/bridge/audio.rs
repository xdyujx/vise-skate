//! Read-only audio publication from completed physical output records.
//! The audio struct's source offsets are recorded in gv_skater.rs. Expose
//! only fields whose producer exists; do not synthesize absent audio state.
use super::Session;

pub(super) struct Settings {
    slip_scale: f32, slip_offset: f32, wheel_impact_scale: f32,
    wheel_classes_from_air: bool, wheel_impact_thresholds: [f32; 2], wheel_air_thresholds: [f32; 2],
    body_impulse_scale: f32,
    tricks: Vec<(skate_core::animation::output::attributes::AttributeName, TrickAudio)>,
}
#[derive(Clone, Copy, Debug)]
pub struct TrickAudio { pub ids: [i32; 2], pub attribute: bool }
impl Settings {
    pub(super) fn load(root: &std::path::Path) -> Result<Self, String> {
        let data = skate_data::collections::Collections::load(root)?;
        let class = "Hash_C1831BDB6CB1B1EA";
        let key = "Hash_BA9837A6CF4C26ED";
        //827A1FEC..2010 reads the actual scoring-trick collection layout.
        //Private AttribSys comparison confirms these fields at164/172/176.
        let mut tricks = Vec::new();
        for definition in skate_data::scoring::ScoringData::load(&data)?.definitions {
            let class = "Hash_6918469984A8C596";
            let key = definition.identifier;
            tricks.push((definition.encoded_name, TrickAudio {
                ids: [data.words::<1>(class,key,"Hash_8C3025DB4D1761AF")?[0] as i32,
                      data.words::<1>(class,key,"Hash_A2C5C22C5BE725F8")?[0] as i32],
                attribute: data.boolean(class,key,"Hash_7B9298C7883E2FA2")?,
            }));
        }
        Ok(Self {
            tricks,
            slip_scale: data.float(class, key, "Hash_56D931D202881C2D")?,
            slip_offset: data.float(class, key, "Hash_E6C3FFE8AA70F944")?,
            wheel_impact_scale: data.float("Hash_C26949FCB638A2CA", "default", "Hash_3D399FE04952B425")?,
            wheel_classes_from_air: data.boolean("Hash_C26949FCB638A2CA", "default", "Hash_642CF9BFEC6BE988")?,
            wheel_impact_thresholds: [
                data.float("Hash_C26949FCB638A2CA", "default", "Hash_63B9250BE57DA556")?,
                data.float("Hash_C26949FCB638A2CA", "default", "Hash_1578F5AD78C9A844")?],
            wheel_air_thresholds: [
                data.float("Hash_C26949FCB638A2CA", "default", "Hash_2A70BB8A382574E4")?,
                data.float("Hash_C26949FCB638A2CA", "default", "Hash_6D3D91A9BA7ADCDC")?],
            //82BD60C8 loads physics_collision+164; the retail class table
            //binds that layout offset to this key.
            body_impulse_scale: data.float("physics_collision", "default", "Hash_1430BD50F0A33475")?,
        })
    }
}

pub fn native_length(v: [f32; 4]) -> f32 {
    skate_core::physics::board_motion_output::length(
        skate_core::math::Vector3::new(v[0], v[1], v[2]))
}
pub fn native_dot(a: [f32; 4], b: [f32; 4]) -> f32 {
    use skate_core::math::Vector3;
    skate_core::physics::board_motion_output::dot(Vector3::new(a[0], a[1], a[2]), Vector3::new(b[0], b[1], b[2]))
}

#[derive(Clone, Debug, Default)]
pub struct AudioInput {
    pub body_specific_contacts: [bool; 2],
    pub root_angular_speed: f32,
    pub limb_relative_speeds: [f32; 4],
    pub trick: Option<TrickAudio>,
    pub body_contact_valid: [bool; 8],
    /// Collision80..108: normalized region impulse (82BD68F0..69D0).
    pub body_contact_impulse: [f32; 8],
    /// Collision112..140: region tangent speed (feedback944), not force880.
    pub body_contact_tangent_speed: [f32; 8],
    pub body_contact_surface: [u32; 8],
    /// Collision180/184/188/192: feedback4056 (group8), 4048 (skater),
    /// 4052 (other skater entity) and 4060 (group11).
    pub body_group_8_force: f32,
    pub body_skater_force: f32,
    pub body_other_skater: i32,
    pub body_group_11_force: f32,
    pub button_mask: u32,
    pub side_slip: f32,
    pub wheel_impact_scale: f32,
    pub wheel_classes_from_air: bool,
    pub wheel_impact_thresholds: [f32; 2],
    pub wheel_air_thresholds: [f32; 2],
    pub air_no_wheel_contact: bool,
    pub wheel_position: [[f32; 4]; 4],
    pub wheel_velocity: [[f32; 4]; 4],
    pub wheel_normal: [[f32; 4]; 4],
    pub turn: f32,
    pub part_audio_surfaces: [u32; 7],
    pub wheel_seam_patterns: [u32; 4],
    pub wheel_contact: [u8; 4],
    pub wheel_contact_count: u32,
    pub foot_flags: [u8; 2],
    pub foot_height: [f32; 2],
    pub foot_surface_tag: u32,
    /// SkateV: footstep producers of packet827A1B78 (Air449/450, Air448,
    /// Air224), published by fill824B0DA8 as game variables 716..768.
    pub footplant_contact: [u8; 2],
    pub footplant_active: u8,
    pub footplant_surface: u32,
    pub grind_contact: u8,
    pub grind_family: u32,
    pub grind_surface: u32,
    pub grind_impact: f32,
    pub grind_flag_323: u8,
    pub state_category: u32,
    pub state_id: u32,
    pub landing_velocity_delta: [f32; 4],
    pub landing_level_valid: bool,
    pub local_deck_angular_velocity: [f32; 3],
    pub board_ground_speed: f32,
    pub com_velocity: [f32; 4],
    pub air_time: f32,
    pub air_scalar_184: f32,
    pub jump_height: f32,
    pub offboard: u8,
    /// State+55, packed at packet148 bit30 by827A1D48.
    pub pushing: bool,
    pub foot_brake: bool,
    pub push_contact: bool,
    pub push_right_toe: bool,
    pub manual_brake: bool,
    pub manual: bool,
    pub wiping_out: bool,
    pub revert: bool,
    /// Completed Skeleton output flags, not animation/state-name guesses.
    pub left_foot_within_deck: u8,
    pub right_foot_within_deck: u8,
    pub skeleton_over: u8,
    /// SkateV: board-foley producers of packet827A1B78, published by
    /// fill824B0DA8: Collision3475 (packet148 bit8, variable614), State80
    /// (packet152 bit5, variables769/776) and PhysOutSkeleton192/208
    /// (packet288..308, variables268..280).
    pub deck_contact: u8,
    /// FillPhysOut82C03488..34DC, Collision24: deck contact ? clamp01(
    /// |dot(acceleration528, normal192)| x 0.00125) : 0 (board impacts).
    pub board_impact_level: f32,
    /// FillPhysOut82C034E8..3570, Collision20: deck contact ? length of the
    /// deck's relative velocity640 off its normal192 : 0.
    pub board_slide_speed: f32,
    pub state_flag_80: bool,
    /// SkateV: packet827A1B78 sources of game variables 309/320/372/684/
    /// 688/689/718 (fill824B0DA8). Common ProcessOutput82DB6EC0 copies
    /// Processed2480 bit18 (OB_Unmounting) and bit8 (KickoutDismount) to
    /// OffBoard309/310 (packet164 bit0, packet160 bit0).
    pub unmounting: bool,
    pub kickout_dismount: bool,
    /// Skateboard FillPhysOut82C035F0 copies Processed2764 (wheel hardness)
    /// to Skateboard200; packet148 bit3 is that value < 0.5.
    pub wheel_hardness: f32,
    /// Grinds152 (packet152 bit23 when it is 234, kept while it is -1).
    pub grind_scorable_id: u32,
    /// Bundle+64 word0 (packet152 bit24 when it is 7).
    pub filtered_state: u32,
    /// PhysOutSkeleton602/603 (packet148 bits1/2), see FootIk::hands_over_deck.
    pub hands_over_deck: [bool; 2],
    /// OffBoard311 (packet164 bit1), board held.
    pub holding_board: bool,
    pub foot_local_velocity: [[f32; 4]; 2],
}

impl Session {
    pub fn audio_input(&self) -> AudioInput {
        let p = &self.skater.player_input.physical;
        let flags = &self.skater.player_state.state_flags;
        //82C02ADC..2B20 publishes the unadjusted physical deck transform to
        //SkateboardReckoning0; effective stance transform starts at64.
        let basis = self.physics.board.part_transforms()[
            skate_core::physics::board::BodyId::Deck.index()].basis.columns;
        let angular = p.skateboard.vector_64.map(f32::from_bits);
        //82772850..28A4 multiplies by the transpose of that raw basis.
        let local_angular = core::array::from_fn(|i| {
            basis[i][2].mul_add(angular[2],
                basis[i][1].mul_add(angular[1], basis[i][0] * angular[0]))
        });
        //82772E18 uses raw SkateboardReckoning0 (not effective stance64).
        let linear = p.skateboard.vector_80.map(f32::from_bits);
        let lateral = native_dot(
            [basis[0][0], basis[0][1], basis[0][2], 0.0], linear).abs();
        let slip = ((lateral - self.audio_settings.slip_offset).max(0.0)
            / self.audio_settings.slip_scale).min(1.0);
        AudioInput {
            //82BD6A20 publishes current groin/face contact, not a sliding flag.
            body_specific_contacts: core::array::from_fn(|i| self.skater.collision_feedback.specific[i].current),
            //82BE50CC confirms assembly stride96 and rates pointer+76;
            //82BE1F00 reads part23, Rates48 (angular), into Skeleton288.
            root_angular_speed: {
                let v = self.skater.skeleton.bodies()[23].rates.angular_velocity;
                native_length([v.x, v.y, v.z, 0.0])
            },
            //82BE1F7C..20DC: pose-derived limb velocities minus Reckoning16.
            limb_relative_speeds: [17,21,4,8].map(|i| {
                let v = self.skater.skeleton.record.velocities[i];
                let com = p.reckoning.vector_16.map(f32::from_bits);
                native_length(core::array::from_fn(|j| v[j] - com[j]))
            }),
            //82DAC498 publishes the UNFILTERED first score name when either
            //score flag24/25 is set. Do not substitute a HUD label, carrier,
            //delayed announcement, or the permission-filtered second ID.
            trick: if self.skater.animation.motion.score_packet.flags & 0x0300_0000 != 0 {
                self.skater.animation.motion.score_packet.trick_names.first.and_then(|name|
                    self.audio_settings.tricks.iter().find(|(n,_)|*n==name).map(|(_,v)|*v))
            } else { None },
            //82BD68F0..69D0: force clears on no part; material retains its old value.
            body_contact_valid: core::array::from_fn(|i| self.skater.collision_feedback.regions[i].part.is_some()),
            //82BD68F0..69D0: |dot(velocity change4048, region normal)| times
            //raw part weight4560 and physics_collision164, then max(0.001)
            //and clamp to one. The4036/4040 accumulators are not audio.
            body_contact_impulse: core::array::from_fn(|i| {
                let region = &self.skater.collision_feedback.regions[i];
                let Some(part) = region.part else { return 0.0 };
                let change = self.skater.skeleton.record.velocity_changes[part];
                let weight = self.skater.skeleton.definition.animation_masses.part_weights[part];
                let level = native_dot(change, region.normal).abs() * weight
                    * self.audio_settings.body_impulse_scale;
                let low = if 0.001f32 - level >= 0.0 { 0.001 } else { level };
                let low = if -low >= 0.0 { 0.0 } else { low };
                if 1.0 - low >= 0.0 { low } else { 1.0 }
            }),
            body_contact_tangent_speed: core::array::from_fn(|i| {
                let region = &self.skater.collision_feedback.regions[i];
                if region.part.is_some() { region.tangent_speed } else { 0.0 }
            }),
            body_group_8_force: self.skater.collision_feedback.maximum_group_8_force,
            body_skater_force: self.skater.collision_feedback.maximum_skater_force,
            body_other_skater: self.skater.collision_feedback.other_skater,
            body_group_11_force: self.skater.collision_feedback.maximum_group_11_force,
            body_contact_surface: core::array::from_fn(|i| self.skater.collision_feedback.regions[i].material_flags),
            button_mask: u32::from(self.input.raw_input().buttons),
            side_slip: if p.collision.wheel_count_0 > 0 { slip } else { 0.0 },
            wheel_impact_scale: self.audio_settings.wheel_impact_scale,
            wheel_classes_from_air: self.audio_settings.wheel_classes_from_air,
            wheel_impact_thresholds: self.audio_settings.wheel_impact_thresholds,
            wheel_air_thresholds: self.audio_settings.wheel_air_thresholds,
            //82DB760C..766C: state ID200..299 and Collision0==0.
            air_no_wheel_contact: (200..300).contains(&p.state.state_16) && p.collision.wheel_count_0 == 0,
            //82C03284..32C4 copies wheel Rates16 to SkateboardReckoning208..256.
            wheel_position: core::array::from_fn(|i| {
                let p = self.physics.board.bodies()[i].rates.position;
                [p.x, p.y, p.z, 0.0]
            }),
            //82C02D54 Motion208..256 copies actual wheel rigid-body velocity.
            wheel_velocity: core::array::from_fn(|i| {
                let v = self.physics.board.bodies()[i].rates.linear_velocity;
                [v.x, v.y, v.z, 0.0]
            }),
            //82C02DA8 Collision3376..3424 uses contact normal, zero on miss.
            wheel_normal: core::array::from_fn(|i| {
                let p = self.physics.riding.ground.parts[i];
                if p.in_contact { [p.normal.x, p.normal.y, p.normal.z, 0.0] } else { [0.0; 4] }
            }),
            //Shared completed Processed2676 used by PhysicalFeedback.
            turn: self.skater.animation_input.fields.turn,
            part_audio_surfaces: self.physics.riding.ground.audio_surfaces,
            wheel_seam_patterns: core::array::from_fn(|i| self.physics.riding.ground.seam_patterns[i]),
            wheel_contact: p.collision.wheel_contact_3296_3299,
            wheel_contact_count: p.collision.wheel_count_0,
            foot_flags: p.off_board.flags_306_307,
            //82BE1EC0/1ECC: Skeleton9024/9280 are pose15/19 translations.
            foot_height: [self.skater.skeleton.record.pose[15][3][1], self.skater.skeleton.record.pose[19][3][1]],
            //82DB76C8/76DC deliberately publish the SAME Processed2596 tag.
            foot_surface_tag: self.skater.player_input.processed.left_surface_2596,
            //827A2654..2690: Air449 (left) / Air450 (right) footplant contact.
            footplant_contact: [p.air.footplant_left_449, p.air.footplant_right_450],
            //827A26C8..2710: Air448 replaces both foot surfaces by Air224.
            footplant_active: p.air.flag_448,
            footplant_surface: p.air.footplant_surface_224,
            local_deck_angular_velocity: local_angular,
            grind_contact: p.grinds.grinding_316,
            grind_family: p.grinds.words_136_140[0],
            grind_surface: p.grinds.audio_surface_216,
            grind_impact: p.grinds.impact_speed_128,
            grind_flag_323: p.grinds.flag_323,
            state_category: p.state.category_12,
            state_id: p.state.state_16,
            landing_velocity_delta: p.air.jump_velocity_delta_112.map(f32::from_bits),
            //82DB7494 rotates Processed2468 bit22 into Air440.
            landing_level_valid: self.skater.player_input.processed.flags_2468 & (1 << 22) != 0,
            board_ground_speed: p.skateboard.scalar_164,
            com_velocity: p.reckoning.vector_16.map(f32::from_bits),
            air_time: p.air.time_in_state_176,
            air_scalar_184: p.air.scalar_184,
            jump_height: p.air.jump_height_200,
            //827A27E0: packet164 bit1 is OffBoard311 (SkateboardController
            //82D76D20), which fill824B0DA8 publishes as game variable308.
            //OffBoard308 (Processed2480 bit19) is not that source.
            offboard: p.off_board.flag_311,
            pushing: flags[55 - 52],
            foot_brake: flags[52 - 52],
            push_contact: flags[56 - 52],
            push_right_toe: flags[57 - 52],
            manual_brake: flags[54 - 52],
            manual: flags[60 - 52],
            wiping_out: flags[59 - 52],
            revert: flags[66 - 52],
            left_foot_within_deck: p.skeleton.flag_600,
            right_foot_within_deck: p.skeleton.flag_601,
            skeleton_over: p.skeleton.over_599,
            deck_contact: p.collision.flag_3475,
            board_impact_level: {
                let deck = skate_core::physics::board::BodyId::Deck.index();
                let ground = &self.physics.riding.ground;
                if ground.parts[deck].in_contact {
                    let a = ground.accelerations[deck];
                    let n = ground.parts[deck].normal;
                    let x = native_dot([a.x, a.y, a.z, 0.0], [n.x, n.y, n.z, 0.0]).abs()
                        * f32::from_bits(0x3AA3_D70A);
                    let x = if -x >= 0.0 { 0.0 } else { x };
                    if 1.0 - x >= 0.0 { x } else { 1.0 }
                } else { 0.0 }
            },
            board_slide_speed: {
                let deck = skate_core::physics::board::BodyId::Deck.index();
                let part = self.physics.riding.ground.parts[deck];
                if part.in_contact {
                    let (n, v) = (part.normal, part.relative_velocity);
                    let along = native_dot([n.x, n.y, n.z, 0.0], [v.x, v.y, v.z, 0.0]);
                    native_length([v.x - n.x * along, v.y - n.y * along, v.z - n.z * along, 0.0])
                } else { 0.0 }
            },
            state_flag_80: flags[80 - 52],
            unmounting: self.skater.player_input.processed.flags_2480 & (1 << 18) != 0,
            kickout_dismount: self.skater.player_input.processed.flags_2480 & (1 << 8) != 0,
            wheel_hardness: self.skater.player_input.processed.scalar_2764,
            grind_scorable_id: p.grinds.scorable_id_152,
            filtered_state: p.filtered_state_0,
            hands_over_deck: self.skater.foot_ik.hands_over_deck(),
            holding_board: p.off_board.flag_311 != 0,
            //82BF22A0: toe velocities in the physical board's frame.
            foot_local_velocity: self.skater.foot_physical.output.local_velocity,
        }
    }
}
