// Written by worthlessnorms for GTA VI (vise-skate): physics step cost vs host bodies (Apache-2.0, see NOTICE).
//! What one Skate step costs with the host's dynamic world around the rider: prop / vehicle bodies with their
//! triangles, and pedestrians with their ragdoll volumes. Needs the converted Skate data:
//! SKATEV_DATA_ROOT=<dir>\assets cargo test --release -p skatev-runtime step_bench -- --ignored --nocapture
use bevy_math::Vec3;
use skate_host::bridge::{Controls, HostBody, Session};

const A: u16 = 0x1000;


fn flat() -> Vec<[[f32; 3]; 3]> {
    let l = 200.0;
    vec![[[-l, 0.0, -l], [-l, 0.0, l], [l, 0.0, l]], [[-l, 0.0, -l], [l, 0.0, l], [l, 0.0, -l]]]
}

/// A box's 12 triangles (Skate space, y up), tagged.
fn box_tris(c: [f32; 3], h: [f32; 3], tag: u32, out: &mut Vec<([[f32; 3]; 3], u32, u32)>) {
    let v = |sx: f32, sy: f32, sz: f32| [c[0] + sx * h[0], c[1] + sy * h[1], c[2] + sz * h[2]];
    let faces = [
        [v(-1., -1., -1.), v(-1., 1., -1.), v(1., 1., -1.), v(1., -1., -1.)],
        [v(-1., -1., 1.), v(1., -1., 1.), v(1., 1., 1.), v(-1., 1., 1.)],
        [v(-1., -1., -1.), v(-1., -1., 1.), v(-1., 1., 1.), v(-1., 1., -1.)],
        [v(1., -1., -1.), v(1., 1., -1.), v(1., 1., 1.), v(1., -1., 1.)],
        [v(-1., 1., -1.), v(-1., 1., 1.), v(1., 1., 1.), v(1., 1., -1.)],
        [v(-1., -1., -1.), v(1., -1., -1.), v(1., -1., 1.), v(-1., -1., 1.)],
    ];
    for f in faces {
        out.push(([f[0], f[1], f[2]], tag, 0));
        out.push(([f[0], f[2], f[3]], tag, 0));
    }
}

/// A box of `k`x`k` quads per face (12 k^2 triangles), like a GTA prop / car bound.
fn dense_box(c: [f32; 3], h: [f32; 3], k: usize, tag: u32, out: &mut Vec<([[f32; 3]; 3], u32, u32)>) {
    let step = 2.0 / k as f32;
    for i in 0..k {
        for j in 0..k {
            let (a0, a1, b0, b1) = (-1.0 + i as f32 * step, -1.0 + (i + 1) as f32 * step, -1.0 + j as f32 * step, -1.0 + (j + 1) as f32 * step);
            let q = |u: f32, v: f32, f: usize| -> [f32; 3] {
                let l = match f { 0 => [u, v, -1.0], 1 => [v, u, 1.0], 2 => [-1.0, u, v], 3 => [1.0, v, u], 4 => [v, 1.0, u], _ => [u, -1.0, v] };
                [c[0] + l[0] * h[0], c[1] + l[1] * h[1], c[2] + l[2] * h[2]]
            };
            for f in 0..6 {
                out.push(([q(a0, b0, f), q(a1, b0, f), q(a1, b1, f)], tag, 0));
                out.push(([q(a0, b0, f), q(a1, b1, f), q(a0, b1, f)], tag, 0));
            }
        }
    }
}

/// Ground as a grid of `n`x`n` cells over a `size` m square (2 n^2 triangles), with small bumps (a city's mesh).
fn dense_ground(size: f32, n: usize) -> Vec<[[f32; 3]; 3]> {
    let d = size / n as f32;
    let y = |i: usize, j: usize| ((i * 7 + j * 13) % 5) as f32 * 0.002;
    let p = |i: usize, j: usize| [-size / 2.0 + i as f32 * d, y(i, j), -size / 2.0 + j as f32 * d];
    let mut out = Vec::with_capacity(2 * n * n);
    for i in 0..n {
        for j in 0..n {
            out.push([p(i, j), p(i, j + 1), p(i + 1, j + 1)]);
            out.push([p(i, j), p(i + 1, j + 1), p(i + 1, j)]);
        }
    }
    out
}

