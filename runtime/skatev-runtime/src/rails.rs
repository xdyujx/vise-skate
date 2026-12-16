//! Grind rails found in collision: the lips a skater can grind.
//!
//! Adapted from chasmlol/2010-rust-rewrite-mashup @ ab43b8a9,
//! `crates/render_anim/src/skate/rails.rs` (Apache-2.0). The algorithm and its
//! tuned thresholds are unchanged; they are expressed in the source's map
//! units (inches). `find_metres` converts GTA metres to inches and back so no
//! constant is re-tuned for GTA. Changes from the source: glam via bevy_math,
//! the convexity gate (valley creases between bank facets are not lips),
//! buried-lip trimming (a handrail flight's top edge running on inside the
//! landing's rail is cut where it goes under), the metre wrapper, and tests.
//!
//! A lip is found by probing the geometry around each edge of a walkable face:
//! the ground must fall away just past the edge and nothing may rise there.
//! Surviving edges are merged along their lines across seams and T-junctions,
//! then chained into polylines where they meet at a gentle turn.

// Port keeps the source's inline map types verbatim.
#![allow(clippy::type_complexity)]

use rustc_hash::FxHashMap as HashMap;

use bevy_math::Vec3;

const INCH: f32 = 0.0254;

/// A face this upward is walkable; its edges are rail candidates.
const UPWARD_Z: f32 = 0.65;
/// XY grid cell for probing, in map units (inches).
const CELL: f32 = 64.0;
/// How far past the lip the probes look.
const PROBE_OUT: f32 = 2.0;
/// Open space the ground must drop below the lip, just past it.
const MIN_DROP: f32 = 3.0;
/// Height above the lip the wall probe runs at.
const WALL_PROBE_UP: f32 = 3.0;
/// Shortest rail kept, after merging and chaining.
const MIN_RAIL: f32 = 24.0;
/// Steepest rail, as rise over length: stair handrails and ramp edges pass.
const MAX_SLOPE: f32 = 0.7;
/// Chains continue through a joint turning less than about 35 degrees.
const MIN_TURN_COS: f32 = 0.82;
/// SkateV: a face across the edge rising more than about one degree above
/// the walkable face's plane makes the edge concave (sin 1 degree).
const CONCAVE_SIN: f32 = 0.017_452;
/// SkateV: a walkable face across the edge within about 10 degrees of this face continues the surface (a
/// quad's diagonal): the edge is not a lip, however narrow the top is (cos 10 degrees).
const CONTINUES_COS: f32 = 0.985;
/// SkateV: lip stretches with collision this close above them are buried
/// (inside another solid) and trimmed; a board there hits that solid.
const BURIED_CLEARANCE: f32 = 18.0;
/// SkateV: spacing of the buried-lip samples along a lip.
const BURIED_STEP: f32 = 2.0;
/// SkateV: the buried test also looks this far to either side of the lip (a
/// truck's half width): a handrail tube's other top edge lies just beside it.
const BURIED_SIDE: f32 = 4.0;
/// SkateV: probes skip faces whose height span misses the probe's by more
/// than this (inches).
const HIT_Z_MARGIN: f32 = 1.0;
/// The skate engine counts rails in a u16.
const MAX_RAILS: usize = u16::MAX as usize;

#[derive(Debug, Default, Clone, Copy)]
pub struct RailCensus {
    /// Candidate edges probed by this build: all of them from scratch, only
    /// those near a change when reusing (`find_metres_reusing`).
    pub candidates: usize,
    pub lips: usize,
    pub runs: usize,
    pub rails: usize,
    /// Rails dropped as duplicates of a longer rail on the same lip.
    pub duplicates: usize,
    /// Pairs of opposite-facing lips on one narrow top (a stair wall) made into one centre rail.
    pub narrow_tops: usize,
}

/// The lips of each candidate edge that gave some last build (`reuse`), with
/// the edge's ends (map units), in key order: the order a full build finds
/// them in.
#[derive(Default, Clone)]
pub struct RailCache {
    edges: std::collections::BTreeMap<([i32; 3], [i32; 3]), (Vec3, Vec3, Vec<Lip>)>,
}

/// A lip's ends and the horizontal direction off it (where the ground falls away), in inches.
pub type Lip = (Vec3, Vec3, Vec3);

/// One cached edge with lips: its key and (ends, lips), in inches (`find_metres_reusing` probes in inches).
pub type RailItem = (([i32; 3], [i32; 3]), (Vec3, Vec3, Vec<Lip>));

impl RailCache {
    /// Stage 2 seeding: the cached edges whose midpoint, in metres, `own` claims.
    pub fn owned(&self, own: impl Fn(Vec3) -> bool) -> Vec<RailItem> {
        self.edges.iter().filter(|(_, (a, b, _))| own((*a + *b) * 0.5 * INCH)).map(|(k, v)| (*k, v.clone())).collect()
    }

    pub fn insert(&mut self, items: impl IntoIterator<Item = RailItem>) {
        self.edges.extend(items);
    }

    pub fn len(&self) -> usize {
        self.edges.len()
    }
}

/// The probes reach this far (metres) from an edge: past it, nothing a lip
/// test reads (`reuse::Dirty` pad).
pub const REUSE_PAD: f32 = 0.5;

/// Rails over GTA-space triangles in metres (Z up), as polylines in metres.
pub fn find_metres(tris: &[[Vec3; 3]]) -> (Vec<Vec<Vec3>>, RailCensus) {
    find_metres_reusing(tris, &crate::reuse::Dirty::everything(), &crate::grid::XyGrid::default(), &mut RailCache::default())
}

/// As `find_metres`, probing only the edges of faces within `REUSE_PAD` of
/// what `dirty` marks (on the triangles they read, found with `grid`: `tris`
/// in XY cells); the others keep their lips from `cache`, which then holds
/// this build's.
pub fn find_metres_reusing(tris: &[[Vec3; 3]], dirty: &crate::reuse::Dirty, grid: &crate::grid::XyGrid, cache: &mut RailCache) -> (Vec<Vec<Vec3>>, RailCensus) {
    let (seed, near) = dirty.reach(tris, grid, REUSE_PAD);
    let inches: Vec<[Vec3; 3]> = near.iter().map(|&i| tris[i].map(|v| v / INCH)).collect();
    let (rails, census) = find_reusing(&inches, |t| seed[near[t]], dirty, INCH, cache);
    (
        rails
            .into_iter()
            .map(|r| r.into_iter().map(|v| v * INCH).collect())
            .collect(),
        census,
    )
}

/// Rails over `tris` (map units, z up), each a polyline of two or more points.
pub fn find(tris: &[[Vec3; 3]]) -> (Vec<Vec<Vec3>>, RailCensus) {
    find_reusing(tris, |_| true, &crate::reuse::Dirty::everything(), 1.0, &mut RailCache::default())
}

