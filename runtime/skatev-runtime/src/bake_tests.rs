//! Stage 2 offline checks on real world-cache tiles. Ignored: they need the user's tiles.
//!   SKATEV_TILES=<worldcache\tiles> cargo test --release -p skatev-runtime --lib bake_tests -- --ignored --nocapture
use crate::world::{Area, RADIUS, build_area_reusing};
use bevy_math::Vec3;
use std::path::PathBuf;

fn tiles_dir() -> Option<PathBuf> {
    std::env::var_os("SKATEV_TILES").map(PathBuf::from)
}

/// The tile triangles the runtime's around_host would use for an area at `p`: every tile triangle whose box reaches
/// the RADIUS square, from the tiles covering it (the plugin pushes material 0 for tiles).
pub(crate) fn area_input(dir: &std::path::Path, p: [f32; 2]) -> Vec<([[f32; 3]; 3], u32)> {
    let c = crate::tiles::CELL as f32;
    let (x0, x1) = (((p[0] - RADIUS) / c).floor() as i32, ((p[0] + RADIUS) / c).floor() as i32);
    let (y0, y1) = (((p[1] - RADIUS) / c).floor() as i32, ((p[1] + RADIUS) / c).floor() as i32);
    let mut out = Vec::new();
    for cy in y0..=y1 {
        for cx in x0..=x1 {
            let Some(t) = crate::tiles::read(dir, cx, cy).unwrap() else { continue };
            for tri in t.tris {
                let (mut lo, mut hi) = ([f32::MAX; 2], [f32::MIN; 2]);
                for v in &tri {
                    for k in 0..2 {
                        lo[k] = lo[k].min(v[k]);
                        hi[k] = hi[k].max(v[k]);
                    }
                }
                if (0..2).all(|k| hi[k] >= p[k] - RADIUS && lo[k] <= p[k] + RADIUS) {
                    out.push((tri, crate::surfaces::tag(0, None)));
                }
            }
        }
    }
    out
}

/// An area's output as a sorted multiset (triangle bits + tag) and sorted rails (point bits): comparable exactly.
pub(crate) fn fingerprint(a: &Area) -> (Vec<([u32; 9], u32)>, Vec<Vec<[u32; 3]>>) {
    let mut t: Vec<([u32; 9], u32)> = a
        .triangles
        .iter()
        .zip(&a.tags)
        .map(|(t, &g)| {
            let f: Vec<u32> = t.iter().flatten().map(|x| x.to_bits()).collect();
            (f.try_into().unwrap(), g)
        })
        .collect();
    t.sort_unstable();
    let mut r: Vec<Vec<[u32; 3]>> = a.rails.iter().map(|r| r.iter().map(|p| p.map(f32::to_bits)).collect()).collect();
    r.sort_unstable();
    (t, r)
}

fn report(what: &str, a: &Area, b: &Area) -> bool {
    let (fa, fb) = (fingerprint(a), fingerprint(b));
    let same_t = fa.0 == fb.0;
    let same_r = fa.1 == fb.1;
    if !same_t || !same_r {
        let only_a = fa.0.iter().filter(|x| fb.0.binary_search(x).is_err()).count();
        let only_b = fb.0.iter().filter(|x| fa.0.binary_search(x).is_err()).count();
        println!(
            "{what}: DIFFER: triangles {} vs {} ({only_a} only in the first, {only_b} only in the second), rails {} vs {} (same: {same_r})",
            fa.0.len(),
            fb.0.len(),
            fa.1.len(),
            fb.1.len()
        );
    } else {
        println!("{what}: identical ({} triangles, {} rails)", fa.0.len(), fa.1.len());
    }
    same_t && same_r
}

