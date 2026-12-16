// Modified by worthlessnorms for GTA VI (vise-skate): dumps include moving geometry; stops and bails beside a prop or car get their own dumps.
//! Grind / bail diagnostics: what the installed collision holds where a grind starts or ends, or where the
//! skater bails. Written to the log on those events only (a few per minute), from a snapshot of each installed area.
use bevy_math::Vec3;
use std::sync::{Arc, Mutex, OnceLock};

/// The installed area's rails (GTA space) and triangles + tags (Skate space, as installed).
pub struct Snapshot {
    rails: Vec<Vec<Vec3>>,
    tris: Vec<[[f32; 3]; 3]>,
    tags: Vec<u32>,
    strip_tag: u32,
}

impl Snapshot {
    pub fn new(rails: &[Vec<[f32; 3]>], tris: &[[[f32; 3]; 3]], tags: &[u32]) -> Self {
        Snapshot {
            rails: rails.iter().map(|r| r.iter().map(|p| crate::coords::from_skate(Vec3::from_array(*p))).collect()).collect(),
            tris: tris.to_vec(),
            tags: tags.to_vec(),
            strip_tag: crate::surfaces::tag(55, None),
        }
    }

    /// The rails within `r` of `p` (GTA space), nearest first: distance, the nearest segment, its slope, how far the
    /// rail runs on each side of the nearest point.
    pub fn rails_near(&self, p: Vec3, r: f32) -> String {
        let mut hits: Vec<(f32, usize, usize, f32)> = Vec::new(); // (distance, rail, segment, t)
        for (i, rail) in self.rails.iter().enumerate() {
            let mut best = (f32::MAX, 0usize, 0f32);
            for (k, w) in rail.windows(2).enumerate() {
                let (a, b) = (w[0], w[1]);
                let ab = b - a;
                let t = if ab.length_squared() > 1e-12 { ((p - a).dot(ab) / ab.length_squared()).clamp(0.0, 1.0) } else { 0.0 };
                let d = (a + ab * t - p).length();
                if d < best.0 {
                    best = (d, k, t);
                }
            }
            if best.0 < r {
                hits.push((best.0, i, best.1, best.2));
            }
        }
        hits.sort_by(|a, b| a.0.total_cmp(&b.0));
        let close = hits.iter().filter(|h| h.0 < 0.3).count();
        let mut out = format!("{} rails within {:.1} m ({} within 0.3 m)", hits.len(), r, close);
        for &(d, i, k, t) in hits.iter().take(4) {
            let rail = &self.rails[i];
            let (a, b) = (rail[k], rail[k + 1]);
            let len = |s: &[Vec3]| s.windows(2).map(|w| (w[1] - w[0]).length()).sum::<f32>();
            let at = a + (b - a) * t;
            let before = len(&rail[..=k]) + (at - a).length();
            let after = len(&rail[k + 1..]) + (b - at).length();
            let h = (b - a).truncate().length();
            let slope = (b.z - a.z).atan2(h).to_degrees();
            out += &format!(
                "; #{i} {:.2} m away ({:+.2} m above): segment ({:.2}, {:.2}, {:.2})->({:.2}, {:.2}, {:.2}) slope {:.0} deg, {:.2} m of rail behind / {:.2} m ahead, {} points",
                d, at.z - p.z, a.x, a.y, a.z, b.x, b.y, b.z, slope, before, after, rail.len()
            );
        }
        out
    }

    /// The triangles within `r` of `p` (GTA space): how many are floor / slope / steep, and the nearest steep ones
    /// (where a landing reads as "not ground") with their normals (GTA space) and tags.
    pub fn ground_near(&self, p: Vec3, r: f32) -> String {
        let q = crate::coords::to_skate(p);
        let mut near: Vec<(f32, usize, Vec3)> = Vec::new();
        for (i, t) in self.tris.iter().enumerate() {
            let [a, b, c] = t.map(Vec3::from_array);
            let lo = a.min(b).min(c) - Vec3::splat(r);
            let hi = a.max(b).max(c) + Vec3::splat(r);
            if q.cmplt(lo).any() || q.cmpgt(hi).any() {
                continue;
            }
            let d = (closest(q, a, b, c) - q).length();
            if d < r {
                let n = crate::coords::from_skate((b - a).cross(c - a).normalize_or_zero());
                near.push((d, i, n));
            }
        }
        near.sort_by(|a, b| a.0.total_cmp(&b.0));
        let (mut floor, mut slope, mut steep, mut strips) = (0, 0, 0, 0);
        for &(_, i, n) in &near {
            if self.tags[i] == self.strip_tag {
                strips += 1;
            }
            match n.z.abs() {
                z if z >= 0.85 => floor += 1,
                z if z >= 0.5 => slope += 1,
                _ => steep += 1,
            }
        }
        let mut out = format!(
            "{} triangles within {:.1} m: {floor} floor, {slope} sloped, {steep} steep (normal z < 0.5), {strips} rail strip",
            near.len(),
            r
        );
        for &(d, i, n) in near.iter().filter(|h| h.2.z.abs() < 0.5).take(5) {
            let c = crate::coords::from_skate(self.tris[i].iter().map(|v| Vec3::from_array(*v)).sum::<Vec3>() / 3.0);
            out += &format!(
                "; steep {:.2} m away: normal ({:.2}, {:.2}, {:.2}) centre ({:.2}, {:.2}, {:.2}) tag {:08x}{}",
                d,
                n.x,
                n.y,
                n.z,
                c.x,
                c.y,
                c.z,
                self.tags[i],
                if self.tags[i] == self.strip_tag { " (rail strip)" } else { "" }
            );
        }
        out
    }
}

