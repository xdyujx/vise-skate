// Written by worthlessnorms for GTA VI (vise-skate): grinds on a narrow sloped handrail (Apache-2.0, see NOTICE).
//! Grinds on a sloped stair handrail (GTA -2153.75,-5499.60 .. -2147.65,-5484.71), offline with the
//! real Skate engine. Ignored: they need the converted Skate data (SKATEV_DATA_ROOT); the exploration tools also the
//! world-cache tiles (SKATEV_TILES) or a diag OBJ (GOBJ):
//!   SKATEV_DATA_ROOT=<dir>\assets cargo test --release -p skatev-runtime --lib grind_rail -- --ignored --nocapture
//! handrail_grind_explore: GR="along,side,heading_off,drop,ticks,stick_x,stick_y,settle|tick,along,up,across|..."
//! (velocity changes in m/s along the rail / up / across it), GRV=1 prints every tick, GWC=<mask> sets
//! WORLD_COLLISION (the plugin rides with 4).
use bevy_math::Vec3;
use skate_host::bridge::{Controls, Session};


const RAIL: [[f32; 3]; 3] = [[-2153.75, -5499.60, 6.17], [-2149.40, -5488.97, 6.17], [-2147.65, -5484.71, 5.08]];

fn area() -> Option<crate::world::Area> {
    let tiles = std::path::PathBuf::from(std::env::var_os("SKATEV_TILES")?);
    let at = Vec3::new(-2150.0, -5490.0, 6.0);
    let input = crate::bake_tests::area_input(&tiles, [at.x, at.y]);
    let mut cache = crate::reuse::AreaCache::default();
    Some(crate::world::build_area_reusing(at, input.iter().copied(), &mut cache))
}

fn seg_dist(p: Vec3, a: Vec3, b: Vec3) -> (f32, f32) {
    let ab = b - a;
    let t = ((p - a).dot(ab) / ab.length_squared()).clamp(0.0, 1.0);
    ((a + ab * t - p).length(), t)
}

#[test]
#[ignore = "needs SKATEV_TILES"]
fn handrail_geometry_dump() {
    let Some(a) = area() else { return eprintln!("SKATEV_TILES unset") };
    let r: Vec<Vec3> = RAIL.iter().map(|p| Vec3::from_array(*p)).collect();
    println!("rails near:");
    for rail in &a.rails {
        let g: Vec<Vec3> = rail.iter().map(|p| crate::coords::from_skate(Vec3::from_array(*p))).collect();
        if g.iter().any(|p| (0..2).any(|k| seg_dist(*p, r[k], r[k + 1]).0 < 1.0)) {
            println!("  {:?}", g.iter().map(|p| (p.x, p.y, p.z)).collect::<Vec<_>>());
        }
    }
    println!("triangles within 0.3 m of the rail line:");
    for (t, tag) in a.triangles.iter().zip(&a.tags) {
        let g: Vec<Vec3> = t.iter().map(|p| crate::coords::from_skate(Vec3::from_array(*p))).collect();
        let c = (g[0] + g[1] + g[2]) / 3.0;
        let near = g.iter().chain(std::iter::once(&c)).any(|p| (0..2).any(|k| seg_dist(*p, r[k], r[k + 1]).0 < 0.3));
        if near {
            let n = (g[1] - g[0]).cross(g[2] - g[0]).normalize_or_zero();
            println!("  tag {tag:08x} n ({:.2},{:.2},{:.2}) {:?}", n.x, n.y, n.z, g.iter().map(|p| (p.x, p.y, p.z)).collect::<Vec<_>>());
        }
    }
}

fn rail_skate() -> Vec<Vec3> {
    RAIL.iter().map(|p| crate::coords::to_skate(Vec3::from_array(*p))).collect()
}

/// Board point vs the rail centre line (Skate space): height above it, horizontal offset across it, along-param.
fn vs_rail(p: Vec3) -> (f32, f32, f32) {
    let r = rail_skate();
    let mut best = (f32::MAX, 0.0, 0.0, 0.0);
    for k in 0..2 {
        let (a, b) = (r[k], r[k + 1]);
        let ab = b - a;
        let t = ((p - a).dot(ab) / ab.length_squared()).clamp(0.0, 1.0);
        let q = a + ab * t;
        let d = (p - q).length();
        if d < best.0 {
            let h = Vec3::new(ab.x, 0.0, ab.z).normalize();
            let across = Vec3::new(h.z, 0.0, -h.x);
            best = (d, p.y - q.y, (p - q).dot(across), k as f32 + t);
        }
    }
    (best.1, best.2, best.3)
}

