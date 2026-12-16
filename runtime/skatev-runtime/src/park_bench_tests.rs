// Written by worthlessnorms for GTA VI (vise-skate): step and rebuild cost at a dense skatepark (Apache-2.0, see NOTICE).
//! The skatepark around GTA (-914, 169) ran the step at 18-28 ms (450k-510k area triangles, ~5k rails)
//! against ~8 ms elsewhere, and its area rebuild took ~14 s. Built here from the world-cache tiles: the area build's
//! stages, Skate's collision build, then riders pushed through the park from several spawn points, timed per tick.
//! SKATEV_DATA_ROOT=<dir>\assets SKATEV_TILES=<tiles> cargo test --release -p skatev-runtime park_bench -- --ignored --nocapture
use bevy_math::Vec3;
use skate_host::bridge::{Controls, Session};

const A: u16 = 0x1000;
pub(crate) const PARK: [f32; 2] = [-914.0, 169.0];

/// The top walkable surface under GTA point `p` (z up) at or below `below`, with its normal's z.
pub(crate) fn floor_under(tris: &[([[f32; 3]; 3], u32)], p: [f32; 2], below: f32) -> Option<(f32, f32)> {
    let mut best: Option<(f32, f32)> = None;
    for (t, _) in tris {
        let [a, b, c] = t.map(Vec3::from_array);
        let n = (b - a).cross(c - a);
        if n.z.abs() < 1e-6 {
            continue;
        }
        let nz = n.z / n.length();
        // barycentric in xy
        let d = (b.y - c.y) * (a.x - c.x) + (c.x - b.x) * (a.y - c.y);
        if d.abs() < 1e-9 {
            continue;
        }
        let l1 = ((b.y - c.y) * (p[0] - c.x) + (c.x - b.x) * (p[1] - c.y)) / d;
        let l2 = ((c.y - a.y) * (p[0] - c.x) + (a.x - c.x) * (p[1] - c.y)) / d;
        let l3 = 1.0 - l1 - l2;
        if l1 < 0.0 || l2 < 0.0 || l3 < 0.0 {
            continue;
        }
        let z = l1 * a.z + l2 * b.z + l3 * c.z;
        if z <= below && nz.abs() > 0.2 && best.is_none_or(|(bz, _)| z > bz) {
            best = Some((z, nz.abs()));
        }
    }
    best
}

/// Spawn points in the park: (label, GTA point on the floor, heading).
pub(crate) fn park_spawns(input: &[([[f32; 3]; 3], u32)]) -> Vec<(String, Vec3, f32)> {
    let mut out = Vec::new();
    // the park's dense cells and slopes (park_density): x -920..-895, y 185..205, floor at z 1-3 m
    for (k, p) in [[-910.0f32, 188.0], [-905.0, 190.0], [-902.0, 203.0], [-899.0, 201.0], [-896.0, 201.0], [-908.0, 186.0], [-912.0, 189.5], [-898.0, 196.0], [-918.0, 187.0], [-914.0, 169.0]]
        .into_iter()
        .enumerate()
    {
        if let Some((z, nz)) = floor_under(input, p, 6.0) {
            out.push((format!("spawn {k} ({:.0}, {:.0}, {z:.1}) nz {nz:.2}", p[0], p[1]), Vec3::new(p[0], p[1], z), k as f32 * 0.8));
        }
    }
    out
}

/// A rider pushing and turning: a pad sequence keyed by tick.
pub(crate) fn ride_controls(i: u32) -> Controls {
    let buttons = if i % 40 < 8 { A } else { 0 };
    let steer = ((i as f32 * 0.02).sin() * 20000.0) as i16;
    Controls { buttons, left: [steer, 0], ..Default::default() }
}

/// This thread's CPU cycles (QueryThreadCycleTime, TSC units) and the TSC, so the
/// bench can report CPU time per step next to wall time (the machine may be loaded: the game running).
#[cfg(windows)]
fn cpu_cycles() -> u64 {
    unsafe extern "system" {
        fn GetCurrentThread() -> isize;
        fn QueryThreadCycleTime(thread: isize, cycles: *mut u64) -> i32;
    }
    let mut c = 0u64;
    unsafe { QueryThreadCycleTime(GetCurrentThread(), &mut c) };
    c
}
#[cfg(not(windows))]
fn cpu_cycles() -> u64 {
    0
}
fn tsc() -> u64 {
    #[cfg(target_arch = "x86_64")]
    {
        unsafe { core::arch::x86_64::_rdtsc() }
    }
    #[cfg(not(target_arch = "x86_64"))]
    {
        0
    }
}


