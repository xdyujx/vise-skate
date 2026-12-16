// Modified by worthlessnorms for GTA VI (vise-skate): tests for exchange_bound, ContactEpisodes and PushEcho. Apache-2.0, see runtime/NOTICE.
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
    let impacts = resolve(&mut cars, 1, &[], &[], &[], &[contact], &mut [&mut part], &mut [], 1, 1.0 / 60.0);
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
    let impacts = resolve(&mut cars, 1, &[], &[], &[], &[contact], &mut [&mut part], &mut [], 1, 1.0 / 60.0);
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
    assert!(resolve(&mut [car], 1, &[], &[], &[], &[c], &mut [&mut p], &mut [], 1, 1.0 / 60.0).is_empty());
    // A parked car the rider skates into is a wall for the retail solve.
    let (mut p, car, c) = scene(Vector3::new(-10.0, 0.0, 0.0), Vector3::ZERO, 0.05);
    assert!(resolve(&mut [car], 1, &[], &[], &[], &[c], &mut [&mut p], &mut [], 1, 1.0 / 60.0).is_empty());
    // Closing at 10 m/s but 1 m away: not within this step.
    let (mut p, car, c) = scene(Vector3::ZERO, Vector3::new(10.0, 0.0, 0.0), 1.0);
    assert!(resolve(&mut [car], 1, &[], &[], &[], &[c], &mut [&mut p], &mut [], 1, 1.0 / 60.0).is_empty());
    assert_eq!(p.rates.linear_velocity, Vector3::ZERO);
}

#[test]
fn a_rider_skating_into_a_both_ways_body_strikes_it_whole() {
    // The rider (80 kg) at 10 m/s into a standing 1200 kg body: inelastic,
    // both end at 10 * 80 / 1280 m/s along the rider's motion.
    let (mut p, body, c) = scene(Vector3::new(-10.0, 0.0, 0.0), Vector3::ZERO, 0.05);
    let mut bodies = [body];
    let impacts = resolve(&mut bodies, 1, &[true], &[], &[], &[c], &mut [&mut p], &mut [], 1, 1.0 / 60.0);
    assert_eq!(impacts.len(), 1);
    assert!((p.rates.linear_velocity.x + 0.625).abs() < 1e-3, "{:?}", p.rates.linear_velocity);
    assert!((bodies[0].rates.linear_velocity.x + 0.625).abs() < 1e-3, "{:?}", bodies[0].rates.linear_velocity);
    // Without the mark it stays a wall for the retail solve.
    let (mut p, body, c) = scene(Vector3::new(-10.0, 0.0, 0.0), Vector3::ZERO, 0.05);
    assert!(resolve(&mut [body], 1, &[false], &[], &[], &[c], &mut [&mut p], &mut [], 1, 1.0 / 60.0).is_empty());
}

#[test]
fn only_the_hosts_own_motion_strikes() {
    // The rider falls onto a resting body at 4 m/s; the solve carries the body
    // a hair toward the rider (a ground residual, a prediction of a push), but
    // its host reports it at rest: the retail solve meets the landing.
    let (mut landing, resting, c_landing) = scene(Vector3::new(-4.0, 0.0, 0.0), Vector3::new(0.002, 0.0, 0.0), 0.0);
    let (mut unreported, carried, c_unreported) = scene(Vector3::new(-4.0, 0.0, 0.0), Vector3::new(0.002, 0.0, 0.0), 0.0);
    let (mut standing, driven, c_driven) = scene(Vector3::ZERO, Vector3::new(10.0, 0.0, 0.0), 0.05);

    let reported_at_rest = resolve(&mut [resting], 1, &[false], &[Vector3::ZERO], &[], &[c_landing], &mut [&mut landing], &mut [], 1, 1.0 / 60.0);
    let no_report = resolve(&mut [carried], 1, &[false], &[], &[], &[c_unreported], &mut [&mut unreported], &mut [], 1, 1.0 / 60.0);
    let driving = resolve(&mut [driven], 1, &[false], &[Vector3::new(10.0, 0.0, 0.0)], &[], &[c_driven], &mut [&mut standing], &mut [], 1, 1.0 / 60.0);

    assert!(reported_at_rest.is_empty());
    assert_eq!(no_report.len(), 1, "without the host's report the carried velocity counts as its own");
    assert_eq!(driving.len(), 1, "a host driving its body into the rider strikes, carried or not");
}

/// The echo of one tick's push `impulse` on `body` where the rider meets it in `scene` (its point on the body).
fn pushed(body: &BodySnapshot, impulse: Vector3, contact: &BoardCollision) -> PushEcho {
    PushEcho::default().with(Push::default().add(impulse, contact.contact.position_on_b, body.rates.position), body, 0)
}