/// As `find`, probing only edges named by a face that is `fresh` (the rest
/// keep their lips in `cache`); `metres` converts map units to `dirty`'s
/// metres.
fn find_reusing(tris: &[[Vec3; 3]], fresh: impl Fn(usize) -> bool, dirty: &crate::reuse::Dirty, metres: f32, cache: &mut RailCache) -> (Vec<Vec<Vec3>>, RailCensus) {
    if dirty.compared() {
        cache.edges.retain(|_, (a, b, _)| !dirty.touches(a.min(*b) * metres, a.max(*b) * metres, REUSE_PAD));
    } else {
        cache.edges.clear();
    }
    let grid = Grid::build(tris);
    // Every edge of a walkable face, once.
    let key = |v: Vec3| v.to_array().map(|x| (x * 8.).round() as i32);
    let edge_key = |a: Vec3, b: Vec3| {
        let (ka, kb) = (key(a), key(b));
        if ka < kb { (ka, kb) } else { (kb, ka) }
    };
    // Every edge of a walkable face, defined by its walkable face with the
    // lowest key (the same face in any triangle order), and whether a fresh
    // face names it.
    let mut slot: HashMap<([i32; 3], [i32; 3]), u32> = HashMap::default();
    let mut edges: Vec<(([i32; 3], [i32; 3]), (Vec3, Vec3, Vec3, Vec3), u64, bool)> = Vec::new();
    for (t, tri) in tris.iter().enumerate() {
        let normal = (tri[1] - tri[0]).cross(tri[2] - tri[0]).normalize_or_zero();
        if normal.z <= UPWARD_Z {
            continue;
        }
        let centroid = (tri[0] + tri[1] + tri[2]) / 3.;
        let rank = crate::reuse::tri_key(tri);
        for i in 0..3 {
            let (a, b) = (tri[i], tri[(i + 1) % 3]);
            let k = edge_key(a, b);
            let e = *slot.entry(k).or_insert_with(|| {
                edges.push((k, (a, b, normal, centroid), rank, false));
                edges.len() as u32 - 1
            });
            let edge = &mut edges[e as usize];
            if rank < edge.2 {
                (edge.1, edge.2) = ((a, b, normal, centroid), rank);
            }
            edge.3 |= fresh(t);
        }
    }
    // SkateV: every face across each candidate edge and its far vertex, for
    // the convexity gate and the lip probes below (per edge, a list threaded
    // through `fars`).
    let mut head = vec![u32::MAX; edges.len()];
    let mut fars: Vec<(Vec3, u32, u32)> = Vec::new();
    for (t, tri) in tris.iter().enumerate() {
        for i in 0..3 {
            if let Some(&e) = slot.get(&edge_key(tri[i], tri[(i + 1) % 3])) {
                fars.push((tri[(i + 2) % 3], t as u32, head[e as usize]));
                head[e as usize] = fars.len() as u32 - 1;
            }
        }
    }
    let across = |e: usize| {
        std::iter::successors(Some(head[e]).filter(|&f| f != u32::MAX), |&f| Some(fars[f as usize].2).filter(|&n| n != u32::MAX))
            .map(|f| (fars[f as usize].0, fars[f as usize].1))
    };
    // Every fresh edge's lips are a function of the triangles alone (each probe keeps only scratch state), so they are
    // found on helper threads in contiguous runs of edges; the cache then takes them in edge order, as one loop would.
    let fresh_edges: Vec<usize> = (0..edges.len()).filter(|&e| edges[e].3).collect();
    let candidates = fresh_edges.len();
    let lips_of = |e: usize, probe: &mut Probe, faces: &mut Vec<u32>| -> Vec<Lip> {
        let (_, (a, b, normal, centroid), _, _) = edges[e];
        let mut lips = Vec::new();
        'probe: {
            let along = b - a;
            let len = along.length();
            if len < 1. || along.z.abs() > MAX_SLOPE * len {
                break 'probe;
            }
            // SkateV: a lip is a convex edge. Where a face across the edge rises
            // above this face's plane the ground climbs (a quarter-pipe or bank
            // facet crease); the probes below run along the tilted face and can
            // miss that, so it is rejected here.
            let rises = across(e).any(|(far, _)| {
                let from = far - a;
                let off_edge = from - along * (from.dot(along) / (len * len));
                off_edge.length() > 1e-3 && from.dot(normal) > CONCAVE_SIN * off_edge.length()
            });
            if rises {
                break 'probe;
            }
            // SkateV: on a top narrower than the probe reach (a 7.6 cm stair wall) the probe past a diagonal lands
            // beyond the far edge and reads a drop: the diagonal would become a rail crossing the real ones.
            let inward = centroid - a;
            let inward = inward - along * (inward.dot(along) / (len * len));
            let continues = across(e).any(|(far, t)| {
                let from = far - a;
                let off_edge = from - along * (from.dot(along) / (len * len));
                let o = &tris[t as usize];
                let n = (o[1] - o[0]).cross(o[2] - o[0]).normalize_or_zero();
                off_edge.dot(inward) < 0.0 && n.z > UPWARD_Z && n.dot(normal) > CONTINUES_COS
            });
            if continues {
                break 'probe;
            }
            let mid = (a + b) * 0.5;
            let mut out = along.cross(normal).normalize_or_zero();
            if out.dot(centroid - mid) > 0. {
                out = -out;
            }
            let samples: &[f32] = if len < 12. {
                &[0.5]
            } else {
                &[0.25, 0.5, 0.75]
            };
            faces.clear();
            faces.extend(across(e).map(|(_, t)| t));
            // Two thirds of the samples must pass: stop once that is decided.
            let need = (samples.len() * 2).div_ceil(3);
            let (mut passing, mut failing) = (0, 0);
            for &s in samples {
                if passing >= need || failing > samples.len() - need {
                    break;
                }
                if probe.is_lip(a + along * s, out, faces) {
                    passing += 1;
                } else {
                    failing += 1;
                }
            }
            if passing >= need {
                let off = Vec3::new(out.x, out.y, 0.).normalize_or_zero();
                lips.extend(probe.unburied(a, b).into_iter().map(|(p, q)| (p, q, off)));
            }
        }
        lips
    };
    let found: Vec<Vec<Lip>> = crate::world::parallel_runs(fresh_edges.len(), |run| {
        let mut probe = Probe { tris, grid: &grid, stamp: vec![0; tris.len()], round: 0, scratch: Vec::new() };
        let mut faces = Vec::new();
        fresh_edges[run].iter().map(|&e| lips_of(e, &mut probe, &mut faces)).collect()
    });
    for (&e, lips) in fresh_edges.iter().zip(found) {
        let (k, (a, b, _, _), _, _) = edges[e];
        if lips.is_empty() {
            cache.edges.remove(&k);
        } else {
            cache.edges.insert(k, (a, b, lips));
        }
    }
    let faced: Vec<Lip> = cache.edges.values().flat_map(|(_, _, l)| l.iter().copied()).collect();
    let lip_count = faced.len();

    let runs = merge_collinear(faced.iter().map(|&(a, b, _)| (a, b)).collect());
    let run_count = runs.len();
    let mut rails = chain(runs);
    rails.retain(|rail| polyline_len(rail) >= MIN_RAIL);
    // Only cached lips feed this (no triangles), so a reusing build centres what a build from scratch centres.
    let narrow_tops = centre_narrow_tops(&mut rails, &faced);
    let duplicates = dedupe(&mut rails);
    if rails.len() > MAX_RAILS {
        rails.sort_by(|a, b| polyline_len(b).total_cmp(&polyline_len(a)));
        rails.truncate(MAX_RAILS);
    }
    let census = RailCensus {
        candidates,
        lips: lip_count,
        runs: run_count,
        rails: rails.len(),
        duplicates,
        narrow_tops,
    };
    (rails, census)
}

