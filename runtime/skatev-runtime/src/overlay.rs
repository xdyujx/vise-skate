//! The rail layer over the static base (static-layer-design.md, option B1).
//!
//! The host sends its emitted rails as their own set (`sv_set_host_rails`): the rail strips (triangles) and the
//! clearance volumes (six planes each) the host used to cut out of its static triangles itself. The runtime keeps
//! the static base (tiles, live geometry, other host triangles) and its build caches apart from the rails, so a rail
//! change never dirties the base: a compose cuts the base's host triangles out of the volumes, appends the strips and
//! redoes only the stages near the cuts and strips on a copy of the base's caches (`world::compose_overlay`).
//!
//! The cut is the host's rail clearance (src/rail_clearance.cpp `subtract` / `pieces`, 0.8.2) ported.

use bevy_math::Vec3;
use rustc_hash::FxHashMap;

/// One clearance volume: the inside is where every plane gives f <= 0 (f = n . p + d).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Vol {
    pub planes: [[f32; 4]; 6],
    pub lo: Vec3,
    pub hi: Vec3,
    /// The host's rail index (groups the volumes of one rail within one set).
    pub rail: u32,
}

/// The host's rail layer: strips (GTA space, materials.dat index) and volumes.
#[derive(Clone, Debug, Default)]
pub struct RailSet {
    pub generation: u32,
    pub strips: Vec<([[f32; 3]; 3], u8)>,
    pub vols: Vec<Vol>,
    /// Content hash (generation left out): equal hashes are the same layer.
    pub hash: u64,
    /// Per rail (by content): its hash and box, for finding what changed between two sets.
    pub rails: Vec<(u64, Vec3, Vec3)>,
}

fn mix(h: u64, v: u64) -> u64 {
    (h ^ v).wrapping_mul(0x0000_0100_0000_01b3)
}

impl RailSet {
    pub fn new(generation: u32, strips: Vec<([[f32; 3]; 3], u8)>, vols: Vec<Vol>) -> Self {
        let mut h = 0xcbf2_9ce4_8422_2325u64;
        for (t, m) in &strips {
            for v in t.iter().flatten() {
                h = mix(h, v.to_bits() as u64);
            }
            h = mix(h, *m as u64);
        }
        // per rail: its volumes' planes and box, keyed by content (rail indices shift when the host's list changes)
        let mut by_rail: FxHashMap<u32, (u64, Vec3, Vec3)> = FxHashMap::default();
        for v in &vols {
            let e = by_rail.entry(v.rail).or_insert((0x84222325, Vec3::splat(f32::MAX), Vec3::splat(f32::MIN)));
            for f in v.planes.iter().flatten() {
                e.0 = mix(e.0, f.to_bits() as u64);
            }
            e.1 = e.1.min(v.lo);
            e.2 = e.2.max(v.hi);
            for f in v.planes.iter().flatten() {
                h = mix(h, f.to_bits() as u64);
            }
        }
        let mut rails: Vec<(u64, Vec3, Vec3)> = by_rail.into_values().collect();
        rails.sort_by_key(|r| r.0);
        Self { generation, strips, vols, hash: h, rails }
    }

    pub fn is_empty(&self) -> bool {
        self.strips.is_empty() && self.vols.is_empty()
    }

    /// Boxes of the rails in one set and not the other (added, removed or changed).
    pub fn changed_from(&self, old: Option<&RailSet>) -> Vec<(Vec3, Vec3)> {
        let Some(old) = old else {
            return self.rails.iter().map(|r| (r.1, r.2)).collect();
        };
        let a: rustc_hash::FxHashSet<u64> = self.rails.iter().map(|r| r.0).collect();
        let b: rustc_hash::FxHashSet<u64> = old.rails.iter().map(|r| r.0).collect();
        let mut out: Vec<(Vec3, Vec3)> = self.rails.iter().filter(|r| !b.contains(&r.0)).map(|r| (r.1, r.2)).collect();
        out.extend(old.rails.iter().filter(|r| !a.contains(&r.0)).map(|r| (r.1, r.2)));
        // strips without volumes (clearance off on the host): any strip change counts everywhere it lies
        if self.vols.is_empty() && old.vols.is_empty() && self.hash != old.hash {
            for (t, _) in self.strips.iter().chain(&old.strips) {
                let p = t.map(Vec3::from_array);
                out.push((p[0].min(p[1]).min(p[2]), p[0].max(p[1]).max(p[2])));
            }
        }
        out
    }
}

/// Horizontal distance from `p` to the nearest of `boxes` (infinity: none).
pub fn nearest(boxes: &[(Vec3, Vec3)], p: Vec3) -> f32 {
    boxes
        .iter()
        .map(|(lo, hi)| {
            let dx = (lo.x - p.x).max(0.0).max(p.x - hi.x);
            let dy = (lo.y - p.y).max(0.0).max(p.y - hi.y);
            (dx * dx + dy * dy).sqrt()
        })
        .fold(f32::INFINITY, f32::min)
}