#[test]
fn a_parked_car_rocking_back_from_our_push_is_not_a_strike() {
    // Arrange: a tick ago the rider pushed the parked 1200 kg car away with 233.8 N s where they touch; on its
    // suspension it rocks back toward him at the speed that push gave it, while he walks into it at 1 m/s
    let (_, parked, c_parked) = scene(Vector3::ZERO, Vector3::ZERO, 0.0);
    let echo = pushed(&parked, Vector3::new(-233.8, 0.0, 0.0), &c_parked);
    let rebound = Vector3::new(233.8 / 1200.0, 0.0, 0.0);
    let (mut walking, rocking, c_rocking) = scene(Vector3::new(-1.0, 0.0, 0.0), rebound, 0.0);
    let (mut standing, driven, c_driven) = scene(Vector3::ZERO, Vector3::new(3.0, 0.0, 0.0), 0.02);

    // Act
    let rocking_back = resolve(&mut [rocking], 1, &[false], &[rebound], &[echo], &[c_rocking], &mut [&mut walking], &mut [], 1, 1.0 / 60.0);
    let driven_in = resolve(&mut [driven], 1, &[false], &[Vector3::new(3.0, 0.0, 0.0)], &[echo], &[c_driven], &mut [&mut standing], &mut [], 1, 1.0 / 60.0);

    // Assert
    assert!(rocking_back.is_empty(), "its rocking back is our push returning: {rocking_back:?}");
    assert_eq!(driven_in.len(), 1, "a car driven into him faster than our pushes explain still strikes");
}

#[test]
fn a_car_driven_in_faster_than_our_push_returns_along_the_normal_still_strikes() {
    // Arrange: our 233.8 N s push on the parked 1200 kg car, square on through its centre, can send it back along the
    // normal at no more than 233.8 / 1200 = 0.195 m/s; its driver brings it at him at 0.6 m/s
    let (_, parked, c_parked) = scene(Vector3::ZERO, Vector3::ZERO, 0.0);
    let echo = pushed(&parked, Vector3::new(-233.8, 0.0, 0.0), &c_parked);
    let (mut standing, driven, c_driven) = scene(Vector3::ZERO, Vector3::new(0.6, 0.0, 0.0), 0.0);

    // Act
    let driven_in = resolve(&mut [driven], 1, &[false], &[Vector3::new(0.6, 0.0, 0.0)], &[echo], &[c_driven], &mut [&mut standing], &mut [], 1, 1.0 / 60.0);

    // Assert
    assert_eq!(driven_in.len(), 1, "{echo:?}");
}

#[test]
fn aligned_rows_in_one_tick_are_one_push() {
    // Arrange: the 233.8 N s push came as four aligned rows of a quarter each in the same tick (wheels and limbs)
    let (_, parked, c_parked) = scene(Vector3::ZERO, Vector3::ZERO, 0.0);
    let rows = (0..4).fold(Push::default(), |push, _| {
        push.add(Vector3::new(-233.8 / 4.0, 0.0, 0.0), c_parked.contact.position_on_b, parked.rates.position)
    });
    let echo = PushEcho::default().with(rows, &parked, 0);
    let rebound = Vector3::new(233.8 / 1200.0, 0.0, 0.0);
    let (mut walking, rocking, c_rocking) = scene(Vector3::new(-1.0, 0.0, 0.0), rebound, 0.0);

    // Act
    let rocking_back = resolve(&mut [rocking], 1, &[false], &[rebound], &[echo], &[c_rocking], &mut [&mut walking], &mut [], 1, 1.0 / 60.0);

    // Assert
    assert!(rocking_back.is_empty(), "the four rows gave it the one push's energy: {echo:?}");
}

#[test]
fn a_push_that_stopped_a_car_driven_into_him_explains_none_of_its_motion() {
    // Arrange: the car came at him at 4 m/s and his push stopped it (4800 N s against it); GTA has not taken the push
    // up and still drives it in at 4 m/s
    let (_, coming, c_coming) = scene(Vector3::ZERO, Vector3::new(4.0, 0.0, 0.0), 0.0);
    let echo = pushed(&coming, Vector3::new(-4800.0, 0.0, 0.0), &c_coming);
    let (mut standing, driven, c_driven) = scene(Vector3::ZERO, Vector3::new(4.0, 0.0, 0.0), 0.02);

    // Act
    let still_driven_in = resolve(&mut [driven], 1, &[false], &[Vector3::new(4.0, 0.0, 0.0)], &[echo], &[c_driven], &mut [&mut standing], &mut [], 1, 1.0 / 60.0);

    // Assert: stopping it stored nothing in it that could come back
    assert_eq!(still_driven_in.len(), 1, "{echo:?}");
}

