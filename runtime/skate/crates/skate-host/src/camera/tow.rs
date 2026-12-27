//! Trailing view for a moving grab. A camera compressed against the bumper
//! can retain both its short distance and an upward aim after the grab.
use bevy::math::Vec3;
use skate_core::camera::{CameraFrame, CameraMan};
use super::super::{collision::CameraCollision, subject::CameraSubjectSnapshot};

#[derive(Default)]
pub(super) struct TowView {
    travel: Vec3,
    grade: f32,
    weight: f32,
    last_held: Option<u32>,
}

fn xyz(p: [f32; 4]) -> Vec3 { Vec3::new(p[0], p[1], p[2]) }

impl TowView {
    /// Keep the just-released bumper out of the camera only through the
    /// short blend back to normal chase. World/physics contacts are unaffected.
    pub fn camera_vehicle(&self, snap: &CameraSubjectSnapshot) -> Option<u32> {
        if snap.subject.reset != 0 || snap.subject.rig.wiping_out != 0 { return None; }
        snap.towing_vehicle.or(self.last_held)
    }

    pub fn apply(&mut self, dt: f32, snap: &CameraSubjectSnapshot, manager: &CameraMan,
                 collision: &mut CameraCollision<'_>, frame: &mut CameraFrame) {
        let held = snap.graph.skitching && snap.towing_vehicle.is_some();
        if snap.subject.reset != 0 || snap.subject.rig.wiping_out != 0 {
            *self = Self::default();
        }
        if held { self.last_held = snap.towing_vehicle; }
        if !held && self.weight <= 0. { return; }
        let deck = xyz(snap.anchors.board_position);
        let raw = xyz(frame.position);
        let velocity = xyz(snap.anchors.board_velocity);
        let horizontal = velocity.with_y(0.);
        let speed = horizontal.length();
        let entering = self.weight == 0.;
        let previous = (deck - raw).with_y(0.);
        let dir = horizontal.normalize_or(previous.normalize_or(Vec3::Z));
        if entering {
            self.travel = if speed > 0.7 { dir } else { previous.normalize_or(dir) };
            // Do not blend through the rider when the previous arm has already collapsed.
            if previous.dot(self.travel) < 1.25 { self.weight = 1.; }
        }
        if speed > 0.7 {
            let gain = 1. - (-dt / 0.11).exp();
            self.travel = self.travel.lerp(dir, gain).normalize_or(dir);
            let slope = (velocity.y / speed).clamp(-0.25, 0.25);
            self.grade += (slope - self.grade) * (1. - (-dt / 0.2).exp());
        }
        self.weight = (self.weight + if held { dt / 0.22 } else { -dt / 0.32 }).clamp(0., 1.);
        if self.weight == 0. { self.last_held = None; return; }
        if held && previous.dot(self.travel) < 1.25 { self.weight = 1.; }
        let blend = self.weight * self.weight * (3. - 2. * self.weight);

        // Skate space, normalized to the rider. Keep the arm relative to the
        // current board, filtering direction rather than lagging world position.
        let reach = 3.2 * 30_f32.to_radians().cos();
        let arm = Vec3::Y * (1.6 - self.grade * reach) - self.travel * reach;
        let shake = xyz(manager.rig.positioner.offset);
        let goal = raw.lerp(deck + arm + shake, blend);
        let offset = goal - deck;
        // Re-run the stock six sweeps at the proposed camera position. Do
        // not feed this temporary arm back into normal camera history.
        let mut probe = manager.rig.positioner;
        let config = &mut probe.config;
        config.anchor = deck.extend(0.).to_array();
        config.heading = (-offset.x).atan2(offset.z);
        config.elevation = offset.y.atan2(offset.x.hypot(offset.z));
        config.reference_heading = config.heading;
        config.reference_elevation = config.elevation;
        config.distance = offset.length();
        config.collision_enabled = 1;
        probe.offset = [0.; 4];
        probe.distance_tracker.position = config.distance;
        probe.resolve(snap.subject.rig.context, collision);
        frame.position = probe.position;

        // Frame the road just beyond the rider; retain the calibrated shake.
        let aim = deck + self.travel * 0.55 + Vec3::Y * (1.05 + self.grade * 0.55);
        let base = Vec3::from_array(manager.orientation.basis.columns[2]);
        let raw_forward = Vec3::from_array(frame.basis.columns[2]);
        let forward = (aim - xyz(frame.position)).normalize_or(self.travel);
        let forward = (base.lerp(forward, blend) + raw_forward - base).normalize_or(forward);
        let right = Vec3::Y.cross(forward).normalize_or(Vec3::X);
        let up = forward.cross(right);
        frame.basis.columns = [right.to_array(), up.to_array(), forward.to_array()];
    }
}