/// `n` props / cars in a ring of radius `r` around (x, z), each a kinematic body with a 1x1x1 m box of triangles.
fn props(n: usize, at: [f32; 3], r: f32) -> (Vec<HostBody>, Vec<([[f32; 3]; 3], u32, u32)>) {
    let (mut bodies, mut tris) = (Vec::new(), Vec::new());
    for i in 0..n {
        let a = i as f32 / n as f32 * std::f32::consts::TAU;
        let c = [at[0] + r * a.cos(), 0.5, at[2] + r * a.sin()];
        let tag = 0x4000_0000 | (i as u32 + 1);
        box_tris(c, [0.5, 0.5, 0.5], tag, &mut tris);
        bodies.push(HostBody {
            tag,
            position: c,
            orientation: [0.0, 0.0, 0.0, 1.0],
            linear_velocity: [0.0; 3],
            angular_velocity: [0.0; 3],
            inverse_mass: 0.0,
            inverse_inertia: [0.0; 3],
            collision_group: 0,
            volumes: Vec::new(),
            shape_orientation: [0.0, 0.0, 0.0, 1.0],
            no_reply: false, driven: false,
        });
    }
    (bodies, tris)
}

/// `n` pedestrians (16 capsules each, the host's ragdoll parts) in a ring of radius `r`.
fn peds(n: usize, at: [f32; 3], r: f32) -> Vec<HostBody> {
    let mut parts = Vec::new();
    for i in 0..n {
        let a = i as f32 / n as f32 * std::f32::consts::TAU + 0.1;
        let s = Vec3::new(at[0] + r * a.cos(), 0.0, at[2] + r * a.sin());
        let g = crate::coords::from_skate(s);
        for k in 0..16 {
            parts.push(crate::ped_bodies::PedPart {
                tag: 0x2000_0000 | (i as u32 + 1),
                kind: crate::ped_bodies::KIND_CAPSULE,
                axes: [Vec3::X, Vec3::Y, Vec3::Z],
                centre: g + Vec3::new(0.0, 0.0, 0.1 + k as f32 * 0.1),
                half_extents: Vec3::new(0.08, 0.12, 0.08),
                radius: 0.08,
                mass: 5.0,
                linear_velocity: Vec3::ZERO,
                angular_velocity: Vec3::ZERO,
            });
        }
    }
    crate::ped_bodies::bodies(&parts)
}

fn time_ticks(s: &mut Session, n: u32) -> (f64, f64) {
    let mut total = 0.0f64;
    let mut worst = 0.0f64;
    for i in 0..n {
        let buttons = if i % 12 < 6 { A } else { 0 };
        let t = std::time::Instant::now();
        s.tick(Controls { buttons, ..Default::default() }).unwrap();
        let ms = t.elapsed().as_secs_f64() * 1000.0;
        total += ms;
        worst = worst.max(ms);
    }
    (total / n as f64, worst)
}

#[test]
#[ignore = "needs the converted Skate data (SKATEV_DATA_ROOT)"]
fn step_bench_host_bodies() {
    let root = crate::skate_data_root();
    let mut s = Session::new(&root, flat(), Vec::new(), [0.0, 0.0, 0.0], 0.0).unwrap();
    s.activate([0.0, 0.0, 0.0], 0.0).unwrap();
    time_ticks(&mut s, 120); // rolling, warm
    let run = |s: &mut Session, label: &str| {
        let (avg, worst) = time_ticks(s, 300);
        let at = s.deck().0;
        println!("{label:<46} step avg {avg:6.2} ms, worst {worst:6.2} ms   (deck at {:.0}, {:.0})", at[0], at[2]);
    };
    run(&mut s, "nothing");
    for (n, r) in [(10usize, 15.0f32), (40, 15.0), (40, 40.0)] {
        let at = s.deck().0;
        let (b, t) = props(n, at, r);
        s.set_dynamic_surfaces(&crate::dynamic::edged(&t));
        s.set_host_bodies(b);
        run(&mut s, &format!("{n} props (bodies + triangles) at {r} m"));
        s.set_host_bodies(Vec::new());
        run(&mut s, &format!("{n} props triangles only (no bodies) at {r} m"));
        s.set_dynamic_surfaces(&[]);
    }
    for (n, r) in [(10usize, 15.0f32), (40, 15.0)] {
        let at = s.deck().0;
        s.set_host_bodies(peds(n, at, r));
        run(&mut s, &format!("{n} peds (16 capsules each) at {r} m"));
        s.set_host_bodies(Vec::new());
    }
    run(&mut s, "nothing again");
    // real-sized bounds: 40 bodies of 432 triangles (k = 6), 17k moving triangles
    for (n, r, k) in [(40usize, 15.0f32, 6usize), (40, 6.0, 6), (40, 15.0, 12)] {
        let at = s.deck().0;
        let (b, _) = props(n, at, r);
        let mut t = Vec::new();
        for body in &b {
            dense_box(body.position, [1.0, 0.75, 2.2], k, body.tag, &mut t);
        }
        s.set_dynamic_surfaces(&crate::dynamic::edged(&t));
        s.set_host_bodies(b);
        run(&mut s, &format!("{n} bodies x {} triangles ({} moving) at {r} m", 12 * k * k, t.len()));
        s.set_host_bodies(Vec::new());
        s.set_dynamic_surfaces(&[]);
    }
}