/// Is today's reuse exact on real tiles? Build at P from scratch, then move to P' reusing, and compare with P' from
/// scratch. Seeding (the bake) leans on the same exactness.
#[test]
#[ignore]
fn reuse_is_exact_on_real_tiles() {
    let Some(dir) = tiles_dir() else { return eprintln!("SKATEV_TILES unset: skipped") };
    // the ss_24 park (bowl), the dense city east of it, a 40 m move and a 70 m move (cells entering / leaving)
    let moves: [([f32; 2], [f32; 2]); 3] = [([-975.0, 145.0], [-935.0, 150.0]), ([-899.0, 150.0], [-830.0, 160.0]), ([-975.0, 145.0], [-975.0, 145.0])];
    let mut all = true;
    for (p, q) in moves {
        let (ip, iq) = (area_input(&dir, p), area_input(&dir, q));
        let t0 = std::time::Instant::now();
        let mut cache = crate::reuse::AreaCache::default();
        let _ = build_area_reusing(Vec3::new(p[0], p[1], 0.0), ip.iter().copied(), &mut cache);
        let first = t0.elapsed();
        let t1 = std::time::Instant::now();
        let moved = build_area_reusing(Vec3::new(q[0], q[1], 0.0), iq.iter().copied(), &mut cache);
        let reused = t1.elapsed();
        let t2 = std::time::Instant::now();
        let fresh = build_area_reusing(Vec3::new(q[0], q[1], 0.0), iq.iter().copied(), &mut crate::reuse::AreaCache::default());
        let scratch = t2.elapsed();
        println!(
            "move {p:?} -> {q:?}: {} -> {} input triangles; first {first:?}, reused {reused:?}, from scratch {scratch:?} ({})",
            ip.len(),
            iq.len(),
            moved.note
        );
        all &= report("  reused vs from scratch", &moved, &fresh);
    }
    assert!(all);
}

/// The plugin's push (world_cache.cpp rebuild_push_set): whole tiles whose cell is within `reach` of the player
/// (sticky: half a cell more for tiles already pushed), nearest first, until `cap` triangles.
fn push_set(dir: &std::path::Path, p: [f32; 2], reach: f32, cap: usize, was: &[(i32, i32)], cache: &mut std::collections::HashMap<(i32, i32), Option<std::sync::Arc<Vec<[[f32; 3]; 3]>>>>) -> (Vec<(i32, i32)>, Vec<([[f32; 3]; 3], u32)>) {
    let c = crate::tiles::CELL as f32;
    let mut v = Vec::new();
    let r = ((reach + c) / c).ceil() as i32;
    let (px, py) = ((p[0] / c).floor() as i32, (p[1] / c).floor() as i32);
    for cy in py - r..=py + r {
        for cx in px - r..=px + r {
            let dx = (cx as f32 * c - p[0]).max(p[0] - (cx as f32 + 1.0) * c).max(0.0);
            let dy = (cy as f32 * c - p[1]).max(p[1] - (cy as f32 + 1.0) * c).max(0.0);
            let d = dx.hypot(dy);
            if d <= reach + if was.contains(&(cx, cy)) { c * 0.5 } else { 0.0 } {
                let t = cache.entry((cx, cy)).or_insert_with(|| crate::tiles::read(dir, cx, cy).unwrap().map(|t| std::sync::Arc::new(t.tris))).clone();
                if let Some(t) = t {
                    v.push((d, (cx, cy), t));
                }
            }
        }
    }
    v.sort_by(|a, b| a.0.total_cmp(&b.0));
    let (mut cells, mut out, mut n) = (Vec::new(), Vec::new(), 0usize);
    for (_, k, t) in v {
        if n + t.len() > cap && !cells.is_empty() {
            continue;
        }
        n += t.len();
        cells.push(k);
        out.extend(t.iter().map(|&tri| (tri, crate::surfaces::tag(0, None))));
    }
    (cells, out)
}

/// Tiles mode, in game terms: a ride through the park and the city east of it in 40 m steps, each step a moved build
/// reusing the last; per step also the same input built again (what a per-cell cache / bake could reach at best:
/// everything entering already processed).
#[test]
#[ignore]
fn tiles_mode_moves_cost() {
    let Some(dir) = tiles_dir() else { return eprintln!("SKATEV_TILES unset: skipped") };
    let mut tiles = std::collections::HashMap::new();
    let mut cache = crate::reuse::AreaCache::default();
    let mut was: Vec<(i32, i32)> = Vec::new();
    let path: Vec<[f32; 2]> = (0..8).map(|i| [-1000.0 + 40.0 * i as f32, 140.0 + 5.0 * i as f32]).collect();
    let (mut moved_total, mut ideal_total) = (0.0f64, 0.0f64);
    for (i, p) in path.iter().enumerate() {
        let (cells, input) = push_set(&dir, *p, 64.0, 400_000, &was, &mut tiles);
        let entered = cells.iter().filter(|c| !was.contains(c)).count();
        was = cells.clone();
        let c = Vec3::new(p[0], p[1], 0.0);
        let t0 = std::time::Instant::now();
        let a = build_area_reusing(c, input.iter().copied(), &mut cache);
        let moved = t0.elapsed().as_secs_f64();
        let t1 = std::time::Instant::now();
        let b = build_area_reusing(c, input.iter().copied(), &mut cache);
        let ideal = t1.elapsed().as_secs_f64();
        assert!(report("  again vs moved", &a, &b));
        if i > 0 {
            moved_total += moved;
            ideal_total += ideal;
        }
        println!("step {i} at {p:?}: {} tiles ({entered} entered), {} input triangles: moved build {:.0} ms, same again {:.0} ms ({})", cells.len(), input.len(), moved * 1e3, ideal * 1e3, a.note);
    }
    println!("moved builds {:.0} ms total, the same with nothing new {:.0} ms (best case of seeding)", moved_total * 1e3, ideal_total * 1e3);
}