/// Interaction reach: seconds until the skater at `p` moving at `v` (GTA space, horizontal) reaches the
/// nearest of `boxes` along his own motion: distance over the approach speed toward each box. Boxes beside or behind
/// (approach under 0.5 m/s) never come due; a box he is in is due now.
pub fn soonest(boxes: &[(Vec3, Vec3)], p: Vec3, v: Vec3) -> f32 {
    boxes
        .iter()
        .map(|(lo, hi)| {
            let qx = p.x.clamp(lo.x, hi.x) - p.x;
            let qy = p.y.clamp(lo.y, hi.y) - p.y;
            let d = (qx * qx + qy * qy).sqrt();
            if d < 1e-3 {
                return 0.0;
            }
            let approach = (qx * v.x + qy * v.y) / d;
            if approach > 0.5 { d / approach } else { f32::INFINITY }
        })
        .fold(f32::INFINITY, f32::min)
}

const MAX_POLY: usize = 24;

#[derive(Clone, Copy)]
struct Poly {
    v: [Vec3; MAX_POLY],
    n: usize,
}

impl Poly {
    fn tri(t: &[Vec3; 3]) -> Self {
        let mut v = [Vec3::ZERO; MAX_POLY];
        v[..3].copy_from_slice(t);
        Self { v, n: 3 }
    }
}

fn f(pl: &[f32; 4], p: Vec3) -> f32 {
    pl[0] * p.x + pl[1] * p.y + pl[2] * p.z + pl[3]
}

/// Sutherland-Hodgman: the part with f <= 0 (inside) or f > 0 (outside).
fn clip(input: &Poly, pl: &[f32; 4], outside: bool) -> Poly {
    let mut out = Poly { v: [Vec3::ZERO; MAX_POLY], n: 0 };
    for i in 0..input.n {
        let (a, b) = (input.v[i], input.v[(i + 1) % input.n]);
        let (fa, fb) = (f(pl, a), f(pl, b));
        let (ka, kb) = if outside { (fa > 0.0, fb > 0.0) } else { (fa <= 0.0, fb <= 0.0) };
        if ka && out.n < MAX_POLY {
            out.v[out.n] = a;
            out.n += 1;
        }
        if ka != kb && out.n < MAX_POLY {
            let t = fa / (fa - fb);
            out.v[out.n] = a + (b - a) * t;
            out.n += 1;
        }
    }
    out
}

fn area(p: &Poly) -> f32 {
    let mut s = Vec3::ZERO;
    for i in 1..p.n.saturating_sub(1) {
        s += (p.v[i] - p.v[0]).cross(p.v[i + 1] - p.v[0]);
    }
    0.5 * s.length()
}

fn box_overlap(p: &Poly, lo: Vec3, hi: Vec3) -> bool {
    let (mut a, mut b) = (Vec3::splat(f32::INFINITY), Vec3::splat(f32::NEG_INFINITY));
    for v in &p.v[..p.n] {
        a = a.min(*v);
        b = b.max(*v);
    }
    !(b.x < lo.x || a.x > hi.x || b.y < lo.y || a.y > hi.y || b.z < lo.z || a.z > hi.z)
}

/// Appends (poly minus vol) to `out`; true when a part of the polygon was inside the volume.
fn subtract(poly: &Poly, vol: &Vol, out: &mut Vec<Poly>) -> bool {
    for pl in &vol.planes {
        if poly.v[..poly.n].iter().all(|&v| f(pl, v) >= -1e-5) {
            out.push(*poly);
            return false;
        }
    }
    let base = out.len();
    let mut cur = *poly;
    for pl in &vol.planes {
        let piece = clip(&cur, pl, true);
        if piece.n >= 3 && area(&piece) > 1e-7 {
            out.push(piece);
        }
        cur = clip(&cur, pl, false);
        if cur.n < 3 {
            break;
        }
    }
    if cur.n < 3 || area(&cur) < 1e-6 {
        out.truncate(base);
        out.push(*poly);
        return false;
    }
    true
}

/// Volumes in 4 m XY cells, for the candidates of one triangle.
pub struct VolIndex<'a> {
    vols: &'a [Vol],
    cells: FxHashMap<(i32, i32), Vec<u32>>,
}

const VCELL: f32 = 4.0;