/// The closest point to `p` on triangle abc (Ericson, Real-Time Collision Detection 5.1.5).
pub(crate) fn closest(p: Vec3, a: Vec3, b: Vec3, c: Vec3) -> Vec3 {
    let (ab, ac, ap) = (b - a, c - a, p - a);
    let (d1, d2) = (ab.dot(ap), ac.dot(ap));
    if d1 <= 0.0 && d2 <= 0.0 {
        return a;
    }
    let bp = p - b;
    let (d3, d4) = (ab.dot(bp), ac.dot(bp));
    if d3 >= 0.0 && d4 <= d3 {
        return b;
    }
    let vc = d1 * d4 - d3 * d2;
    if vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0 {
        return a + ab * (d1 / (d1 - d3));
    }
    let cp = p - c;
    let (d5, d6) = (ab.dot(cp), ac.dot(cp));
    if d6 >= 0.0 && d5 <= d6 {
        return c;
    }
    let vb = d5 * d2 - d1 * d6;
    if vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0 {
        return a + ac * (d2 / (d2 - d6));
    }
    let va = d3 * d6 - d5 * d4;
    if va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0 {
        return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    }
    let denom = 1.0 / (va + vb + vc);
    a + ab * (vb * denom) + ac * (vc * denom)
}

impl Snapshot {
    /// Writes the triangles within `r` of `p` (GTA space, as OBJ faces) and the rails passing within `r` (as OBJ
    /// lines) to `<log dir>/diag/<event>-<tick>.obj`, within the session's `DumpBudgets`. Returns the file name.
    /// `dynamic`: the host's moving geometry (props, vehicles; Skate space, `dynamic_triangles`: mesh triangles and the
    /// volumes' probe triangles), written after the static ones under `# dynamic <mesh | volume> tag <entity tag>`: a
    /// stop can come from a prop loading beside it, which a static-only dump cannot show.
    pub fn dump_obj(&self, p: Vec3, r: f32, event: DumpEvent, tick: u64, dynamic: &crate::dynamic::Geometry) -> Option<String> {
        use std::io::Write;
        let dir = DIR.get()?.join("diag");
        if !BUDGETS.take(event, || moving_geometry_within(dynamic, p, MOVING_GEOMETRY_NEAR)) {
            return None;
        }
        std::fs::create_dir_all(&dir).ok()?;
        let what = event.name();
        let name = format!("{what}-{tick}.obj");
        let mut f = std::io::BufWriter::new(std::fs::File::create(dir.join(&name)).ok()?);
        writeln!(f, "# vise-skate diag: {what} at ({:.3}, {:.3}, {:.3}) GTA space, radius {r}", p.x, p.y, p.z).ok()?;
        let q = crate::coords::to_skate(p);
        let mut n = 0usize;
        for (t, tag) in self.tris.iter().zip(&self.tags) {
            let [a, b, c] = t.map(Vec3::from_array);
            if (closest(q, a, b, c) - q).length() > r {
                continue;
            }
            writeln!(f, "# tag {tag:08x}").ok()?;
            for v in [a, b, c] {
                let g = crate::coords::from_skate(v);
                writeln!(f, "v {:.4} {:.4} {:.4}", g.x, g.y, g.z).ok()?;
            }
            writeln!(f, "f {} {} {}", n + 1, n + 2, n + 3).ok()?;
            n += 3;
        }
        for (t, tag, surface, kind) in dynamic_triangles(dynamic) {
            let [a, b, c] = t.map(Vec3::from_array);
            if (closest(q, a, b, c) - q).length() > r {
                continue;
            }
            writeln!(f, "# dynamic {kind} tag {tag:08x} surface {surface:08x}").ok()?;
            for v in [a, b, c] {
                let g = crate::coords::from_skate(v);
                writeln!(f, "v {:.4} {:.4} {:.4}", g.x, g.y, g.z).ok()?;
            }
            writeln!(f, "f {} {} {}", n + 1, n + 2, n + 3).ok()?;
            n += 3;
        }
        for rail in &self.rails {
            if !rail.windows(2).any(|w| {
                let ab = w[1] - w[0];
                let t = if ab.length_squared() > 1e-12 { ((p - w[0]).dot(ab) / ab.length_squared()).clamp(0.0, 1.0) } else { 0.0 };
                (w[0] + ab * t - p).length() <= r
            }) {
                continue;
            }
            writeln!(f, "# rail").ok()?;
            for v in rail {
                writeln!(f, "v {:.4} {:.4} {:.4}", v.x, v.y, v.z).ok()?;
            }
            let ids: Vec<String> = (1..=rail.len()).map(|k| (n + k).to_string()).collect();
            writeln!(f, "l {}", ids.join(" ")).ok()?;
            n += rail.len();
        }
        Some(name)
    }
}