#[test]
fn a_push_against_its_swing_takes_the_echo_back_out() {
    // Arrange: a push gave the parked car its echo; it swings back at him at the speed the push gave it
    let (_, parked, c_parked) = scene(Vector3::ZERO, Vector3::ZERO, 0.0);
    let echo = pushed(&parked, Vector3::new(-233.8, 0.0, 0.0), &c_parked);
    let (_, swinging_back, c_swinging) = scene(Vector3::ZERO, Vector3::new(233.8 / 1200.0, 0.0, 0.0), 0.0);

    // Act: he stops it with the same push
    let stopped = echo.with(Push::default().add(Vector3::new(-233.8, 0.0, 0.0), c_swinging.contact.position_on_b, swinging_back.rates.position), &swinging_back, 1);

    // Assert: the energy it held came back to him
    assert!(echo.energy() > 20.0 && stopped.energy().abs() < 1e-2, "{echo:?} then {stopped:?}");
}

/// The share of `echo` (pushed in the host's sample 0) it holds after each of GTA's `reports` (kinetic energy as a
/// share of its energy, taken up), each a new sample.
fn held_after(echo: PushEcho, reports: &[(f32, bool)]) -> Vec<f32> {
    held_after_samples(echo, &reports.iter().enumerate().map(|(i, &(kinetic, taken_up))| (kinetic, taken_up, i as u64 + 1)).collect::<Vec<_>>())
}

/// The share of `echo` it holds after each of `reports` (kinetic energy as a share of its energy, taken up, the host's
/// sample).
fn held_after_samples(echo: PushEcho, reports: &[(f32, bool, u64)]) -> Vec<f32> {
    let given = echo.energy();
    reports.iter().scan(echo, |e, &(kinetic, taken_up, sample)| {
        *e = e.seen(kinetic * given, taken_up, sample);
        Some(e.energy() / given)
    }).collect()
}

fn parked_car_pushed() -> PushEcho {
    let (_, parked, c_parked) = scene(Vector3::ZERO, Vector3::ZERO, 0.0);
    pushed(&parked, Vector3::new(-233.8, 0.0, 0.0), &c_parked)
}

#[test]
fn an_echo_drains_to_each_peak_of_the_motion_gta_shows() {
    // Arrange: GTA takes the push up at once with 60% of its work in the car's motion (its suspension took the rest);
    // the car swings on, its kinetic energy gone at each turn (its spring holds it) and smaller at each peak as the
    // suspension damps it
    let reports = [(0.6, true), (0.3, true), (0.0, true), (0.5, true), (0.2, true), (0.0, true)];

    // Act
    let held = held_after(parked_car_pushed(), &reports);

    // Assert: each peak, once past, is all it still holds
    let expected = [1.0, 0.6, 0.6, 0.6, 0.5, 0.5];
    assert!(held.iter().zip(expected).all(|(h, e)| (h - e).abs() < 1e-4), "{held:?}");
}

#[test]
fn an_echo_gta_took_up_late_waits_for_a_peak_it_was_shown() {
    // Arrange: the solve carried the car through its first swing (GTA had not taken the push up), so the first report
    // after is half-way down that swing, not its peak; the swing back peaks at 90%
    let reports = [(0.9, false), (0.5, false), (0.2, true), (0.05, true), (0.4, true), (0.9, true), (0.7, true)];

    // Act
    let held = held_after(parked_car_pushed(), &reports);

    // Assert
    let expected = [1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 0.9];
    assert!(held.iter().zip(expected).all(|(h, e)| (h - e).abs() < 1e-4), "{held:?}");
}

#[test]
fn an_echo_seen_on_every_solve_tick_of_a_sample_drains_as_if_seen_once() {
    // Arrange: the game runs at half the solve's rate, so each of GTA's samples is seen on two solve ticks; the first
    // is the one the push was made on; the car's swing rises to 90% and falls back
    let swing = [(0.0, true), (0.3, true), (0.6, true), (0.9, true), (0.7, true)];
    let each_twice: Vec<(f32, bool, u64)> =
        std::iter::once((0.0, true, 0)).chain(swing.iter().enumerate().flat_map(|(i, &(k, up))| [(k, up, i as u64 + 1); 2])).collect();

    // Act
    let held = held_after_samples(parked_car_pushed(), &each_twice);

    // Assert: it holds what the samples seen once leave (here: all, until the swing's peak at 90% is past)
    let once = held_after(parked_car_pushed(), &swing);
    let at_sample_ends: Vec<f32> = held.iter().skip(2).step_by(2).copied().collect();
    assert_eq!(at_sample_ends, once, "every tick: {held:?}");
    assert!((once[once.len() - 1] - 0.9).abs() < 1e-4, "{once:?}");
}

#[test]
fn an_echo_of_a_car_gta_shows_at_rest_is_gone() {
    // Arrange: GTA took the push up late and then reports the car still
    let reports = [(0.0, false), (0.0, true), (0.0, true)];

    // Act
    let held = held_after(parked_car_pushed(), &reports);

    // Assert
    assert_eq!(held, [1.0, 1.0, 0.0]);
}