#[test]
#[ignore = "needs the converted Skate data (SKATEV_DATA_ROOT)"]
fn step_bench_dense_world() {
    let root = crate::skate_data_root();
    let ground = dense_ground(256.0, 390); // ~304k triangles, 0.66 m cells
    println!("static ground: {} triangles", ground.len());
    let t0 = std::time::Instant::now();
    let mut s = Session::new(&root, ground, Vec::new(), [0.0, 0.0, 0.0], 0.0).unwrap();
    println!("session over it: {} ms", t0.elapsed().as_millis());
    s.activate([0.0, 0.0, 0.0], 0.0).unwrap();
    time_ticks(&mut s, 120);
    let (avg, worst) = time_ticks(&mut s, 300);
    println!("dense ground, rolling: step avg {avg:.2} ms, worst {worst:.2} ms (deck {:?})", s.deck().0);
    let at = s.deck().0;
    let (b, _) = props(40, at, 15.0);
    let mut t = Vec::new();
    for body in &b {
        dense_box(body.position, [1.0, 0.75, 2.2], 6, body.tag, &mut t);
    }
    s.set_dynamic_surfaces(&crate::dynamic::edged(&t));
    s.set_host_bodies(b);
    let (avg, worst) = time_ticks(&mut s, 300);
    println!("dense ground + 40 bodies ({} moving triangles): step avg {avg:.2} ms, worst {worst:.2} ms", t.len());
}

/// Rails: the ride had ~3700 streamed + ~300 entity rails in the area.
#[test]
#[ignore = "needs the converted Skate data (SKATEV_DATA_ROOT)"]
fn step_bench_rails() {
    let root = crate::skate_data_root();
    for n in [0usize, 1000, 4000] {
        let mut rails = Vec::with_capacity(n);
        for i in 0..n {
            // 4 m rails, 0.5 m high, scattered over 256 m, away from the ride line x = 0..40
            let x = 60.0 + (i * 37 % 190) as f32 - 250.0 * ((i % 2) as f32);
            let z = -128.0 + (i * 53 % 256) as f32;
            rails.push(vec![[x, 0.5, z], [x + 2.0, 0.5, z + 0.3], [x + 4.0, 0.5, z]]);
        }
        let mut s = Session::new(&root, flat(), rails, [0.0, 0.0, 0.0], 0.0).unwrap();
        s.activate([0.0, 0.0, 0.0], 0.0).unwrap();
        time_ticks(&mut s, 120);
        let (avg, worst) = time_ticks(&mut s, 300);
        println!("{n:5} rails: step avg {avg:.2} ms, worst {worst:.2} ms");
    }
}