/// What a dump is written for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DumpEvent {
    Grind,
    Stop,
    Bail,
}

impl DumpEvent {
    fn name(self) -> &'static str {
        match self {
            DumpEvent::Grind => "grind",
            DumpEvent::Stop => "stop",
            DumpEvent::Bail => "bail",
        }
    }
}

/// How close (m) a prop or car must be for a stop or bail to count as one beside it.
pub const MOVING_GEOMETRY_NEAR: f32 = 2.0;

/// Dumps per session: one budget every event shares, and one for stops and bails beside a prop or car, which grind
/// entries (many a minute) would otherwise use up before such an episode comes.
struct DumpBudgets {
    shared: std::sync::atomic::AtomicUsize,
    beside_moving: std::sync::atomic::AtomicUsize,
}

impl DumpBudgets {
    const EACH: usize = 30;

    const fn new() -> Self {
        DumpBudgets { shared: std::sync::atomic::AtomicUsize::new(0), beside_moving: std::sync::atomic::AtomicUsize::new(0) }
    }

    /// Takes one dump for `event` from its budget; false when that budget is used up. `moving_geometry_near` is asked
    /// only for a stop or bail while dumps beside moving geometry are left.
    fn take(&self, event: DumpEvent, moving_geometry_near: impl FnOnce() -> bool) -> bool {
        use std::sync::atomic::Ordering::Relaxed;
        let beside = event != DumpEvent::Grind && self.beside_moving.load(Relaxed) < Self::EACH && moving_geometry_near();
        let budget = if beside { &self.beside_moving } else { &self.shared };
        budget.fetch_add(1, Relaxed) < Self::EACH
    }
}

static BUDGETS: DumpBudgets = DumpBudgets::new();

/// Whether any of the host's moving geometry (its mesh triangles and its volumes' probe triangles, as
/// `dynamic_triangles`) lies within `r` of `p` (GTA space).
pub fn moving_geometry_within(g: &crate::dynamic::Geometry, p: Vec3, r: f32) -> bool {
    let q = crate::coords::to_skate(p);
    let near = |t: [[f32; 3]; 3]| {
        let [a, b, c] = t.map(Vec3::from_array);
        (closest(q, a, b, c) - q).length() <= r
    };
    if g.triangles.iter().any(|t| near(t.v)) {
        return true;
    }
    let mut probe = Vec::new();
    g.volumes.iter().any(|v| {
        probe.clear();
        skate_core::physics::board_world::probe_triangles(v.primitive, &mut probe);
        probe.iter().any(|t| near(t.map(|p| [p.x, p.y, p.z])))
    })
}
static DIR: OnceLock<std::path::PathBuf> = OnceLock::new();

/// The runtime log's folder: dumps go to its `diag` subfolder.
pub fn set_dir(dir: &std::path::Path) {
    let _ = DIR.set(dir.to_path_buf());
}

fn slot() -> &'static Mutex<Option<Arc<Snapshot>>> {
    static S: OnceLock<Mutex<Option<Arc<Snapshot>>>> = OnceLock::new();
    S.get_or_init(|| Mutex::new(None))
}

/// The snapshot of the area just installed.
pub fn installed(s: Option<Arc<Snapshot>>) {
    if let Ok(mut g) = slot().lock() {
        *g = s;
    }
}