// exchange_bound: what a rider of 200 kg can have given a host body in one 1/60 s solve. Skate space: +y up.
const RIDER_KG: f32 = 200.0;
const DT: f32 = 1.0 / 60.0;
const GRAVITY: Vector3 = Vector3::new(0.0, -9.8, 0.0);

fn exchange(rider_velocity_change: f32, body_mass: f32) -> Exchange {
    Exchange { rider_mass: RIDER_KG, rider_velocity_change, body_mass, ground: Vector3::ZERO, gravity: GRAVITY, dt: DT }
}

/// The rider and a body of `mass` kg as one two-body collision: their reduced mass.
fn reduced(mass: f32) -> f32 {
    RIDER_KG * mass / (RIDER_KG + mass)
}

#[test]
fn a_rider_placed_inside_a_prop_gives_it_nothing_sideways() {
    let pushed_out = Vector3::new(700.0, 0.0, 0.0);

    let not_closing = exchange_bound(pushed_out, 0.0, &exchange(1.0, 600.0));
    let moving_away = exchange_bound(pushed_out, -1.0, &exchange(1.0, 600.0));

    assert_eq!(not_closing, 0.0, "pushed out sideways at 1 m/s by the overlap: he did not close on it");
    assert_eq!(moving_away, 0.0, "moving away from it as he is pushed out");
}

#[test]
fn a_rider_closing_gives_what_he_lost() {
    // 6 m/s into something immovable (held: no mass), slowed by 5 m/s: the third-law bound
    let into_a_wall = exchange_bound(Vector3::new(30.0, 0.0, 0.0), 6.0, &exchange(5.0, 0.0));
    // a change past reversing his closing (restitution > 1) is not his to give
    let past_reversal = exchange_bound(Vector3::new(30.0, 0.0, 0.0), 1.0, &exchange(5.0, 0.0));

    assert!((into_a_wall - RIDER_KG * 5.0).abs() < 1e-3, "{into_a_wall}");
    assert!((past_reversal - RIDER_KG * 2.0).abs() < 1e-3, "{past_reversal}");
}

#[test]
fn a_light_prop_gets_at_most_the_two_body_collision() {
    // a 28 kg fence hit at 5 m/s by a rider who loses 3.7 m/s in the solve (a bail: ground and fall included)
    let bound = exchange_bound(Vector3::new(700.0, 0.0, 0.0), 5.0, &exchange(3.7, 28.0));

    assert!((bound - 2.0 * reduced(28.0) * 5.0).abs() < 1e-2, "{bound}");
    // the fence leaves at no more than an elastic collision gives it: 2 a M / (M + m)
    let fence = bound / 28.0;
    assert!((fence - 2.0 * 5.0 * RIDER_KG / (RIDER_KG + 28.0)).abs() < 1e-3, "{fence}");
}

#[test]
fn a_supported_prop_takes_the_push_its_ground_resists() {
    // a 10 kg box pushed across its floor at 0.5 m/s, its floor resisting 6 N s against the push
    let mut supported = exchange(1.0, 10.0);
    supported.ground = Vector3::new(-6.0, 1.6, 0.0);
    // a held body has no ground of its own in the solve
    let mut held = exchange(1.0, 0.0);
    held.ground = Vector3::new(-6.0, 0.0, 0.0);
    let push = Vector3::new(20.0, 0.0, 0.0);

    let supported_bound = exchange_bound(push, 0.5, &supported);
    let held_bound = exchange_bound(push, 0.5, &held);

    let expected = 2.0 * reduced(10.0) * 0.5 + RIDER_KG / (RIDER_KG + 10.0) * 6.0;
    assert!((supported_bound - expected).abs() < 1e-3, "{supported_bound} vs {expected}");
    assert!((held_bound - RIDER_KG * 1.0).abs() < 1e-3, "{held_bound}");
}

#[test]
fn a_rider_resting_on_a_prop_gives_his_weight_downward_only() {
    let weight = RIDER_KG * 9.8 * DT;

    let down = exchange_bound(Vector3::new(0.0, -2.0, 0.0), 0.0, &exchange(0.0, 0.0));
    let slanted = exchange_bound(Vector3::new(1.0, -1.0, 0.0), 0.0, &exchange(0.0, 0.0));
    let up = exchange_bound(Vector3::new(0.0, 2.0, 0.0), 0.0, &exchange(0.0, 0.0));

    assert!((down - weight).abs() < 1e-4, "{down}");
    assert!((slanted - weight / 2.0f32.sqrt()).abs() < 1e-4, "{slanted}");
    assert_eq!(up, 0.0);
}

#[test]
fn a_prop_resting_on_the_rider_is_held_up_by_its_own_weight() {
    // a 20 kg crate on the rider's shoulder: he pushes it up by its weight
    let weight = 20.0 * 9.8 * DT;

    let up = exchange_bound(Vector3::new(0.0, 4.0, 0.0), 0.0, &exchange(0.0, 20.0));
    let sideways = exchange_bound(Vector3::new(4.0, 0.0, 0.0), 0.0, &exchange(0.0, 20.0));

    assert!((up - weight).abs() < 1e-4, "{up}");
    assert_eq!(sideways, 0.0, "not sideways, and the rider's own weight does not hold it up");
}