/// What Skate's own collision build (CollisionBuilder: BoardWorld + grind provider) costs for an area's triangles,
/// apart from our stages: the price of re-installing a static base with a changed rail overlay on top.
#[test]
#[ignore = "needs the converted Skate data (SKATEV_DATA_ROOT)"]
fn step_bench_collision_build() {
    let root = crate::skate_data_root();
    let b = skate_host::bridge::CollisionBuilder::load(&root).unwrap();
    for n in [100usize, 280, 390] {
        let g = dense_ground(256.0, n);
        let rails: Vec<Vec<[f32; 3]>> = (0..3000).map(|i| {
            let (x, z) = (-120.0 + (i * 37 % 240) as f32, -120.0 + (i * 53 % 240) as f32);
            vec![[x, 0.5, z], [x + 4.0, 0.5, z]]
        }).collect();
        let t = std::time::Instant::now();
        let p = b.build(g.clone(), rails).unwrap();
        println!("collision build: {} triangles + 3000 rails: {} ms", g.len(), t.elapsed().as_millis());
        drop(p);
    }
}

/// What a wipeout costs per step. In game long bails (5-11 s tumbles) ran the step at 30-50 ms against
/// ~9 ms riding. The rider rolls into a ring of walls (radius 10 m) at speed and crashes; steps are timed by player
/// state, on a bare floor, a dense floor, and with host bodies (props, peds) nearby.
#[test]
#[ignore = "needs the converted Skate data (SKATEV_DATA_ROOT)"]
fn step_bench_wipeout() {
    let root = crate::skate_data_root();
    let walls = || {
        let mut t = Vec::new();
        for i in 0..24 {
            let a = i as f32 / 24.0 * std::f32::consts::TAU;
            box_tris([10.0 * a.cos(), 1.0, 10.0 * a.sin()], [1.4, 1.0, 1.4], 0, &mut t);
        }
        t.into_iter().map(|(t, _, _)| t).collect::<Vec<_>>()
    };
    let run = |label: &str, ground: Vec<[[f32; 3]; 3]>, extra: &dyn Fn(&mut Session)| {
        let mut world = ground;
        world.extend(walls());
        let mut s = Session::new(&root, world, Vec::new(), [0.0, 0.0, 0.0], 0.0).unwrap();
        s.activate([0.0, 0.0, 0.0], 0.0).unwrap();
        extra(&mut s);
        for i in 0..240u32 {
            s.tick(Controls { buttons: if i % 12 < 6 { A } else { 0 }, ..Default::default() }).unwrap();
        }
        let before = s.deck().0;
        // no crash comes from rolling alone in this rig: force the wipeout state the in-game bails reached
        if let Err(e) = s.force_physical_state(300) {
            println!("force wipeout: {e}");
        }
        let mut by: std::collections::BTreeMap<String, (u32, f64, f64)> = Default::default();
        for i in 0..900u32 {
            let buttons = if by.is_empty() { 0 } else { 0 };
            let _ = i;
            let buttons2 = if i % 12 < 6 { A } else { 0 };
            let t = std::time::Instant::now();
            s.tick(Controls { buttons, ..Default::default() }).unwrap();
            let _ = buttons2;
            let ms = t.elapsed().as_secs_f64() * 1000.0;
            let st = s.quirk_state().state;
            let st = if st.starts_with("Wipeout") || st.contains("Bail") { format!("~{st}") } else { st };
            let e = by.entry(st).or_default();
            e.0 += 1;
            e.1 += ms;
            e.2 = e.2.max(ms);
        }
        println!("== {label} (deck {:?} -> {:?})", before, s.deck().0);
        for (k, (n, sum, worst)) in &by {
            println!("   {k:<28} ticks {n:5}  avg {:6.2} ms  worst {worst:6.2} ms", sum / *n as f64);
        }
    };
    run("bare floor", flat(), &|_| {});
    run("dense floor (304k triangles)", dense_ground(256.0, 390), &|_| {});
    run("bare floor + 40 bodies (17k moving triangles)", flat(), &|s| {
        let (b, _) = props(40, [0.0, 0.0, 0.0], 6.0);
        let mut t = Vec::new();
        for body in &b {
            dense_box(body.position, [1.0, 0.75, 2.2], 6, body.tag, &mut t);
        }
        s.set_dynamic_surfaces(&crate::dynamic::edged(&t));
        s.set_host_bodies(b);
    });
    run("bare floor + 40 peds", flat(), &|s| s.set_host_bodies(peds(40, [0.0, 0.0, 0.0], 6.0)));
}

