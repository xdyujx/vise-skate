// Written by worthlessnorms for GTA VI (vise-skate): contact exchange with a GTA prop while GTA lags (Apache-2.0, see NOTICE).
//! A struck prop is carried forward in the solve until GTA's own state takes the push over, so the stale pose GTA
//! keeps reporting for a few ticks is not pushed again. Offline with the real Skate engine; ignored, they need the
//! converted Skate data (SKATEV_DATA_ROOT):
//!   SKATEV_DATA_ROOT=<dir>\assets cargo test --release -p skatev-runtime --lib dynamic_exchange -- --ignored --nocapture
//! The host bodies reach the session as the worker sends them: `dynamic::Templates` turns each GTA body into its
//! dynamic triangles and its contact-exchange proxy (real mass), and both are installed before every tick.
//! A prop's proxy rests on the static world in the solve (ground support), so a light box holds a landing rider and a
//! push on it meets the floor's friction.
use bevy_math::{Quat, Vec3};
use skate_host::bridge::{Controls, Session};


/// GTA-space flat floor at z = 0, 60 m across, around the origin (Skate space, counterclockwise from above).
fn floor() -> Vec<[[f32; 3]; 3]> {
    let s = |x: f32, y: f32| crate::coords::to_skate(Vec3::new(x, y, 0.0)).to_array();
    let l = 30.0;
    vec![[s(-l, -l), s(l, -l), s(l, l)], [s(-l, -l), s(l, l), s(-l, l)]]
}

/// Prop tag: kind 2 (object) in bits 28..30, as the host tags props.
const BOX_TAG: u32 = 2 << 28 | 5;
/// The box: GTA's mass and the half extents (GTA space, m) of a 0.5 m crate.
const BOX_KG: f32 = 10.0;
const BOX_HALF: f32 = 0.25;
/// Where the box stands (GTA y, m) and where the rider starts (GTA y): 3 m of run-up.
const BOX_Y: f32 = 0.0;
const START_Y: f32 = -3.0;
/// The rider's speed toward the box (m/s).
const SPEED: f32 = 6.0;
/// Ticks GTA keeps reporting the box at rest at its original pose after the first push (its lag).
const LAG_TICKS: usize = 6;
/// The brief's tolerance: the lagging host's impulses over the lag may differ from the exchange by this fraction.
const EXCHANGE_TOLERANCE: f32 = 0.1;
/// The rider is not dragged by stale-pose pushes: after the lag the deck's horizontal speed against the lagging host
/// is within this fraction of the speed against the no-lag host (an absolute 4 m/s would assume the board keeps its
/// speed through the exchange; the no-lag ride is the reference).
const RIDER_SPEED_TOLERANCE: f32 = 0.1;

/// How the host reports the box each tick.
#[derive(Clone, Copy)]
enum Host {
    /// GTA lags: the box at rest at its original pose whatever was pushed.
    Lagging,
    /// GTA applies every reported impulse before the next tick: the box's velocity gains the impulse's horizontal part
    /// over its mass (its floor carries the vertical part) and it moves on at that velocity. No friction: an ideal host,
    /// the reference for one contact's exchange.
    Following,
    /// GTA lags, and from the tick after the first push flags the box held (the plugin's readback found it a fixture).
    HeldAfterPush,
    /// GTA drives the box into the standing rider at `DRIVEN_SPEED` and keeps it going (it lags the push).
    DrivenInto,
    /// GTA drives the box across the rider's path, speeding up at `DRIVE_ACCEL` (a car pulling away), and never takes
    /// up the push: its own motion keeps changing during the carry.
    Driving,
    /// GTA holds the box in place from the start (`SV_BODY_HELD`: a fixture).
    Held,
    /// No box: the same ride on the empty floor, the reference for what the box costs the rider.
    Absent,
    /// GTA keeps the box where it stands, sprung on its ground (a parked car on its suspension, undamped: it gives back
    /// all it was given): each push's velocity change goes into a spring of `SPRUNG_HZ`, and GTA reports the box's
    /// velocity on it.
    Sprung,
    /// Someone drives the box away ahead of the rider at `PULLING_AWAY` (GTA takes his pushes up at once, as
    /// `Following`); `REVERSES_AFTER` ticks after his first push the driver reverses it into him at `REVERSING`.
    Reversing,
}

/// `Host::DrivenInto`: where the box starts (GTA y, m; it comes toward the rider along -y) and its speed (m/s).
const DRIVEN_FROM_Y: f32 = START_Y + 2.0;
const DRIVEN_SPEED: f32 = 4.0;
/// `Host::Driving`: where the box starts (GTA x, m: its centre crosses the rider's line about when the rider gets
/// there), its starting speed along +x (m/s) and its acceleration (m/s^2).
const DRIVE_FROM_X: f32 = -0.6;
const DRIVE_SPEED: f32 = 1.0;
const DRIVE_ACCEL: f32 = 2.0;
/// `Host::Reversing`: the box's speed away from the rider until its driver reverses (m/s), the ticks after his first
/// push that the driver reverses it, and its speed back into him (m/s).
const PULLING_AWAY: f32 = 2.0;
const REVERSES_AFTER: usize = 20;
const REVERSING: f32 = 1.0;
/// `Host::Sprung`: the spring's natural frequency (Hz; a car's body on its suspension).
const SPRUNG_HZ: f32 = 1.5;

/// The box as the host samples it: its centre and velocity (GTA space), `held` as the plugin flags it.
fn box_body(centre: Vec3, velocity: Vec3, held: bool, mass_kg: f32) -> crate::dynamic::HostBody {
    sized_box_body(centre, Vec3::splat(BOX_HALF), velocity, held, mass_kg)
}

/// `box_body` with its own half extents (GTA space, m).
fn sized_box_body(centre: Vec3, half_extents: Vec3, velocity: Vec3, held: bool, mass_kg: f32) -> crate::dynamic::HostBody {
    let fallback = crate::dynamic::HostBox { tag: BOX_TAG, center: centre, rotation: Quat::IDENTITY, half_extents };
    crate::dynamic::HostBody {
        model: 0,
        position: centre,
        axes: [Vec3::X, Vec3::Y, Vec3::Z],
        fallback,
        allow_box: true,
        velocity: Some((velocity, Vec3::ZERO)),
        grab_point: None,
        mass_kg,
        held,
        no_reply: false, driven: false,
    }
}

struct Tick {
    /// This tick's impulses on the box the host applies, summed (GTA space, N s).
    impulse: Vec3,
    /// This tick's impulses on the box reported flagged `no_reply` (the host records them, never applies them), summed.
    unapplied: Vec3,
    /// The deck's horizontal speed after the tick (m/s).
    speed: f32,
    /// The skater's horizontal speed over the tick (GTA space, m/s): the animation root's motion over the tick.
    body_speed: f32,
    /// The deck's centre after the tick (GTA space).
    deck: Vec3,
    /// The deck's nose pitch after the tick (sine: + nose up).
    pitch: f32,
    state: String,
    /// Where the board or skater touched the box's triangles this tick (GTA space), if it did.
    touch: Option<Vec3>,
    /// The points of this tick's impulses on the box, as reported to the host (GTA space).
    points: Vec<Vec3>,
    /// Host-driven impacts this tick (any entity).
    impacts: usize,
    /// The skeleton contact reports this tick's host-driven impacts handed to the rider's collision feedback (bails).
    impact_reports: usize,
    /// The box's velocity as the host reported it for this tick (Skate space).
    reported: Vec3,
    /// The box's centre as the host reported it for this tick (GTA space).
    centre: Vec3,
    /// The box's carry as this tick's solve built it, if it had one.
    carry: Option<skate_host::bridge::HostCarry>,
    /// The box rested on the static world in this tick's solve (ground support).
    supported: bool,
    /// The board and skater assembly's horizontal speed after the tick: its momentum over its mass (m/s).
    rider_speed: f32,
}

/// The box and the rider's run-up of one ride.
#[derive(Clone, Copy)]
struct Setup {
    box_kg: f32,
    /// The rider's speed toward the box (m/s).
    speed: f32,
    /// False: the box has no ground support in the solve (`Session::set_host_support`, test builds only): a free body.
    supported: bool,
    /// `Host::DrivenInto`: how much farther (m) than `DRIVEN_FROM_Y` the box starts from the rider.
    lead: f32,
    /// How high (m) above the static floor GTA reports the box resting: it stands on something the solve's static world
    /// does not have (a car roof, another prop). 0: on the floor.
    raise: f32,
    /// The box is a mission entity or a script mover (`SV_BODY_NO_REPLY`): GTA is never pushed.
    no_reply: bool,
    /// The box's half height (m); its other half extents are `BOX_HALF`.
    half_height: f32,
    /// The tick the rider is sent toward the box at `speed` a second time (none: once, at the start).
    again: Option<usize>,
    /// Someone drives the box (`SV_BODY_DRIVEN`).
    driven: bool,
    /// The solve ticks per GTA sample of the box (the game's frames are this many times slower than the solve's).
    ticks_per_sample: usize,
}