/// SkateV: a rail lying wholly within a wheel's diameter of a longer rail is
/// the same lip to a skater (stacked GTA faces, a deck skin over its ramp,
/// yield lips one to three centimetres apart; one wheel spans both, the grind
/// probes cannot tell them apart and the duplicates multiply the catches
/// along that lip). The longer rail is kept. Returns how many were dropped.
fn dedupe(rails: &mut Vec<Vec<Vec3>>) -> usize {
    let radius = 2.0 * skate_core::physics::board::RETAIL_WHEEL_RADIUS / INCH;
    let mut order: Vec<usize> = (0..rails.len()).collect();
    order.sort_by(|&a, &b| polyline_len(&rails[b]).total_cmp(&polyline_len(&rails[a])));
    // Kept segments by grid cell (every cell a segment's padded box touches).
    let mut cells: HashMap<(i32, i32), Vec<(Vec3, Vec3)>> = HashMap::default();
    let mut keep = vec![false; rails.len()];
    for i in order {
        let rail = &rails[i];
        let near = |p: Vec3| {
            cells.get(&(cell_of(p.x), cell_of(p.y))).is_some_and(|segs| {
                segs.iter().any(|&(a, b)| {
                    let ab = b - a;
                    let t = ((p - a).dot(ab) / ab.length_squared().max(1e-12)).clamp(0., 1.);
                    p.distance(a + ab * t) <= radius
                })
            })
        };
        let covered = rail.windows(2).all(|w| {
            let steps = (w[0].distance(w[1]) / radius).ceil().max(1.) as usize;
            (0..=steps).all(|k| near(w[0].lerp(w[1], k as f32 / steps as f32)))
        });
        if covered {
            continue;
        }
        keep[i] = true;
        for w in rail.windows(2) {
            let (lo, hi) = (w[0].min(w[1]) - Vec3::splat(radius), w[0].max(w[1]) + Vec3::splat(radius));
            for x in cell_of(lo.x)..=cell_of(hi.x) {
                for y in cell_of(lo.y)..=cell_of(hi.y) {
                    cells.entry((x, y)).or_default().push((w[0], w[1]));
                }
            }
        }
    }
    let before = rails.len();
    let mut k = keep.into_iter();
    rails.retain(|_| k.next().unwrap_or(true));
    before - rails.len()
}

/// A top this narrow (a 7.6 cm stair wall) has one lip per long edge. Every truck takes the nearest rail and both are
/// equally near on a centred board, so the contact flips between them, and with the trucks on different edges the 50-50
/// direction from the two contacts skews about 10 deg: grinds are lost. Skate's own handrails are one line down the top
/// of the tube; the engine's side probes (9 cm out) miss a top this narrow, so a centre line grinds as a thin rail.
/// Pairs: lips facing opposite ways (each falls away on its own side, so the top lies between them: not two kerbs
/// facing across a gutter, not stacked or chamfered lips facing the same way), parallel, within `NARROW_TOP` across and
/// `NARROW_RISE` in height over most of the shorter rail. Each pair (or a rail and every piece paired with it) becomes
/// one rail through the midpoints. Returns the pairs.
const NARROW_TOP: f32 = 3.5;
const NARROW_RISE: f32 = 1.5;
const NARROW_COS: f32 = 0.985; // 10 deg
const NARROW_STEP: f32 = 2.0;

fn centre_narrow_tops(rails: &mut Vec<Vec<Vec3>>, faced: &[Lip]) -> usize {
    if rails.len() < 2 {
        return 0;
    }
    // The facing of a rail: the lip under its longest segment's midpoint.
    let mut lip_cells: HashMap<(i32, i32), Vec<usize>> = HashMap::default();
    for (i, &(a, b, _)) in faced.iter().enumerate() {
        let (lo, hi) = (a.min(b) - Vec3::splat(1.0), a.max(b) + Vec3::splat(1.0));
        for x in cell_of(lo.x)..=cell_of(hi.x) {
            for y in cell_of(lo.y)..=cell_of(hi.y) {
                lip_cells.entry((x, y)).or_default().push(i);
            }
        }
    }
    let facing = |rail: &[Vec3]| -> Option<Vec3> {
        let w = rail.windows(2).max_by(|p, q| p[0].distance(p[1]).total_cmp(&q[0].distance(q[1])))?;
        let (m, d) = ((w[0] + w[1]) * 0.5, (w[1] - w[0]).normalize_or_zero());
        lip_cells.get(&(cell_of(m.x), cell_of(m.y)))?.iter().map(|&i| faced[i]).find(|&(a, b, off)| {
            off != Vec3::ZERO && seg_dist(m, a, b) < 0.5 && (b - a).normalize_or_zero().dot(d).abs() > NARROW_COS
        }).map(|l| l.2)
    };
    let facings: Vec<Option<Vec3>> = rails.iter().map(|r| facing(r)).collect();
    let mut cells: HashMap<(i32, i32), Vec<usize>> = HashMap::default();
    for (i, r) in rails.iter().enumerate() {
        let (lo, hi) = bounds(r, NARROW_TOP);
        for x in cell_of(lo.x)..=cell_of(hi.x) {
            for y in cell_of(lo.y)..=cell_of(hi.y) {
                cells.entry((x, y)).or_default().push(i);
            }
        }
    }
    let mut order: Vec<usize> = (0..rails.len()).collect();
    order.sort_by(|&a, &b| polyline_len(&rails[b]).total_cmp(&polyline_len(&rails[a])).then(a.cmp(&b)));
    let mut consumed = vec![false; rails.len()];
    let mut centred: Vec<(usize, Vec<Vec3>)> = Vec::new();
    for &ai in &order {
        if consumed[ai] {
            continue;
        }
        let Some(out_a) = facings[ai] else { continue };
        let a = &rails[ai];
        let (lo, hi) = bounds(a, NARROW_TOP);
        // A sample of B can pass only within NARROW_TOP across and NARROW_RISE up of its closest point on A, which lies
        // in A's box; a segment of B wholly outside that reach (plus 0.1 in for rounding) has no passing sample, so its
        // samples are counted without the search.
        let (reach_lo, reach_hi) = {
            let (l, h) = bounds(a, 0.0);
            let pad = Vec3::new(NARROW_TOP + 0.1, NARROW_TOP + 0.1, NARROW_RISE + 0.1);
            (l - pad, h + pad)
        };
        let mut near: Vec<usize> = Vec::new();
        for x in cell_of(lo.x)..=cell_of(hi.x) {
            for y in cell_of(lo.y)..=cell_of(hi.y) {
                near.extend(cells.get(&(x, y)).into_iter().flatten().copied());
            }
        }
        near.sort_unstable();
        near.dedup();
        let mut pieces: Vec<usize> = Vec::new();
        for bi in near {
            if bi == ai || consumed[bi] {
                continue;
            }
            let Some(out_b) = facings[bi] else { continue };
            if out_a.dot(out_b) > -0.9 {
                continue;
            }
            let b = &rails[bi];
            // B sampled every 2 in: the share within reach of A, on A's inward side, parallel there.
            let (mut total, mut hits) = (0usize, 0usize);
            let mut covered = 0.0f32;
            for w in b.windows(2) {
                let len = w[0].distance(w[1]);
                let dir = (w[1] - w[0]).normalize_or_zero();
                let steps = (len / NARROW_STEP).ceil().max(1.) as usize;
                let (sl, sh) = (w[0].min(w[1]), w[0].max(w[1]));
                if sh.cmplt(reach_lo).any() || sl.cmpgt(reach_hi).any() {
                    total += steps + 1;
                    if total > 0 && hits * 5 >= total * 4 {
                        covered += len;
                    }
                    continue;
                }
                for k in 0..=steps {
                    let p = w[0].lerp(w[1], k as f32 / steps as f32);
                    total += 1;
                    let Some((q, qd)) = closest_on(a, p) else { continue };
                    let across = Vec3::new(p.x - q.x, p.y - q.y, 0.);
                    if across.length() <= NARROW_TOP && (p.z - q.z).abs() <= NARROW_RISE && across.dot(out_a) < 0.
                        && dir.dot(qd).abs() > NARROW_COS
                    {
                        hits += 1;
                    }
                }
                if total > 0 && hits * 5 >= total * 4 {
                    covered += len;
                }
            }
            let shorter = polyline_len(a).min(polyline_len(b));
            if total > 0 && hits * 5 >= total * 4 && covered >= 0.8 * shorter {
                pieces.push(bi);
            }
        }
        if pieces.is_empty() {
            continue;
        }
        // The centre: A's vertices and every piece's, each moved halfway to the other side's extended segment,
        // ordered along A.
        let others: Vec<&Vec<Vec3>> = pieces.iter().map(|&i| &rails[i]).collect();
        let mut pts: Vec<(f32, Vec3)> = Vec::new();
        let origin = a[0];
        let axis = (a[a.len() - 1] - a[0]).normalize_or_zero();
        for &p in a {
            if let Some(f) = others.iter().filter_map(|o| foot_on_extended(o, p)).min_by(|x, y| x.1.total_cmp(&y.1)) {
                let m = (p + f.0) * 0.5;
                pts.push(((m - origin).dot(axis), m));
            }
        }
        for o in &others {
            for &p in o.iter() {
                if let Some(f) = foot_on_extended(a, p) {
                    let m = (p + f.0) * 0.5;
                    pts.push(((m - origin).dot(axis), m));
                }
            }
        }
        pts.sort_by(|x, y| x.0.total_cmp(&y.0));
        let mut line: Vec<Vec3> = Vec::with_capacity(pts.len());
        for (_, m) in pts {
            if line.last().is_none_or(|l: &Vec3| l.distance(m) > 0.5) {
                line.push(m);
            }
        }
        if line.len() < 2 {
            continue;
        }
        consumed[ai] = true;
        for &i in &pieces {
            consumed[i] = true;
        }
        centred.push((ai, line));
    }
    let pairs = centred.len();
    if pairs == 0 {
        return 0;
    }
    let mut replace: HashMap<usize, Vec<Vec3>> = centred.into_iter().collect();
    let mut kept = Vec::with_capacity(rails.len());
    for (i, r) in rails.drain(..).enumerate() {
        if let Some(c) = replace.remove(&i) {
            kept.push(c);
        } else if !consumed[i] {
            kept.push(r);
        }
    }
    *rails = kept;
    pairs
}

