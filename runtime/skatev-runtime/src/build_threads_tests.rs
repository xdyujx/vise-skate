// Written by worthlessnorms for GTA VI (vise-skate): threaded area build vs sequential (Apache-2.0, see NOTICE).
//! The area build runs its rail finder, curb bevels and ply filters side by side and splits their
//! per-item loops over helper threads. The output must be the build run in sequence on one thread, bit for bit:
//! a synthetic park (here) and the real skatepark from the tiles (ignored, SKATEV_TILES).
use crate::reuse::AreaCache;
use crate::world::{Area, SEQUENTIAL, build_area_reusing};
use bevy_math::Vec3;

type Tri = ([[f32; 3]; 3], u32);

fn quad(out: &mut Vec<Tri>, a: Vec3, b: Vec3, c: Vec3, d: Vec3) {
    out.push(([a, b, c].map(|v| v.to_array()), 0));
    out.push(([a, c, d].map(|v| v.to_array()), 0));
}

/// An axis-aligned box (GTA space, z up), outward faces, no bottom.
fn cuboid(out: &mut Vec<Tri>, lo: Vec3, hi: Vec3) {
    let p = |x: f32, y: f32, z: f32| Vec3::new(if x > 0.5 { hi.x } else { lo.x }, if y > 0.5 { hi.y } else { lo.y }, if z > 0.5 { hi.z } else { lo.z });
    quad(out, p(0., 0., 1.), p(1., 0., 1.), p(1., 1., 1.), p(0., 1., 1.));
    quad(out, p(0., 0., 0.), p(1., 0., 0.), p(1., 0., 1.), p(0., 0., 1.));
    quad(out, p(1., 1., 0.), p(0., 1., 0.), p(0., 1., 1.), p(1., 1., 1.));
    quad(out, p(0., 1., 0.), p(0., 0., 0.), p(0., 0., 1.), p(0., 1., 1.));
    quad(out, p(1., 0., 0.), p(1., 1., 0.), p(1., 1., 1.), p(1., 0., 1.));
}

/// A dense synthetic park around `c`: a floor of 0.5 m cells, ledges (some abutting, some overlapping, some with a
/// plywood sheet on top), stairs with a handrail, and a faceted quarter pipe.
fn park(c: Vec3, shift: f32) -> Vec<Tri> {
    let mut out = Vec::new();
    for i in 0..120 {
        for j in 0..120 {
            let (x, y) = (c.x - 30.0 + i as f32 * 0.5, c.y - 30.0 + j as f32 * 0.5);
            let z = c.z + ((i * 7 + j * 3) % 5) as f32 * 0.001;
            quad(&mut out, Vec3::new(x, y, z), Vec3::new(x + 0.5, y, z), Vec3::new(x + 0.5, y + 0.5, z), Vec3::new(x, y + 0.5, z));
        }
    }
    for k in 0..36 {
        let (x, y) = (c.x - 25.0 + (k % 6) as f32 * 8.0 + shift * (k == 7) as u8 as f32, c.y - 25.0 + (k / 6) as f32 * 8.0);
        let h = 0.3 + (k % 4) as f32 * 0.15;
        cuboid(&mut out, Vec3::new(x, y, c.z), Vec3::new(x + 3.0, y + 0.6, c.z + h));
        match k % 3 {
            0 => cuboid(&mut out, Vec3::new(x + 3.0, y, c.z), Vec3::new(x + 5.0, y + 0.6, c.z + h)), // abutting
            1 => cuboid(&mut out, Vec3::new(x + 1.0, y + 0.1, c.z), Vec3::new(x + 2.0, y + 0.5, c.z + h - 0.05)), // buried
            _ => cuboid(&mut out, Vec3::new(x + 0.2, y + 0.05, c.z + h), Vec3::new(x + 2.8, y + 0.55, c.z + h + 0.02)), // sheet
        }
    }
    // stairs and a handrail
    for s in 0..10 {
        let x = c.x + 22.0 + s as f32 * 0.3;
        cuboid(&mut out, Vec3::new(x, c.y - 4.0, c.z), Vec3::new(x + 0.3, c.y + 4.0, c.z + 0.15 * (s + 1) as f32));
    }
    cuboid(&mut out, Vec3::new(c.x + 22.0, c.y + 4.2, c.z + 0.9), Vec3::new(c.x + 25.0, c.y + 4.25, c.z + 2.4));
    // a quarter pipe of 12 facets
    for f in 0..12 {
        let (a0, a1) = (f as f32 / 12.0 * 1.4, (f + 1) as f32 / 12.0 * 1.4);
        let (x0, z0, x1, z1) = (2.5 * a0.sin(), 2.5 - 2.5 * a0.cos(), 2.5 * a1.sin(), 2.5 - 2.5 * a1.cos());
        let (xa, xb, ya, yb) = (c.x - 28.0 + x0, c.x - 28.0 + x1, c.y + 26.0, c.y + 30.0);
        quad(&mut out, Vec3::new(xa, ya, c.z + z0), Vec3::new(xa, yb, c.z + z0), Vec3::new(xb, yb, c.z + z1), Vec3::new(xb, ya, c.z + z1));
    }
    out
}

fn build(c: Vec3, tris: &[Tri], cache: &mut AreaCache, sequential: bool) -> Area {
    SEQUENTIAL.set(sequential);
    let a = build_area_reusing(c, tris.iter().copied(), cache);
    SEQUENTIAL.set(false);
    a
}

fn check(c: Vec3, sets: &[Vec<Tri>]) -> (usize, usize, usize) {
    let (mut threaded, mut single) = (AreaCache::default(), AreaCache::default());
    let mut counts = (0, 0, 0);
    for (k, tris) in sets.iter().enumerate() {
        let a = build(c, tris, &mut threaded, false);
        let b = build(c, tris, &mut single, true);
        assert!(crate::bake_tests::fingerprint(&a) == crate::bake_tests::fingerprint(&b), "build {k}: threaded differs from sequential");
        assert_eq!(format!("{:?} {:?}", a.census, a.bevels), format!("{:?} {:?}", b.census, b.bevels), "build {k}: census");
        counts = (a.triangles.len(), a.rails.len(), tris.len() - a.tags.iter().filter(|&&t| t & skate_host::bridge::NO_GRIND_TAG == 0).count());
    }
    counts
}

#[test]
fn threaded_build_matches_sequential() {
    let c = Vec3::new(-914.0, 169.0, 20.0);
    // a build from scratch, then a rebuild with one ledge moved (the reuse path)
    let (tris, rails, dropped) = check(c, &[park(c, 0.0), park(c, 0.7)]);
    println!("{tris} collision triangles, {rails} rails, {dropped} dropped by the filters");
    assert!(tris > 25_000 && rails > 40 && dropped > 20, "{tris} {rails} {dropped}");
}

#[test]
#[ignore = "needs SKATEV_TILES"]
fn threaded_build_matches_sequential_at_the_skatepark() {
    let Some(tiles) = std::env::var_os("SKATEV_TILES").map(std::path::PathBuf::from) else { return eprintln!("SKATEV_TILES unset") };
    let p = crate::park_bench_tests::PARK;
    let input = crate::bake_tests::area_input(&tiles, p);
    let moved = crate::bake_tests::area_input(&tiles, [p[0] + 9.0, p[1] - 5.0]);
    let (tris, rails, _) = check(Vec3::new(p[0], p[1], 0.0), &[input, moved]);
    println!("{tris} collision triangles, {rails} rails");
}