#[test]
fn a_prop_its_ground_carries_gets_no_lift_from_the_rider() {
    // a 600 kg cabin standing on its floor, pushed up from inside
    let weight = 600.0 * 9.8 * DT;
    let mut standing = exchange(0.0, 600.0);
    standing.ground = Vector3::new(0.0, weight, 0.0);
    // its floor carries a third of it (tipping on an edge): the rest is the rider's to hold
    let mut tipping = standing;
    tipping.ground = Vector3::new(0.0, weight / 3.0, 0.0);
    let push_up = Vector3::new(0.0, 90.0, 0.0);

    let standing_bound = exchange_bound(push_up, 0.0, &standing);
    let tipping_bound = exchange_bound(push_up, 0.0, &tipping);

    assert_eq!(standing_bound, 0.0);
    assert!((tipping_bound - weight * 2.0 / 3.0).abs() < 1e-3, "{tipping_bound}");
}

#[test]
fn no_impulse_no_bound() {
    let bound = exchange_bound(Vector3::ZERO, 6.0, &exchange(5.0, 20.0));

    assert_eq!(bound, 0.0);
}

#[test]
fn a_contact_begun_without_closing_is_a_placement() {
    let (at_rest, moving_away, skating_into) = (Approach::closing(0.0), Approach::closing(-1.0), Approach::closing(6.0));

    let placed = [at_rest, moving_away, skating_into].map(begins_placed);

    assert_eq!(placed, [true, true, false], "teleported in at rest, moving away as he is pushed out, skating into it");
}

#[test]
fn a_contact_deeper_than_its_closing_explains_is_a_placement() {
    let (mut teleported, mut hit, mut resting) = (Approach::default(), Approach::default(), Approach::default());

    // an idle limb swinging at 1 m/s where the rider was teleported 0.1 m into a wall
    teleported.row(-0.1, 1.0, DT);
    // a board nose closing at 6 m/s, 0.05 m past touching after one solve
    hit.row(0.03, 6.0, DT);
    hit.row(-0.05, 6.0, DT);
    // within the touch tolerance at rest: resting against it
    resting.row(-0.01, 0.0, DT);

    assert!(begins_placed(teleported), "{teleported:?}");
    assert!(!begins_placed(hit), "{hit:?}");
    assert!(!resting.put_inside, "nothing put inside");
    assert_eq!(hit.speed, 6.0, "the fastest row is what the rider brings");
}

#[test]
fn a_board_spinning_into_a_prop_closes_on_it_where_they_touch() {
    // the deck's centre passes alongside the prop (+x), its nose swings into it (+z) at 2 rad/s about +y, 0.4 m out
    let centre = Vector3::new(3.0, 0.0, 0.0);
    let nose = point_velocity(centre, Vector3::new(0.0, 2.0, 0.0), Vector3::ZERO, Vector3::new(-0.4, 0.0, 0.0));
    let prop = Vector3::ZERO;
    // contact normal from the prop (B) to the board (A): the board is on -z of the prop's face
    let normal = Vector3::new(0.0, 0.0, -1.0);
    let mut episodes = ContactEpisodes::default();

    let at_the_point = approach_speed(nose, prop, normal);
    let at_the_centre = approach_speed(centre, prop, normal);
    episodes.begin_solve(1);
    let allowed = episodes.allowed(7, Vector3::new(0.0, 0.0, 40.0), Approach::closing(at_the_point), &exchange(0.5, 60.0));

    assert!((at_the_point - 0.8).abs() < 1e-5, "{at_the_point}");
    assert_eq!(at_the_centre, 0.0);
    assert!(!episodes.is_placed(7), "a swing into the prop is a hit, not a placement");
    assert!((allowed - 2.0 * reduced(60.0) * at_the_point).abs() < 1e-3, "{allowed}");
}