pub fn current() -> Option<Arc<Snapshot>> {
    slot().lock().ok().and_then(|g| g.clone())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_the_rail_under_a_point_and_steep_faces_next_to_it() {
        let rail = vec![
            crate::coords::to_skate(Vec3::new(0.0, 0.0, 1.0)).to_array(),
            crate::coords::to_skate(Vec3::new(4.0, 0.0, 1.0)).to_array(),
        ];
        // a vertical face (GTA normal along -y) next to the rail end
        let wall = [Vec3::new(4.0, 0.1, 0.0), Vec3::new(5.0, 0.1, 0.0), Vec3::new(4.5, 0.1, 1.5)]
            .map(|v| crate::coords::to_skate(v).to_array());
        let s = Snapshot::new(&[rail], &[wall], &[0]);
        let r = s.rails_near(Vec3::new(3.9, 0.05, 1.1), 1.0);
        assert!(r.starts_with("1 rails within 1.0 m (1 within 0.3 m)"), "{r}");
        assert!(r.contains("0.10 m of rail behind") || r.contains("3.90 m of rail behind"), "{r}");
        let g = s.ground_near(Vec3::new(4.2, 0.0, 1.0), 0.5);
        assert!(g.starts_with("1 triangles within 0.5 m: 0 floor, 0 sloped, 1 steep"), "{g}");
        assert!(s.rails_near(Vec3::new(10.0, 0.0, 1.0), 1.0).starts_with("0 rails"));
    }

    fn car_side_at(x: f32) -> crate::dynamic::Geometry {
        let side = [Vec3::new(x, -2.0, 0.0), Vec3::new(x, 2.0, 0.0), Vec3::new(x, 0.0, 1.5)].map(|v| crate::coords::to_skate(v).to_array());
        crate::dynamic::Geometry {
            triangles: vec![crate::dynamic::DynTri { v: side, tag: 0x11a3, surface: 0, edge_cos: [0.0; 3], flags: 0 }],
            volumes: Vec::new(),
        }
    }

    #[test]
    fn a_stop_beside_a_car_gets_a_dump_after_grinds_used_theirs() {
        // Arrange: every dump the grinds and the other events share is taken
        let budgets = DumpBudgets::new();
        while budgets.take(DumpEvent::Grind, || false) {}
        let (rider, car) = (Vec3::new(0.0, 0.0, 0.5), car_side_at(1.2));

        // Act
        let car_is_near = moving_geometry_within(&car, rider, MOVING_GEOMETRY_NEAR);
        let stop_beside_car = budgets.take(DumpEvent::Stop, || car_is_near);
        let bail_in_the_open = budgets.take(DumpEvent::Bail, || moving_geometry_within(&car_side_at(4.0), rider, MOVING_GEOMETRY_NEAR));
        let grind_beside_car = budgets.take(DumpEvent::Grind, || car_is_near);

        // Assert
        assert!(car_is_near);
        assert!(stop_beside_car, "a stop beside a car has its own dumps");
        assert!(!bail_in_the_open, "a bail with nothing moving near shares the grinds' dumps");
        assert!(!grind_beside_car, "a grind shares them wherever it is");
    }

    #[test]
    fn the_moving_geometry_is_searched_only_for_a_stop_or_bail_with_dumps_left() {
        // Arrange: the dumps beside moving geometry are all taken
        let budgets = DumpBudgets::new();
        for _ in 0..DumpBudgets::EACH {
            budgets.take(DumpEvent::Stop, || true);
        }

        // Act: a search would panic
        let grind = budgets.take(DumpEvent::Grind, || panic!("searched for a grind"));
        let stop = budgets.take(DumpEvent::Stop, || panic!("searched with no dumps beside moving geometry left"));

        // Assert
        assert!(grind && stop, "both take from the shared dumps");
    }
}

/// The host's moving geometry as triangles (Skate space) for the diag views: each mesh triangle with its edge data, and
/// each contact volume as the probe triangles Skate's line probes see (`kind` says which).
pub fn dynamic_triangles(g: &crate::dynamic::Geometry) -> Vec<([[f32; 3]; 3], u32, u32, String)> {
    let mut out: Vec<_> = g
        .triangles
        .iter()
        .map(|t| (t.v, t.tag, t.surface, format!("mesh edge_cos {:?} flags {:#05x}", t.edge_cos, t.flags)))
        .collect();
    let mut probe = Vec::new();
    for v in &g.volumes {
        probe.clear();
        skate_core::physics::board_world::probe_triangles(v.primitive, &mut probe);
        out.extend(probe.iter().map(|t| (t.map(|p| [p.x, p.y, p.z]), v.tag, v.surface, format!("volume {:?}", v.primitive))));
    }
    out
}
