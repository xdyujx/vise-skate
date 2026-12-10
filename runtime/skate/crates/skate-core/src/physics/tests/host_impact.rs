use super::*;
use crate::physics::{
    contact::RetailContactInput,
    rigid_body::{RetailBodyRates, RetailInertiaDynamics, RetailQuaternion, world_inverse_inertia},
};

const IDENTITY: Basis3 = Basis3 { columns: [[1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, 0.0, 1.0]] };

/// A sphere-like body of `mass` kg (radius 0.3 m) at `position`.
fn body(mass: f32, position: Vector3, velocity: Vector3) -> BodySnapshot {
    let i = 1.0 / (0.4 * mass * 0.09);
    let tensor = Vector3::new(i, i, i);
    BodySnapshot {
        state_flags: 4,
        rates: RetailBodyRates {
            orientation: RetailQuaternion { x: 0.0, y: 0.0, z: 0.0, w: 1.0 },
            basis: IDENTITY,
            world_inverse_inertia: world_inverse_inertia(IDENTITY, tensor),
            position,
            linear_velocity: velocity,
            angular_velocity: Vector3::ZERO,
            force_acceleration: Vector3::ZERO,
            torque_acceleration: Vector3::ZERO,
            kinetic_energy: 0.0,
            cool_down: 0,
        },
        inertia: RetailInertiaDynamics {
            inverse_tensor: tensor,
            inverse_mass: 1.0 / mass,
            spherical: 0.0,
            maximum_linear_velocity: f32::MAX,
            maximum_angular_velocity: f32::MAX,
            linear_drag: 0.0,
            angular_drag: 0.0,
        },
    }
}

/// One 80 kg rider part at (0, 1, 0) and a 1200 kg host body to its -x side
/// moving at `host`; one contact at the rider's centre height, normal +x
/// (host toward rider), `gap` apart.
fn scene(rider: Vector3, host: Vector3, gap: f32) -> (BodySnapshot, BodySnapshot, BoardCollision) {
    let part = body(80.0, Vector3::new(0.0, 1.0, 0.0), rider);
    let car = body(1200.0, Vector3::new(-1.3 - gap, 1.0, 0.0), host);
    let contact = BoardCollision {
        body_a: CollisionBody::Attached(0),
        body_b: CollisionBody::Attached(1),
        contact: RetailContactInput {
            position_on_a: Vector3::new(-0.3, 1.0, 0.0),
            position_on_b: Vector3::new(-0.3 - gap, 1.0, 0.0),
            normal: Vector3::new(1.0, 0.0, 0.0),
            restitution: 0.0,
            static_friction: 0.5,
            dynamic_friction: 0.5,
            tag: 7,
        },
    };
    (part, car, contact)
}

#[test]
fn a_car_striking_the_rider_carries_the_whole_assembly() {
    let (mut part, car, contact) = scene(Vector3::ZERO, Vector3::new(10.0, 0.0, 0.0), 0.05);
    let mut cars = [car];
    let impacts = resolve(&mut cars, 1, &[], &[contact], &mut [&mut part], &mut [], 1, 1.0 / 60.0);
    assert_eq!(impacts.len(), 1);
    // Perfectly inelastic through the centre of mass: 10 * 1200 / 1280.
    let v = part.rates.linear_velocity;
    assert!((v.x - 9.375).abs() < 1e-3 && v.y.abs() < 1e-4 && v.z.abs() < 1e-4, "{v:?}");
    // The host loses the same momentum (third law) and is told so.
    assert!((impacts[0].impulse_on_host[0] + 750.0).abs() < 0.1, "{:?}", impacts[0]);
    assert!((cars[0].rates.linear_velocity.x - 9.375).abs() < 1e-3);
    // The skeleton feedback sees the hit at the pre-impact relative speed.
    let report = impacts[0].reports[0];
    assert_eq!(report.part, 0);
    assert!((report.body_b.linear_velocity[0] - v.x - 10.0).abs() < 1e-3);
}

#[test]
fn an_off_centre_hit_also_spins_the_assembly() {
    let (mut part, car, mut contact) = scene(Vector3::ZERO, Vector3::new(10.0, 0.0, 0.0), 0.05);
    contact.contact.position_on_a.y = 1.25;
    contact.contact.position_on_b.y = 1.25;
    let mut cars = [car];
    let impacts = resolve(&mut cars, 1, &[], &[contact], &mut [&mut part], &mut [], 1, 1.0 / 60.0);
    assert_eq!(impacts.len(), 1);
    // A push along +x above the centre turns the body about -z.
    assert!(part.rates.angular_velocity.z < -1.0, "{:?}", part.rates.angular_velocity);
    // The contact points' normal speeds meet (inelastic): rider point at
    // (-0.3, +0.25) from its centre, host point at (+1.0, +0.25) from its.
    let w = part.rates.angular_velocity;
    let at_point = part.rates.linear_velocity.x - w.z * 0.25;
    let host = cars[0].rates.linear_velocity.x - cars[0].rates.angular_velocity.z * 0.25;
    assert!((at_point - host).abs() < 1e-3, "{at_point} vs {host}");
}

#[test]
fn sliding_parked_and_distant_bodies_are_left_to_the_solve() {
    // Moving along the face: no motion into the contact.
    let (mut p, car, c) = scene(Vector3::ZERO, Vector3::new(0.0, 0.0, 10.0), 0.05);
    assert!(resolve(&mut [car], 1, &[], &[c], &mut [&mut p], &mut [], 1, 1.0 / 60.0).is_empty());
    // A parked car the rider skates into is a wall for the retail solve.
    let (mut p, car, c) = scene(Vector3::new(-10.0, 0.0, 0.0), Vector3::ZERO, 0.05);
    assert!(resolve(&mut [car], 1, &[], &[c], &mut [&mut p], &mut [], 1, 1.0 / 60.0).is_empty());
    // Closing at 10 m/s but 1 m away: not within this step.
    let (mut p, car, c) = scene(Vector3::ZERO, Vector3::new(10.0, 0.0, 0.0), 1.0);
    assert!(resolve(&mut [car], 1, &[], &[c], &mut [&mut p], &mut [], 1, 1.0 / 60.0).is_empty());
    assert_eq!(p.rates.linear_velocity, Vector3::ZERO);
}

#[test]
fn a_rider_skating_into_a_both_ways_body_strikes_it_whole() {
    // The rider (80 kg) at 10 m/s into a standing 1200 kg body: inelastic,
    // both end at 10 * 80 / 1280 m/s along the rider's motion.
    let (mut p, body, c) = scene(Vector3::new(-10.0, 0.0, 0.0), Vector3::ZERO, 0.05);
    let mut bodies = [body];
    let impacts = resolve(&mut bodies, 1, &[true], &[c], &mut [&mut p], &mut [], 1, 1.0 / 60.0);
    assert_eq!(impacts.len(), 1);
    assert!((p.rates.linear_velocity.x + 0.625).abs() < 1e-3, "{:?}", p.rates.linear_velocity);
    assert!((bodies[0].rates.linear_velocity.x + 0.625).abs() < 1e-3, "{:?}", bodies[0].rates.linear_velocity);
    // Without the mark it stays a wall for the retail solve.
    let (mut p, body, c) = scene(Vector3::new(-10.0, 0.0, 0.0), Vector3::ZERO, 0.05);
    assert!(resolve(&mut [body], 1, &[false], &[c], &mut [&mut p], &mut [], 1, 1.0 / 60.0).is_empty());
}