#[test]
fn a_placement_lasts_until_the_two_part_then_a_hit_is_credited() {
    let push = Vector3::new(900.0, 0.0, 0.0);
    let mut episodes = ContactEpisodes::default();

    // teleported straddling its wall: pushed out over three solves, the overlap closing on it at the end
    let mut pushed_out = Vec::new();
    for (solve, approach) in [(1, 0.0), (2, 0.0), (3, 3.0)] {
        episodes.begin_solve(solve);
        let allowed = episodes.allowed(9, push, Approach::closing(approach), &exchange(3.5, 600.0));
        episodes.end_solve([9]);
        pushed_out.push((solve, allowed, episodes.is_placed(9)));
    }
    // a solve in which the solve pushes nothing, but the rider still has contacts with it: not parted yet, and the
    // speed the overlap gave him back into it is not a hit
    episodes.begin_solve(4);
    episodes.end_solve([9]);
    let placed_while_touching = episodes.is_placed(9);
    episodes.begin_solve(5);
    let overlap_speed_back_into_it = episodes.allowed(9, push, Approach::closing(4.0), &exchange(4.0, 600.0));
    episodes.end_solve([9]);
    // a solve without any contact with it: they parted
    episodes.begin_solve(6);
    episodes.end_solve([]);
    let placed_after_parting = episodes.is_placed(9);
    // skating back into it at 2 m/s, slowed by 1.5 m/s
    episodes.begin_solve(7);
    let skating_back = episodes.allowed(9, Vector3::new(-300.0, 0.0, 0.0), Approach::closing(2.0), &exchange(1.5, 600.0));

    for (solve, allowed, placed) in pushed_out {
        assert_eq!(allowed, 0.0, "solve {solve}");
        assert!(placed, "solve {solve}");
    }
    assert!(placed_while_touching);
    assert_eq!(overlap_speed_back_into_it, 0.0);
    assert!(!placed_after_parting);
    assert!(!episodes.is_placed(9));
    assert!((skating_back - RIDER_KG * 1.5).abs() < 1e-3, "{skating_back}");
}

#[test]
fn a_gap_between_solves_or_a_reset_ends_every_contact() {
    let push = Vector3::new(900.0, 0.0, 0.0);
    let mut episodes = ContactEpisodes::default();

    episodes.begin_solve(1);
    episodes.allowed(9, push, Approach::closing(0.0), &exchange(3.5, 600.0));
    episodes.end_solve([9]);
    let placed_at_first = episodes.is_placed(9);
    // the next solve is not the one after: the contact did not carry over
    episodes.begin_solve(3);
    let placed_after_the_gap = episodes.is_placed(9);
    let after_the_gap = episodes.allowed(9, push, Approach::closing(2.0), &exchange(1.0, 600.0));
    episodes.end_solve([9]);
    // the rider moved elsewhere (activate)
    episodes.forget();
    episodes.begin_solve(4);
    let placed_after_the_reset = episodes.is_placed(9);
    let after_the_reset = episodes.allowed(9, push, Approach::closing(0.0), &exchange(1.0, 600.0));

    assert!(placed_at_first);
    assert!(!placed_after_the_gap);
    assert!((after_the_gap - RIDER_KG).abs() < 1e-3, "{after_the_gap}");
    assert!(!placed_after_the_reset);
    assert!(after_the_reset == 0.0);
    assert!(episodes.is_placed(9));
}

#[test]
fn a_contact_gives_a_body_no_more_over_its_solves_than_the_riders_closing_explains() {
    // Arrange: a 179 kg prop met at 2.9 m/s; his parts hang on drive targets that keep them closing on it at 2.9 m/s
    // in the next two solves too, and each solve pushes it with 400 N s
    let (body_kg, approach, push) = (179.0, 2.9, Vector3::new(400.0, 0.0, 0.0));
    let rider_keeps_his_speed = exchange(10.0, body_kg);
    let mut episodes = ContactEpisodes::default();

    // Act
    let mut delivered = Vec::new();
    for solve in 1..=3 {
        episodes.begin_solve(solve);
        let allowed = episodes.allowed(9, push, Approach::closing(approach), &rider_keeps_his_speed);
        delivered.push(allowed.min(400.0));
        episodes.end_solve([9]);
    }

    // Assert: the three solves together get what one collision at his closing explains
    let explained = closing_explains(RIDER_KG, body_kg, approach);
    let total: f32 = delivered.iter().sum();
    assert!((total - explained).abs() < 1e-2, "{delivered:?}: {total} N s against {explained}");
    assert_eq!(delivered[0], 400.0, "the first solve is within it");
}

#[test]
fn a_second_hit_after_he_bounced_back_gets_its_own_collision() {
    // Arrange: he hits the 179 kg prop at 2.9 m/s and its collision is spent; next solve he moves away from it while a
    // row still touches it (bounced back), then pumps into it again at 2.9 m/s
    let (body_kg, push) = (179.0, Vector3::new(400.0, 0.0, 0.0));
    let rider = exchange(10.0, body_kg);
    let explained = closing_explains(RIDER_KG, body_kg, 2.9);
    let mut episodes = ContactEpisodes::default();
    for solve in 1..=2 {
        episodes.begin_solve(solve);
        episodes.allowed(9, push, Approach::closing(2.9), &rider);
        episodes.end_solve([9]);
    }

    // Act
    episodes.begin_solve(3);
    episodes.allowed(9, Vector3::new(1.0, 0.0, 0.0), Approach::closing(0.0), &rider);
    episodes.end_solve([9]);
    episodes.begin_solve(4);
    let second_hit = episodes.allowed(9, push, Approach::closing(2.9), &rider);

    // Assert: what the weights alone allow (no ground, a sideways push) is nothing, so all of it is the collision
    assert!((second_hit - explained).abs() < 1e-2, "{second_hit} N s against {explained}");
}