pub(crate) struct Run {
    pub rows: Vec<String>,
    /// per tick: (state, found, family, h of the board origin over the nearest edge (trace), vy)
    pub trace: Vec<(u32, bool, u32, f32, f32)>,
}

/// One attempt: spawn beside the rail at `along` m from its start, `side` m across (Skate across axis), facing
/// `heading_off` rad off the rail direction, settle, then one velocity change (along, up, across) at tick 0.
pub(crate) struct World {
    pub triangles: Vec<[[f32; 3]; 3]>,
    pub tags: Vec<u32>,
    pub rails: Vec<Vec<[f32; 3]>>,
}

/// A diag OBJ (GTA space, `# tag` comments, `l` rails) as a Skate world.
pub(crate) fn world_from_obj(path: &str) -> World {
    let text = std::fs::read_to_string(path).unwrap();
    let (mut v, mut w, mut tag) = (Vec::<Vec3>::new(), World { triangles: Vec::new(), tags: Vec::new(), rails: Vec::new() }, 0u32);
    for line in text.lines() {
        let mut it = line.split_whitespace();
        match it.next() {
            Some("#") if line.starts_with("# tag") => tag = u32::from_str_radix(line[6..].trim(), 16).unwrap(),
            Some("v") => {
                let c: Vec<f32> = it.map(|x| x.parse().unwrap()).collect();
                v.push(crate::coords::to_skate(Vec3::new(c[0], c[1], c[2])));
            }
            Some("f") => {
                let i: Vec<usize> = it.map(|x| x.split('/').next().unwrap().parse::<usize>().unwrap() - 1).collect();
                w.triangles.push([v[i[0]].to_array(), v[i[1]].to_array(), v[i[2]].to_array()]);
                w.tags.push(tag);
            }
            Some("l") => w.rails.push(it.map(|x| v[x.parse::<usize>().unwrap() - 1].to_array()).collect()),
            _ => {}
        }
    }
    w
}

pub(crate) fn attempt(s_root: &std::path::Path, a: &World, along: f32, side: f32, heading_off: f32, dy: f32, boosts: &[(u32, [f32; 3])], stick: [i16; 2], ticks: u32, settle: u32) -> Run {
    let r = rail_skate();
    let l0 = (r[1] - r[0]).length();
    let (k, d) = if along <= l0 { (0, along) } else { (1, along - l0) };
    let dir = (r[k + 1] - r[k]).normalize();
    let flat = Vec3::new(dir.x, 0.0, dir.z).normalize();
    let across = Vec3::new(flat.z, 0.0, -flat.x);
    let p = r[k] + dir * d + across * side;
    let base = flat.x.atan2(flat.z);
    let heading = base + heading_off;
    let spawn = [p.x, p.y + dy, p.z];
    let mut s = Session::new_tagged(s_root, a.triangles.clone(), a.tags.clone(), a.rails.clone(), spawn, heading).unwrap();
    s.activate(spawn, heading).unwrap();
    s.set_lip_rule(false);
    for _ in 0..settle {
        s.tick(Controls::default()).unwrap();
    }
    let mut run = Run { rows: Vec::new(), trace: Vec::new() };
    let d0 = Vec3::from_array(s.deck().0);
    run.rows.push(format!("start deck {:?} rail-rel {:?}", d0, vs_rail(d0)));
    for t in 0..ticks {
        for (bt, v) in boosts {
            if *bt == t {
                let dv = dir * v[0] + Vec3::Y * v[1] + across * v[2];
                s.queue_velocity_boost(dv.to_array(), false);
            }
        }
        s.tick(Controls { left: stick, ..Default::default() }).unwrap();
        let (dp, dq) = s.deck();
        let d = Vec3::from_array(dp);
        let (h, x, u) = vs_rail(d);
        let q = bevy_math::Quat::from_array(dq);
        let (fwd, up) = (q * Vec3::Z, q * Vec3::Y);
        let tr = s.grind_trace();
        let f = tr.last().copied().unwrap_or_default();
        let qs = s.quirk_state();
        run.trace.push((f.state, f.found, f.family, f.geo[0], f.geo[2]));
        run.rows.push(format!(
            "{t:3} {:<22} st {:3} {} fam {} kind {:3} prox {} edges {:2} | trace h {:+.3} lat {:+.3} vy {:+.2} | deck h {:+.3} x {:+.3} u {:.2} v ({:+.2},{:+.2},{:+.2}) fwd.dir {:+.2} up.y {:+.2}",
            qs.state, f.state, if f.found { 'F' } else { '-' }, f.family, f.kind, f.proximity, f.edges,
            f.geo[0], f.geo[1], f.geo[2], h, x, u, qs.deck_velocity[0], qs.deck_velocity[1], qs.deck_velocity[2], fwd.dot(dir), up.y
        ));
    }
    run
}