/// The carry rides: the free 10 kg box at 6 m/s. Free (no ground support): their reference host (`Host::Following`)
/// applies the pushes without friction, so a box the solve holds back with its floor's friction would part from it
/// (with support the lever arms differed by 6 mm, the 6-tick sums by 10.1%). Support has its own tests below.
const FREE_BOX: Setup = Setup { box_kg: BOX_KG, speed: SPEED, supported: false, lead: 0.0, raise: 0.0, no_reply: false, half_height: BOX_HALF, again: None, driven: false, ticks_per_sample: 1 };

/// One ride: its ticks, the support contacts' friction coefficient, the solve's period (s), its gravity (m/s^2) and
/// the board and skater assembly's mass (kg).
struct Run {
    ticks: Vec<Tick>,
    friction: f32,
    dt: f32,
    gravity: f32,
    rider_kg: f32,
}

/// Ride into the box at `SPEED` (stand still for `Host::DrivenInto`) with the plugin's riding collision mask
/// (WORLD_COLLISION 4). The host bodies reach the session as the worker sends them (`Templates::geometry` +
/// `Templates::proxies`, installed before each tick). Returns every tick from the boost on.
fn ride(root: &std::path::Path, ticks: usize, host: Host) -> Vec<Tick> {
    ride_with(root, ticks, host, FREE_BOX).ticks
}

/// `ride` with the box and run-up of `setup`.
fn ride_with(root: &std::path::Path, ticks: usize, host: Host, setup: Setup) -> Run {
    let start = Vec3::new(0.0, START_Y, 0.1);
    let dir = crate::coords::to_skate(Vec3::Y);
    let heading = dir.x.atan2(dir.z);
    let spawn = crate::coords::to_skate(start).to_array();
    let triangles = floor();
    let tags = vec![0; triangles.len()];
    let mut s = Session::new_tagged(root, triangles, tags, Vec::new(), spawn, heading).unwrap();
    s.set_host_support(setup.supported);
    s.activate(spawn, heading).unwrap();
    for _ in 0..30 {
        s.tick(Controls::default()).unwrap();
    }
    let dt = s.period();
    let mut templates = crate::dynamic::Templates::new(None);
    let (mut centre, mut velocity) = match host {
        Host::DrivenInto => (Vec3::new(0.0, DRIVEN_FROM_Y + setup.lead, setup.half_height), Vec3::new(0.0, -DRIVEN_SPEED, 0.0)),
        Host::Driving => (Vec3::new(DRIVE_FROM_X, BOX_Y, setup.half_height), Vec3::new(DRIVE_SPEED, 0.0, 0.0)),
        Host::Reversing => (Vec3::new(0.0, BOX_Y, setup.half_height), Vec3::new(0.0, PULLING_AWAY, 0.0)),
        _ => (Vec3::new(0.0, BOX_Y, setup.half_height), Vec3::ZERO),
    };
    centre.z += setup.raise;
    let tag = BOX_TAG | crate::dynamic::DYNAMIC_TAG;
    let mut pushed = false;
    // `Host::Sprung`: the box's displacement on its spring (m); its velocity is `velocity`
    let mut sprung = Vec3::ZERO;
    let mut first_push: Option<usize> = None;
    // GTA's last sample of the box: its velocity (Skate space) and centre
    let (mut reported, mut reported_centre) = (Vec3::ZERO, centre);
    let mut out = Vec::new();
    let root_at = |s: &Session| crate::coords::from_skate(s.pose().root.w_axis.truncate());
    let mut root = root_at(&s);
    for t in 0..ticks {
        if (t == 0 || setup.again == Some(t)) && !matches!(host, Host::DrivenInto) {
            s.queue_velocity_boost((dir * setup.speed).to_array(), false);
        }
        if t % setup.ticks_per_sample == 0 {
            (reported, reported_centre) = (crate::coords::to_skate(velocity), centre);
            let held = matches!(host, Host::Held) || matches!(host, Host::HeldAfterPush) && pushed;
            let mut the_box = sized_box_body(centre, Vec3::new(BOX_HALF, BOX_HALF, setup.half_height), velocity, held, setup.box_kg);
            the_box.no_reply = setup.no_reply;
            the_box.driven = setup.driven;
            let bodies = if matches!(host, Host::Absent) { Vec::new() } else { vec![the_box] };
            let (dynamic, _) = templates.geometry(&bodies);
            dynamic.install(&mut s);
            s.set_host_bodies(templates.proxies(&bodies));
        }
        s.tick(Controls::default()).unwrap();
        let (flagged, mine): (Vec<_>, Vec<_>) = s.take_host_impulses().into_iter().filter(|i| i.tag == tag).partition(|i| i.no_reply);
        let sum = |rows: &[skate_host::bridge::HostImpulse]| {
            rows.iter().fold(Vec3::ZERO, |sum, i| sum + crate::coords::from_skate(Vec3::from_array(i.impulse)))
        };
        let (impulse, unapplied) = (sum(&mine), sum(&flagged));
        let points = mine.iter().map(|i| crate::coords::from_skate(Vec3::from_array(i.point))).collect();
        let impacts = s.take_host_impacts().len();
        let impact_reports = s.host_impact_reports();
        let carry = s.host_carry(tag);
        pushed |= impulse != Vec3::ZERO;
        first_push = first_push.or((impulse != Vec3::ZERO).then_some(t));
        match host {
            Host::Following => velocity += Vec3::new(impulse.x, impulse.y, 0.0) / setup.box_kg,
            Host::Driving => velocity.x += DRIVE_ACCEL * dt,
            Host::Reversing if first_push.is_some_and(|p| t >= p + REVERSES_AFTER) => velocity = Vec3::new(0.0, -REVERSING, 0.0),
            Host::Reversing => velocity += Vec3::new(impulse.x, impulse.y, 0.0) / setup.box_kg,
            Host::Sprung => {
                // exact over the tick: the spring keeps the energy, (x, v / w) turns by w dt
                velocity += Vec3::new(impulse.x, impulse.y, 0.0) / setup.box_kg;
                let w = std::f32::consts::TAU * SPRUNG_HZ;
                let (sin, cos) = (w * dt).sin_cos();
                (sprung, velocity) = (sprung * cos + velocity * (sin / w), velocity * cos - sprung * (w * sin));
            }
            _ => {}
        }
        if !matches!(host, Host::Sprung) {
            centre += velocity * dt;
        }
        let v = s.pose().velocity;
        let deck = crate::coords::from_skate(Vec3::from_array(s.deck().0));
        let pitch = (Quat::from_array(s.deck().1) * Vec3::Z).y;
        let touch = s
            .dynamic_hits()
            .iter()
            .find(|h| h.0 == tag)
            .map(|h| crate::coords::from_skate(Vec3::from_array(h.1)));
        let root_now = root_at(&s);
        let body_speed = (root_now - root).truncate().length() / dt;
        root = root_now;
        let supported = s.host_supported().contains(&tag);
        let (rider_kg, momentum) = s.rider_momentum();
        let rider_speed = momentum[0].hypot(momentum[2]) / rider_kg;
        out.push(Tick { impulse, unapplied, speed: v.x.hypot(v.z), body_speed, deck, pitch, state: s.quirk_state().state, touch, points, impacts, impact_reports, reported, centre: reported_centre, carry, supported, rider_speed });
    }
    Run { ticks: out, friction: s.host_support_friction(), dt, gravity: Vec3::from_array(s.gravity()).length(), rider_kg: s.rider_momentum().0 }
}

fn print(what: &str, run: &[Tick]) {
    println!("== {what}");
    for (t, k) in run.iter().enumerate() {
        println!(
            "{t:3} {:<22} rider {:.2} m/s body {:.2} m/s deck y {:+.3} z {:.3} pitch {:+.3} |h| {:.2} m/s impulse on the box ({:+.2},{:+.2},{:+.2}) |{:.2}| N s{}{}, touched at {}{}, carry {}",
            k.state, k.rider_speed, k.body_speed, k.deck.y, k.deck.z, k.pitch, k.speed, k.impulse.x, k.impulse.y, k.impulse.z, k.impulse.length(),
            if k.supported { " supported" } else { "" },
            if k.impacts > 0 { format!(" ({} host impacts)", k.impacts) } else { String::new() },
            k.touch.map_or("-".to_string(), |p| format!("({:+.4},{:+.4},{:+.4})", p.x, p.y, p.z)),
            k.points.iter().map(|p| format!(" @({:+.3},{:+.3},{:+.3})", p.x, p.y, p.z)).collect::<String>(),
            k.carry.map_or("-".to_string(), |c| format!(
                "v ({:+.3},{:+.3},{:+.3}) over reported ({:+.3},{:+.3},{:+.3}) spin |{:.4}| offset ({:+.3},{:+.3},{:+.3}) tick {}",
                c.velocity[0], c.velocity[1], c.velocity[2], k.reported.x, k.reported.y, k.reported.z,
                Vec3::from_array(c.spin).length(), c.offset[0], c.offset[1], c.offset[2], c.ticks
            ))
        );
    }
}