#[test]
#[ignore = "needs SKATEV_DATA_ROOT and SKATEV_TILES"]
fn park_bench() {
    let root = crate::skate_data_root();
    let Some(tiles) = std::env::var_os("SKATEV_TILES").map(std::path::PathBuf::from) else { return eprintln!("SKATEV_TILES unset") };
    let t = std::time::Instant::now();
    // SKATEV_PARK="x,y" builds around another GTA point (default PARK)
    let park: [f32; 2] = std::env::var("SKATEV_PARK").ok().map_or(PARK, |v| {
        let f: Vec<f32> = v.split(',').map(|x| x.trim().parse().unwrap()).collect();
        [f[0], f[1]]
    });
    let input = crate::bake_tests::area_input(&tiles, park);
    println!("input: {} triangles in {} ms", input.len(), t.elapsed().as_millis());
    let mut cache = crate::reuse::AreaCache::default();
    let t = std::time::Instant::now();
    let a = crate::world::build_area_reusing(Vec3::new(park[0], park[1], 0.0), input.iter().copied(), &mut cache);
    println!("area build {} ms: {} triangles, {} rails; {}", t.elapsed().as_millis(), a.triangles.len(), a.rails.len(), a.note);
    // SKATEV_PARK_PROPS=<metres>: the triangles that close to the park centre become moving host geometry (as if the
    // park's ramps were props with live shapes), the rest stays static
    let props: Option<f32> = std::env::var("SKATEV_PARK_PROPS").ok().and_then(|v| v.parse().ok());
    let centre = crate::coords::to_skate(Vec3::new(-905.0, 192.0, 2.0));
    let (mut stat, mut stat_tags, mut moving) = (Vec::new(), Vec::new(), Vec::new());
    for (t, &tag) in a.triangles.iter().zip(&a.tags) {
        let c = (Vec3::from_array(t[0]) + Vec3::from_array(t[1]) + Vec3::from_array(t[2])) / 3.0;
        if props.is_some_and(|r| (c.x - centre.x).hypot(c.z - centre.z) < r) {
            moving.push((*t, 0x4000_0000 | (moving.len() as u32 / 128), 0u32));
        } else {
            stat.push(*t);
            stat_tags.push(tag);
        }
    }
    let t = std::time::Instant::now();
    let mut s = Session::new_tagged(&root, stat, stat_tags, a.rails.clone(), [0.0; 3], 0.0).unwrap();
    if !moving.is_empty() {
        println!("{} triangles as moving host geometry", s.set_dynamic_surfaces(&crate::dynamic::edged(&moving)));
    }
    println!("session {} ms", t.elapsed().as_millis());
    let b = s.collision_builder();
    let t = std::time::Instant::now();
    let p = b.build_tagged(a.triangles.clone(), a.tags.clone(), a.rails.clone()).unwrap();
    println!("collision build (skate) {} ms", t.elapsed().as_millis());
    drop(p);
    // SKATEV_WC=<mask> rides with that world-collision mask (the plugin rides with
    // 4, or 6 with deck_coll_skating=1; 3 = retail, the default here)
    if let Some(m) = std::env::var("SKATEV_WC").ok().and_then(|v| v.parse().ok()) {
        skate_host::bridge::WORLD_COLLISION.store(m, std::sync::atomic::Ordering::Relaxed);
        println!("world collision mask {m}");
    }
    let ticks: u32 = std::env::var("SKATEV_TICKS").ok().and_then(|v| v.parse().ok()).unwrap_or(600);
    let (mut all, mut n_all) = (0.0f64, 0u32);
    let (mut cyc_all, t_run, tsc_run) = (0u64, std::time::Instant::now(), tsc());
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    let mut mix = |v: u32| {
        for b in v.to_le_bytes() {
            h = (h ^ b as u64).wrapping_mul(0x100_0000_01b3);
        }
    };
    for (label, at, heading) in park_spawns(&input) {
        let spawn = crate::coords::to_skate(at + Vec3::Z * 0.3).to_array();
        s.activate(spawn, heading).unwrap();
        let mut by: std::collections::BTreeMap<String, (u32, f64, f64)> = Default::default();
        let (mut sum, mut worst) = (0.0f64, 0.0f64);
        for i in 0..ticks {
            let t = std::time::Instant::now();
            let c0 = cpu_cycles();
            s.tick(ride_controls(i)).unwrap();
            cyc_all += cpu_cycles().wrapping_sub(c0);
            let ms = t.elapsed().as_secs_f64() * 1000.0;
            sum += ms;
            worst = worst.max(ms);
            let (p, q) = s.deck();
            for v in p.into_iter().chain(q) {
                mix(v.to_bits());
            }
            let e = by.entry(s.quirk_state().state).or_default();
            e.0 += 1;
            e.1 += ms;
            e.2 = e.2.max(ms);
        }
        all += sum;
        n_all += ticks;
        let d = crate::coords::from_skate(Vec3::from_array(s.deck().0));
        println!("== {label}: avg {:.2} ms worst {worst:.2} ms, board ends at ({:.1}, {:.1}, {:.1})", sum / ticks as f64, d.x, d.y, d.z);
        for (k, (n, sum, worst)) in &by {
            println!("   {k:<24} ticks {n:4}  avg {:6.2} ms  worst {worst:6.2} ms", sum / *n as f64);
        }
    }
    let tsc_hz = tsc().wrapping_sub(tsc_run) as f64 / t_run.elapsed().as_secs_f64();
    println!(
        "ALL spawns: step avg {:.2} ms (CPU {:.2} ms) over {n_all} ticks; deck fingerprint {h:016x}",
        all / n_all.max(1) as f64,
        cyc_all as f64 / tsc_hz * 1000.0 / n_all.max(1) as f64
    );
}