#[test]
#[ignore = "needs SKATEV_DATA_ROOT and SKATEV_TILES"]
fn handrail_grind_explore() {
    let root = crate::skate_data_root();
    let a = match std::env::var("GOBJ") {
        Ok(p) => world_from_obj(&p),
        Err(_) => {
            let Some(a) = area() else { return eprintln!("SKATEV_TILES unset") };
            World { triangles: a.triangles, tags: a.tags, rails: a.rails }
        }
    };
    println!("world: {} triangles, {} rails", a.triangles.len(), a.rails.len());
    if let Ok(m) = std::env::var("GWC") {
        skate_host::bridge::WORLD_COLLISION.store(m.parse().unwrap(), std::sync::atomic::Ordering::Relaxed);
    }
    let spec = std::env::var("GR").unwrap_or_else(|_| "4,0,0,0.4,60,0,0|0,4.5,0,0".into());
    let verbose = std::env::var("GRV").is_ok();
    for one in spec.split(';') {
        let mut parts = one.split('|');
        let f: Vec<f32> = parts.next().unwrap().split(',').map(|x| x.parse().unwrap()).collect();
        let boosts: Vec<(u32, [f32; 3])> = parts
            .map(|b| {
                let v: Vec<f32> = b.split(',').map(|x| x.parse().unwrap()).collect();
                (v[0] as u32, [v[1], v[2], v[3]])
            })
            .collect();
        let run = attempt(&root, &a, f[0], f[1], f[2], f[3], &boosts, [f[5] as i16, f[6] as i16], f[4] as u32, f.get(7).map_or(40, |v| *v as u32));
        let grind: Vec<String> = run
            .trace
            .iter()
            .enumerate()
            .filter(|(_, t)| t.0 >= 400 && t.0 < 700 || t.1)
            .map(|(i, t)| format!("{i}:{}{}f{}h{:+.3}", t.0, if t.1 { 'F' } else { '-' }, t.2, t.3))
            .collect();
        println!("== {one}: {}", grind.join(" "));
        if verbose {
            for r in &run.rows {
                println!("{r}");
            }
        }
    }
}

/// The handrail's collision as the world-cache tiles hold it (GTA space, `handrail_geometry_dump`): a 7.6 cm wide slab
/// from 4.02 m up to its top, 11.5 m flat then 4.6 m down at -13 degrees.
const SLAB: [[[f32; 3]; 3]; 14] = [
    [[-2147.688, -5484.699, 5.081], [-2147.688, -5484.699, 4.02], [-2153.79, -5499.589, 4.02]],
    [[-2153.719, -5499.618, 4.02], [-2153.719, -5499.618, 6.172], [-2153.79, -5499.589, 4.02]],
    [[-2149.361, -5488.983, 6.172], [-2153.719, -5499.618, 4.02], [-2147.618, -5484.728, 4.02]],
    [[-2153.79, -5499.589, 4.02], [-2149.432, -5488.953, 6.172], [-2147.688, -5484.699, 5.081]],
    [[-2153.79, -5499.589, 6.172], [-2153.79, -5499.589, 4.02], [-2153.719, -5499.618, 6.172]],
    [[-2153.79, -5499.589, 4.02], [-2153.79, -5499.589, 6.172], [-2149.432, -5488.953, 6.172]],
    [[-2149.361, -5488.983, 6.172], [-2153.719, -5499.618, 6.172], [-2153.719, -5499.618, 4.02]],
    [[-2153.719, -5499.618, 6.172], [-2149.361, -5488.983, 6.172], [-2153.79, -5499.589, 6.172]],
    [[-2149.432, -5488.953, 6.172], [-2153.79, -5499.589, 6.172], [-2149.361, -5488.983, 6.172]],
    [[-2147.688, -5484.699, 4.02], [-2147.688, -5484.699, 5.081], [-2147.618, -5484.728, 4.02]],
    [[-2147.618, -5484.728, 5.081], [-2147.618, -5484.728, 4.02], [-2147.688, -5484.699, 5.081]],
    [[-2147.618, -5484.728, 4.02], [-2147.618, -5484.728, 5.081], [-2149.361, -5488.983, 6.172]],
    [[-2147.618, -5484.728, 5.081], [-2147.688, -5484.699, 5.081], [-2149.361, -5488.983, 6.172]],
    [[-2149.432, -5488.953, 6.172], [-2149.361, -5488.983, 6.172], [-2147.688, -5484.699, 5.081]],
];