/// The first tick with an impulse on the box and the sum over it and the next `LAG_TICKS - 1` ticks.
fn lag_window(run: &[Tick]) -> (usize, Vec3) {
    let first = run.iter().position(|k| k.impulse != Vec3::ZERO).expect("the rider never touched the box");
    assert!(first + LAG_TICKS <= run.len(), "the run ended inside the lag window");
    (first, run[first..first + LAG_TICKS].iter().fold(Vec3::ZERO, |s, k| s + k.impulse))
}

/// WORLD_COLLISION is process-wide: rides that set it take turns (this module's and deck_ground_tests').
pub(crate) fn riding_mask_turn() -> std::sync::MutexGuard<'static, ()> {
    static TURN: std::sync::Mutex<()> = std::sync::Mutex::new(());
    TURN.lock().unwrap_or_else(|e| e.into_inner())
}

/// Runs `f` with the plugin's riding mask (WORLD_COLLISION 4), in turn.
fn with_riding_mask<T>(f: impl FnOnce() -> T) -> T {
    let _turn = riding_mask_turn();
    let before = skate_host::bridge::WORLD_COLLISION.swap(4, std::sync::atomic::Ordering::Relaxed);
    let out = f();
    skate_host::bridge::WORLD_COLLISION.store(before, std::sync::atomic::Ordering::Relaxed);
    out
}

/// The rider rolls at 6 m/s into a free 10 kg box on flat ground; GTA keeps reporting the box at rest where it stood
/// for 6 ticks. The solve must carry the struck box on, not push its stale pose again every tick: the impulses of
/// those 6 ticks sum to within 10% of the one-contact exchange, and the rider is not dragged.
///
/// The one-contact exchange is measured, not taken from tick 1 alone: Skate's solve spreads one contact over more
/// than one tick (the first tick's contact is the wheel's, the board meets the box fully the next tick; the box leaves
/// slower than the rider and is met again while it is in the way). The reference is the same ride against a host
/// that applies every impulse before the next tick (`Host::Following`), so whatever the lagging host adds is a push
/// from the stale pose. Tick 1 alone is printed beside it.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn struck_prop_not_repushed_from_stale_pose() {
    let root = crate::skate_data_root();
    let (lagging, following) = with_riding_mask(|| (ride(&root, 50, Host::Lagging), ride(&root, 50, Host::Following)));
    print("GTA lagging", &lagging);
    print("GTA following", &following);
    let (first, lagged) = lag_window(&lagging);
    let (reference_first, exchange) = lag_window(&following);
    let speed = lagging[first + LAG_TICKS - 1].speed;
    println!(
        "first contact tick {first}: tick 1 alone |{:.2}| N s; over {LAG_TICKS} ticks GTA lagging |{:.2}| N s, GTA following |{:.2}| N s (off by {:.2}); rider {speed:.2} m/s",
        lagging[first].impulse.length(), lagged.length(), exchange.length(), (lagged - exchange).length()
    );
    // The pushes are reported where GTA has the box: GTA takes the lever arm from the pose it reports. The lagging
    // host's box stands still while the solve carries it on; the following host's box is where the solve has it. The
    // same contacts give the same lever arm about each host's reported centre (the furthest point along the push per
    // tick, GTA y). One reported in the carried frame is off by the carry's offset (solve minus host position): the
    // two rides' lever arms may differ by less than that, as their contacts drift apart, never by that much.
    let reach = |k: &Tick| k.points.iter().map(|p| p.y - k.centre.y).fold(f32::MIN, f32::max);
    let carried = |k: &Tick| k.carry.map_or(0.0, |c| Vec3::from_array(c.offset).length());
    let mut carried_frame = Vec::new();
    for t in first..first + LAG_TICKS {
        let (a, b) = (&lagging[t], &following[t]);
        if a.points.is_empty() || b.points.is_empty() {
            continue;
        }
        let differ = (reach(a) - reach(b)).abs();
        println!(
            "tick {t}: lever arm along the push, GTA lagging {:+.4} m, GTA following {:+.4} m; the carry's offset {:.4} m",
            reach(a), reach(b), carried(a)
        );
        if differ > 0.0 && differ >= carried(a) {
            carried_frame.push((t, differ, carried(a)));
        }
    }
    println!("rider with GTA following {:.2} m/s", following[first + LAG_TICKS - 1].speed);
    let reference = following[first + LAG_TICKS - 1].speed;

    assert_eq!(first, reference_first, "the rides differ before the first contact");
    assert!(carried_frame.is_empty(), "impulse points reported in the carried frame (tick, lever arms differ by, carry offset): {carried_frame:?}");
    assert!(
        (lagged - exchange).length() <= EXCHANGE_TOLERANCE * exchange.length(),
        "the box was pushed again from its stale pose: {LAG_TICKS}-tick sum {lagged:?} vs the exchange {exchange:?}"
    );
    assert!(
        (speed - reference).abs() <= RIDER_SPEED_TOLERANCE * reference,
        "the rider was dragged by the stale box: {speed:.2} m/s after {LAG_TICKS} ticks, {reference:.2} m/s with GTA following"
    );
}


/// f32 rounding slack (m/s) between the carried velocity and the same sum done in the test.
const CARRY_SLACK: f32 = 1e-4;

/// Numerical slack (m) for a touch point lying on the box's surface.
const ON_SURFACE: f32 = 0.001;

/// Distance (m) from `p` to the surface of the box where GTA keeps it (GTA space).
fn off_box_surface(p: Vec3) -> f32 {
    let centre = Vec3::new(0.0, BOX_Y, BOX_HALF);
    let q = (p - centre).abs() - Vec3::splat(BOX_HALF);
    let outside = q.max(Vec3::ZERO).length();
    let inside = q.max_element().min(0.0);
    (outside + inside).abs()
}

/// GTA holds some props in place until uprooted; the plugin flags one held only after a readback after the push. Once
/// the box arrives held its carry ends at once: the solve stops moving it (and its triangles) ahead of where GTA keeps
/// it, so every touch after that is on the box where GTA holds it, not on a box predicted to be moving away.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn struck_prop_carry_ends_when_gta_holds_it() {
    let root = crate::skate_data_root();
    let run = with_riding_mask(|| ride(&root, 50, Host::HeldAfterPush));
    print("GTA holds the box after the first push", &run);
    let (first, _) = lag_window(&run);
    let off: Vec<f32> = run[first + 1..].iter().filter_map(|k| k.touch.map(off_box_surface)).collect();
    let worst = off.iter().copied().fold(0.0f32, f32::max);
    println!("first contact tick {first}: {} touches after the hold, furthest {worst:.4} m off the box where GTA holds it", off.len());
    assert!(!off.is_empty(), "the rider never touched the held box");
    assert!(worst <= ON_SURFACE, "the held box was still carried away from where GTA holds it: touched {worst:.4} m off its surface");
}

/// A host-driven impact (GTA drives a light box into the standing rider) changes the proxy's spin for that solve
/// (`host_impact`, I^-1 (r x J)); the carry that follows keeps no spin for a prop: the proxy has no ground under it, so
/// a free-body spin would swing the box into the rider (the bounce the linear-only row pushes avoid).
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn struck_prop_driven_into_rider_carries_no_spin() {
    let root = crate::skate_data_root();
    let run = with_riding_mask(|| ride(&root, 50, Host::DrivenInto));
    print("GTA drives the box into the standing rider", &run);
    let (first, _) = lag_window(&run);
    let carried: Vec<f32> = run[first + 1..].iter().filter_map(|k| k.carry.map(|c| Vec3::from_array(c.spin).length())).collect();
    let worst = carried.iter().copied().fold(0.0f32, f32::max);
    println!("first contact tick {first}: {} carried ticks, largest carried spin {worst:.6} rad/s", carried.len());

    assert!(run[first].impacts > 0, "the first push on the box was not a host-driven impact");
    assert!(!carried.is_empty(), "the struck box was not carried");
    assert_eq!(worst, 0.0, "the carried box keeps a spin of {worst} rad/s");
}

