//! Observed deck motion from TU3 Skateboard::FillPhysOut82C02A80.
//! These calculations consume the live solver body and the actual Reckoning
//! normal. They do not infer contact state from height or vertical velocity.
use crate::math::{Basis3, Vector3};
use super::{board::BodyId, board_runtime::BoardRuntime, native_arithmetic};

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct BoardMotionOutput {
    pub angular_velocity: Vector3,
    pub linear_velocity: Vector3,
    pub ground_velocity: Vector3,
    /// SkateboardMotion+160: magnitude of the unprojected deck velocity.
    pub speed: f32,
    /// SkateboardMotion+164: magnitude after rejecting the Reckoning normal.
    pub ground_speed: f32,
    /// SkateboardMotion+168: raw deck velocity projected onto effective Z.
    pub forward_speed: f32,
    pub effective_basis: Basis3,
}

impl BoardMotionOutput {
    pub fn from_board(
        board: &BoardRuntime,
        reckoning_ground_normal: Vector3,
        processed_flags_2468: u32,
    ) -> Self {
        let deck = board.bodies()[BodyId::Deck.index()].rates;
        let mut effective_basis = board.part_transforms()[BodyId::Deck.index()].basis;
        // Complete GetEffectiveTransform82C01BF8 axis adjustment; translation
        // and Y remain the physical part's values.
        if processed_flags_2468 & 0x0010_0000 != 0 {
            for axis in [0, 2] {
                effective_basis.columns[axis] = effective_basis.columns[axis].map(|v| -v);
            }
        }
        let normal_speed = dot(deck.linear_velocity, reckoning_ground_normal);
        let ground_velocity = subtract(
            deck.linear_velocity,
            scale(reckoning_ground_normal, normal_speed),
        );
        let z = effective_basis.columns[2];
        Self {
            angular_velocity: deck.angular_velocity,
            linear_velocity: deck.linear_velocity,
            ground_velocity,
            speed: length(deck.linear_velocity),
            ground_speed: length(ground_velocity),
            forward_speed: dot(deck.linear_velocity, Vector3::new(z[0], z[1], z[2])),
            effective_basis,
        }
    }
}

pub fn dot(a: Vector3, b: Vector3) -> f32 {
    native_arithmetic::dot3([a.x, a.y, a.z, 0.0], [b.x, b.y, b.z, 0.0])
}
pub(crate) fn scale(v: Vector3, s: f32) -> Vector3 {
    Vector3::new(v.x * s, v.y * s, v.z * s)
}
pub(crate) fn add(a: Vector3, b: Vector3) -> Vector3 {
    Vector3::new(a.x + b.x, a.y + b.y, a.z + b.z)
}
pub(crate) fn subtract(a: Vector3, b: Vector3) -> Vector3 {
    Vector3::new(a.x - b.x, a.y - b.y, a.z - b.z)
}
pub(crate) fn inverse_length_squared(squared: f32, refinements: usize) -> f32 {
    // Match the pinned movement_velocity exponent-normalization precedent:
    // a positive subnormal q has finite rsqrt(q), but r*r overflows during
    // refinement. Scaling by 2^24 keeps that product representable.
    let (squared, rescale) = if squared > 0.0 && squared.is_subnormal() {
        (squared * 16_777_216.0, 4096.0)
    } else { (squared, 1.0) };
    let mut inverse = native_arithmetic::reciprocal_square_root_estimate(squared);
    for _ in 0..refinements {
        let correction = (-squared).mul_add(inverse * inverse, 1.0);
        inverse = (inverse * 0.5).mul_add(correction, inverse);
    }
    inverse * rescale
}
pub fn length(v: Vector3) -> f32 {
    let squared = dot(v, v);
    let value = squared * inverse_length_squared(squared, 2);
    if squared == 0.0 { 0.0 } else { value }
}

#[cfg(test)]
mod stability_tests {
    use super::*;
    #[test]
    fn positive_subnormal_squared_lengths_remain_finite() {
        for squared in [f32::from_bits(1), 5.63559e-40, f32::from_bits(0x007f_ffff)] {
            for refinements in [1, 2] {
                let inverse = inverse_length_squared(squared, refinements);
                assert!(inverse.is_finite() && inverse > 0.0);
                assert!((inverse / (1.0 / squared.sqrt()) - 1.0).abs() < 0.00001);
            }
        }
    }
}