impl<'a> VolIndex<'a> {
    pub fn new(vols: &'a [Vol]) -> Self {
        let mut cells: FxHashMap<(i32, i32), Vec<u32>> = FxHashMap::default();
        for (i, v) in vols.iter().enumerate() {
            if !(v.lo.is_finite() && v.hi.is_finite()) || (v.hi.x - v.lo.x) > 512.0 || (v.hi.y - v.lo.y) > 512.0 {
                continue;
            }
            for x in (v.lo.x / VCELL).floor() as i32..=(v.hi.x / VCELL).floor() as i32 {
                for y in (v.lo.y / VCELL).floor() as i32..=(v.hi.y / VCELL).floor() as i32 {
                    cells.entry((x, y)).or_default().push(i as u32);
                }
            }
        }
        Self { vols, cells }
    }

    /// Indices (ascending) of the volumes whose box meets [lo, hi].
    fn candidates(&self, lo: Vec3, hi: Vec3, out: &mut Vec<u32>) {
        out.clear();
        if self.cells.is_empty() || (hi.x - lo.x) > 4096.0 || (hi.y - lo.y) > 4096.0 {
            return;
        }
        for x in (lo.x / VCELL).floor() as i32..=(hi.x / VCELL).floor() as i32 {
            for y in (lo.y / VCELL).floor() as i32..=(hi.y / VCELL).floor() as i32 {
                if let Some(c) = self.cells.get(&(x, y)) {
                    out.extend(c.iter().copied().filter(|&k| {
                        let v = &self.vols[k as usize];
                        !(hi.x < v.lo.x || lo.x > v.hi.x || hi.y < v.lo.y || lo.y > v.hi.y || hi.z < v.lo.z || lo.z > v.hi.z)
                    }));
                }
            }
        }
        out.sort_unstable();
        out.dedup();
    }
}

/// What cutting one triangle gave.
pub enum Cut {
    /// No volume reaches inside it: kept whole.
    Whole,
    /// Its pieces outside every volume (none when it lay wholly inside).
    Pieces(Vec<[Vec3; 3]>),
}

/// Scratch for `cut` (reused across triangles).
#[derive(Default)]
pub struct Scratch {
    cand: Vec<u32>,
    a: Vec<Poly>,
    b: Vec<Poly>,
}

/// `t` minus every volume (the host's `clr::one` with its `pieces`): the surviving pieces fanned into triangles,
/// slivers (area under 1e-7 m^2, an edge under 1 mm) left out.
pub fn cut(t: &[Vec3; 3], index: &VolIndex<'_>, sc: &mut Scratch) -> Cut {
    let (lo, hi) = (t[0].min(t[1]).min(t[2]), t[0].max(t[1]).max(t[2]));
    if !(lo.is_finite() && hi.is_finite()) {
        return Cut::Whole;
    }
    index.candidates(lo, hi, &mut sc.cand);
    if sc.cand.is_empty() {
        return Cut::Whole;
    }
    sc.a.clear();
    sc.a.push(Poly::tri(t));
    let mut touched = false;
    for &k in &sc.cand {
        let vol = &index.vols[k as usize];
        sc.b.clear();
        let mut hit = false;
        for p in &sc.a {
            if !box_overlap(p, vol.lo, vol.hi) {
                sc.b.push(*p);
                continue;
            }
            if subtract(p, vol, &mut sc.b) {
                hit = true;
            }
        }
        touched |= hit;
        std::mem::swap(&mut sc.a, &mut sc.b);
        if sc.a.len() > 512 {
            break; // pathological: stop splitting (as the host did)
        }
    }
    if !touched {
        return Cut::Whole;
    }
    let mut out = Vec::new();
    for p in &sc.a {
        for k in 1..p.n.saturating_sub(1) {
            let tri = [p.v[0], p.v[k], p.v[k + 1]];
            if 0.5 * (tri[1] - tri[0]).cross(tri[2] - tri[0]).length() < 1e-7 {
                continue;
            }
            if (0..3).any(|i| tri[i].distance_squared(tri[(i + 1) % 3]) < 1e-6) {
                continue;
            }
            out.push(tri);
        }
    }
    Cut::Pieces(out)
}

#[cfg(test)]
mod tests {
    #[test]
    fn soonest_counts_only_what_lies_ahead() {
        let b = |x: f32, y: f32| (Vec3::new(x - 0.5, y - 0.5, 0.0), Vec3::new(x + 0.5, y + 0.5, 0.0));
        let p = Vec3::ZERO;
        let v = Vec3::new(10.0, 0.0, 0.0);
        assert!((super::soonest(&[b(20.5, 0.0)], p, v) - 2.0).abs() < 1e-3); // 20 m ahead at 10 m/s
        assert!(super::soonest(&[b(-20.5, 0.0)], p, v).is_infinite()); // behind
        assert!(super::soonest(&[b(0.0, 20.5)], p, v).is_infinite()); // beside
        assert_eq!(super::soonest(&[b(0.0, 0.0)], p, v), 0.0); // inside
        assert!(super::soonest(&[b(5.0, 0.0)], p, Vec3::ZERO).is_infinite()); // standing still
    }