/// A wipeout on the real geometry of the in-game bails that ran the step at 30-50 ms (stairs by the
/// handrail), built from the world-cache tiles (SKATEV_TILES). Rider spawned at each spot, rolled briefly, wipeout forced.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT and SKATEV_TILES"]
fn step_bench_wipeout_real() {
    let root = crate::skate_data_root();
    let Some(tiles) = std::env::var_os("SKATEV_TILES").map(std::path::PathBuf::from) else { return eprintln!("SKATEV_TILES unset") };
    for (label, at) in [
        ("long bail 1 (11.6 s)", Vec3::new(-2153.46, -5503.67, 5.40)),
        ("long bail 2 (10.7 s)", Vec3::new(-2164.91, -5528.11, 5.26)),
        ("short bail (1.5 s)", Vec3::new(-2149.02, -5487.86, 5.92)),
    ] {
        let input = crate::bake_tests::area_input(&tiles, [at.x, at.y]);
        let mut cache = crate::reuse::AreaCache::default();
        let a = crate::world::build_area_reusing(Vec3::new(at.x, at.y, 0.0), input.iter().copied(), &mut cache);
        let spawn = crate::coords::to_skate(at + Vec3::Z * 0.3).to_array();
        for heading in [0.0f32, 1.6, 3.2] {
            let mut s = Session::new(&root, a.triangles.clone(), a.rails.clone(), spawn, heading).unwrap();
            s.activate(spawn, heading).unwrap();
            for _ in 0..30 {
                s.tick(Controls::default()).unwrap();
            }
            let _ = s.force_physical_state(300);
            let mut by: std::collections::BTreeMap<String, (u32, f64, f64)> = Default::default();
            for _ in 0..600u32 {
                let t = std::time::Instant::now();
                s.tick(Controls::default()).unwrap();
                let ms = t.elapsed().as_secs_f64() * 1000.0;
                let e = by.entry(s.quirk_state().state).or_default();
                e.0 += 1;
                e.1 += ms;
                e.2 = e.2.max(ms);
            }
            let d = crate::coords::from_skate(Vec3::from_array(s.deck().0));
            println!("== {label}, heading {heading}: {} area triangles, board ends at ({:.1}, {:.1}, {:.1})", a.triangles.len(), d.x, d.y, d.z);
            for (k, (n, sum, worst)) in &by {
                println!("   {k:<20} ticks {n:4}  avg {:6.2} ms  worst {worst:6.2} ms", sum / *n as f64);
            }
        }
    }
}

/// In game the step ran at 30-50 ms for 15-20 s while the rider stood still or lay in a bail at one spot
/// (40 bodies, same area as a minute before at 4-8 ms), and the log showed the skeleton touching a ped. Here the rider
/// stands, then wipes out, right against one body: a dense prop / car (triangles) or a ped (capsules).
#[test]
#[ignore = "needs the converted Skate data (SKATEV_DATA_ROOT)"]
fn step_bench_contact() {
    let root = crate::skate_data_root();
    let case = |label: &str, setup: &dyn Fn(&mut Session, [f32; 3])| {
        let mut s = Session::new(&root, flat(), Vec::new(), [0.0, 0.0, 0.0], 0.0).unwrap();
        s.activate([0.0, 0.0, 0.0], 0.0).unwrap();
        for _ in 0..60 {
            s.tick(Controls::default()).unwrap();
        }
        let at = s.deck().0;
        setup(&mut s, at);
        let (stand, stand_w) = time_idle(&mut s, 300);
        let _ = s.force_physical_state(300);
        let (wipe, wipe_w) = time_idle(&mut s, 300);
        let hits = s.dynamic_hits().len();
        println!("{label:<52} standing {stand:6.2} ms (worst {stand_w:6.2}), wipeout {wipe:6.2} ms (worst {wipe_w:6.2}), hits now {hits}");
    };
    case("nothing", &|_, _| {});
    for (k, d) in [(6usize, 0.9f32), (12, 0.9), (12, 0.5), (24, 0.5)] {
        case(&format!("prop body {} triangles, {d} m from the deck", 12 * k * k), &move |s, at| {
            let tag = 0x4000_0001;
            let c = [at[0] + d + 0.5, 0.5, at[2]];
            let mut t = Vec::new();
            dense_box(c, [0.5, 0.5, 0.5], k, tag, &mut t);
            s.set_dynamic_surfaces(&crate::dynamic::edged(&t));
            s.set_host_bodies(vec![HostBody {
                tag,
                position: c,
                orientation: [0.0, 0.0, 0.0, 1.0],
                linear_velocity: [0.0; 3],
                angular_velocity: [0.0; 3],
                inverse_mass: 0.0,
                inverse_inertia: [0.0; 3],
                collision_group: 0,
                volumes: Vec::new(),
                shape_orientation: [0.0, 0.0, 0.0, 1.0],
                no_reply: false, driven: false,
            }]);
        });
    }
    for (n, r) in [(1usize, 0.5f32), (1, 0.3), (4, 0.6)] {
        case(&format!("{n} ped(s) at {r} m"), &move |s, at| s.set_host_bodies(peds(n, at, r)));
    }
}