/// A seed store with no cap (tests): what a cell left with, given back when it enters again.
#[derive(Default)]
pub(crate) struct MemStore {
    pub map: std::collections::HashMap<(i32, i32), crate::reuse::CellSeed>,
    pub taken: usize,
}

impl crate::reuse::SeedStore for MemStore {
    fn take(&mut self, cell: (i32, i32)) -> Option<crate::reuse::CellSeed> {
        let s = self.map.remove(&cell);
        self.taken += s.is_some() as usize;
        s
    }
    fn keep(&mut self, seed: crate::reuse::CellSeed) {
        self.map.insert(seed.cell, seed);
    }
}

struct Lcg(u64);
impl Lcg {
    fn f(&mut self) -> f32 {
        self.0 = self.0.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (self.0 >> 40) as f32 / (1u64 << 24) as f32
    }
}

/// Clearance-like cuts (triangles whose box meets a 3 m box at random points dropped, a 1 m quad added there) and
/// prop-like additions near `p`, different every call.
fn perturb(input: &mut Vec<([[f32; 3]; 3], u32)>, p: [f32; 2], rng: &mut Lcg) {
    let tag = crate::surfaces::tag(0, None);
    for _ in 0..6 {
        let q = [p[0] + (rng.f() - 0.5) * 120.0, p[1] + (rng.f() - 0.5) * 120.0];
        input.retain(|(t, _)| {
            let (lo, hi) = (t.iter().fold([f32::MAX; 2], |a, v| [a[0].min(v[0]), a[1].min(v[1])]), t.iter().fold([f32::MIN; 2], |a, v| [a[0].max(v[0]), a[1].max(v[1])]));
            hi[0] < q[0] - 1.5 || lo[0] > q[0] + 1.5 || hi[1] < q[1] - 1.5 || lo[1] > q[1] + 1.5
        });
        let z = rng.f() * 3.0;
        input.push(([[q[0], q[1], z], [q[0] + 1.0, q[1], z], [q[0], q[1] + 1.0, z]], tag));
        input.push(([[q[0] + 1.0, q[1], z], [q[0] + 1.0, q[1] + 1.0, z], [q[0], q[1] + 1.0, z]], tag));
    }
    for _ in 0..4 {
        // a prop box straddling wherever it lands (some across cell lines): a 2 m cube's top and sides
        let (x, y, z) = (p[0] + (rng.f() - 0.5) * 100.0, p[1] + (rng.f() - 0.5) * 100.0, rng.f() * 2.0);
        let c = |dx: f32, dy: f32, dz: f32| [x + dx, y + dy, z + dz];
        for t in [[c(0., 0., 1.), c(2., 0., 1.), c(2., 2., 1.)], [c(0., 0., 1.), c(2., 2., 1.), c(0., 2., 1.)], [c(0., 0., 0.), c(2., 0., 0.), c(2., 0., 1.)], [c(0., 0., 0.), c(2., 0., 1.), c(0., 0., 1.)]] {
            input.push((t, tag));
        }
    }
}

/// Seeding is exact: out and back over real tiles (cells leave, come back from the store), cuts and additions
/// changing every step; each seeded build equals a build from scratch of the same input.
#[test]
#[ignore]
fn seeded_builds_match_scratch() {
    let Some(dir) = tiles_dir() else { return eprintln!("SKATEV_TILES unset: skipped") };
    let mut tiles = std::collections::HashMap::new();
    let (mut cache, mut store, mut rng) = (crate::reuse::AreaCache::default(), MemStore::default(), Lcg(7));
    let mut was: Vec<(i32, i32)> = Vec::new();
    let xs = [-1000.0f32, -950.0, -890.0, -830.0, -890.0, -950.0, -1010.0, -950.0];
    let mut ok = true;
    for (i, &x) in xs.iter().enumerate() {
        let p = [x, 150.0 + 3.0 * i as f32];
        let (cells, mut input) = push_set(&dir, p, 64.0, 400_000, &was, &mut tiles);
        was = cells.clone();
        perturb(&mut input, p, &mut rng);
        let c = Vec3::new(p[0], p[1], 0.0);
        let t0 = std::time::Instant::now();
        let seeded = crate::world::build_area_seeding(c, input.iter().copied(), &mut cache, Some(crate::world::Seeding { present: cells.iter().copied().collect(), store: &mut store }));
        let ms = t0.elapsed().as_millis();
        let fresh = build_area_reusing(c, input.iter().copied(), &mut crate::reuse::AreaCache::default());
        println!("step {i} at {p:?}: {} cells, {} triangles, seeded build {ms} ms ({})", cells.len(), input.len(), seeded.note);
        ok &= report("  seeded vs scratch", &seeded, &fresh);
    }
    println!("seeds taken from the store: {}", store.taken);
    assert!(store.taken > 0, "the ride never re-entered a cell");
    assert!(ok);
}