/// GTA drives the box across the rider's path, speeding up, and never takes up the push: the carry rides on GTA's own
/// motion (the host's velocity now plus the part of the push not taken over), it does not freeze the velocity of the
/// push's tick. Checked on every carried tick without a push of its own (a push re-bases the carry after the tick's
/// solve built it).
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn struck_prop_carried_on_top_of_the_hosts_own_motion() {
    let root = crate::skate_data_root();
    let run = with_riding_mask(|| ride(&root, 60, Host::Driving));
    print("GTA drives the box across, speeding up", &run);
    let quiet: Vec<(&Tick, skate_host::bridge::HostCarry)> =
        run.iter().filter(|k| k.impulse == Vec3::ZERO).filter_map(|k| k.carry.map(|c| (k, c))).collect();
    assert!(quiet.len() >= 2, "too few carried ticks without a push ({})", quiet.len());
    let mut worst = 0.0f32;
    for (k, c) in &quiet {
        let (start, change) = (Vec3::from_array(c.start), Vec3::from_array(c.change));
        let taken = if change.length_squared() > 0.0 { ((k.reported - start).dot(change) / change.length_squared()).clamp(0.0, 1.0) } else { 0.0 };
        let expected = k.reported + change * (1.0 - taken);
        worst = worst.max((Vec3::from_array(c.velocity) - expected).length());
    }
    let (a, b) = (quiet[0], quiet[quiet.len() - 1]);
    let host_change = (b.0.reported - a.0.reported).length();
    let carry_change = (Vec3::from_array(b.1.velocity) - Vec3::from_array(a.1.velocity)).length();
    println!(
        "{} carried ticks without a push: carried velocity off the host's velocity + the untaken push by at most {worst:.6} m/s; \
         over them the host's velocity changed {host_change:.3} m/s, the carried velocity {carry_change:.3} m/s",
        quiet.len()
    );
    assert!(worst <= CARRY_SLACK, "the carried velocity is not the host's velocity + the untaken push (off by {worst} m/s)");
    assert!(host_change > 0.0 && carry_change > 0.5 * host_change, "the carry froze while GTA's own motion changed");
}

/// The supported box: GTA's mass (kg) of a light 0.5 m crate (`BOX_HALF`).
const LIGHT_KG: f32 = 15.0;
/// The landing: the rider starts this far (m) above where he rests (on the box top, or on the floor for the reference).
const DROP_M: f32 = 0.5;
/// The landing's limits (brief): the rider rests within `HOLD_M` of the box top + his riding offset by `HOLD_TICKS`
/// ticks after the first touch, and the box receives at least `HOLD_SHARE` of the downward momentum brought onto it.
const HOLD_M: f32 = 0.03;
const HOLD_TICKS: usize = 10;
const HOLD_SHARE: f32 = 0.9;
/// Ticks after `HOLD_TICKS` the rider must stay held (he stopped, he did not pass through on the way down).
const HELD_FOR: usize = 10;
/// The push: the rider rolls into the box at this speed (m/s).
const PUSH_SPEED: f32 = 3.0;

/// One tick of a drop (GTA space): the root's and the deck's height after it, the impulse reported on the box in it,
/// the physical board's downward momentum going into it.
struct Drop {
    root: f32,
    deck: f32,
    impulse: Vec3,
    down: f32,
    state: String,
}

/// One drop: the riding offsets (root, deck: their height over the flat floor at rest), the physical board's mass (kg),
/// the solve's gravity (m/s^2) and period (s), and the ticks from the teleport.
struct Fall {
    offsets: (f32, f32),
    board_kg: f32,
    gravity: f32,
    dt: f32,
    ticks: Vec<Drop>,
}

/// The rider rests on the flat floor, then is teleported `DROP_M` above where he would rest on the box's top (`with_box`)
/// or on the floor, and falls. GTA keeps reporting the 15 kg box at rest where it stands (GTA's floor holds it).
fn drop(root: &std::path::Path, with_box: bool) -> Fall {
    let dir = crate::coords::to_skate(Vec3::Y);
    let heading = dir.x.atan2(dir.z);
    let start = crate::coords::to_skate(Vec3::new(0.0, START_Y, 0.1)).to_array();
    let triangles = floor();
    let tags = vec![0; triangles.len()];
    let mut s = Session::new_tagged(root, triangles, tags, Vec::new(), start, heading).unwrap();
    s.activate(start, heading).unwrap();
    for _ in 0..30 {
        s.tick(Controls::default()).unwrap();
    }
    let root_at = |s: &Session| crate::coords::from_skate(s.pose().root.w_axis.truncate()).z;
    let deck_at = |s: &Session| crate::coords::from_skate(Vec3::from_array(s.deck().0)).z;
    let offsets = (root_at(&s), deck_at(&s));
    let top = if with_box { 2.0 * BOX_HALF } else { 0.0 };
    let mut templates = crate::dynamic::Templates::new(None);
    let tag = BOX_TAG | crate::dynamic::DYNAMIC_TAG;
    let bodies = [box_body(Vec3::new(0.0, BOX_Y, BOX_HALF), Vec3::ZERO, false, LIGHT_KG)];
    let install = |s: &mut Session, templates: &mut crate::dynamic::Templates| {
        if with_box {
            let (dynamic, _) = templates.geometry(&bodies);
            dynamic.install(s);
            s.set_host_bodies(templates.proxies(&bodies));
        }
    };
    install(&mut s, &mut templates);
    let above = crate::coords::to_skate(Vec3::new(0.0, BOX_Y, top + offsets.0 + DROP_M)).to_array();
    s.activate(above, heading).unwrap();
    s.take_host_impulses();
    let mut out = Vec::new();
    for _ in 0..60 {
        install(&mut s, &mut templates);
        let (_, before) = s.board_momentum();
        s.tick(Controls::default()).unwrap();
        let impulse = s
            .take_host_impulses()
            .into_iter()
            .filter(|i| i.tag == tag)
            .fold(Vec3::ZERO, |sum, i| sum + crate::coords::from_skate(Vec3::from_array(i.impulse)));
        let down = -crate::coords::from_skate(Vec3::from_array(before)).z;
        out.push(Drop { root: root_at(&s), deck: deck_at(&s), impulse, down, state: s.quirk_state().state });
    }
    Fall { offsets, board_kg: s.board_momentum().0, gravity: Vec3::from_array(s.gravity()).length(), dt: s.period(), ticks: out }
}

/// A 15 kg, 0.5 m box rests on flat ground (GTA keeps reporting it at rest: GTA's floor holds it). The rider drops
/// onto its top from 0.5 m. The box's ground holds it in the solve as the floor holds him:
/// - by 10 ticks after the first touch the board rests within 3 cm of the box top + its riding offset (its height over
///   flat ground) and stays there;
/// - the box receives at least 90% of the downward momentum the board brings onto it (reported impulses over those 10
///   ticks, less the board's weight over them: what it carries of the board at rest is not the landing's momentum);
/// - his root follows, tick for tick, the same drop onto the flat floor, raised by the box, within 3 cm.
///
/// Skate's rider is the board alone for what he stands on: the skater's bodies (~190 of ~200 kg here) hang on their
/// animation drives, whose targets are static. On the flat floor too, his root dips ~19 cm in the landing (the knees
/// take it) and is back at rest ~18 ticks after the touch, and the floor carries the board's weight and momentum only
/// (see the report of task 5). The brief's limits are applied to the board, and the root to the floor landing.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn landing_on_supported_light_box_holds_rider() {
    let root = crate::skate_data_root();
    let (fall, floor_fall) = with_riding_mask(|| (drop(&root, true), drop(&root, false)));
    let ((root_offset, deck_offset), run, floor_run) = (fall.offsets, &fall.ticks, &floor_fall.ticks);
    let top = 2.0 * BOX_HALF;
    let target = top + deck_offset;
    println!("== drop onto the box: riding offsets root {root_offset:.3} m, deck {deck_offset:.3} m; board rest target {target:.3} m");
    for (t, (k, f)) in run.iter().zip(floor_run).enumerate() {
        println!(
            "{t:3} {:<22} deck z {:.3} ({:+.3} off) root z {:.3} (floor drop + box {:+.3}) board down momentum {:7.2} N s going in, impulse on the box ({:+.2},{:+.2},{:+.2}) N s",
            k.state, k.deck, k.deck - target, k.root, k.root - (f.root + top), k.down, k.impulse.x, k.impulse.y, k.impulse.z
        );
    }
    let first = run.iter().position(|k| k.impulse != Vec3::ZERO).expect("the rider never touched the box");
    println!("first touch tick {first}");
    assert!(first + HOLD_TICKS + HELD_FOR <= run.len(), "the run ended before the hold was checked");
    let momentum = run[first].down;
    // What the box carries over the window beyond the board's weight (its weight impulse over the ticks): the
    // momentum the board brought onto it.
    let weight = fall.board_kg * fall.gravity * HOLD_TICKS as f32 * fall.dt;
    let carried: f32 = run[first..first + HOLD_TICKS].iter().map(|k| -k.impulse.z).sum();
    let received = carried - weight;
    let held = run[first + HOLD_TICKS..first + HOLD_TICKS + HELD_FOR].iter().map(|k| (k.deck - target).abs()).fold(0.0f32, f32::max);
    let follow = run[first..first + HOLD_TICKS + HELD_FOR]
        .iter()
        .zip(&floor_run[first..])
        .map(|(k, f)| (k.root - (f.root + top)).abs())
        .fold(0.0f32, f32::max);
    println!(
        "board down momentum {momentum:.2} N s at the touch, box received {carried:.2} N s down over {HOLD_TICKS} ticks, less the \
         board's weight ({:.2} kg, g {:.3}: {weight:.2} N s) {received:.2} N s ({:.0}%); \
         board off its rest on the box by at most {held:.3} m over ticks {}..{}; root off the floor landing + box by at most {follow:.3} m",
        fall.board_kg, fall.gravity, 100.0 * received / momentum, first + HOLD_TICKS, first + HOLD_TICKS + HELD_FOR
    );
    assert!(momentum > 0.0, "the board was not falling at the touch");
    assert!(held <= HOLD_M, "the box did not hold the rider: board {held:.3} m off the box top + riding offset");
    assert!(follow <= HOLD_M, "the rider did not land on the box as on the floor: root {follow:.3} m off");
    assert!(
        received >= HOLD_SHARE * momentum,
        "the box received {received:.2} N s of the board's {momentum:.2} N s downward momentum"
    );
}