fn bounds(r: &[Vec3], pad: f32) -> (Vec3, Vec3) {
    let lo = r.iter().fold(Vec3::splat(f32::MAX), |m, p| m.min(*p)) - Vec3::splat(pad);
    let hi = r.iter().fold(Vec3::splat(f32::MIN), |m, p| m.max(*p)) + Vec3::splat(pad);
    (lo, hi)
}

fn seg_dist(p: Vec3, a: Vec3, b: Vec3) -> f32 {
    let ab = b - a;
    let t = ((p - a).dot(ab) / ab.length_squared().max(1e-12)).clamp(0., 1.);
    p.distance(a + ab * t)
}

/// The closest point on a polyline (clamped) and that segment's direction.
fn closest_on(r: &[Vec3], p: Vec3) -> Option<(Vec3, Vec3)> {
    r.windows(2)
        .map(|w| {
            let ab = w[1] - w[0];
            let t = ((p - w[0]).dot(ab) / ab.length_squared().max(1e-12)).clamp(0., 1.);
            (w[0] + ab * t, ab.normalize_or_zero())
        })
        .min_by(|x, y| x.0.distance(p).total_cmp(&y.0.distance(p)))
}

/// The foot of `p` on the line through the polyline's nearest segment (not clamped: past the ends the line goes on),
/// and the distance to that segment.
fn foot_on_extended(r: &[Vec3], p: Vec3) -> Option<(Vec3, f32)> {
    r.windows(2)
        .map(|w| {
            let ab = w[1] - w[0];
            let t = (p - w[0]).dot(ab) / ab.length_squared().max(1e-12);
            (w[0] + ab * t, seg_dist(p, w[0], w[1]))
        })
        .min_by(|x, y| x.1.total_cmp(&y.1))
}

fn polyline_len(points: &[Vec3]) -> f32 {
    points.windows(2).map(|w| w[0].distance(w[1])).sum()
}

struct Grid {
    xy: crate::grid::XyGrid,
    /// Each triangle's height span (lowest, highest vertex z).
    span: Vec<(f32, f32)>,
}

fn cell_of(v: f32) -> i32 {
    (v / CELL).floor() as i32
}

impl Grid {
    fn build(tris: &[[Vec3; 3]]) -> Self {
        let span = tris
            .iter()
            .map(|t| (t[0].z.min(t[1].z).min(t[2].z), t[0].z.max(t[1].z).max(t[2].z)))
            .collect();
        Self { xy: crate::grid::XyGrid::triangles(CELL, tris), span }
    }
}

struct Probe<'a> {
    tris: &'a [[Vec3; 3]],
    grid: &'a Grid,
    stamp: Vec<u32>,
    round: u32,
    scratch: Vec<u32>,
}