/// Seeded vs plain reuse on the same out-and-back ride, no perturbation (timing).
#[test]
#[ignore]
fn seeded_vs_reuse_timing() {
    let Some(dir) = tiles_dir() else { return eprintln!("SKATEV_TILES unset: skipped") };
    let mut tiles = std::collections::HashMap::new();
    let (mut a, mut b, mut store) = (crate::reuse::AreaCache::default(), crate::reuse::AreaCache::default(), MemStore::default());
    let mut was: Vec<(i32, i32)> = Vec::new();
    let xs = [-1000.0f32, -950.0, -890.0, -830.0, -890.0, -950.0, -1010.0, -950.0, -890.0];
    let (mut ts, mut tr) = (0u128, 0u128);
    for (i, &x) in xs.iter().enumerate() {
        let p = [x, 150.0];
        let (cells, input) = push_set(&dir, p, 64.0, 400_000, &was, &mut tiles);
        was = cells.clone();
        let c = Vec3::new(p[0], p[1], 0.0);
        let t0 = std::time::Instant::now();
        let s = crate::world::build_area_seeding(c, input.iter().copied(), &mut a, Some(crate::world::Seeding { present: cells.iter().copied().collect(), store: &mut store }));
        let ms_s = t0.elapsed().as_millis();
        let t1 = std::time::Instant::now();
        let r = build_area_reusing(c, input.iter().copied(), &mut b);
        let ms_r = t1.elapsed().as_millis();
        if i > 0 {
            ts += ms_s;
            tr += ms_r;
        }
        assert_eq!(fingerprint(&s), fingerprint(&r));
        println!("step {i} x {x}: seeded {ms_s} ms, reuse {ms_r} ms{}", s.note.split("order").nth(1).unwrap_or(""));
    }
    println!("total after the first build: seeded {ts} ms, reuse {tr} ms");
}

/// Rebuild cost: the same number of changed triangles, all in one spot vs scattered over the area like rail clearance
/// cuts. A change: every triangle near a spot split in three at its centroid (same surface, new keys).
#[test]
#[ignore]
fn rebuild_cost_scattered_vs_local() {
    let Some(dir) = tiles_dir() else { return eprintln!("SKATEV_TILES unset: skipped") };
    let p = [-2162.0f32, -5378.0];
    let base = area_input(&dir, p);
    let c = Vec3::new(p[0], p[1], 0.0);
    let split = |input: &[([[f32; 3]; 3], u32)], spots: &[[f32; 2]], r: f32| -> (Vec<([[f32; 3]; 3], u32)>, usize) {
        let mut out = Vec::with_capacity(input.len() + 4096);
        let mut n = 0;
        for &(t, tag) in input {
            let m = [(t[0][0] + t[1][0] + t[2][0]) / 3.0, (t[0][1] + t[1][1] + t[2][1]) / 3.0, (t[0][2] + t[1][2] + t[2][2]) / 3.0];
            if spots.iter().any(|s| (m[0] - s[0]).hypot(m[1] - s[1]) < r) {
                n += 1;
                out.push(([t[0], t[1], m], tag));
                out.push(([t[1], t[2], m], tag));
                out.push(([t[2], t[0], m], tag));
            } else {
                out.push((t, tag));
            }
        }
        (out, n)
    };
    let t0 = std::time::Instant::now();
    let mut cache = crate::reuse::AreaCache::default();
    let a = build_area_reusing(c, base.iter().copied(), &mut cache);
    println!("{} input triangles at {p:?}: from scratch {:?} ({})", base.len(), t0.elapsed(), a.note);
    let t1 = std::time::Instant::now();
    let a = build_area_reusing(c, base.iter().copied(), &mut cache);
    println!("same input again: {:?} ({})", t1.elapsed(), a.note);
    // one spot near the centre vs 60 spots over the 256 m square
    let one = [[p[0] + 5.0, p[1] + 5.0]];
    let many: Vec<[f32; 2]> = (0..60).map(|i| [p[0] - 110.0 + (i % 10) as f32 * 24.0, p[1] - 110.0 + (i / 10) as f32 * 40.0]).collect();
    // a cell batch: 30 rail-sized spots inside one 64 m cell at the area edge, and in the cell the skater is in
    let edge: Vec<[f32; 2]> = (0..30).map(|i| [p[0] + 70.0 + (i % 6) as f32 * 11.0, p[1] - 30.0 + (i / 6) as f32 * 13.0]).collect();
    let centre: Vec<[f32; 2]> = (0..30).map(|i| [p[0] - 30.0 + (i % 6) as f32 * 11.0, p[1] - 30.0 + (i / 6) as f32 * 13.0]).collect();
    for (label, spots, r) in [("one spot", &one[..], 9.0f32), ("60 spots", &many[..], 1.3), ("one cell at the edge (30 spots)", &edge[..], 1.3), ("one cell in the middle (30 spots)", &centre[..], 1.3)] {
        let (input, n) = split(&base, spots, r);
        let mut cc = crate::reuse::AreaCache::default();
        let _ = build_area_reusing(c, base.iter().copied(), &mut cc);
        let t = std::time::Instant::now();
        let a = build_area_reusing(c, input.iter().copied(), &mut cc);
        println!("{label}: {n} triangles split: {:?} ({})", t.elapsed(), a.note);
    }
}

