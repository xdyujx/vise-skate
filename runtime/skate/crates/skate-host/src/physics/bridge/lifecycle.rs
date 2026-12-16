// Modified by worthlessnorms for GTA VI (vise-skate): activate_offboard ends the rider's host contacts. Apache-2.0, see runtime/NOTICE.
//! SkateV lifecycle entry points (overlay patch 0007). Entry points only:
//! nothing here changes how Skate simulates once it runs.
//!
//! The host enters Skate off the board, carrying it, through Skate's own
//! manual-return path with an off-board checkpoint: the same
//! `request_teleport` + `TeleportState::request_manual(.., on_board = false)`
//! pair the session marker uses to return a player who placed the marker
//! while walking (`session_marker::update`). Skate's `enter_after_teleport`
//! then selects `BipedGround`, and `SetPhysicsState` starts the
//! SkateboardController in its held state (`state_448 == 1`). Getting on the
//! board from there is Skate's ordinary board action (Y), fed as controller
//! input like any other press.
use super::*;

/// Skate's own state as the lifecycle needs it (read-only).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct LifecycleView {
    pub tick: u64,
    /// `PhysicalStateId` (100 PhysicsGround .. 500 BipedGround .. 702 Teleporting).
    pub state: u32,
    /// SkateboardController +448: 0 riding / stopped, 1 held, 2 released,
    /// 3 hidden, 4 retrieving.
    pub board_possession: u32,
    /// SkateboardController +452: the off-board hand-held controller runs.
    pub controller_on: bool,
    /// A teleport request is waiting for Skate's next input phase.
    pub teleport_pending: bool,
    /// Skate's own mount in progress: the animation attributes
    /// `OB_Mounting` (processed 2480 bit 19) or `OB_DroppingBoard`
    /// (processed 2476 bit 9) are published.
    pub mounting: bool,
}

impl Session {
    /// SkateV lifecycle: the skater stands at `spawn` (Skate world, ground
    /// contact) facing `heading` (radians about Skate +Y), off the board with
    /// the board in hand. The retained world and animation session are reused
    /// exactly as `activate` reuses them.
    pub fn activate_offboard(&mut self, spawn: [f32; 3], heading: f32) -> Result<Pose, String> {
        self.input = ControllerInput::default();
        self.markers.suspend();
        if self.physics.ticks == 0 {
            self.tick(Controls::default())?;
        }
        // A teleport Skate itself requested (bail recovery) must complete
        // before a new one can be queued; let Skate consume it first.
        let mut drain = 0;
        while self.skater.player_input.pending_teleport().is_some() {
            if drain == 60 {
                return Err("Skate teleport still pending after 60 ticks".into());
            }
            self.tick(Controls::default())?;
            drain += 1;
        }
        let mut transform = Mat4::from_rotation_translation(
            Quat::from_rotation_y(heading),
            Vec3::from_array(spawn),
        )
        .to_cols_array_2d();
        transform[3][3] = 0.;
        self.skater.player_input.request_teleport(transform)?;
        self.skater.teleport_state.request_manual(transform, false);
        self.physics.host_bodies.episodes.forget();
        // Bail recovery starts from here, not from an earlier entry elsewhere
        // in Los Santos (whose collision is no longer loaded).
        let stance = self.skater.animation.checkpoint_stance();
        self.skater.respawn.skatev_restart(transform, stance);
        for _ in 0..4 {
            self.tick(Controls::default())?;
        }
        self.input = ControllerInput::default();
        Ok(self.pose())
    }

    /// SkateV diagnostic: the last grind geometry verdicts, oldest first.
    pub fn grind_trace(&self) -> Vec<super::GrindTraceFrame> {
        self.skater.player_input.grind.skatev_trace.iter().copied().collect()
    }

    /// SkateV lifecycle: Skate's state and board possession.
    pub fn lifecycle_view(&self) -> LifecycleView {
        let controller = &self.skater.skateboard_controller.fields;
        LifecycleView {
            tick: self.physics.ticks,
            state: self.skater.player_state.current() as u32,
            board_possession: controller.state_448,
            controller_on: controller.system_on_452,
            teleport_pending: self.skater.player_input.pending_teleport().is_some(),
            mounting: self.skater.player_input.processed.flags_2480 & 0x80000 != 0
                || self.skater.player_input.processed.flags_2476 & 0x200 != 0,
        }
    }
}