impl Probe<'_> {
    /// Past `p` along `out` the ground falls away and nothing rises. The
    /// faces `across` the edge are tried first: on open ground one of them
    /// takes the drop probe, and the grid would find it too.
    fn is_lip(&mut self, p: Vec3, out: Vec3, across: &[u32]) -> bool {
        let down_from = p + out * PROBE_OUT + Vec3::Z;
        let tris = self.tris;
        if across.iter().any(|&i| ray_triangle(down_from, -Vec3::Z, 1. + MIN_DROP, &tris[i as usize]))
            || self.hit(down_from, -Vec3::Z, 1. + MIN_DROP)
        {
            return false;
        }
        let across_from = p - out + Vec3::Z * WALL_PROBE_UP;
        !self.hit(across_from, out, 2. + PROBE_OUT)
    }

    /// SkateV: the triangles any buried-lip ray of lip `a`..`b` could hit:
    /// those whose box meets the prism the rays sweep (the lip padded by the
    /// truck half width, from just above it to the clearance). Testing the
    /// rays against this short list gives the same answers as probing the
    /// grid's full-height columns per sample (2-3 s per area:
    /// collision fell behind the skater).
    fn burial_candidates(&mut self, a: Vec3, b: Vec3) -> Vec<u32> {
        // Inch coordinates run to ~1e5 (float steps ~0.01): pad generously.
        let pad = Vec3::new(BURIED_SIDE, BURIED_SIDE, 0.) + Vec3::splat(0.25);
        let lo = a.min(b) - pad + Vec3::Z * 0.5;
        let hi = a.max(b) + pad + Vec3::Z * (0.5 + BURIED_CLEARANCE);
        self.round = self.round.wrapping_add(1);
        if self.round == 0 {
            self.stamp.fill(0);
            self.round = 1;
        }
        let mut out = Vec::new();
        for x in cell_of(lo.x)..=cell_of(hi.x) {
            for y in cell_of(lo.y)..=cell_of(hi.y) {
                for &index in self.grid.xy.cell(x, y) {
                    let (zl, zh) = self.grid.span[index as usize];
                    if zh < lo.z || zl > hi.z {
                        continue;
                    }
                    let seen = &mut self.stamp[index as usize];
                    if *seen == self.round {
                        continue;
                    }
                    *seen = self.round;
                    let t = &self.tris[index as usize];
                    let (tlo, thi) = (t[0].min(t[1]).min(t[2]), t[0].max(t[1]).max(t[2]));
                    if tlo.cmple(hi).all() && thi.cmpge(lo).all() {
                        out.push(index);
                    }
                }
            }
        }
        out
    }

    /// SkateV: the stretches of lip `a`..`b` that are not buried, with each
    /// cut refined to a fraction of an inch. A point is buried when solid
    /// geometry lies just above it or a truck's half width to either side
    /// (a stair handrail's sloped top edge continuing under the landing
    /// rail's top: bails at the bottom or half-way
    /// point of a handrail).
    fn unburied(&mut self, a: Vec3, b: Vec3) -> Vec<(Vec3, Vec3)> {
        let candidates = self.burial_candidates(a, b);
        if candidates.is_empty() {
            return vec![(a, b)];
        }
        let tris = self.tris;
        let steps = ((b - a).length() / BURIED_STEP).ceil().max(1.) as usize;
        let side = Vec3::new(a.y - b.y, b.x - a.x, 0.).normalize_or_zero() * BURIED_SIDE;
        let offsets = [Vec3::ZERO, side, -side];
        // Per candidate and ray line (the lip, and the lip moved a truck's
        // half width to either side): the stretch of lip fractions over the
        // triangle's plan, padded a quarter inch. A vertical ray outside it
        // cannot meet the triangle; one inside is tested as before. Faces
        // the vertical rays cannot hit (Möller–Trumbore's determinant, as
        // `ray_triangle` computes it) are dropped.
        let d = b - a;
        let pad = 0.25 / Vec3::new(d.x, d.y, 0.).length().max(1e-3);
        let mut spans: Vec<(u32, [(f32, f32); 3])> = Vec::with_capacity(candidates.len());
        for &i in &candidates {
            let t = &tris[i as usize];
            let (e1, e2) = (t[1] - t[0], t[2] - t[0]);
            if e1.dot(Vec3::Z.cross(e2)).abs() < 1e-8 {
                continue;
            }
            let lines = offsets.map(|off| plan_span(a + off, d, t, pad));
            if lines.iter().any(|(t0, t1)| t0 <= t1) {
                spans.push((i, lines));
            }
        }
        if spans.is_empty() {
            return vec![(a, b)];
        }
        let buried = |p: Vec3, f: f32| {
            offsets.iter().enumerate().any(|(k, &off)| {
                let origin = p + off + Vec3::Z * 0.5;
                // Faces wholly below or above the ray are skipped: nearly
                // parallel to it (a wall face ending at the lip) Möller–Trumbore
                // can report them hit.
                spans.iter().any(|(i, lines)| {
                    let (t0, t1) = lines[k];
                    let t = &tris[*i as usize];
                    f >= t0
                        && f <= t1
                        && t[0].z.max(t[1].z).max(t[2].z) >= origin.z
                        && t[0].z.min(t[1].z).min(t[2].z) <= origin.z + BURIED_CLEARANCE
                        && ray_triangle(origin, Vec3::Z, BURIED_CLEARANCE, t)
                })
            })
        };
        let at = |i: usize| i as f32 / steps as f32;
        let clear: Vec<bool> = (0..=steps).map(|i| !buried(a.lerp(b, at(i)), at(i))).collect();
        if clear.iter().all(|c| *c) {
            return vec![(a, b)];
        }
        // The last clear fraction between a clear sample and a buried one.
        let edge = |mut inside: f32, mut outside: f32| {
            for _ in 0..8 {
                let mid = (inside + outside) * 0.5;
                if buried(a.lerp(b, mid), mid) {
                    outside = mid;
                } else {
                    inside = mid;
                }
            }
            inside
        };
        let mut spans = Vec::new();
        let mut i = 0;
        while i <= steps {
            if !clear[i] {
                i += 1;
                continue;
            }
            let first = i;
            while i < steps && clear[i + 1] {
                i += 1;
            }
            let t0 = if first == 0 { 0. } else { edge(at(first), at(first - 1)) };
            let t1 = if i == steps { 1. } else { edge(at(i), at(i + 1)) };
            if (t1 - t0) * (b - a).length() >= 1. {
                spans.push((a.lerp(b, t0), a.lerp(b, t1)));
            }
            i += 1;
        }
        spans
    }

    /// Whether the segment from `origin` along unit `dir` for `len` crosses
    /// any triangle, either side facing.
    fn hit(&mut self, origin: Vec3, dir: Vec3, len: f32) -> bool {
        let end = origin + dir * len;
        let (min, max) = (origin.min(end), origin.max(end));
        let (zlo, zhi) = (min.z - HIT_Z_MARGIN, max.z + HIT_Z_MARGIN);
        self.round = self.round.wrapping_add(1);
        if self.round == 0 {
            self.stamp.fill(0);
            self.round = 1;
        }
        self.scratch.clear();
        for x in cell_of(min.x)..=cell_of(max.x) {
            for y in cell_of(min.y)..=cell_of(max.y) {
                for &index in self.grid.xy.cell(x, y) {
                    let (lo, hi) = self.grid.span[index as usize];
                    if hi < zlo || lo > zhi {
                        continue;
                    }
                    let seen = &mut self.stamp[index as usize];
                    if *seen != self.round {
                        *seen = self.round;
                        self.scratch.push(index);
                    }
                }
            }
        }
        self.scratch
            .iter()
            .any(|&index| ray_triangle(origin, dir, len, &self.tris[index as usize]))
    }
}

/// The fractions `t` in 0..=1 where point `from + along * t` lies over
/// triangle `tri` in plan (XY), widened by `pad`; empty (t0 > t1) if none.
fn plan_span(from: Vec3, along: Vec3, tri: &[Vec3; 3], pad: f32) -> (f32, f32) {
    let (mut t0, mut t1) = (0f32, 1f32);
    // Counterclockwise in plan: inside is left of every edge.
    let ccw = (tri[1].x - tri[0].x) * (tri[2].y - tri[0].y) - (tri[1].y - tri[0].y) * (tri[2].x - tri[0].x) > 0.;
    for i in 0..3 {
        let (p, q) = if ccw { (tri[i], tri[(i + 1) % 3]) } else { (tri[(i + 1) % 3], tri[i]) };
        let (ex, ey) = (q.x - p.x, q.y - p.y);
        let len = (ex * ex + ey * ey).sqrt();
        if len < 1e-9 {
            continue;
        }
        // Signed distance left of the edge, linear in t: s0 + ds * t >= -pad_dist.
        let s0 = (ex * (from.y - p.y) - ey * (from.x - p.x)) / len;
        let ds = (ex * along.y - ey * along.x) / len;
        let slack = s0 + pad * (along.x * along.x + along.y * along.y).sqrt() + 0.25;
        if ds.abs() < 1e-12 {
            if slack < 0. {
                return (1., 0.);
            }
        } else if ds > 0. {
            t0 = t0.max(-slack / ds);
        } else {
            t1 = t1.min(-slack / ds);
        }
    }
    (t0 - pad, t1 + pad)
}