/// The host's clearance volume for one rail segment (src/rail_clearance.cpp `make_vol`, ported for the tests).
fn make_vol(a: Vec3, b: Vec3, dl: f32, dr: f32, zl: f32, zh: f32, e: f32, rail: u32) -> crate::overlay::Vol {
    let l = (b.x - a.x).hypot(b.y - a.y);
    let (ux, uy) = ((b.x - a.x) / l, (b.y - a.y) / l);
    let (sx, sy) = (-uy, ux);
    let k = if l > 1e-5 { (b.z - a.z) / l } else { 0.0 };
    let (pu, ps) = (ux * a.x + uy * a.y, sx * a.x + sy * a.y);
    let planes = [
        [-ux, -uy, 0.0, pu - e],
        [ux, uy, 0.0, -pu - l - e],
        [sx, sy, 0.0, -ps - dl],
        [-sx, -sy, 0.0, ps - dr],
        [-k * ux, -k * uy, 1.0, -a.z + k * pu - zh],
        [k * ux, k * uy, -1.0, a.z - k * pu + zl],
    ];
    let (mut lo, mut hi) = (Vec3::splat(f32::INFINITY), Vec3::splat(f32::NEG_INFINITY));
    for c in 0..8 {
        let t = if c & 1 != 0 { l + e } else { -e };
        let s = if c & 2 != 0 { dl } else { -dr };
        let z = if c & 4 != 0 { zh } else { zl };
        let p = Vec3::new(a.x + ux * t + sx * s, a.y + uy * t + sy * s, a.z + k * t + z);
        lo = lo.min(p);
        hi = hi.max(p);
    }
    crate::overlay::Vol { planes, lo, hi, rail }
}

/// A rail strip like the host's (`strip`): flat top `hw` either side, two sides `depth` deep, end caps; top up, sides out.
fn strip(pts: &[Vec3], hw: f32, depth: f32) -> Vec<[[f32; 3]; 3]> {
    let mut out = Vec::new();
    let mut tri = |a: Vec3, b: Vec3, c: Vec3, want: Vec3| {
        let n = (b - a).cross(c - a);
        out.push(if n.dot(want) >= 0.0 { [a.to_array(), b.to_array(), c.to_array()] } else { [a.to_array(), c.to_array(), b.to_array()] });
    };
    for w in pts.windows(2) {
        let (a, b) = (w[0], w[1]);
        let d = Vec3::new(b.x - a.x, b.y - a.y, 0.0).normalize_or_zero();
        if d == Vec3::ZERO {
            continue;
        }
        let s = Vec3::new(-d.y, d.x, 0.0) * hw;
        let dn = Vec3::new(0.0, 0.0, -depth);
        let (la, lb, ra, rb) = (a + s, b + s, a - s, b - s);
        tri(ra, rb, lb, Vec3::Z);
        tri(ra, lb, la, Vec3::Z);
        tri(la, lb, lb + dn, s);
        tri(la, lb + dn, la + dn, s);
        tri(ra, rb + dn, rb, -s);
        tri(ra, ra + dn, rb + dn, -s);
    }
    out
}