fn time_idle(s: &mut Session, n: u32) -> (f64, f64) {
    let (mut total, mut worst) = (0.0f64, 0.0f64);
    for _ in 0..n {
        let t = std::time::Instant::now();
        s.tick(Controls::default()).unwrap();
        let ms = t.elapsed().as_secs_f64() * 1000.0;
        total += ms;
        worst = worst.max(ms);
    }
    (total / n as f64, worst)
}

/// A city second as a ride logged it (~19 props, ~11 cars, ~56 peds, ~83 vehicles in range, 2.2k
/// rails, 175k area triangles) on the real tiles, rolling; each host part added alone, then all. The step's on-CPU
/// share in game was 91% at ~7 ms against 1-2.6 ms offline, so the gap is work these parts add.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT and SKATEV_TILES"]
fn step_bench_city() {
    let root = crate::skate_data_root();
    let Some(tiles) = std::env::var_os("SKATEV_TILES").map(std::path::PathBuf::from) else { return eprintln!("SKATEV_TILES unset") };
    let at = Vec3::new(-2125.0, -5470.0, 4.2);
    let input = crate::bake_tests::area_input(&tiles, [at.x, at.y]);
    let mut cache = crate::reuse::AreaCache::default();
    let a = crate::world::build_area_reusing(Vec3::new(at.x, at.y, 0.0), input.iter().copied(), &mut cache);
    println!("area: {} triangles, {} rails", a.triangles.len(), a.rails.len());
    // host parts around the deck (Skate space, y up)
    let cars = |d: [f32; 3]| {
        let (mut b, mut t) = (Vec::new(), Vec::new());
        for i in 0..11usize {
            let ang = i as f32 * 0.57;
            let r = 8.0 + (i % 4) as f32 * 5.0;
            let c = [d[0] + r * ang.cos(), d[1] + 0.8, d[2] + r * ang.sin()];
            let tag = 0x4000_0100 | i as u32;
            dense_box(c, [1.0, 0.75, 2.2], 9, tag, &mut t); // 972 triangles a car
            b.push(HostBody { tag, position: c, orientation: [0.0, 0.0, 0.0, 1.0], linear_velocity: [0.0; 3], angular_velocity: [0.0; 3],
                inverse_mass: 0.0, inverse_inertia: [0.0; 3], collision_group: 0, volumes: Vec::new(), shape_orientation: [0.0, 0.0, 0.0, 1.0], no_reply: false, driven: false });
        }
        (b, t)
    };
    let props_near = |d: [f32; 3]| {
        let (mut b, mut t) = (Vec::new(), Vec::new());
        for i in 0..19usize {
            let ang = i as f32 * 0.33 + 0.2;
            let r = 4.0 + (i % 5) as f32 * 3.5;
            let c = [d[0] + r * ang.cos(), d[1] + 0.4, d[2] + r * ang.sin()];
            let tag = 0x4000_0200 | i as u32;
            dense_box(c, [0.4, 0.4, 0.4], 3, tag, &mut t); // 108 triangles a prop (~3k in all with the cars' share)
            b.push(HostBody { tag, position: c, orientation: [0.0, 0.0, 0.0, 1.0], linear_velocity: [0.0; 3], angular_velocity: [0.0; 3],
                inverse_mass: 0.0, inverse_inertia: [0.0; 3], collision_group: 0, volumes: Vec::new(), shape_orientation: [0.0, 0.0, 0.0, 1.0], no_reply: false, driven: false });
        }
        (b, t)
    };
    let lines = |d: [f32; 3]| -> Vec<skate_host::bridge::GrabLine> {
        (0..83usize)
            .map(|i| {
                let ang = i as f32 * 0.21;
                let r = 6.0 + (i % 9) as f32 * 4.0;
                let (x, z) = (d[0] + r * ang.cos(), d[2] + r * ang.sin());
                skate_host::bridge::GrabLine {
                    tag: 0x4000_0300 | i as u32,
                    frame: [[1.0, 0.0, 0.0, 0.0], [0.0, 1.0, 0.0, 0.0], [0.0, 0.0, 1.0, 0.0], [x, d[1] + 0.6, z, 1.0]],
                    velocity: [0.0; 4],
                    points: [[-1.0, 0.0, 2.2, 0.0], [1.0, 0.0, 2.2, 0.0]],
                    approach: [0.0, -1.0, 0.0, 0.0],
                }
            })
            .collect()
    };
    let spawn = crate::coords::to_skate(at + Vec3::Z * 0.3).to_array();
    for case in ["nothing", "cars", "props", "peds", "far peds", "grab lines", "all"] {
        let mut s = Session::new(&root, a.triangles.clone(), a.rails.clone(), spawn, 0.0).unwrap();
        s.activate(spawn, 0.0).unwrap();
        time_ticks(&mut s, 60);
        let d = s.deck().0;
        let (mut bodies, mut tris) = (Vec::new(), Vec::new());
        if case == "cars" || case == "all" {
            let (b, t) = cars(d);
            bodies.extend(b);
            tris.extend(t);
        }
        if case == "props" || case == "all" {
            let (b, t) = props_near(d);
            bodies.extend(b);
            tris.extend(t);
        }
        if case == "peds" || case == "all" {
            bodies.extend(peds(20, d, 7.0));
            bodies.extend(peds(36, d, 18.0));
        }
        if case == "far peds" {
            bodies.extend(peds(56, d, 25.0));
        }
        s.set_dynamic_surfaces(&crate::dynamic::edged(&tris));
        s.set_host_bodies(bodies);
        if case == "grab lines" || case == "all" {
            let _ = s.set_grab_lines(&lines(d));
        }
        let (avg, worst) = time_ticks(&mut s, 400);
        println!("{case:<12} step avg {avg:6.2} ms, worst {worst:6.2} ms ({} moving triangles)", tris.len());
    }
}