/// Ground support is interaction-driven: the box's static-world query runs only in a solve where the rider touches it
/// (within the hit tolerance) or closes on it fast enough to reach it in that tick, not for every predictive row the
/// world query makes ahead of him (up to ~0.55 m). The rider rolls at 3 m/s into the 15 kg box (GTA keeps reporting it
/// at rest): every tick the box is supported, the rider touches it or pushes it, or the solve carries it after a push
/// (a carried prop stands on its floor on every carried tick); and it is supported in the push.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn support_only_where_the_rider_reaches_the_box() {
    let root = crate::skate_data_root();
    let setup = Setup { box_kg: LIGHT_KG, speed: PUSH_SPEED, supported: true, lead: 0.0, raise: 0.0, no_reply: false, half_height: BOX_HALF, again: None, driven: false, ticks_per_sample: 1 };
    let run = with_riding_mask(|| ride_with(&root, 80, Host::Lagging, setup));
    print("supported box", &run.ticks);
    let idle: Vec<usize> = run
        .ticks
        .iter()
        .enumerate()
        .filter(|(_, k)| k.supported && k.touch.is_none() && k.impulse == Vec3::ZERO && k.carry.is_none())
        .map(|(t, _)| t)
        .collect();
    let supported = run.ticks.iter().filter(|k| k.supported).count();
    println!("supported in {supported} ticks, {} of them with neither a touch nor a push: {idle:?}", idle.len());
    assert!(supported > 0, "the box was never supported");
    assert!(idle.is_empty(), "the box was supported in ticks the rider did not reach it: {idle:?}");
}

/// `struck_prop_supported_on_the_strike_tick`: the box starts this much farther (m) than `DRIVEN_FROM_Y`, so that GTA's
/// impact comes from a predictive gap, not a touch (at `DRIVEN_SPEED` a tick's approach is ~7 cm; with no lead the
/// impact tick is a touch, within `HIT_TOUCH`).
const STRIKE_LEAD: f32 = 0.04;

/// `struck_prop_supported_on_the_strike_tick`: how far (m) the box's solved centre may rise above the centre GTA
/// reports while GTA reports it on its floor. A measurement tolerance: the solve's strikes may hop the box (v^2 / 2g,
/// ~4 cm for the ~0.87 m/s upward they give it here) and set it on the standing board's deck (its top ~0.1 m over the
/// floor); it may not climb (without gravity on its carry it rose 0.27 m).
/// A coarse sanity bound; `gravity_misses` is the exact check.
const LIFT_M: f32 = 0.1;
/// ... and how far (m) above GTA's centre it may still be at the end of the ride: it has landed (the hit tolerance).
const LANDED_M: f32 = 0.02;
/// The hit tolerance (m, skate-core `HIT_TOUCH`): a carried box may not sink further than this below GTA's pose.
const HIT_TOUCH_M: f32 = 0.02;
/// Float tolerance (m/s) of a carry's one-tick velocity change against g dt.
const GRAVITY_TOLERANCE: f32 = 0.002;

/// The box's solved centre above the centre GTA reports (m, Skate +y): its carry's offset, 0 without a carry.
fn lift(k: &Tick) -> f32 {
    k.carry.map_or(0.0, |c| c.offset[1])
}

/// Every carried tick on which the box was in the air above GTA's pose (no floor met, no push, no host impact): the
/// carry's vertical velocity must change by -g dt over the tick (gravity alone acts). Returns the ticks checked and
/// those off by more than `GRAVITY_TOLERANCE`, with their change (m/s). The host's report must not change meanwhile
/// (the rides here report a constant velocity).
fn gravity_misses(run: &Run) -> (usize, Vec<(usize, f32)>) {
    let (mut checked, mut misses) = (0, Vec::new());
    for (t, pair) in run.ticks.windows(2).enumerate() {
        let (k, next) = (&pair[0], &pair[1]);
        let (Some(now), Some(then)) = (k.carry, next.carry) else { continue };
        if k.supported || k.impulse != Vec3::ZERO || k.impacts > 0 || !(lift(k) > 0.0) {
            continue;
        }
        checked += 1;
        let change = then.velocity[1] - now.velocity[1];
        if (change + run.gravity * run.dt).abs() > GRAVITY_TOLERANCE {
            misses.push((t, change));
        }
    }
    (checked, misses)
}

/// GTA drives the 15 kg box into the standing rider at `DRIVEN_SPEED` and keeps reporting it on its floor. The
/// host-driven impact strikes it before the solve from a predictive gap: afterwards box and rider no longer close on
/// each other, but the box is in the solve with the rider and must stand on its ground there.
/// - On the first impact tick (no touch: the gap is over the hit tolerance) the box is supported.
/// - While the solve carries the struck box, gravity and its floor act on it every tick: its solved centre never rises
///   more than `LIFT_M` above GTA's, it is down (within `LANDED_M`) at the end, and on every later impact tick it is
///   supported, or in the air above GTA's pose; in the air its carry's vertical velocity changes by exactly g dt a tick.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn struck_prop_supported_on_the_strike_tick() {
    let root = crate::skate_data_root();
    let setup = Setup { box_kg: LIGHT_KG, speed: SPEED, supported: true, lead: STRIKE_LEAD, raise: 0.0, no_reply: false, half_height: BOX_HALF, again: None, driven: false, ticks_per_sample: 1 };
    // The second ride starts the box at `DRIVEN_FROM_Y`: its first impacts (from a touch) leave the box's carry with an
    // upward velocity (before gravity acted on carried props: +0.76 m/s, the box 0.21 m up by tick 39).
    let (run, touched) = with_riding_mask(|| {
        (ride_with(&root, 50, Host::DrivenInto, setup), ride_with(&root, 50, Host::DrivenInto, Setup { lead: 0.0, ..setup }))
    });
    print("GTA drives the supported box into the standing rider", &run.ticks);
    print("the same from DRIVEN_FROM_Y", &touched.ticks);
    let strike = run.ticks.iter().position(|k| k.impacts > 0).expect("GTA's box never struck the rider");
    let k = &run.ticks[strike];
    println!("first host-driven impact tick {strike}: touched {}, supported {}", k.touch.is_some(), k.supported);
    let mut rides = Vec::new();
    for (name, ride) in [("lead", &run), ("no lead", &touched)] {
        let ticks = &ride.ticks;
        let (checked, misses) = gravity_misses(ride);
        println!("{name}: {checked} ticks in the air, the carry's vertical change off g dt on {misses:?}");
        let strikes: Vec<usize> = ticks.iter().enumerate().filter(|(_, k)| k.impacts > 0).map(|(t, _)| t).collect();
        let unheld: Vec<usize> = strikes.iter().copied().filter(|&t| !ticks[t].supported && !(lift(&ticks[t]) > 0.0)).collect();
        let (highest, at) = ticks.iter().enumerate().map(|(t, k)| (lift(k), t)).fold((0.0f32, 0), |a, b| if b.0 > a.0 { b } else { a });
        let end = lift(&ticks[ticks.len() - 1]);
        println!(
            "{name}: impact ticks {strikes:?}, neither supported nor in the air {unheld:?}; highest solved centre {highest:.3} m above \
             GTA's (tick {at}), {end:.3} m at the end"
        );
        rides.push((name, misses, unheld, highest, at, end));
    }

    assert!(k.touch.is_none(), "the impact came from a touch, not from a predictive gap: no case for the gate");
    assert!(k.supported, "the struck box had no ground support on its strike tick {strike}");
    for (name, misses, unheld, highest, at, end) in rides {
        assert!(misses.is_empty(), "{name}: gravity did not act on the carried box in the air: (tick, change m/s) {misses:?}");
        assert!(unheld.is_empty(), "{name}: the struck box was neither on its ground nor in the air on impact ticks {unheld:?}");
        assert!(highest <= LIFT_M, "{name}: the carried box climbed {highest:.3} m above GTA's floor pose (tick {at})");
        assert!(end <= LANDED_M, "{name}: the carried box did not come down: {end:.3} m above GTA's floor pose at the end");
    }
}