/// A realistic rail layer for an area: the rails the runtime finds in it, alternately as ledge lips (cleared above the
/// top only, as the host does for kind 0) and as open tubes (cleared below too), strips 5 cm wide.
fn rail_layer(base: &Area, p: [f32; 2], max: usize, skip: usize) -> crate::overlay::RailSet {
    let (hw, side, below, above, end) = (0.025f32, 0.025 + 0.11, 0.086, 0.48, 0.05);
    let mut strips = Vec::new();
    let mut vols = Vec::new();
    let rails: Vec<Vec<Vec3>> = base
        .rails
        .iter()
        .map(|r| r.iter().map(|q| crate::coords::from_skate(Vec3::from_array(*q))).collect::<Vec<Vec3>>())
        .filter(|r| r.len() >= 2 && r.iter().all(|q| (q.x - p[0]).abs() < 100.0 && (q.y - p[1]).abs() < 100.0))
        .skip(skip)
        .take(max)
        .collect();
    for (i, r) in rails.iter().enumerate() {
        let tube = (r[0].x.to_bits() ^ r[0].y.to_bits()) & 1 == 1; // by the rail itself, not its place in the list
        strips.extend(strip(r, hw, if tube { 0.05 } else { 0.03 }).into_iter().map(|t| (t, 55u8)));
        for w in r.windows(2) {
            if (w[1].x - w[0].x).hypot(w[1].y - w[0].y) < 1e-3 {
                continue;
            }
            vols.push(make_vol(w[0], w[1], side, side, if tube { -below } else { 0.008 }, above, end, i as u32));
        }
    }
    crate::overlay::RailSet::new(1, strips, vols)
}

/// Option B1: a rail layer composed over the base (`compose_overlay`) vs a build from scratch of the cut set
/// with the strips (what the host's clearance + append fed before). Rails must match exactly; triangles may differ
/// only where the inherited buried-faces answer differs.
#[test]
#[ignore]
fn rail_layer_matches_scratch() {
    let Some(dir) = tiles_dir() else { return eprintln!("SKATEV_TILES unset: skipped") };
    for p in [[-2162.0f32, -5378.0], [-989.0, 156.0]] {
        let input = area_input(&dir, p);
        if input.is_empty() {
            continue;
        }
        let c = Vec3::new(p[0], p[1], 0.0);
        let mut cache = crate::reuse::AreaCache::default();
        let t = std::time::Instant::now();
        let base = build_area_reusing(c, input.iter().copied(), &mut cache);
        let base_ms = t.elapsed().as_millis();
        let set = rail_layer(&base, p, 250, 0);
        let bi = crate::world::BaseInput { tris: input.clone(), live_n: 0 };
        let mut composed_cache = crate::reuse::AreaCache::default();
        let t = std::time::Instant::now();
        let composed = crate::world::compose_overlay(c, &bi, &cache, &set, &mut composed_cache);
        let compose_ms = t.elapsed().as_millis();
        let scratch_of = |set: &crate::overlay::RailSet| {
            let ix = crate::overlay::VolIndex::new(&set.vols);
            let mut sc = crate::overlay::Scratch::default();
            let mut cut_input = Vec::with_capacity(input.len());
            for &(tri, tag) in &input {
                let q = tri.map(Vec3::from_array);
                match crate::overlay::cut(&q, &ix, &mut sc) {
                    crate::overlay::Cut::Whole => cut_input.push((tri, tag)),
                    crate::overlay::Cut::Pieces(ps) => cut_input.extend(ps.into_iter().map(|t| (t.map(|v| v.to_array()), tag))),
                }
            }
            cut_input.extend(set.strips.iter().map(|(t, m)| (*t, crate::surfaces::tag(*m, None))));
            crate::world::build_area_tagged(c, cut_input.into_iter())
        };
        let t = std::time::Instant::now();
        let scratch = scratch_of(&set);
        let scratch_ms = t.elapsed().as_millis();
        println!(
            "{p:?}: {} input triangles, {} rails ({} volumes, {} strip triangles): base {base_ms} ms, first compose {compose_ms} ms, scratch {scratch_ms} ms\n  {}",
            input.len(),
            set.rails.len(),
            set.vols.len(),
            set.strips.len(),
            composed.note
        );
        let check = |what: &str, a: &Area, b: &Area| {
            let (fc, fs) = (fingerprint(a), fingerprint(b));
            let only_c = fc.0.iter().filter(|x| fs.0.binary_search(x).is_err()).count();
            let only_s = fs.0.iter().filter(|x| fc.0.binary_search(x).is_err()).count();
            println!("  {what}: triangles {} vs {} ({only_c} only composed, {only_s} only scratch); rails {} vs {}", fc.0.len(), fs.0.len(), fc.1.len(), fs.1.len());
            assert_eq!(fc.1, fs.1, "{what}: the rails must match a build from scratch");
            assert!((only_c + only_s) * 200 < fs.0.len(), "{what}: triangles differ beyond the buried-faces inheritance");
        };
        check("first compose", &composed, &scratch);
        // later rail changes (incremental on the last compose): 10 rails swapped, then 2
        for (skip, label) in [(10usize, "10 rails swapped"), (12, "2 more swapped")] {
            let set2 = rail_layer(&base, p, 250, skip);
            let t = std::time::Instant::now();
            let again = crate::world::compose_overlay(c, &bi, &cache, &set2, &mut composed_cache);
            println!("  {label}: compose {} ms ({})", t.elapsed().as_millis(), again.note);
            check(label, &again, &scratch_of(&set2));
        }
    }
}