/// The step under memory contention like GTA's (other threads streaming over big buffers: shared cache and
/// bandwidth taken), full area against one cut to 60 m around the rider, with the city's host parts. In game the step
/// ran ~4x its quiet offline cost while on CPU 91% of the time.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT and SKATEV_TILES"]
fn step_bench_contended() {
    let root = crate::skate_data_root();
    let Some(tiles) = std::env::var_os("SKATEV_TILES").map(std::path::PathBuf::from) else { return eprintln!("SKATEV_TILES unset") };
    let at = Vec3::new(-2125.0, -5470.0, 4.2);
    let input = crate::bake_tests::area_input(&tiles, [at.x, at.y]);
    let mut cache = crate::reuse::AreaCache::default();
    let a = crate::world::build_area_reusing(Vec3::new(at.x, at.y, 0.0), input.iter().copied(), &mut cache);
    let spawn = crate::coords::to_skate(at + Vec3::Z * 0.3).to_array();
    let near: Vec<[[f32; 3]; 3]> = a
        .triangles
        .iter()
        .filter(|t| {
            let c = (Vec3::from_array(t[0]) + Vec3::from_array(t[1]) + Vec3::from_array(t[2])) / 3.0;
            (c.x - spawn[0]).hypot(c.z - spawn[2]) < 60.0
        })
        .copied()
        .collect();
    let stop = std::sync::Arc::new(std::sync::atomic::AtomicBool::new(false));
    let contend = |n: usize| -> Vec<std::thread::JoinHandle<()>> {
        (0..n)
            .map(|k| {
                let stop = stop.clone();
                std::thread::spawn(move || {
                    let mut buf = vec![0u64; 8 << 20]; // 64 MB each
                    let mut i = k * 4099;
                    while !stop.load(std::sync::atomic::Ordering::Relaxed) {
                        for _ in 0..1 << 16 {
                            i = (i.wrapping_mul(2862933555777941757).wrapping_add(3037000493)) % buf.len();
                            buf[i] = buf[i].wrapping_add(1);
                        }
                    }
                    std::hint::black_box(&buf);
                })
            })
            .collect()
    };
    let threads = std::thread::available_parallelism().map_or(8, |n| n.get());
    let within = |r: f32| -> Vec<[[f32; 3]; 3]> {
        a.triangles
            .iter()
            .filter(|t| {
                let c = (Vec3::from_array(t[0]) + Vec3::from_array(t[1]) + Vec3::from_array(t[2])) / 3.0;
                (c.x - spawn[0]).hypot(c.z - spawn[2]) < r
            })
            .copied()
            .collect()
    };
    let _ = &near;
    let rounds: usize = std::env::var("SKATEV_ROUNDS").ok().and_then(|v| v.parse().ok()).unwrap_or(1);
    let cases = [("full area", a.triangles.clone()), ("100 m", within(100.0)), ("80 m", within(80.0)), ("60 m", within(60.0)), ("40 m", within(40.0))];
    for _ in 0..rounds {
    for (label, tris) in cases.iter().cloned() {
        for load in [threads - 2] {
            stop.store(false, std::sync::atomic::Ordering::Relaxed);
            let hogs = contend(load);
            let mut s = Session::new(&root, tris.clone(), a.rails.clone(), spawn, 0.0).unwrap();
            s.activate(spawn, 0.0).unwrap();
            time_ticks(&mut s, 60);
            let d = s.deck().0;
            s.set_host_bodies([peds(20, d, 7.0), peds(36, d, 18.0)].concat());
            let (avg, worst) = time_ticks(&mut s, 400);
            stop.store(true, std::sync::atomic::Ordering::Relaxed);
            for h in hogs {
                h.join().unwrap();
            }
            println!("{label:<24} {:>7} triangles, {load:2} memory hogs: step avg {avg:6.2} ms, worst {worst:6.2} ms", tris.len());
        }
    }
    }
}