/// The slab on a floor at its foot, with the rail finder's centre rail (Skate space).
fn slab_world() -> World {
    let s = |p: [f32; 3]| crate::coords::to_skate(Vec3::from_array(p)).to_array();
    let mut triangles: Vec<[[f32; 3]; 3]> = SLAB.iter().map(|t| t.map(s)).collect();
    let (x, y, l, z) = (-2150.0, -5492.0, 30.0, 4.02);
    triangles.push([s([x - l, y - l, z]), s([x + l, y - l, z]), s([x + l, y + l, z])]);
    triangles.push([s([x - l, y - l, z]), s([x + l, y + l, z]), s([x - l, y + l, z])]);
    let tags = vec![0; triangles.len()];
    World { triangles, tags, rails: vec![RAIL.iter().map(|p| s(*p)).collect()] }
}

/// Regression: in game the plugin rides with the board deck and trucks off the world (WORLD_COLLISION 4,
/// deck_coll_skating=0); on a top narrower than the wheel track only the deck (boardslide) or the trucks (5-0, 50-50)
/// rest on it, and grinds on this handrail sank through its top. Each grind, dropped onto the sloped part moving along
/// it at 4.5 m/s, must hold to the rail's end without the board sinking under the top.
#[test]
#[ignore = "needs the converted Skate data (SKATEV_DATA_ROOT)"]
fn handrail_grinds_hold_with_the_deck_off_the_world() {
    let root = crate::skate_data_root();
    let world = slab_world();
    let before = skate_host::bridge::WORLD_COLLISION.swap(4, std::sync::atomic::Ordering::Relaxed);
    let mut failures = Vec::new();
    // (what, along the rail m, across m, heading off the rail rad, drop m)
    for (what, along, side, heading, dy) in [
        ("boardslide", 12.5, 0.0, std::f32::consts::FRAC_PI_2, 0.5),
        ("5-0", 12.5, -0.24, std::f32::consts::FRAC_PI_2, 1.0),
        ("50-50", 10.5, 0.0, 0.0, 1.0),
    ] {
        let run = attempt(&root, &world, along, side, heading, dy, &[(0, [4.5, 0.0, 0.0])], [0, 0], 60, 0);
        // the grind trace's frames in a grind state: h = the board origin's height over the nearest rail edge
        let grind: Vec<&(u32, bool, u32, f32, f32)> = run.trace.iter().filter(|t| (400..=405).contains(&t.0)).collect();
        let lowest = grind.iter().map(|t| t.3).fold(f32::MAX, f32::min);
        let families: std::collections::BTreeSet<u32> = grind.iter().map(|t| t.0).collect();
        println!("{what}: {} grind ticks, states {families:?}, lowest board origin over the rail edge {lowest:+.3} m", grind.len());
        if grind.len() < 12 || lowest < -0.02 {
            for r in &run.rows {
                println!("  {r}");
            }
            failures.push(format!("{what}: {} grind ticks, lowest {lowest:+.3} m", grind.len()));
        }
    }
    skate_host::bridge::WORLD_COLLISION.store(before, std::sync::atomic::Ordering::Relaxed);
    assert!(failures.is_empty(), "grinds lost on the handrail: {failures:?}");
}