/// Debug probe: the rails and the triangles a tile-only area build has near SKATEV_AT="x,y,z" (radius SKATEV_R, 3 m).
#[test]
#[ignore]
fn probe_rails_near() {
    let Some(dir) = tiles_dir() else { return eprintln!("SKATEV_TILES unset: skipped") };
    let Ok(at) = std::env::var("SKATEV_AT") else { return eprintln!("SKATEV_AT unset: skipped") };
    let v: Vec<f32> = at.split(',').map(|s| s.trim().parse().unwrap()).collect();
    let q = Vec3::new(v[0], v[1], v[2]);
    let r: f32 = std::env::var("SKATEV_R").ok().and_then(|s| s.parse().ok()).unwrap_or(3.0);
    let input = area_input(&dir, [q.x, q.y]);
    let raw = input
        .iter()
        .filter(|(t, _)| (t.iter().map(|v| Vec3::from_array(*v)).sum::<Vec3>() / 3.0 - q).length() < r.min(1.5))
        .count();
    eprintln!("tile input: {} triangles, {raw} within {:.1} m of the point", input.len(), r.min(1.5));
    let mut cache = crate::reuse::AreaCache::default();
    let a = build_area_reusing(Vec3::new(q.x, q.y, 0.0), input.iter().copied(), &mut cache);
    let near = |p: Vec3| (p - q).length() < r;
    eprintln!("area: {} triangles, {} rails", a.triangles.len(), a.rails.len());
    for (i, rl) in a.rails.iter().enumerate() {
        if rl.windows(2).any(|w| {
            let (p0, p1) = (crate::coords::from_skate(Vec3::from_array(w[0])), crate::coords::from_skate(Vec3::from_array(w[1])));
            (0..=10).any(|k| near(p0.lerp(p1, k as f32 / 10.0)))
        }) {
            let pts: Vec<String> = rl
                .iter()
                .map(|p| crate::coords::from_skate(Vec3::from_array(*p)))
                .map(|p| format!("({:.2},{:.2},{:.2})", p.x, p.y, p.z))
                .collect();
            eprintln!("rail {i}: {} points: {}", rl.len(), pts.join(" "));
        }
    }
    let mut n = 0;
    for (t, g) in a.triangles.iter().zip(&a.tags) {
        let t = t.map(|v| crate::coords::from_skate(Vec3::from_array(v)).to_array());
        let c = (Vec3::from_array(t[0]) + Vec3::from_array(t[1]) + Vec3::from_array(t[2])) / 3.0;
        if (c - q).length() < r.min(1.5) {
            let nrm = (Vec3::from_array(t[1]) - Vec3::from_array(t[0])).cross(Vec3::from_array(t[2]) - Vec3::from_array(t[0])).normalize_or_zero();
            n += 1;
            if n <= 80 {
                eprintln!("tri tag {g:08x} n=({:.2},{:.2},{:.2}) {:?}", nrm.x, nrm.y, nrm.z, t.map(|p| p.map(|x| (x * 100.0).round() / 100.0)));
            }
        }
    }
    eprintln!("{n} triangles within {:.1} m", r.min(1.5));
}