/// Möller–Trumbore, both faces, hits within `(0, len]`.
fn ray_triangle(origin: Vec3, dir: Vec3, len: f32, tri: &[Vec3; 3]) -> bool {
    let e1 = tri[1] - tri[0];
    let e2 = tri[2] - tri[0];
    let p = dir.cross(e2);
    let det = e1.dot(p);
    if det.abs() < 1e-8 {
        return false;
    }
    let inv = 1. / det;
    let s = origin - tri[0];
    let u = s.dot(p) * inv;
    if !(0. ..=1.).contains(&u) {
        return false;
    }
    let q = s.cross(e1);
    let v = dir.dot(q) * inv;
    if v < 0. || u + v > 1. {
        return false;
    }
    let t = e2.dot(q) * inv;
    t > 1e-4 && t <= len
}

/// Lips on one line, merged into maximal runs where they overlap or touch.
fn merge_collinear(lips: Vec<(Vec3, Vec3)>) -> Vec<(Vec3, Vec3)> {
    let mut lines: HashMap<([i32; 3], [i32; 3]), (Vec3, Vec3, Vec<(f32, f32)>)> = HashMap::default();
    for (mut a, mut b) in lips {
        let mut d = (b - a).normalize_or_zero();
        if d == Vec3::ZERO {
            continue;
        }
        let flip =
            d.x < -1e-4 || (d.x.abs() <= 1e-4 && (d.y < -1e-4 || (d.y.abs() <= 1e-4 && d.z < 0.)));
        if flip {
            d = -d;
            std::mem::swap(&mut a, &mut b);
        }
        let o = a - d * a.dot(d);
        let k = (
            (d * 64.).to_array().map(|x| x.round() as i32),
            (o * 2.).to_array().map(|x| x.round() as i32),
        );
        let line = lines.entry(k).or_insert((d, o, Vec::new()));
        line.2.push((a.dot(line.0), b.dot(line.0)));
    }
    let mut runs = Vec::new();
    let mut lines: Vec<_> = lines.into_iter().collect();
    lines.sort_unstable_by_key(|(k, _)| *k);
    for (_, (d, o, mut spans)) in lines {
        spans.sort_by(|x, y| x.0.total_cmp(&y.0));
        let mut current = spans[0];
        for &(t0, t1) in &spans[1..] {
            if t0 <= current.1 + 1.5 {
                current.1 = current.1.max(t1);
            } else {
                runs.push((o + d * current.0, o + d * current.1));
                current = (t0, t1);
            }
        }
        runs.push((o + d * current.0, o + d * current.1));
    }
    runs
}

