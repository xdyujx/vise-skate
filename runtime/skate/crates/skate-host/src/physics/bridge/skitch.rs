//! SkateV skitching (overlay patch 0032): which host vehicle the rider holds,
//! so the host can leave that vehicle to GTA (Skate's reaction impulses on the
//! towing vehicle are not applied, and neither are contact pushes on it).
use super::Session;
use skate_core::player::state::PhysicalStateId;

impl Session {
    /// The grab-line tag (the vehicle's dynamic tag) of the vehicle being
    /// skitched, while the rider is in the Skitching state.
    pub fn skitch_held_tag(&self) -> Option<u32> {
        matches!(self.skater.player_state.current(), PhysicalStateId::Skitching)
            .then_some(self.skater.skitch.skitch.id_1316)
            .filter(|tag| *tag != 0)
    }
    /// SkateV patch 0041: the held skitch state for the release log (phase
    /// and its timer, grab angle, arm-to-line distances against the reach,
    /// along-line position against the half length, released hands, speeds).
    pub fn skitch_snapshot(&self) -> String {
        let k = &self.skater.skitch.skitch;
        let len = |v: [f32; 4]| (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt();
        format!(
            "phase={} timer={:.2} angle={:.3} arms=[{:.2}, {:.2}] grab={:.2} along={:.2}/{:.2} released={:?} speed={:.1} line_speed={:.1} line_velocity={:.1}",
            k.phase_1324, k.phase_timer_948, k.angle_940, k.arm_distances_916_920[0], k.arm_distances_916_920[1],
            k.grab_distance_860, k.along_836, k.half_length_928, k.released_1328_1332, k.speed_832,
            k.line_speed_868, len(k.line_velocity_752)
        )
    }
}