/// A fingerprint of the rider meeting peds (parts overlapping and around the deck, 200 ticks: deck path,
/// host impulses). Run before and after a change to the host-body pairing; the two prints must match.
#[test]
#[ignore = "needs SKATEV_DATA_ROOT"]
fn step_fingerprint_peds() {
    let root = crate::skate_data_root();
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    let mut mix = |v: f32| {
        for b in v.to_bits().to_le_bytes() {
            h = (h ^ b as u64).wrapping_mul(0x100_0000_01b3);
        }
    };
    let (mut impulses, mut contacts) = (0usize, 0usize);
    for (radius, n) in [(0.25f32, 6usize), (0.6, 10), (1.2, 12), (20.0, 40)] {
        let mut s = Session::new(&root, flat(), Vec::new(), [0.0, 0.0, 0.0], 0.0).unwrap();
        s.activate([0.0, 0.0, 0.0], 0.0).unwrap();
        for _ in 0..30 {
            s.tick(Controls::default()).unwrap();
        }
        let d = s.deck().0;
        s.set_host_bodies(peds(n, d, radius));
        for t in 0..200 {
            if t == 100 {
                let _ = s.force_physical_state(300);
            }
            s.tick(Controls::default()).unwrap();
            let (p, _) = s.deck();
            for v in p {
                mix(v);
            }
            // the runtime hands impulses out of a hash map: order them first
            let mut got: Vec<(u32, [u32; 3])> = s.take_host_impulses().iter().map(|i| (i.tag, i.impulse.map(f32::to_bits))).collect();
            got.sort();
            for (tag, imp) in got {
                impulses += 1;
                mix(f32::from_bits(tag));
                for v in imp {
                    mix(f32::from_bits(v));
                }
            }
        }
        contacts += s.dynamic_hits().len();
    }
    println!("fingerprint {h:016x}: {impulses} host impulses, {contacts} hits at the ends, over 800 ticks");
}