/// `carried_prop_off_the_static_world_does_not_sink`: how high (m) above the static floor GTA reports the box resting
/// (on a car roof or another prop the static world does not have): over the support query's reach (its 0.05 m padding).
const RAISE_M: f32 = 0.1;

/// GTA reports the 15 kg box at rest `RAISE_M` above the static floor (it stands on something the solve's static world
/// lacks), and the rider rolls into it at `SPEED`. The strikes give its carry a vertical velocity (here downward: the
/// raised box is struck low, and the same held for a box GTA drives into the standing rider; without the hold it sank
/// 0.100 m, onto the static floor). No static floor is in reach under GTA's pose, so whatever holds it
/// there in GTA holds it in the solve: its solved centre never sinks more than the hit tolerance below GTA's, and in
/// the air above it gravity alone acts on its carry.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn carried_prop_off_the_static_world_does_not_sink() {
    let root = crate::skate_data_root();
    let setup = Setup { box_kg: LIGHT_KG, speed: SPEED, supported: true, lead: 0.0, raise: RAISE_M, no_reply: false, half_height: BOX_HALF, again: None, driven: false, ticks_per_sample: 1 };
    let run = with_riding_mask(|| ride_with(&root, 60, Host::Lagging, setup));
    print("the box resting off the static world", &run.ticks);
    let (down, up) = run.ticks.iter().filter_map(|k| k.carry).map(|c| c.velocity[1]).fold((0.0f32, 0.0f32), |(d, u), v| (d.min(v), u.max(v)));
    let (lowest, at) = run.ticks.iter().enumerate().map(|(t, k)| (lift(k), t)).fold((0.0f32, 0), |a, b| if b.0 < a.0 { b } else { a });
    let (checked, misses) = gravity_misses(&run);
    println!(
        "vertical carry from {down:+.3} to {up:+.3} m/s; lowest solved centre {lowest:+.3} m from GTA's (tick {at}); {checked} ticks \
         in the air, the carry's vertical change off g dt on {misses:?}"
    );
    assert!(down < 0.0 || up > 0.0, "the strikes never gave the box a vertical carry: no case");
    assert!(lowest >= -HIT_TOUCH_M, "the carried box sank {:.3} m below GTA's pose (tick {at})", -lowest);
    assert!(misses.is_empty(), "gravity did not act on the carried box in the air: (tick, change m/s) {misses:?}");
}

/// The box's velocity (GTA +y, m/s, along the push) as the solve predicts it after tick `t`: GTA keeps reporting it at
/// rest (`Host::Lagging`), so the carry's change is the whole predicted velocity.
fn predicted_push(run: &[Tick], t: usize) -> f32 {
    run[t].carry.map_or(0.0, |c| crate::coords::from_skate(Vec3::from_array(c.change)).y)
}

/// The rider rolls at 3 m/s into the 15 kg box resting on flat ground; GTA keeps reporting it at rest. Over the push
/// (from the first touch until the free box of the same ride without support parts from the rider):
/// - the supported box's predicted velocity change is smaller than the free box's (the same ride without ground
///   support);
/// - it falls short of the free-body response to its own pushes (their sum over m, what a free box's carry gives) by at
///   least the friction impulse mu m g dt per contact tick, over m (mu: the support contacts' friction, Skate's
///   material combine with the floor material).
///
/// The free box's own change is not the measure of the friction: a box held back by its floor stays against the board
/// and is pushed harder (the impulses are printed), so the two rides' changes differ by less than the friction.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn pushing_supported_box_meets_friction() {
    let root = crate::skate_data_root();
    let setup = Setup { box_kg: LIGHT_KG, speed: PUSH_SPEED, supported: true, lead: 0.0, raise: 0.0, no_reply: false, half_height: BOX_HALF, again: None, driven: false, ticks_per_sample: 1 };
    let (supported, free) = with_riding_mask(|| {
        (ride_with(&root, 80, Host::Lagging, setup), ride_with(&root, 80, Host::Lagging, Setup { supported: false, ..setup }))
    });
    print("supported box", &supported.ticks);
    print("free box", &free.ticks);
    let first = supported.ticks.iter().position(|k| k.impulse != Vec3::ZERO).expect("the rider never touched the supported box");
    let free_first = free.ticks.iter().position(|k| k.impulse != Vec3::ZERO).expect("the rider never touched the free box");
    // The push: the free box's contact, from the first touch to its last tick with a push before it parts.
    let last = first + free.ticks[first..].iter().take_while(|k| k.impulse != Vec3::ZERO).count() - 1;
    let window = &supported.ticks[first..=last];
    let contact_ticks = window.iter().filter(|k| k.impulse != Vec3::ZERO).count() as f32;
    let pushes: f32 = window.iter().map(|k| k.impulse.y).sum();
    let free_pushes: f32 = free.ticks[first..=last].iter().map(|k| k.impulse.y).sum();
    let (with, without) = (predicted_push(&supported.ticks, last), predicted_push(&free.ticks, last));
    let response = pushes / setup.box_kg;
    let friction = supported.friction * supported.gravity * supported.dt * contact_ticks;
    println!(
        "push ticks {first}..={last}: predicted box velocity change {with:.3} m/s supported, {without:.3} m/s free; pushes {pushes:.2} N s \
         on the supported box, {free_pushes:.2} N s on the free one; free-body response to the supported box's pushes {response:.3} m/s, \
         short by {:.3}; friction mu {:.3} g dt over {contact_ticks} contact ticks: {friction:.3} m/s",
        response - with, supported.friction
    );

    assert_eq!(first, free_first, "the rides differ before the first contact");
    assert!(supported.friction > 0.0, "the support contacts have no friction");
    assert!(with < without, "the supported box gained no less than the free one: {with:.3} vs {without:.3} m/s");
    assert!(
        response - with >= friction,
        "the push met less than the floor's friction: {:.3} m/s short of the free-body response, friction {friction:.3} m/s",
        response - with
    );
}

/// `rider_placed_inside_resting_prop_reports_no_push`: GTA's mass (kg) of the portable toilet the rider was teleported
/// into in game (9649 N s reported, and the toilet flew at 19 m/s), and its half extents (GTA space, m): a cabin the
/// rider and his board fit inside.
const TOILET_KG: f32 = 600.0;
const TOILET_HALF: Vec3 = Vec3::new(0.65, 0.65, 1.2);
/// ... and how far (m) its side wall stands past the rider's centre: he is placed straddling it (deep inside a solid
/// box he touches nothing).
const STRADDLE_M: f32 = 0.1;
/// `rider_placed_inside_resting_prop_reports_no_push`: ticks watched after the teleport.
const PLACED_TICKS: usize = 30;