#[test]
fn a_contact_is_judged_at_its_first_push() {
    // near it for a solve (contacts, no push), then pushed out of an overlap without closing: a placement
    let mut near_then_pushed_out = ContactEpisodes::default();
    // a hit stays a hit while they touch: a later push with nothing closing is still the rider's
    let mut hit_then_pushed = ContactEpisodes::default();

    near_then_pushed_out.begin_solve(1);
    near_then_pushed_out.end_solve([4]);
    near_then_pushed_out.begin_solve(2);
    let pushed_out = near_then_pushed_out.allowed(4, Vector3::new(500.0, 0.0, 0.0), Approach::closing(0.0), &exchange(2.0, 600.0));
    near_then_pushed_out.end_solve([4]);
    hit_then_pushed.begin_solve(1);
    let hit = hit_then_pushed.allowed(5, Vector3::new(100.0, 0.0, 0.0), Approach::closing(2.0), &exchange(0.5, 60.0));
    hit_then_pushed.end_solve([5]);
    hit_then_pushed.begin_solve(2);
    hit_then_pushed.allowed(5, Vector3::new(100.0, 0.0, 0.0), Approach::closing(0.0), &exchange(0.5, 60.0));

    assert_eq!(pushed_out, 0.0);
    assert!(near_then_pushed_out.is_placed(4));
    assert!((hit - RIDER_KG * 0.5).abs() < 1e-3, "{hit}");
    assert!(!hit_then_pushed.is_placed(5));
}

#[test]
fn a_host_driven_impact_is_a_hit_and_its_closing_is_spent() {
    // a prop GTA drives into the rider, struck before the solve: deep in him, the rows no longer closing
    let mut struck = Approach::default();
    struck.row(-0.1, 0.0, DT);
    struck.struck = true;
    let mut struck_closing = Approach::closing(1.0);
    struck_closing.struck = true;
    let mut episodes = ContactEpisodes::default();

    let struck_is_placed = begins_placed(struck);
    episodes.begin_solve(1);
    // the impact spent the closing: the rows' own approach (none) is all the solve may add
    let spent = episodes.allowed(3, Vector3::new(50.0, 0.0, 0.0), struck, &exchange(2.0, 40.0));
    let struck_body_placed = episodes.is_placed(3);
    episodes.end_solve([3]);
    // a placement a host-driven impact strikes becomes a hit
    episodes.begin_solve(2);
    episodes.allowed(4, Vector3::new(50.0, 0.0, 0.0), Approach::closing(0.0), &exchange(2.0, 40.0));
    let placed_before_the_strike = episodes.is_placed(4);
    episodes.end_solve([3, 4]);
    episodes.begin_solve(3);
    let allowed = episodes.allowed(4, Vector3::new(50.0, 0.0, 0.0), struck_closing, &exchange(2.0, 40.0));

    assert!(!struck_is_placed, "{struck:?}");
    assert_eq!(spent, 0.0);
    assert!(!struck_body_placed);
    assert!(placed_before_the_strike);
    assert!(!episodes.is_placed(4));
    assert!((allowed - 2.0 * reduced(40.0) * 1.0).abs() < 1e-3, "{allowed}");
}

#[test]
fn a_placement_is_credited_the_weights_alone() {
    // pushed out of a cabin wall along its floor: the floor resists the push-out, which is still no collision
    let mut on_its_floor = exchange(2.0, 600.0);
    on_its_floor.ground = Vector3::new(-80.0, 98.0, 0.0);
    let mut episodes = ContactEpisodes::default();

    episodes.begin_solve(1);
    let pushed_out = episodes.allowed(9, Vector3::new(500.0, 0.0, 0.0), Approach::closing(0.0), &on_its_floor);
    let pressed_down = episodes.allowed(9, Vector3::new(0.0, -500.0, 0.0), Approach::closing(0.0), &on_its_floor);

    assert_eq!(pushed_out, 0.0);
    assert!((pressed_down - RIDER_KG * 9.8 * DT).abs() < 1e-3, "his weight: {pressed_down}");
}

fn close(a: Vector3, b: Vector3) -> bool {
    (a.x - b.x).abs() < 1e-4 && (a.y - b.y).abs() < 1e-4 && (a.z - b.z).abs() < 1e-4
}