    use super::*;

    /// A box volume [lo, hi] (axis-aligned planes).
    fn aabb(lo: Vec3, hi: Vec3, rail: u32) -> Vol {
        Vol {
            planes: [
                [-1.0, 0.0, 0.0, lo.x],
                [1.0, 0.0, 0.0, -hi.x],
                [0.0, -1.0, 0.0, lo.y],
                [0.0, 1.0, 0.0, -hi.y],
                [0.0, 0.0, -1.0, lo.z],
                [0.0, 0.0, 1.0, -hi.z],
            ],
            lo,
            hi,
            rail,
        }
    }

    fn total_area(ts: &[[Vec3; 3]]) -> f32 {
        ts.iter().map(|t| 0.5 * (t[1] - t[0]).cross(t[2] - t[0]).length()).sum()
    }

    #[test]
    fn a_volume_cuts_its_footprint_out_of_a_floor() {
        let floor = [Vec3::new(0.0, 0.0, 0.0), Vec3::new(10.0, 0.0, 0.0), Vec3::new(0.0, 10.0, 0.0)];
        let vols = [aabb(Vec3::new(1.0, 1.0, -0.5), Vec3::new(3.0, 2.0, 0.5), 0)];
        let ix = VolIndex::new(&vols);
        let mut sc = Scratch::default();
        let Cut::Pieces(p) = cut(&floor, &ix, &mut sc) else { panic!("the floor is cut") };
        assert!((total_area(&p) - (50.0 - 2.0)).abs() < 1e-3, "{}", total_area(&p));
        // no piece reaches into the volume
        for t in &p {
            let c = (t[0] + t[1] + t[2]) / 3.0;
            assert!(!(c.x > 1.0 && c.x < 3.0 && c.y > 1.0 && c.y < 2.0), "{c}");
        }
    }

    #[test]
    fn untouched_and_swallowed_triangles() {
        let vols = [aabb(Vec3::new(1.0, 1.0, -0.5), Vec3::new(3.0, 2.0, 0.5), 0)];
        let ix = VolIndex::new(&vols);
        let mut sc = Scratch::default();
        let far = [Vec3::new(20.0, 0.0, 0.0), Vec3::new(21.0, 0.0, 0.0), Vec3::new(20.0, 1.0, 0.0)];
        assert!(matches!(cut(&far, &ix, &mut sc), Cut::Whole));
        let above = [Vec3::new(1.5, 1.2, 2.0), Vec3::new(2.5, 1.2, 2.0), Vec3::new(1.5, 1.8, 2.0)];
        assert!(matches!(cut(&above, &ix, &mut sc), Cut::Whole), "box overlaps in XY only");
        let inside = [Vec3::new(1.5, 1.2, 0.0), Vec3::new(2.5, 1.2, 0.0), Vec3::new(1.5, 1.8, 0.0)];
        assert!(matches!(cut(&inside, &ix, &mut sc), Cut::Pieces(ref p) if p.is_empty()));
    }

    #[test]
    fn changed_rails_are_found_by_content() {
        let a = aabb(Vec3::new(0.0, 0.0, 0.0), Vec3::new(1.0, 1.0, 1.0), 0);
        let b = aabb(Vec3::new(50.0, 0.0, 0.0), Vec3::new(51.0, 1.0, 1.0), 1);
        let c = aabb(Vec3::new(90.0, 0.0, 0.0), Vec3::new(91.0, 1.0, 1.0), 2);
        let old = RailSet::new(1, Vec::new(), vec![a, b]);
        // same rails under other indices + one new: only the new one changed
        let new = RailSet::new(2, Vec::new(), vec![Vol { rail: 7, ..b }, Vol { rail: 3, ..a }, c]);
        let ch = new.changed_from(Some(&old));
        assert_eq!(ch.len(), 1);
        assert_eq!(ch[0].0.x, 90.0);
        assert_eq!(nearest(&ch, Vec3::new(80.0, 0.5, 0.0)), 10.0);
        assert_eq!(RailSet::new(9, Vec::new(), vec![a, b]).hash, old.hash, "the generation is not content");
    }
}

/// The newest rail set the host sent (the builder composes with it; `sv_set_host_rails` via the worker).
static LATEST: std::sync::Mutex<Option<std::sync::Arc<RailSet>>> = std::sync::Mutex::new(None);

pub fn publish(set: Option<std::sync::Arc<RailSet>>) {
    *LATEST.lock().unwrap() = set;
}

pub fn latest() -> Option<std::sync::Arc<RailSet>> {
    LATEST.lock().unwrap().clone()
}