/// After a recentre (base A -> base B), compose the rail layer (a) on the previous composed cache (what the
/// builder does) vs (b) on a fresh copy of base B's cache. Outputs must match; which is cheaper?
#[test]
#[ignore]
fn recentre_compose_cost() {
    let Some(dir) = tiles_dir() else { return eprintln!("SKATEV_TILES unset: skipped") };
    let a = [-2162.0f32, -5378.0];
    for step in [[64.0f32, 0.0], [40.0, 30.0]] {
        let b = [a[0] + step[0], a[1] + step[1]];
        let (ia, ib) = (area_input(&dir, a), area_input(&dir, b));
        let mut cache = crate::reuse::AreaCache::default();
        let base_a = build_area_reusing(Vec3::new(a[0], a[1], 0.0), ia.iter().copied(), &mut cache);
        let set_a = rail_layer(&base_a, a, 400, 0);
        let mut composed = cache.clone();
        let bia = crate::world::BaseInput { tris: ia.clone(), live_n: 0 };
        let _ = crate::world::compose_overlay(Vec3::new(a[0], a[1], 0.0), &bia, &cache, &set_a, &mut composed);
        let t = std::time::Instant::now();
        let base_b = build_area_reusing(Vec3::new(b[0], b[1], 0.0), ib.iter().copied(), &mut cache);
        let base_ms = t.elapsed().as_millis();
        let set_b = rail_layer(&base_b, b, 400, 0);
        let bib = crate::world::BaseInput { tris: ib.clone(), live_n: 0 };
        let mut old = composed.clone();
        let t = std::time::Instant::now();
        let ca = crate::world::compose_overlay(Vec3::new(b[0], b[1], 0.0), &bib, &cache, &set_b, &mut old);
        let old_ms = t.elapsed().as_millis();
        let mut fresh = cache.clone();
        let t = std::time::Instant::now();
        let cb = crate::world::compose_overlay(Vec3::new(b[0], b[1], 0.0), &bib, &cache, &set_b, &mut fresh);
        let fresh_ms = t.elapsed().as_millis();
        let (fa, fb) = (fingerprint(&ca), fingerprint(&cb));
        eprintln!(
            "step {:?}: base B {base_ms} ms; compose on old composed {old_ms} ms ({}), on fresh base copy {fresh_ms} ms ({}); rails equal {}, triangles equal {} ({} vs {})",
            step, ca.note.split("then stages").nth(1).unwrap_or(""), cb.note.split("then stages").nth(1).unwrap_or(""),
            fa.1 == fb.1, fa.0 == fb.0, fa.0.len(), fb.0.len()
        );
    }
}

/// Debug: the rail finder on a collision dump (`<log dir>\diag\*.obj`, written at grind entries / bails / stops):
/// SKATEV_OBJ=<file>. Prints the rails the finder makes from the dumped triangles next to the rails that were installed.
#[test]
#[ignore]
fn probe_obj() {
    let Ok(path) = std::env::var("SKATEV_OBJ") else { return eprintln!("SKATEV_OBJ unset: skipped") };
    let text = std::fs::read_to_string(&path).unwrap();
    let (mut v, mut tris, mut installed) = (Vec::<Vec3>::new(), Vec::<[Vec3; 3]>::new(), Vec::<Vec<Vec3>>::new());
    for line in text.lines() {
        let mut it = line.split_whitespace();
        match it.next() {
            Some("v") => {
                let p: Vec<f32> = it.map(|x| x.parse().unwrap()).collect();
                v.push(Vec3::new(p[0], p[1], p[2]));
            }
            Some("f") => {
                let i: Vec<usize> = it.map(|x| x.parse::<usize>().unwrap() - 1).collect();
                tris.push([v[i[0]], v[i[1]], v[i[2]]]);
            }
            Some("l") => installed.push(it.map(|x| v[x.parse::<usize>().unwrap() - 1]).collect()),
            _ => {}
        }
    }
    let show = |what: &str, rails: &[Vec<Vec3>]| {
        for r in rails {
            let len: f32 = r.windows(2).map(|w| (w[1] - w[0]).length()).sum();
            let (a, b) = (r[0], r[r.len() - 1]);
            let slope = (b.z - a.z).atan2((b - a).truncate().length()).to_degrees();
            eprintln!(
                "{what}: {} points, {len:.2} m, ({:.2}, {:.2}, {:.2}) -> ({:.2}, {:.2}, {:.2}), overall slope {slope:.0} deg",
                r.len(), a.x, a.y, a.z, b.x, b.y, b.z
            );
        }
    };
    eprintln!("{}: {} triangles, {} installed rails", path, tris.len(), installed.len());
    show("installed", &installed);
    let (found, census) = crate::rails::find_metres(&tris);
    eprintln!("finder on the dump: {} rails ({census:?})", found.len());
    show("found", &found);
}