#[test]
fn the_ground_resists_no_more_of_a_push_than_was_reported() {
    let weight = 10.0 * 9.8 * DT;
    // pushed sideways (+x) by 1 N s, its floor's friction resisting 0.35 and carrying its weight
    let sideways_ground = Vector3::new(-0.35, weight, 0.0);
    let sideways = Vector3::new(1.0, 0.0, 0.0);
    // pushed down into the floor by 3 N s and sideways by 1, none of it reported: its floor carries its weight alone
    // (the floor's answer to the downward part is across the push's direction, not along it)
    let pressed_ground = Vector3::new(-0.35, weight + 3.0, 0.0);
    let pressed = Vector3::new(1.0, -3.0, 0.0);
    // lifted by the push: the floor pushes nothing back against it
    let lifted_ground = Vector3::new(0.0, 0.5, 0.0);

    let all_reported = ground_after_bound(sideways_ground, sideways, sideways, GRAVITY);
    let half_reported = ground_after_bound(sideways_ground, sideways, Vector3::new(0.5, 0.0, 0.0), GRAVITY);
    let fifth_reported = ground_after_bound(sideways_ground, sideways, Vector3::new(0.2, 0.0, 0.0), GRAVITY);
    let none_reported = ground_after_bound(sideways_ground, sideways, Vector3::ZERO, GRAVITY);
    let pressed_none_reported = ground_after_bound(pressed_ground, pressed, Vector3::ZERO, GRAVITY);
    let lifted = ground_after_bound(lifted_ground, Vector3::new(0.0, 4.0, 0.0), Vector3::ZERO, GRAVITY);

    assert!(close(all_reported, sideways_ground), "all reported: as solved");
    assert!(close(half_reported, sideways_ground), "still past friction");
    assert!(close(fifth_reported, Vector3::new(-0.2, weight, 0.0)), "{fifth_reported:?}");
    assert!(close(none_reported, Vector3::new(0.0, weight, 0.0)));
    assert!(close(pressed_none_reported, Vector3::new(0.0, weight, 0.0)), "{pressed_none_reported:?}");
    assert!(close(lifted, lifted_ground), "{lifted:?}");
}

const BOARD_PART: usize = 0;
const SKELETON_PART: usize = ATTACHED_REACTION_BASE + 3;
const STATIC_WORLD: usize = ATTACHED_REACTION_BASE + 100;

/// More than any push of these tests: his closing explains all of it.
const CLOSING_EXPLAINS_ALL: f32 = 1000.0;

#[test]
fn the_skater_follows_the_board_with_the_rest_of_a_host_contact_it_met_with_his_mass() {
    let board_share = 0.25;
    let followed = followed_by_skater([(0, BOARD_PART, [-8.0, 0.0, 4.0])], &[board_share], &[CLOSING_EXPLAINS_ALL]);
    assert_eq!(followed, Vector3::new(6.0, 0.0, -3.0), "the board took a quarter of the push back, he takes the rest");
}

#[test]
fn only_the_boards_host_contacts_at_its_share_move_the_skater_with_it() {
    let whole_board = 1.0;
    let rows = [(0, SKELETON_PART, [-8.0, 0.0, 0.0]), (0, STATIC_WORLD, [0.0, 0.0, 50.0]), (1, BOARD_PART, [-8.0, 0.0, 0.0])];
    let followed = followed_by_skater(rows, &[0.25, whole_board], &[CLOSING_EXPLAINS_ALL; 2]);
    assert_eq!(followed, Vector3::ZERO, "his own parts' rows, the prop's ground, and a car the board met alone");
}

#[test]
fn the_skater_follows_no_more_of_a_push_than_his_closing_on_the_prop_explains() {
    // Arrange: the board, a quarter of the assembly, closing at 0.1 m/s on a 28 kg fence jammed against its ground;
    // the solve's overlap recovery pushes the fence with 1080 N s through two board rows
    let board_share = 0.25;
    let explained = closing_explains(RIDER_KG, 28.0, 0.1);
    let rows = [(0, BOARD_PART, [-600.0, 0.0, 0.0]), (0, BOARD_PART + 1, [-480.0, 0.0, 0.0])];

    // Act
    let followed = followed_by_skater(rows, &[board_share], &[explained]);

    // Assert: he takes the rest of the collision his closing explains, not of the recovery
    assert!((followed.x - (1.0 - board_share) * explained).abs() < 1e-3, "{followed:?} against {explained}");
    assert_eq!((followed.y, followed.z), (0.0, 0.0));
}

#[test]
fn a_contact_the_rider_does_not_close_on_moves_the_skater_with_nothing() {
    let followed = followed_by_skater([(0, BOARD_PART, [-50.0, 0.0, 0.0])], &[0.25], &[closing_explains(RIDER_KG, 10.0, -0.5)]);

    assert_eq!(followed, Vector3::ZERO);
}

#[test]
fn a_closing_explains_the_two_body_collision_and_against_an_immovable_body_his_whole_mass() {
    let light = closing_explains(RIDER_KG, 28.0, 5.0);
    let immovable = closing_explains(RIDER_KG, 0.0, 5.0);

    assert!((light - 2.0 * reduced(28.0) * 5.0).abs() < 1e-3, "{light}");
    assert!((immovable - 2.0 * RIDER_KG * 5.0).abs() < 1e-3, "{immovable}");
}