/// A map of the park: floor height (dm digits) and slope marks on a 3 m grid, to pick spawns in bowls / transitions.
#[test]
#[ignore = "needs SKATEV_TILES"]
fn park_map() {
    let Some(tiles) = std::env::var_os("SKATEV_TILES").map(std::path::PathBuf::from) else { return eprintln!("SKATEV_TILES unset") };
    let input = crate::bake_tests::area_input(&tiles, PARK);
    let near: Vec<_> = input
        .iter()
        .copied()
        .filter(|(t, _)| t.iter().all(|v| (v[0] - PARK[0]).abs() < 70.0 && (v[1] - PARK[1]).abs() < 70.0))
        .collect();
    println!("{} triangles within 70 m", near.len());
    for j in (-20..=20).rev() {
        let mut line = format!("{:6.0} ", PARK[1] + j as f32 * 3.0);
        for i in -20..=20 {
            let p = [PARK[0] + i as f32 * 3.0, PARK[1] + j as f32 * 3.0];
            line.push_str(&match floor_under(&near, p, 80.0) {
                None => "  . ".into(),
                Some((z, nz)) => format!("{:3.0}{}", z * 10.0 % 1000.0, if nz < 0.8 { '#' } else if nz < 0.97 { '/' } else { ' ' }),
            });
        }
        println!("{line}");
    }
}

/// Triangle density (centroids per 2 m cell, z 0..10 m, log2 digits) and floor slope marks, +-40 m around the park.
#[test]
#[ignore = "needs SKATEV_TILES"]
fn park_density() {
    let Some(tiles) = std::env::var_os("SKATEV_TILES").map(std::path::PathBuf::from) else { return eprintln!("SKATEV_TILES unset") };
    let input = crate::bake_tests::area_input(&tiles, PARK);
    let mut count = std::collections::HashMap::<(i32, i32), u32>::new();
    for (t, _) in &input {
        let c = (Vec3::from_array(t[0]) + Vec3::from_array(t[1]) + Vec3::from_array(t[2])) / 3.0;
        if c.z > -1.0 && c.z < 10.0 {
            *count.entry((((c.x - PARK[0]) / 2.0).floor() as i32, ((c.y - PARK[1]) / 2.0).floor() as i32)).or_default() += 1;
        }
    }
    let near: Vec<_> = input.iter().copied().filter(|(t, _)| t.iter().all(|v| (v[0] - PARK[0]).abs() < 45.0 && (v[1] - PARK[1]).abs() < 45.0)).collect();
    for j in (-20..20).rev() {
        let mut line = format!("{:6.0} ", PARK[1] + j as f32 * 2.0);
        for i in -20..20 {
            let n = count.get(&(i, j)).copied().unwrap_or(0);
            let d = if n == 0 { '.' } else { char::from_digit((32 - n.leading_zeros()).min(15), 16).unwrap() };
            let p = [PARK[0] + i as f32 * 2.0 + 1.0, PARK[1] + j as f32 * 2.0 + 1.0];
            let s = match floor_under(&near, p, 6.0) {
                None => ' ',
                Some((_, nz)) => if nz < 0.8 { '#' } else if nz < 0.97 { '/' } else { ' ' },
            };
            line.push(d);
            line.push(s);
        }
        println!("{line}");
    }
}

/// The park's area build alone, with the stage split and a fingerprint of the result.
#[test]
#[ignore = "needs SKATEV_TILES"]
fn park_build() {
    let Some(tiles) = std::env::var_os("SKATEV_TILES").map(std::path::PathBuf::from) else { return eprintln!("SKATEV_TILES unset") };
    let input = crate::bake_tests::area_input(&tiles, PARK);
    // SKATEV_SEQUENTIAL=1: every stage in sequence on this thread (the reference the threaded build matches)
    crate::world::SEQUENTIAL.set(std::env::var_os("SKATEV_SEQUENTIAL").is_some());
    for _ in 0..std::env::var("SKATEV_ROUNDS").ok().and_then(|v| v.parse().ok()).unwrap_or(1usize) {
        let mut cache = crate::reuse::AreaCache::default();
        let t = std::time::Instant::now();
        let a = crate::world::build_area_reusing(Vec3::new(PARK[0], PARK[1], 0.0), input.iter().copied(), &mut cache);
        let (tf, rf) = crate::bake_tests::fingerprint(&a);
        let mut h: u64 = 0xcbf2_9ce4_8422_2325;
        for v in tf.iter().flat_map(|(t, g)| t.iter().copied().chain([*g])).chain(rf.iter().flatten().flatten().copied()) {
            h = (h ^ v as u64).wrapping_mul(0x100_0000_01b3);
        }
        println!("area build {} ms: {} triangles, {} rails, fingerprint {h:016x}; {}", t.elapsed().as_millis(), a.triangles.len(), a.rails.len(), a.note);
    }
}