/// The rider rests on the flat floor, then is placed (a teleport, as `drop`) standing in the middle of a portable-toilet
/// sized box GTA keeps at rest. Neither closes on the other: the solve pushes them apart (overlap recovery), but no
/// momentum is exchanged, so what is reported to GTA over the ticks after the teleport stays within the board's weight
/// over them (what the box may carry of the board standing on it), not the push-out (decision 10).
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn rider_placed_inside_resting_prop_reports_no_push() {
    let root = crate::skate_data_root();
    let (reported, weight) = with_riding_mask(|| {
        let dir = crate::coords::to_skate(Vec3::Y);
        let heading = dir.x.atan2(dir.z);
        let start = crate::coords::to_skate(Vec3::new(0.0, START_Y, 0.1)).to_array();
        let triangles = floor();
        let tags = vec![0; triangles.len()];
        let mut s = Session::new_tagged(&root, triangles, tags, Vec::new(), start, heading).unwrap();
        s.activate(start, heading).unwrap();
        for _ in 0..30 {
            s.tick(Controls::default()).unwrap();
        }
        let rest = crate::coords::from_skate(s.pose().root.w_axis.truncate()).z;
        let mut templates = crate::dynamic::Templates::new(None);
        let tag = BOX_TAG | crate::dynamic::DYNAMIC_TAG;
        let bodies = [sized_box_body(Vec3::new(TOILET_HALF.x - STRADDLE_M, BOX_Y, TOILET_HALF.z), TOILET_HALF, Vec3::ZERO, false, TOILET_KG)];
        let install = |s: &mut Session, templates: &mut crate::dynamic::Templates| {
            let (dynamic, _) = templates.geometry(&bodies);
            dynamic.install(s);
            s.set_host_bodies(templates.proxies(&bodies));
        };
        install(&mut s, &mut templates);
        let inside = crate::coords::to_skate(Vec3::new(0.0, BOX_Y, rest)).to_array();
        s.activate(inside, heading).unwrap();
        s.take_host_impulses();
        let mut reported = Vec::new();
        for t in 0..PLACED_TICKS {
            install(&mut s, &mut templates);
            s.tick(Controls::default()).unwrap();
            let impulse = s
                .take_host_impulses()
                .into_iter()
                .filter(|i| i.tag == tag)
                .fold(Vec3::ZERO, |sum, i| sum + crate::coords::from_skate(Vec3::from_array(i.impulse)));
            println!("{t:3} {:<22} impulse on the box ({:+.2},{:+.2},{:+.2}) |{:.2}| N s", s.quirk_state().state, impulse.x, impulse.y, impulse.z, impulse.length());
            reported.push(impulse);
        }
        let weight = s.board_momentum().0 * Vec3::from_array(s.gravity()).length() * s.period() * PLACED_TICKS as f32;
        (reported, weight)
    });
    let total: f32 = reported.iter().map(|j| j.length()).sum();
    println!("placed inside the {TOILET_KG} kg box: {total:.2} N s reported over {PLACED_TICKS} ticks; the board's weight over them {weight:.2} N s");
    assert!(total <= weight, "the push-out was reported as exchanged momentum: {total:.2} N s over {PLACED_TICKS} ticks");
}

/// A mission entity or script mover (`SV_BODY_NO_REPLY`) meets the rider with its real mass, but GTA is never pushed
/// (decision 7). The rider rolls at 6 m/s into such a free 10 kg box: its impulses are reported flagged, never to be
/// applied (the host keeps them as a record of what the rider hit), and the solve does not carry it on (nothing moves it
/// in GTA, so a carried proxy would drift away from where GTA keeps it and snap back).
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn no_reply_prop_is_reported_flagged_and_not_carried() {
    // Arrange
    let root = crate::skate_data_root();

    // Act
    let run = with_riding_mask(|| ride_with(&root, 50, Host::Lagging, Setup { no_reply: true, ..FREE_BOX }));

    // Assert
    print("a mission box GTA is never pushed on", &run.ticks);
    let touched = run.ticks.iter().filter(|k| k.touch.is_some()).count();
    let ticks = |f: &dyn Fn(&Tick) -> bool| -> Vec<usize> { run.ticks.iter().enumerate().filter(|(_, k)| f(k)).map(|(t, _)| t).collect() };
    let applied = ticks(&|k| k.impulse != Vec3::ZERO);
    let flagged = ticks(&|k| k.unapplied != Vec3::ZERO);
    let carried = ticks(&|k| k.carry.is_some());
    println!("{touched} ticks touching the box; impulses to apply on ticks {applied:?}, flagged on ticks {flagged:?}; carried on ticks {carried:?}");
    assert!(touched > 0, "the rider never touched the box");
    assert!(applied.is_empty(), "impulses to apply were reported for a body GTA is never pushed on: ticks {applied:?}");
    assert!(!flagged.is_empty(), "the rider's impulses on the box were not reported at all (the host keeps them as records)");
    assert!(carried.is_empty(), "the solve carried a body GTA never moves: ticks {carried:?}");
}

/// GTA drives a mission entity or script mover (`SV_BODY_NO_REPLY`) into the standing rider: the host-driven impact
/// still feeds his collision feedback (bails) and is logged, and its impulse reaches the host flagged (the plugin
/// attributes the hit, a mission car's included, without applying it); the body is not carried.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn no_reply_body_driven_into_the_rider_still_feeds_his_bails() {
    // Arrange
    let root = crate::skate_data_root();

    // Act
    let run = with_riding_mask(|| ride_with(&root, 50, Host::DrivenInto, Setup { no_reply: true, ..FREE_BOX }));

    // Assert
    print("GTA drives a mission box into the standing rider", &run.ticks);
    let struck = run.ticks.iter().position(|k| k.unapplied != Vec3::ZERO || k.impulse != Vec3::ZERO);
    let impacts: usize = run.ticks.iter().map(|k| k.impacts).sum();
    let reports: usize = run.ticks.iter().map(|k| k.impact_reports).sum();
    let applied = run.ticks.iter().filter(|k| k.impulse != Vec3::ZERO).count();
    let carried = run.ticks.iter().filter(|k| k.carry.is_some()).count();
    println!("first push on tick {struck:?}: {impacts} host impacts logged, {reports} skeleton reports, {applied} ticks to apply, {carried} carried");
    assert!(reports > 0, "the host-driven impact did not reach the rider's collision feedback (bails)");
    assert!(impacts > 0, "the host-driven impact was not logged");
    let first = struck.expect("the impact's impulse did not reach the host as a flagged record");
    assert!(run.ticks[first].unapplied != Vec3::ZERO, "the impact's impulse did not reach the host as a flagged record");
    assert_eq!(applied, 0, "impulses to apply were reported for a body GTA is never pushed on");
    assert_eq!(carried, 0, "the solve carried a body GTA never moves");
}

/// The mass sweep: GTA's masses (kg) of the free box the rider meets at `SPEED`, from a cone to a fixture-weight crate.
const SWEEP_KG: [f32; 4] = [2.0, 10.0, 50.0, 200.0];
/// Ticks of each sweep ride: the contact (first at tick ~26) is over well before the end.
const SWEEP_TICKS: usize = 60;
/// A collision at most reverses the closing velocity (restitution at most 1).
const MAX_REVERSAL: f32 = 2.0;

/// The rides of one mass sweep against a box of half height `half_height`: the same ride without a box, one per
/// `SWEEP_KG` mass with a free box (GTA applies every push at once, without friction: `Host::Following`), and one
/// against the box GTA holds.
struct Sweep {
    absent: Run,
    free: Vec<(f32, Run)>,
    held: Run,
}

fn sweep(root: &std::path::Path, half_height: f32) -> Sweep {
    let setup = Setup { half_height, ..FREE_BOX };
    with_riding_mask(|| Sweep {
        absent: ride_with(root, SWEEP_TICKS, Host::Absent, setup),
        free: SWEEP_KG.iter().map(|&kg| (kg, ride_with(root, SWEEP_TICKS, Host::Following, Setup { box_kg: kg, ..setup }))).collect(),
        held: ride_with(root, SWEEP_TICKS, Host::Held, setup),
    })
}

/// One free box of a sweep: its mass (kg), what it cost the rider (his assembly's speed at the end of the ride less
/// the same ride's without a box, m/s) and the two-body bound on that (m/s): in a collision between his assembly (mass
/// M, closing at v) and a free body of mass m, restitution at most 1, he loses at most 2 m v / (M + m), the elastic
/// exchange.
struct SweepLoss {
    kg: f32,
    lost: f32,
    bound: f32,
}

/// How far the rider's speed moves on its own from one tick to the next in the ride without a box, from the first
/// contact's tick on (m/s): two losses closer than that are the same.
fn speed_unsteadiness(s: &Sweep) -> f32 {
    let first = s.free.iter().map(|(_, run)| lag_window(&run.ticks).0).min().unwrap_or(0);
    s.absent.ticks[first..].windows(2).map(|w| (w[1].rider_speed - w[0].rider_speed).abs()).fold(0.0, f32::max)
}

/// The losses of a sweep's free boxes and of the held one, printed.
fn sweep_losses(what: &str, s: &Sweep) -> (Vec<SweepLoss>, f32) {
    let end = SWEEP_TICKS - 1;
    let free_speed = s.absent.ticks[end].rider_speed;
    let rider_kg = s.absent.rider_kg;
    let loss = |run: &Run| free_speed - run.ticks[end].rider_speed;
    let mut out = Vec::new();
    for (kg, run) in &s.free {
        print(&format!("{what}: free {kg} kg box, GTA following"), &run.ticks);
        let (first, _) = lag_window(&run.ticks);
        let closing = run.ticks[first - 1].rider_speed;
        let bound = MAX_REVERSAL * kg / (rider_kg + kg) * closing;
        println!("{what}: {kg:6.1} kg: first contact tick {first}, closing {closing:.2} m/s; speed lost {:.4} m/s, two-body bound {bound:.3} m/s", loss(run));
        out.push(SweepLoss { kg: *kg, lost: loss(run), bound });
    }
    print(&format!("{what}: held box"), &s.held.ticks);
    let held = loss(&s.held);
    println!("{what}: held box: speed lost {held:.3} m/s; without a box the rider ends at {free_speed:.2} m/s; assembly {rider_kg:.1} kg");
    (out, held)
}