/// Runs joined end to end into polylines through joints where exactly two
/// runs meet at a gentle turn.
fn chain(runs: Vec<(Vec3, Vec3)>) -> Vec<Vec<Vec3>> {
    let node = |v: Vec3| v.to_array().map(|x| x.round() as i32);
    let mut at: HashMap<[i32; 3], Vec<(usize, bool)>> = HashMap::default();
    for (i, (a, b)) in runs.iter().enumerate() {
        at.entry(node(*a)).or_default().push((i, false));
        at.entry(node(*b)).or_default().push((i, true));
    }
    let mut used = vec![false; runs.len()];
    let far = |i: usize, from_end: bool| if from_end { runs[i].0 } else { runs[i].1 };
    let near = |i: usize, from_end: bool| if from_end { runs[i].1 } else { runs[i].0 };
    // The run continuing a polyline at `joint`, arriving along `heading`.
    let next = |joint: Vec3, heading: Vec3, used: &[bool]| -> Option<(usize, bool)> {
        let there = at.get(&node(joint))?;
        if there.len() != 2 {
            return None;
        }
        let &(i, at_end) = there.iter().find(|(i, _)| !used[*i])?;
        let leave = (far(i, at_end) - near(i, at_end)).normalize_or_zero();
        (heading.dot(leave) >= MIN_TURN_COS).then_some((i, at_end))
    };
    let mut rails = Vec::new();
    for start in 0..runs.len() {
        if used[start] {
            continue;
        }
        used[start] = true;
        let (a, b) = runs[start];
        let mut points = std::collections::VecDeque::from([a, b]);
        // Forward from b, then backward from a.
        let mut tip = b;
        let mut heading = (b - a).normalize_or_zero();
        while let Some((i, at_end)) = next(tip, heading, &used) {
            used[i] = true;
            let to = far(i, at_end);
            heading = (to - tip).normalize_or_zero();
            tip = to;
            points.push_back(to);
        }
        let mut tip = a;
        let mut heading = (a - b).normalize_or_zero();
        while let Some((i, at_end)) = next(tip, heading, &used) {
            used[i] = true;
            let to = far(i, at_end);
            heading = (to - tip).normalize_or_zero();
            tip = to;
            points.push_front(to);
        }
        rails.push(points.into_iter().collect());
    }
    rails
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Two counterclockwise (upward) triangles covering an axis-aligned quad.
    fn quad(min: Vec3, max: Vec3, z: f32, out: &mut Vec<[Vec3; 3]>) {
        let (a, b) = (Vec3::new(min.x, min.y, z), Vec3::new(max.x, min.y, z));
        let (c, d) = (Vec3::new(max.x, max.y, z), Vec3::new(min.x, max.y, z));
        out.push([a, b, c]);
        out.push([a, c, d]);
    }

    /// A vertical wall face along y = `y` from x0..x1, z0..z1.
    fn wall_y(y: f32, x0: f32, x1: f32, z0: f32, z1: f32, out: &mut Vec<[Vec3; 3]>) {
        let (a, b) = (Vec3::new(x0, y, z0), Vec3::new(x1, y, z0));
        let (c, d) = (Vec3::new(x1, y, z1), Vec3::new(x0, y, z1));
        out.push([a, b, c]);
        out.push([a, c, d]);
    }

    /// A 0.4 m high ledge, 3 m long, 0.5 m deep, standing on open ground.
    fn ledge() -> Vec<[Vec3; 3]> {
        let mut t = Vec::new();
        quad(
            Vec3::new(-10.0, -10.0, 0.0),
            Vec3::new(10.0, 0.0, 0.0),
            0.0,
            &mut t,
        );
        quad(
            Vec3::new(-10.0, 0.5, 0.0),
            Vec3::new(10.0, 10.0, 0.0),
            0.0,
            &mut t,
        );
        quad(
            Vec3::new(-1.5, 0.0, 0.0),
            Vec3::new(1.5, 0.5, 0.0),
            0.4,
            &mut t,
        );
        wall_y(0.0, -1.5, 1.5, 0.0, 0.4, &mut t);
        wall_y(0.5, -1.5, 1.5, 0.0, 0.4, &mut t);
        t
    }

    #[test]
    fn rails_on_the_same_lip_collapse_to_the_longest() {
        let r = skate_core::physics::board::RETAIL_WHEEL_RADIUS / INCH;
        let line = |y: f32, x0: f32, x1: f32| vec![Vec3::new(x0, y, 10.), Vec3::new(x1, y, 10.)];
        // A lip, a shorter copy just over a wheel radius off it, and a
        // parallel lip three wheel radii away (a separate edge).
        let mut rails = vec![line(1.1 * r, 5., 95.), line(0., 0., 100.), line(3. * r, 0., 100.)];
        assert_eq!(dedupe(&mut rails), 1);
        assert_eq!(rails, vec![line(0., 0., 100.), line(3. * r, 0., 100.)]);
        // A copy only partly on the lip stays.
        let mut rails = vec![line(0., 0., 100.), line(r / 3., 50., 150.)];
        assert_eq!(dedupe(&mut rails), 0);
    }

    #[test]
    fn ledge_lips_become_rails_in_metres() {
        let (rails, census) = find_metres(&ledge());
        assert!(census.rails >= 2, "{census:?}");
        let on_top = |r: &&Vec<Vec3>| r.iter().all(|p| (p.z - 0.4).abs() < 1e-3);
        let lips: Vec<_> = rails
            .iter()
            .filter(on_top)
            .filter(|r| polyline_len(r) > 2.9)
            .collect();
        assert!(lips.len() >= 2, "front and back ledge lips: {rails:?}");
        for y in [0.0, 0.5] {
            assert!(
                lips.iter()
                    .any(|r| r.iter().all(|p| (p.y - y).abs() < 1e-3)),
                "lip along y={y}: {lips:?}"
            );
        }
        // Where the ground meets the ledge wall nothing drops away.
        let seam = rails.iter().any(|r| {
            r.iter().all(|p| {
                p.z.abs() < 1e-3
                    && p.x.abs() < 1.6
                    && (p.y.abs() < 1e-3 || (p.y - 0.5).abs() < 1e-3)
            })
        });
        assert!(!seam, "ground/ledge seam must not be a rail: {rails:?}");
    }

    #[test]
    fn flat_ground_interior_edges_are_not_rails() {
        let mut t = Vec::new();
        for i in -3..3 {
            for j in -3..3 {
                let min = Vec3::new(i as f32 * 2.0, j as f32 * 2.0, 0.0);
                quad(min, min + Vec3::new(2.0, 2.0, 0.0), 0.0, &mut t);
            }
        }
        // Surround the plaza with ground so only interior seams are candidates.
        quad(
            Vec3::new(-50.0, -50.0, 0.0),
            Vec3::new(50.0, -6.0, 0.0),
            0.0,
            &mut t,
        );
        quad(
            Vec3::new(-50.0, 6.0, 0.0),
            Vec3::new(50.0, 50.0, 0.0),
            0.0,
            &mut t,
        );
        quad(
            Vec3::new(-50.0, -6.0, 0.0),
            Vec3::new(-6.0, 6.0, 0.0),
            0.0,
            &mut t,
        );
        quad(
            Vec3::new(6.0, -6.0, 0.0),
            Vec3::new(50.0, 6.0, 0.0),
            0.0,
            &mut t,
        );
        let (rails, census) = find_metres(&t);
        let interior = rails
            .iter()
            .any(|r| r.iter().all(|p| p.x.abs() < 5.9 && p.y.abs() < 5.9));
        assert!(!interior, "{census:?} {rails:?}");
    }

    #[test]
    fn edge_against_a_rising_wall_is_not_a_lip() {
        let mut t = Vec::new();
        quad(
            Vec3::new(-2.0, -2.0, 0.0),
            Vec3::new(2.0, 0.0, 0.0),
            0.0,
            &mut t,
        );
        wall_y(0.0, -2.0, 2.0, 0.0, 3.0, &mut t);
        let (rails, _) = find_metres(&t);
        assert!(
            !rails
                .iter()
                .any(|r| r.iter().all(|p| p.y.abs() < 1e-3 && p.z.abs() < 1e-3)),
            "floor/wall seam must not be grindable: {rails:?}"
        );
    }

    #[test]
    fn bank_facet_crease_is_not_a_lip() {
        // Floor, a 30 degree facet, then a steeper 57 degree facet: the valley
        // between the two facets rises on both sides and is never grindable.
        let p = |x: f32, y: f32, z: f32| Vec3::new(x, y, z);
        let (z1, z2) = (0.5 * 30f32.to_radians().tan(), 0.5 * 30f32.to_radians().tan() + 0.5 * 57f32.to_radians().tan());
        let mut t = Vec::new();
        quad(p(-3., -3., 0.), p(3., 0., 0.), 0., &mut t);
        for (y0, y1, za, zb) in [(0., 0.5, 0., z1), (0.5, 1.0, z1, z2)] {
            t.push([p(-3., y0, za), p(3., y0, za), p(3., y1, zb)]);
            t.push([p(-3., y0, za), p(3., y1, zb), p(-3., y1, zb)]);
        }
        let (rails, _) = find_metres(&t);
        assert!(
            !rails.iter().any(|r| r.iter().all(|v| (v.y - 0.5).abs() < 1e-3)),
            "facet crease must not be a rail: {rails:?}"
        );
    }

    /// A box (all six faces) from `min` to `max`, tilted so its top rises by
    /// `rise` from min.x to max.x.
    fn sloped_box(min: Vec3, max: Vec3, rise: f32, out: &mut Vec<[Vec3; 3]>) {
        let p = |x: f32, y: f32, z: f32| Vec3::new(x, y, z + rise * (x - min.x) / (max.x - min.x));
        let c = [
            p(min.x, min.y, min.z), p(max.x, min.y, min.z), p(max.x, max.y, min.z), p(min.x, max.y, min.z),
            p(min.x, min.y, max.z), p(max.x, min.y, max.z), p(max.x, max.y, max.z), p(min.x, max.y, max.z),
        ];
        for [a, b, cc, d] in [[4, 5, 6, 7], [3, 2, 1, 0], [0, 1, 5, 4], [2, 3, 7, 6], [1, 2, 6, 5], [3, 0, 4, 7]] {
            out.push([c[a], c[b], c[cc]]);
            out.push([c[a], c[cc], c[d]]);
        }
    }

    #[test]
    fn handrail_flight_is_cut_where_it_runs_under_the_landing_rail() {
        // A 1 m high landing rail from x 0..2 (top 1.0) and a flight rail
        // coming down from x -3 that runs on 0.4 m into the landing rail,
        // its top edge going 0.24 m under the landing rail's top.
        let mut t = Vec::new();
        quad(Vec3::new(-10.0, -10.0, -5.0), Vec3::new(10.0, 10.0, -5.0), -5.0, &mut t);
        sloped_box(Vec3::new(0.0, 0.0, 0.9), Vec3::new(2.0, 0.3, 1.0), 0.0, &mut t);
        // Top from 3.0 at x -3 down to 1.0 at x 0 (slope -2/3), on to x 0.4.
        sloped_box(Vec3::new(-3.0, 0.0, 2.9), Vec3::new(0.4, 0.3, 3.0), -2.0 * 3.4 / 3.0, &mut t);
        let (rails, _) = find_metres(&t);
        let flight: Vec<_> = rails
            .iter()
            .filter(|r| r.iter().any(|p| p.x < -2.5 && p.z > 2.5))
            .collect();
        assert!(!flight.is_empty(), "the flight's lip is a rail: {rails:?}");
        for r in &flight {
            let end = r.iter().map(|p| p.x).fold(f32::MIN, f32::max);
            assert!(end < 0.02, "flight rail must stop where it goes under the landing rail, ends at x {end}: {r:?}");
            assert!(end > -0.05, "flight rail keeps its open part, ends at x {end}");
        }
        // The landing rail itself is untouched.
        assert!(rails.iter().any(|r| r.iter().all(|p| (p.z - 1.0).abs() < 1e-3) && polyline_len(r) > 1.9), "{rails:?}");
    }

    #[test]
    fn narrow_top_diagonals_are_not_rails() {
        // a 7.6 cm wide sloped stair wall (in game at (-2148.6, -5487.3)): each top quad's diagonal sits within the
        // 2 in probe of the drop on the far side, yet only the two long top edges are lips
        let mut t = Vec::new();
        quad(Vec3::new(-10.0, -10.0, 0.0), Vec3::new(10.0, 10.0, 0.0), 0.0, &mut t);
        sloped_box(Vec3::new(-2.3, 0.0, 0.0), Vec3::new(2.3, 0.076, 1.6), -1.09, &mut t);
        let (rails, _) = find_metres(&t);
        let on_top: Vec<_> = rails.iter().filter(|r| r.iter().all(|p| p.z > 0.4)).collect();
        assert!(!on_top.is_empty(), "the wall's top edges are rails: {rails:?}");
        for r in &on_top {
            let ys: Vec<f32> = r.iter().map(|p| p.y).collect();
            let edge = |y: f32| ys.iter().all(|v| (v - y).abs() < 2e-3);
            // the two long edges make one centre rail (`narrow_top_is_one_centre_rail`)
            assert!(edge(0.0) || edge(0.076) || edge(0.038), "a rail runs off the top's long edges (a diagonal): {r:?}");
        }
        assert!(on_top.len() <= 2, "{on_top:?}");
    }

    #[test]
    fn narrow_top_is_one_centre_rail() {
        // the stair wall at (-2148.6, -5487.3): with one rail per long edge of its 7.6 cm top the engine's contact
        // flips between them with one high side for both and the grind is lost
        let mut t = Vec::new();
        quad(Vec3::new(-10.0, -10.0, 0.0), Vec3::new(10.0, 10.0, 0.0), 0.0, &mut t);
        sloped_box(Vec3::new(-2.3, 0.0, 0.0), Vec3::new(2.3, 0.076, 1.6), -1.09, &mut t);
        let (rails, _) = find_metres(&t);
        let on_top: Vec<_> = rails.iter().filter(|r| r.iter().all(|p| p.z > 0.4)).collect();
        assert_eq!(on_top.len(), 1, "one rail on the narrow top: {on_top:?}");
        assert!(on_top[0].iter().all(|p| (p.y - 0.038).abs() < 0.005), "it runs down the middle: {:?}", on_top[0]);
        assert!(polyline_len(on_top[0]) > 4.3, "it spans the top: {:?}", on_top[0]);
    }

    fn top_rails(t: &[[Vec3; 3]], above: f32) -> Vec<Vec<Vec3>> {
        find_metres(t).0.into_iter().filter(|r| r.iter().all(|p| p.z > above)).collect()
    }

    #[test]
    fn narrow_tops_of_unequal_length_centre_over_both() {
        // The far edge 1 m shorter at its end (a notch): the centre still runs the full length.
        let mut t = Vec::new();
        quad(Vec3::new(-10.0, -10.0, 0.0), Vec3::new(10.0, 10.0, 0.0), 0.0, &mut t);
        sloped_box(Vec3::new(-2.0, 0.0, 0.0), Vec3::new(2.0, 0.076, 1.0), 0.0, &mut t);
        sloped_box(Vec3::new(1.0, 0.076, 0.0), Vec3::new(2.0, 0.4, 1.0), 0.0, &mut t); // widens past x 1
        let on_top = top_rails(&t, 0.5);
        let centre: Vec<_> = on_top.iter().filter(|r| r.iter().all(|p| (p.y - 0.038).abs() < 0.006)).collect();
        assert_eq!(centre.len(), 1, "{on_top:?}");
        let xs: Vec<f32> = centre[0].iter().map(|p| p.x).collect();
        let (lo, hi) = (xs.iter().copied().fold(f32::MAX, f32::min), xs.iter().copied().fold(f32::MIN, f32::max));
        assert!(lo < -1.95 && hi > 0.9, "centred over the whole narrow part: {lo}..{hi} {on_top:?}");
    }

    #[test]
    fn two_kerbs_with_a_gutter_keep_both_edges() {
        // Facing edges 8 cm apart across a drop: each lip falls away toward the other, so nothing lies between.
        let mut t = Vec::new();
        quad(Vec3::new(-10.0, -10.0, 0.0), Vec3::new(10.0, 10.0, 0.0), 0.0, &mut t);
        sloped_box(Vec3::new(-2.0, -1.0, 0.0), Vec3::new(2.0, 0.0, 0.3), 0.0, &mut t);
        sloped_box(Vec3::new(-2.0, 0.08, 0.0), Vec3::new(2.0, 1.08, 0.3), 0.0, &mut t);
        let on_top = top_rails(&t, 0.2);
        for y in [0.0, 0.08] {
            assert!(on_top.iter().any(|r| r.iter().all(|p| (p.y - y).abs() < 2e-3)), "edge at y {y} kept: {on_top:?}");
        }
    }

    #[test]
    fn wide_ledge_keeps_both_edges() {
        let mut t = Vec::new();
        quad(Vec3::new(-10.0, -10.0, 0.0), Vec3::new(10.0, 10.0, 0.0), 0.0, &mut t);
        sloped_box(Vec3::new(-2.0, 0.0, 0.0), Vec3::new(2.0, 0.3, 0.5), 0.0, &mut t);
        let on_top = top_rails(&t, 0.4);
        for y in [0.0, 0.3] {
            assert!(on_top.iter().any(|r| r.iter().all(|p| (p.y - y).abs() < 2e-3)), "edge at y {y} kept: {on_top:?}");
        }
    }

    #[test]
    fn chamfered_ledge_keeps_its_edge_rail() {
        // A 45 deg chamfer under the top edge: the top edge and the chamfer's foot face the same way.
        let mut t = Vec::new();
        quad(Vec3::new(-10.0, -10.0, 0.0), Vec3::new(10.0, 10.0, 0.0), 0.0, &mut t);
        quad(Vec3::new(-2.0, 0.03, 0.5), Vec3::new(2.0, 1.0, 0.5), 0.5, &mut t);
        let (a, b) = (Vec3::new(-2.0, 0.0, 0.47), Vec3::new(2.0, 0.0, 0.47));
        let (c, d) = (Vec3::new(2.0, 0.03, 0.5), Vec3::new(-2.0, 0.03, 0.5));
        t.push([a, b, c]);
        t.push([a, c, d]);
        wall_y(0.0, -2.0, 2.0, 0.0, 0.47, &mut t);
        let on_top = top_rails(&t, 0.4);
        let along_x: Vec<_> = on_top.iter().filter(|r| r.iter().all(|p| (p.y - r[0].y).abs() < 1e-3)).collect();
        assert!(along_x.iter().any(|r| r[0].y < 0.035), "the front edge is a rail: {on_top:?}");
        assert!(along_x.iter().all(|r| r[0].y < 0.035 || r[0].y > 0.99), "no rail moved inward: {on_top:?}");
    }

    #[test]
    fn non_walkable_faces_are_not_candidates() {
        let mut t = Vec::new();
        wall_y(0.0, -2.0, 2.0, 0.0, 1.0, &mut t);
        let (_, census) = find_metres(&t);
        assert_eq!(census.candidates, 0);
    }

    #[test]
    fn short_lips_are_dropped() {
        let mut t = Vec::new();
        quad(
            Vec3::new(0.0, 0.0, 0.0),
            Vec3::new(0.3, 0.3, 0.0),
            1.0,
            &mut t,
        );
        let (rails, _) = find_metres(&t);
        assert!(
            rails
                .iter()
                .all(|r| polyline_len(r) >= MIN_RAIL * INCH - 1e-4)
        );
        assert!(
            rails.is_empty(),
            "0.3 m edges are under the 24 in minimum: {rails:?}"
        );
    }
}