/// A box the rider's board alone meets: its top `LOW_HALF_HEIGHT` * 2 = 0.1 m above the floor, under his feet on the
/// deck (his lowest skeleton volumes meet a box from ~0.13 m up).
const LOW_HALF_HEIGHT: f32 = 0.05;

/// The skater's response changes continuously with the prop's mass (spec, tests; goal: "a light object barely slows
/// the skater"). The rider rolls at `SPEED` into a low box (`LOW_HALF_HEIGHT`) of each `SWEEP_KG` mass and into one
/// GTA holds:
/// - momentum exchange bounds what each free box costs him (`SweepLoss::bound`);
/// - the cost rises with the mass (within the rider's own speed unsteadiness, `speed_unsteadiness`), and the held box
///   costs him at least as much as the heaviest free one.
///
/// The board meets the box with the whole assembly's mass (`AttachedStep::host_contact_scale`).
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn rider_speed_loss_rises_with_prop_mass_within_the_two_body_bound() {
    let root = crate::skate_data_root();
    let rides = sweep(&root, LOW_HALF_HEIGHT);
    let (rows, held) = sweep_losses("low box", &rides);
    let unsteadiness = speed_unsteadiness(&rides);
    println!("the rider's own speed moves up to {unsteadiness:.4} m/s a tick without a box");

    for r in &rows {
        assert!(r.lost <= r.bound, "the {} kg box cost the rider {:.3} m/s, more than the two-body exchange allows ({:.3} m/s)", r.kg, r.lost, r.bound);
    }
    for pair in rows.windows(2) {
        assert!(
            pair[1].lost >= pair[0].lost - unsteadiness,
            "the {} kg box cost less ({:.4} m/s) than the {} kg one ({:.4} m/s)",
            pair[1].kg, pair[1].lost, pair[0].kg, pair[0].lost
        );
    }
    let heaviest = &rows[rows.len() - 1];
    assert!(held >= heaviest.lost, "the held box cost less ({held:.3} m/s) than the free {} kg one ({:.3} m/s)", heaviest.kg, heaviest.lost);
}

/// Known gap (PR known limits): a light box as tall as the rider's shins (the 0.5 m crate) still stops him. His
/// skeleton's parts meet it; they hang on drive targets that are kinematic, so they push it as an immovable body would
/// and the solve takes none of that from him, and Skate's own collision feedback then turns the board back (the deck
/// went from 5.50 to 0.86 m/s in one tick with no row against the box on the board). Only the board meets a host body
/// with the assembly's mass. This guard pins that the gap is still there; when it fails, the gap is closed: put the
/// crate into the mass sweep.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn shin_high_light_box_still_costs_more_than_the_two_body_bound() {
    let root = crate::skate_data_root();
    let (absent, crate_ride) = with_riding_mask(|| {
        (ride_with(&root, SWEEP_TICKS, Host::Absent, FREE_BOX), ride_with(&root, SWEEP_TICKS, Host::Following, FREE_BOX))
    });
    print("the free 10 kg crate, GTA following", &crate_ride.ticks);
    let end = SWEEP_TICKS - 1;
    let lost = absent.ticks[end].rider_speed - crate_ride.ticks[end].rider_speed;
    let (first, _) = lag_window(&crate_ride.ticks);
    let closing = crate_ride.ticks[first - 1].rider_speed;
    let bound = MAX_REVERSAL * BOX_KG / (absent.rider_kg + BOX_KG) * closing;
    println!("the {BOX_KG} kg crate cost the rider {lost:.3} m/s; the two-body bound is {bound:.3} m/s");

    assert!(lost > bound, "the shin-high crate now costs the rider {lost:.3} m/s, within the two-body bound ({bound:.3} m/s): the known gap is closed");
}

/// Known gap (PR known limits): the momentum a light free box takes is not all taken from the rider. Only his board
/// meets it (with the assembly's mass, `AttachedStep::host_contact_scale`); the rest of him hangs on kinematic drive
/// targets that bring the board back to their own speed after the contact, so his assembly ends the ride about as
/// fast as without the box, although the box took momentum from him. By momentum conservation he loses what the box
/// took along his travel over his mass (rolling on the same floor as the ride without a box). This guard pins that the
/// gap is still there; when it fails, the gap is closed: assert that loss in the mass sweep.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn light_box_momentum_is_not_yet_taken_from_the_rider() {
    let root = crate::skate_data_root();
    let setup = Setup { half_height: LOW_HALF_HEIGHT, ..FREE_BOX };
    let (absent, run) = with_riding_mask(|| (ride_with(&root, SWEEP_TICKS, Host::Absent, setup), ride_with(&root, SWEEP_TICKS, Host::Following, setup)));
    print("the free 10 kg low box, GTA following", &run.ticks);
    let end = SWEEP_TICKS - 1;
    let lost = absent.ticks[end].rider_speed - run.ticks[end].rider_speed;
    let travel = Vec3::Y;
    let took: f32 = run.ticks.iter().map(|k| k.impulse.dot(travel)).sum();
    let conserved = took / absent.rider_kg;
    let (first, _) = lag_window(&run.ticks);
    let unsteadiness = absent.ticks[first..].windows(2).map(|w| (w[1].rider_speed - w[0].rider_speed).abs()).fold(0.0, f32::max);
    println!("the {BOX_KG} kg low box took {took:.2} N s along the travel: {conserved:.3} m/s of the rider's {:.1} kg; he lost {lost:.4} m/s", absent.rider_kg);

    assert!(
        lost < conserved - unsteadiness,
        "the rider now loses {lost:.4} m/s, the {conserved:.3} m/s the box took (within his own unsteadiness {unsteadiness:.4}): the known gap is closed"
    );
}

/// The rider rolls into a parked car (a 1530 kg box sprung on its ground, `Host::Sprung`) and, while it still rocks from
/// his pushes, rolls into it again as it swings back toward him: its swing is his own pushes returning, which never
/// strikes him (no host-driven impact, nothing fed to his bails). The second run-up's tick puts him there on the swing.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn a_parked_car_rocking_back_from_the_riders_pushes_never_strikes_him() {
    parked_car_rocking_back_never_strikes_him(1);
}

/// The same at 30 fps: each of GTA's samples of the car is seen on two solve ticks.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn a_parked_car_rocking_back_at_half_the_solve_rate_never_strikes_him() {
    parked_car_rocking_back_never_strikes_him(2);
}

fn parked_car_rocking_back_never_strikes_him(ticks_per_sample: usize) {
    // Arrange
    let root = crate::skate_data_root();
    let again = 105;
    let parked = Setup { box_kg: 1530.0, speed: 3.0, supported: true, again: Some(again), ticks_per_sample, ..FREE_BOX };

    // Act
    let run = with_riding_mask(|| ride_with(&root, 180, Host::Sprung, parked));

    // Assert
    print("sprung parked car", &run.ticks);
    // the rider is at -y of the box: the box moves toward him when its reported velocity has a -y part (Skate space
    // carries it as `reported`; GTA space here)
    let toward_him = |k: &Tick| crate::coords::from_skate(k.reported).y < 0.0;
    let met_on_its_swing_back: Vec<usize> =
        (again..run.ticks.len()).filter(|&t| (run.ticks[t].touch.is_some() || run.ticks[t].impulse != Vec3::ZERO) && toward_him(&run.ticks[t])).collect();
    let strikes: Vec<usize> = run.ticks.iter().enumerate().filter(|(_, k)| k.impacts > 0 || k.impact_reports > 0).map(|(t, _)| t).collect();
    assert!(!met_on_its_swing_back.is_empty(), "the second run-up never met the car while it swung toward him");
    assert!(strikes.is_empty(), "his own pushes coming back struck him on ticks {strikes:?}");
}

/// Someone drives a 1530 kg car away ahead of the rider; he catches it and pushes it on along its own motion (work
/// against its engine, not energy stored in its springs), then its driver reverses it into him at 1 m/s. A driven car's
/// motion is its driver's: it strikes him.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn a_driven_car_he_pushed_along_strikes_him_when_its_driver_reverses() {
    // Arrange
    let root = crate::skate_data_root();
    let driven = Setup { box_kg: 1530.0, speed: SPEED, supported: true, driven: true, ..FREE_BOX };

    // Act
    let run = with_riding_mask(|| ride_with(&root, 120, Host::Reversing, driven));

    // Assert
    print("driven car reversing", &run.ticks);
    let first_push = run.ticks.iter().position(|k| k.impulse != Vec3::ZERO).expect("the rider never caught the car");
    let strikes: Vec<usize> = (first_push + REVERSES_AFTER..run.ticks.len()).filter(|&t| run.ticks[t].impacts > 0).collect();
    assert!(!strikes.is_empty(), "the car its driver reversed into him never struck him");
}
