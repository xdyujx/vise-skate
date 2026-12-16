// Modified by xdyujx for GTA VI (vise-skate), 2026-12-09: host-world triangles from the GTA VI plugin as the static world (sv_set_host_world; Apache-2.0, see NOTICE).
// Modified by xdyujx for GTA VI (vise-skate), 2026-12-11: live StaticBounds merged over the host's tiles (live_static_bounds=on, around_on); build counters for the live stats (stats.rs); HostWorld.mover, Area.host_gen (bridge-static).
//! Static GTA collision around the skater, as Skate collision + grind rails.
//! The static map is GTA's own loaded collision, read from its physics level
//! (`live.rs`), never from per-frame GTA raycasts; moving GTA entities are
//! `dynamic.rs`. Beside the cache path only the sidecars are read (`.svsd`
//! surfaces, `crackmaps.svgj` ground joints), by triangle vertex bits and
//! position.
//!
//! Modified 2026-12-08 for the GTA VI port (gta6-port branch): a host that has
//! no physics-level reader (GTA VI) can hand the runtime its own static
//! triangles (`HostWorld`, `sv_set_host_world`); with no live level set,
//! `StaticWorld::around` builds its area from them.
use crate::{coords, curbs, rails};
use bevy_math::Vec3;
use std::path::Path;
use std::sync::{Arc, Mutex};

/// Static collision the host sampled itself (GTA space, Z up, metres), used
/// when no live physics level is set. A heightfield from ground probes, for
/// instance: the host decides how it was made.
#[derive(Debug, Default, Clone)]
pub struct HostWorld {
    /// Where the host centred its sample (GTA space).
    pub center: Vec3,
    /// The host's counter for this set (logged; a new one replaces the old).
    pub generation: u32,
    pub tris: Vec<svwc::Tri>,
    /// Per triangle: a world-cache tile triangle live StaticBounds may replace (material bit 31 from the host, set
    /// only with `live_static_bounds=on`); empty = none.
    pub tile: Vec<bool>,
    /// Per triangle: a still mover's static copy (material bit 30, bridge-static): rebuilds at once, at any
    /// distance (`static_bounds::host_sig`); empty = none.
    pub mover: Vec<bool>,
    /// Per triangle: a tile piece the host's rail clearance cut (material bit 29): it changes with the
    /// rails, so `static_bounds::host_sig` gates it by distance like them; empty = none.
    pub clipped: Vec<bool>,
    /// The 64 m world-cache cells (`reuse::seed_cell`) the tile triangles come from, sorted (tiles mode).
    pub cells: Vec<(i32, i32)>,
}

/// Half-size of the XY square of collision built around the skater.
pub const RADIUS: f32 = 128.0;
/// Horizontal drift from the built centre that triggers a rebuild.
pub const RECENTRE: f32 = 64.0;

pub struct Area {
    pub center: Vec3,
    /// Skate space (Y up), counterclockwise.
    pub triangles: Vec<[[f32; 3]; 3]>,
    /// Packed Skate audio/physics/seam surface per triangle, plus
    /// `NO_GRIND_TAG` for curb bevels (grind probes ignore them).
    pub tags: Vec<u32>,
    /// Skate space polylines.
    pub rails: Vec<Vec<[f32; 3]>>,
    pub census: rails::RailCensus,
    pub bevels: curbs::BevelCensus,
    /// Where the triangles came from (live physics level census), for the log.
    pub note: String,
    /// GTA's bounds the triangles were read from (`live::changed_near`).
    pub bounds: Vec<crate::live::Seen>,
    /// Triangles new or gone since the last build (`reuse`); None: built
    /// from scratch.
    pub changed: Option<usize>,
    /// The host set's generation it was built from (0: GTA's own level, no host set), reported once installed
    /// (`sv_installed_host_generation`, bridge-static).
    pub host_gen: u32,
    /// live_static_bounds=tiles: where this area has floor, the tiles the plugin pushed around its host
    /// set's centre (recentres are decided from it, `request_centre_floor`). None: the area square / live floor.
    pub floor: Option<Floor>,
    /// Rail layer: what this area was built from (GTA space, before the build's filters) when it came from
    /// the host's set; `compose_overlay` cuts and extends it. None: GTA's own level, or a composed area.
    pub input: Option<Arc<BaseInput>>,
}

/// The input of a base build (rail layer): the triangles with their tags; the first `live_n` are GTA's
/// live StaticBounds (`live_static_bounds=on`), which the rail clearance never cut (only the host's own triangles).
pub struct BaseInput {
    pub tris: Vec<([[f32; 3]; 3], u32)>,
    pub live_n: usize,
}

/// A triangle the build uses (finite, not degenerate).
fn usable(p: &[Vec3; 3]) -> bool {
    p.iter().all(|v| v.is_finite()) && (p[1] - p[0]).cross(p[2] - p[0]).length_squared() > 1e-10
}

/// Where an installed tiles-only area has floor: the world-cache cells its tiles came from (sorted).
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Floor {
    pub cells: Arc<Vec<(i32, i32)>>,
}

/// Floor needed around the skater and around the point they reach while the next area builds (m).
const FLOOR_MARGIN: f32 = 16.0;

/// The seed cell of a triangle: its box's min corner (`reuse::inside`).
pub fn tri_cell(v: &[[f32; 3]; 3]) -> (i32, i32) {
    crate::reuse::seed_cell(v[0][0].min(v[1][0]).min(v[2][0]), v[0][1].min(v[1][1]).min(v[2][1]))
}

/// Whether cell `c` meets the square `p +- margin`.
fn meets(c: (i32, i32), p: [f32; 2], margin: f32) -> bool {
    let (a, b) = (crate::reuse::seed_cell(p[0] - margin, p[1] - margin), crate::reuse::seed_cell(p[0] + margin, p[1] + margin));
    (a.0..=b.0).contains(&c.0) && (a.1..=b.1).contains(&c.1)
}

/// Whether every 64 m cell meeting the square `p +- margin` is in `cells` or has no tile (`empty`).
fn covered(cells: &[(i32, i32)], p: [f32; 2], margin: f32, empty: &dyn Fn((i32, i32)) -> bool) -> bool {
    let (a, b) = (crate::reuse::seed_cell(p[0] - margin, p[1] - margin), crate::reuse::seed_cell(p[0] + margin, p[1] + margin));
    (a.0..=b.0).all(|x| (a.1..=b.1).all(|y| cells.binary_search(&(x, y)).is_ok() || empty((x, y))))
}

/// A cell without a world-cache tile (none generated: water, out of the map), from `SKATEV_TILES_DIR` (the plugin's
/// tiles folder), cached. Without the folder every cell counts as having a tile.
pub fn tile_missing(c: (i32, i32)) -> bool {
    static DIR: std::sync::OnceLock<Option<std::path::PathBuf>> = std::sync::OnceLock::new();
    static SEEN: std::sync::OnceLock<Mutex<rustc_hash::FxHashMap<(i32, i32), bool>>> = std::sync::OnceLock::new();
    let Some(dir) = DIR.get_or_init(|| std::env::var_os("SKATEV_TILES_DIR").map(std::path::PathBuf::from)) else { return false };
    *SEEN.get_or_init(Default::default).lock().unwrap().entry(c).or_insert_with(|| !crate::tiles::path(dir, c.0, c.1).exists())
}

pub struct StaticWorld {
    /// Recovered sound surfaces beside the cache (`.svsd`), if baked.
    recovered: crate::surfaces::Recovered,
    /// Visual ground with texture joint maps beside the cache (`crackmaps.svgj`).
    ground: crate::ground::GroundSource,
    /// GTA's own loaded collision (`live.rs`), once the host has found it;
    /// until then no area can be built.
    live: Option<crate::live::Level>,
    /// Triangles the host sent (`sv_set_host_world`), used while `live` is None.
    host: Option<Arc<HostWorld>>,
    /// GTA VI StaticBounds merged over the host's tiles (`live_static_bounds=on`).
    on: Option<Arc<crate::static_bounds::On>>,
    /// What the last build found, reused where nothing nearby changed.
    reuse: crate::reuse::AreaCache,
    /// The sidecar reads (recovered surfaces, ground joints) depend on the
    /// centre only: kept for rebuilds in place.
    sidecars_at: Option<[f32; 2]>,
    recovered_area: std::collections::HashMap<u64, svwc::surfaces::Surface>,
}

impl StaticWorld {
    /// `path` names the cache the sidecars sit beside; the cache itself is
    /// not read.
    pub fn open(path: &Path) -> Self {
        Self {
            recovered: crate::surfaces::Recovered::open(path),
            ground: crate::ground::GroundSource::open(path),
            live: None,
            host: None,
            on: None,
            reuse: Default::default(),
            sidecars_at: None,
            recovered_area: Default::default(),
        }
    }

    /// Where GTA's loaded collision is (None: it is not available).
    /// Rail layer: the caches of the last base build (`compose_overlay` composes on a copy).
    pub fn base_cache(&self) -> &crate::reuse::AreaCache {
        &self.reuse
    }

    pub fn set_live(&mut self, level: Option<crate::live::Level>) {
        self.live = level;
    }

    /// The host's own static triangles (None: withdrawn). Used only while no
    /// live level is set.
    pub fn set_host(&mut self, host: Option<Arc<HostWorld>>) {
        self.host = host;
    }

    /// `live_static_bounds=on` (None: off / shadow, plain host builds).
    pub fn set_on(&mut self, on: Option<Arc<crate::static_bounds::On>>) {
        self.on = on;
    }

    /// Whether an area can be built at all (a live level or host triangles).
    pub fn has_source(&self) -> bool {
        self.live.is_some() || self.host.as_ref().is_some_and(|h| !h.tris.is_empty())
    }

    /// The recovered-surface sidecar's load state, for the log.
    pub fn recovered_status(&self) -> &str {
        self.recovered.status()
    }

    /// The ground-joint sidecar's load state, for the log.
    pub fn ground_status(&self) -> &str {
        self.ground.status()
    }

    /// Collision and rails around GTA point `center`, from GTA's loaded
    /// collision (which already holds whatever map states are active).
    pub fn around(&mut self, center: Vec3) -> Result<Area, String> {
        let t = std::time::Instant::now();
        let area = self.around_any(center);
        if let Ok(a) = &area {
            crate::stats::build(t.elapsed(), a.triangles.len()); // 2026-12-11 live stats
        }
        area
    }

    fn around_any(&mut self, center: Vec3) -> Result<Area, String> {
        let Some(level) = self.live else {
            return match self.host.clone() {
                Some(host) => match self.on.clone() {
                    Some(on) => self.around_on(&on, &host, center),
                    None => self.around_host(&host, center, 0),
                },
                None => Err("GTA's loaded collision (its physics level) has not been found yet, and the host sent no triangles".into()),
            };
        };
        let read = std::time::Instant::now();
        let (tris, census, bounds) = level.walk([center.x, center.y], RADIUS)?;
        let walked = read.elapsed();
        let mut note = census.to_string();
        let p = [center.x, center.y];
        if !tris.iter().any(|t| svwc::clean::floor_at(t, p).is_some_and(|z| (z - center.z).abs() < 4.0)) {
            note.push_str(&format!("; NO FLOOR under ({:.1}, {:.1}, {:.1}): {}", p[0], p[1], center.z, level.under(p).unwrap_or_else(|e| e)));
        }
        let in_place = self.sidecars_at == Some(p);
        if !in_place {
            self.recovered_area = self.recovered.around(p, RADIUS)?;
            crate::ground::publish(self.ground.around(p, RADIUS)?);
            self.sidecars_at = Some(p);
        }
        let recovered = &self.recovered_area;
        if self.recovered.is_loaded() {
            let matched = tris.iter().filter(|t| recovered.contains_key(&svwc::surfaces::key(&t.v))).count();
            note.push_str(&format!("; surface records matched {matched} of {} triangles", tris.len()));
        }
        // Recovered joint lines of this area for the audio tick's wheel lookup.
        if self.recovered.is_loaded() {
            crate::surfaces::publish(crate::surfaces::GridIndex::build(tris.iter().filter_map(|t| {
                recovered.get(&svwc::surfaces::key(&t.v)).map(|r| (t.v, r.families))
            })));
        }
        crate::ground_at::stage(center, crate::ground_at::GroundIndex::build(tris.iter().map(|t| (t.v, t.material))));
        let (read, build) = (read.elapsed(), std::time::Instant::now());
        let mut area = build_area_reusing(
            center,
            tris.iter().map(|t| (t.v, crate::surfaces::tag(t.material, recovered.get(&svwc::surfaces::key(&t.v))))),
            &mut self.reuse,
        );
        if let Some(n) = area.changed {
            note.push_str(&format!("; {n} triangles changed since the last build, the rest reused"));
        }
        note.push_str(&format!(
            "; read {} ms (GTA's bounds {} ms{}), built {} ms",
            read.as_millis(),
            walked.as_millis(),
            if in_place { ", sidecars kept" } else { "" },
            build.elapsed().as_millis()
        ));
        area.note = format!("{note} ({})", area.note);
        area.bounds = bounds;
        Ok(area)
    }
}

impl StaticWorld {
    /// `live_static_bounds=on`: GTA VI's loaded StaticBounds pieces around `center` merged with the host's set
    /// (`static_bounds::merge`: tiles only where live has no floor). Not settled, off or a failed walk: the plain
    /// host build (today's). One log line per build either way.
    fn around_on(&mut self, on: &crate::static_bounds::On, host: &Arc<HostWorld>, center: Vec3) -> Result<Area, String> {
        let t0 = std::time::Instant::now();
        let p = [center.x, center.y];
        // live_static_bounds=tiles: the host set only, recorded as built so host pushes are gated
        if on.tiles_only() {
            let mut area = self.around_host(host, center, 0)?;
            area.floor = Some(Floor { cells: Arc::new(host.cells.clone()) });
            on.record_build(Some(crate::static_bounds::Built { pieces: Vec::new(), cells: Vec::new(), host: Arc::clone(host) }));
            return Ok(area);
        }
        let plain = |w: &mut Self, why: &str| {
            on.record_build(None);
            let r = w.around_host(host, center, 0);
            on.log(&format!("live static bounds: tiles-only area around ({:.0}, {:.0}) ({why}): built {} ms", p[0], p[1], t0.elapsed().as_millis()));
            r
        };
        let Some(store) = on.usable() else { return plain(self, "store not settled or off") };
        // live within the tiles' own reach (wcache_push_radius 64 m = about a 3 x 3 tile block): the whole RADIUS
        // square read 2-3x the tiles' triangles and built in 1.5-2.7 s instead of 0.6 (2026-12-11); tiles stay beyond
        let half = crate::static_bounds::LIVE_HALF;
        let walk = match store.walk(p, half) {
            Ok(w) => w,
            Err(e) => {
                on.walk_result(Some(&e));
                return plain(self, &format!("walk failed: {e}"));
            }
        };
        on.walk_result(None);
        let walked = t0.elapsed();
        let (tris, m) = crate::static_bounds::merge(&walk.tris, &walk.fail_boxes, host, p, half);
        let merging = t0.elapsed() - walked;
        let merged = HostWorld { center: host.center, generation: host.generation, tris, tile: Vec::new(), mover: Vec::new(), clipped: Vec::new(), cells: Vec::new() };
        let mut area = self.around_host(&merged, center, m.live)?;
        let line = format!(
            "live static bounds: area around ({:.0}, {:.0}): {} pieces ({} failed, {} stale{}), {} live triangles + {} host (non-tile) + {} tile triangles kept ({} dropped, {} cells tiles-only, {} cells with tile fallback); walk {} ms, built {} ms{}",
            p[0],
            p[1],
            walk.decoded,
            walk.failed,
            walk.stale,
            if walk.fails.is_empty() { String::new() } else { format!(": {}", walk.fails.join("; ")) },
            m.live,
            m.host,
            m.tiles_kept,
            m.tiles_dropped,
            m.untrusted,
            m.fallback.len(),
            walked.as_millis(),
            (t0.elapsed() - walked).as_millis(),
            area.changed.map_or(String::new(), |n| format!(", {n} triangles changed"))
        ) + &format!("; merge {} ms, then {}", merging.as_millis(), area.note);
        on.log(&line);
        {
            use crate::stats::*; // 2026-12-11 live stats
            set(WALK_LAST_NS, walked.as_nanos() as u64);
            for (i, v) in [(LIVE_PIECES, walk.decoded), (LIVE_FAILED, walk.failed), (LIVE_STALE, walk.stale), (LIVE_TRIS, m.live), (HOST_TRIS, m.host), (TILE_TRIS, m.tiles_kept)] {
                set(i, v as u64);
            }
        }
        area.note = line;
        on.record_build(Some(crate::static_bounds::Built { pieces: walk.pieces, cells: m.fallback, host: Arc::clone(host) }));
        Ok(area)
    }

    /// As `around`, from the host's triangles: those whose bounding box
    /// reaches into the RADIUS square around `center`. No sidecars (they are
    /// GTA V Los Santos data); surfaces come from the host's material index.
    /// `live_n`: the first `live_n` of `host.tris` are GTA's live StaticBounds (the rail layer does not cut them).
    fn around_host(&mut self, host: &HostWorld, center: Vec3, live_n: usize) -> Result<Area, String> {
        let t = std::time::Instant::now();
        let p = [center.x, center.y];
        let inside = |tri: &svwc::Tri| {
            let (mut lo, mut hi) = ([f32::MAX; 2], [f32::MIN; 2]);
            for v in &tri.v {
                for k in 0..2 {
                    lo[k] = lo[k].min(v[k]);
                    hi[k] = hi[k].max(v[k]);
                }
            }
            (0..2).all(|k| hi[k] >= p[k] - RADIUS && lo[k] <= p[k] + RADIUS)
        };
        let live_kept = host.tris[..live_n.min(host.tris.len())].iter().filter(|t| inside(t)).count();
        let tris: Vec<&svwc::Tri> = host.tris.iter().filter(|t| inside(t)).collect();
        if tris.is_empty() {
            return Err(format!(
                "host world (generation {}, {} triangles around ({:.0}, {:.0})) has none around ({:.0}, {:.0})",
                host.generation,
                host.tris.len(),
                host.center.x,
                host.center.y,
                p[0],
                p[1]
            ));
        }
        let mut note = format!(
            "host world generation {}: {} of {} triangles (sampled around ({:.0}, {:.0}))",
            host.generation,
            tris.len(),
            host.tris.len(),
            host.center.x,
            host.center.y
        );
        if !tris.iter().any(|t| svwc::clean::floor_at(t, p).is_some_and(|z| (z - center.z).abs() < 4.0)) {
            note.push_str(&format!("; NO FLOOR under ({:.1}, {:.1}, {:.1})", p[0], p[1], center.z));
        }
        let pick = t.elapsed();
        crate::ground_at::stage(center, crate::ground_at::GroundIndex::build(tris.iter().map(|t| (t.v, t.material))));
        let ground = t.elapsed() - pick;
        // the input is kept for composing the host's rails over this area
        let input: Vec<([[f32; 3]; 3], u32)> = tris.iter().map(|t| (t.v, crate::surfaces::tag(t.material, None))).collect();
        let mut area = build_area_reusing(center, input.iter().copied(), &mut self.reuse);
        area.input = Some(Arc::new(BaseInput { tris: input, live_n: live_kept }));
        if let Some(n) = area.changed {
            note.push_str(&format!("; {n} triangles changed since the last build, the rest reused"));
        }
        note.push_str(&format!(
            "; built {} ms (pick {}, ground index {}, {})",
            t.elapsed().as_millis(),
            pick.as_millis(),
            ground.as_millis(),
            area.note
        ));
        area.note = note;
        area.host_gen = host.generation;
        Ok(area)
    }
}

/// Converts GTA-space triangles to a Skate collision area with rails.
pub fn build_area(center: Vec3, tris: impl Iterator<Item = [[f32; 3]; 3]>) -> Area {
    build_area_materials(center, tris.map(|t| (t, 0)))
}

pub fn build_area_materials(center: Vec3, tris: impl Iterator<Item = ([[f32; 3]; 3], u8)>) -> Area {
    build_area_tagged(center, tris.map(|(t, material)| (t, crate::materials::surface(material).packed())))
}

/// As `build_area_materials`, with each triangle's audio tag already chosen.
pub fn build_area_tagged(center: Vec3, tris: impl Iterator<Item = ([[f32; 3]; 3], u32)>) -> Area {
    build_area_reusing(center, tris, &mut crate::reuse::AreaCache::default())
}

/// As `build_area_tagged`, redoing the rails, bevels and ply filters only
/// where the triangles changed since the build `cache` holds (`reuse`); the
/// result is the same as a build from scratch.
pub fn build_area_reusing(center: Vec3, tris: impl Iterator<Item = ([[f32; 3]; 3], u32)>, cache: &mut crate::reuse::AreaCache) -> Area {
    build_area_seeding(center, tris, cache, None)
}

/// A build that seeds. `present`: the 64 m seed cells (`reuse::seed_cell`) whose world-cache tiles this build's
/// triangles come from; cells that were present in the last build and are not now go to `store`
/// (`AreaCache::extract`), cells new to this build take their seed from it when it has one (`AreaCache::seed`).
pub struct Seeding<'a> {
    pub present: rustc_hash::FxHashSet<(i32, i32)>,
    pub store: &'a mut dyn crate::reuse::SeedStore,
}

/// As `build_area_reusing`, seeding with `seeding` (None: exactly `build_area_reusing`). The result is the same as a
/// build from scratch either way (bake_tests: seeded_builds_match_scratch).
pub fn build_area_seeding(center: Vec3, tris: impl Iterator<Item = ([[f32; 3]; 3], u32)>, cache: &mut crate::reuse::AreaCache, seeding: Option<Seeding<'_>>) -> Area {
    build_core(center, tris, cache, seeding, None)
}

/// The build. `solids`: Some for a rail-layer compose: the buried-faces answer of each usable input triangle (in
/// order), inherited from the base (that filter reads 13 m around a change; the cuts and strips do not close or open
/// solids except right at the rails), instead of redoing it.
fn build_core(
    center: Vec3,
    tris: impl Iterator<Item = ([[f32; 3]; 3], u32)>,
    cache: &mut crate::reuse::AreaCache,
    mut seeding: Option<Seeding<'_>>,
    solids: Option<&dyn Fn(usize) -> bool>,
) -> Area {
    // stage split for the log (2026-12-11 rebuild cost): ms per stage since the previous lap
    let mut lap = std::time::Instant::now();
    let mut stages = String::from("stages ms:");
    let mut mark = |name: &str| {
        stages.push_str(&format!(" {name} {}", lap.elapsed().as_millis()));
        lap = std::time::Instant::now();
    };
    let (gta, surfaces): (Vec<[Vec3; 3]>, Vec<u32>) = tris
        .map(|(t, tag)| (t.map(Vec3::from_array), tag))
        .filter(|(p, _)| usable(p))
        .unzip();
    mark("input");
    let (mut marks, mut seed_note) = (Vec::new(), String::new());
    if let Some(sd) = seeding.as_mut()
        && !cache.boxes.is_empty()
        && !cache.last.is_empty()
    {
        let context = cache.builds;
        let leaving: Vec<(i32, i32)> = cache.cells.iter().filter(|c| !sd.present.contains(c)).copied().collect();
        for &c in &leaving {
            sd.store.keep(cache.extract(c, context));
        }
        let entering: Vec<(i32, i32)> = sd.present.iter().filter(|c| !cache.cells.contains(c)).copied().collect();
        let seeds: Vec<crate::reuse::CellSeed> = entering.iter().filter_map(|&c| sd.store.take(c)).collect();
        seed_note = format!(" (cells: {} left, {} entered, {} seeded)", leaving.len(), entering.len(), seeds.len());
        if !seeds.is_empty() {
            marks = cache.seed(seeds);
        }
    }
    mark("seed");
    let (mut dirty, keys) = cache.diff(&gta);
    for (lo, hi) in &marks {
        dirty.mark_region(*lo, *hi);
    }
    if seeding.is_some() {
        seed_note.push_str(&format!(" [dirty: {} changed triangles, {} marks]", dirty.changed, marks.len()));
    }
    mark("diff");
    // Every stage redoes only what lies near a change (`reuse::Dirty::reach`), found with this grid.
    let grid = crate::grid::XyGrid::triangles(curbs::CELL, &gta);
    mark("grid");
    // The rail finder, the curb bevels and the three ply filters read only the input, `dirty` and `grid`, each with its
    // own cache, so they run side by side on helper threads at this thread's priority. Same answers as in sequence.
    let crate::reuse::AreaCache { boxes, rails: rail_cache, curbs: curb_cache, interior: interior_prev, caps: caps_prev, buried: buried_prev, .. } = &mut *cache;
    let boxes = &*boxes;
    let inherited: Option<Vec<usize>> = solids.map(|f| (0..gta.len()).filter(|&i| f(i)).collect());
    let priority = priority::current();
    let timed = |f: &mut dyn FnMut()| {
        priority::set(priority);
        let t = std::time::Instant::now();
        f();
        t.elapsed().as_millis()
    };
    let (gta_r, dirty_r, grid_r, keys_r) = (&gta, &dirty, &grid, &keys);
    let near = move |pad: f32, prev: &mut rustc_hash::FxHashSet<u64>, filter: &dyn Fn(&[[Vec3; 3]], &(dyn Fn(usize, f32) -> bool + Sync)) -> Vec<usize>| {
        crate::reuse::filter_near(gta_r, keys_r, dirty_r, grid_r, pad, prev, filter)
    };
    let (mut rail_out, mut bevel_out, mut interior, mut caps, mut solids) = (None, None, Vec::new(), Vec::new(), inherited.clone().unwrap_or_default());
    let mut split = [0u128; 5];
    {
        let [t_rails, t_curbs, t_interior, t_caps, t_buried] = &mut split;
        let (rail_out, bevel_out, interior, caps, solids) = (&mut rail_out, &mut bevel_out, &mut interior, &mut caps, &mut solids);
        let mut tasks: Vec<Box<dyn FnOnce() + Send + '_>> = vec![
            Box::new(move || *t_rails = timed(&mut || *rail_out = Some(rails::find_metres_reusing(gta_r, dirty_r, grid_r, rail_cache)))),
            Box::new(move || {
                *t_curbs = timed(&mut || *bevel_out = Some(curbs::bevels_reusing(gta_r, dirty_r, grid_r, |k| boxes.get(&k).map(|b| b.2), curb_cache)))
            }),
            Box::new(move || {
                *t_interior = timed(&mut || {
                    *interior = near(0.1, interior_prev, &|sub, fresh| {
                        crate::plies::interior_reusing(sub, &crate::grid::XyGrid::triangles(curbs::CELL, sub), |i, pad| (!fresh(i, pad)).then_some(false))
                    })
                })
            }),
            Box::new(move || {
                *t_caps = timed(&mut || {
                    *caps = near(2.5, caps_prev, &|sub, fresh| crate::plies::abutting_caps_reusing(sub, |i, pad| (!fresh(i, pad)).then_some(false)))
                })
            }),
        ];
        if inherited.is_none() {
            tasks.push(Box::new(move || {
                *t_buried = timed(&mut || {
                    *solids = near(13.0, buried_prev, &|sub, fresh| crate::plies::buried_faces_reusing(sub, |i, pad| (!fresh(i, pad)).then_some(false)))
                })
            }));
        }
        if sequential() {
            tasks.into_iter().for_each(|t| t());
        } else {
            std::thread::scope(|scope| {
                let last = tasks.pop();
                for t in tasks {
                    scope.spawn(t);
                }
                if let Some(t) = last {
                    t();
                }
            });
        }
    }
    let ((found, census), curbs::Bevels { triangles: bevel_tris, sources, buried, census: bevels }) =
        (rail_out.expect("rail finder ran"), bevel_out.expect("curb bevels ran"));
    mark(&format!(
        "[side by side: rails {} curbs {} plies.interior {} plies.caps {} plies.buried {}] rails+curbs+plies",
        split[0], split[1], split[2], split[3], split[4]
    ));
    // Rails were found on the full GTA set; buried risers then leave the
    // collision (their bevels cover them).
    let mut keep = vec![true; gta.len()];
    for &i in buried.iter().chain(&interior).chain(&caps).chain(&solids) {
        keep[i] = false;
    }
    let mut collision: Vec<([Vec3; 3], u32)> = gta
        .iter()
        .zip(&surfaces)
        .zip(&keep)
        .filter(|(_, k)| **k)
        .map(|((t, s), _)| (*t, *s))
        .chain(bevel_tris.iter().zip(&sources).map(|(t, &i)| (*t, surfaces[i] | skate_host::bridge::NO_GRIND_TAG)))
        .collect();
    spatial_order(&mut collision);
    mark("order");
    stages.push_str(&seed_note);
    match seeding {
        Some(sd) => {
            cache.cells = sd.present;
            cache.last = gta;
            cache.builds += 1;
        }
        None => {
            cache.cells.clear();
            cache.last = Vec::new();
        }
    }
    Area {
        tags: collision.iter().map(|(_, s)| *s).collect(),
        center,
        triangles: collision.iter().map(|(p, _)| p.map(|v| coords::to_skate(v).to_array())).collect(),
        rails: found
            .into_iter()
            .map(|r| {
                r.into_iter()
                    .map(|p| coords::to_skate(p).to_array())
                    .collect()
            })
            .collect(),
        census,
        bevels,
        note: stages,
        bounds: Vec::new(),
        changed: dirty.compared().then_some(dirty.changed),
        host_gen: 0,
        floor: None,
        input: None,
    }
}

/// Rail layer (option B1): the base area (`input`, built with `base_cache`) with the host's rails over it:
/// the host's triangles (not the live ones) cut out of the rails' clearance volumes, the strips appended, and every
/// stage redone near what changed since the last compose, on `composed` (the caches of the last compose; the base's
/// own caches never see the rails, so a rail change never dirties the base). An empty `composed` starts from a copy
/// of the base's. The buried-faces filter is inherited from the base (`build_core`). Same rails as a build from
/// scratch of the cut set (bake_tests: rail_layer_matches_scratch).
pub fn compose_overlay(
    center: Vec3,
    input: &BaseInput,
    base_cache: &crate::reuse::AreaCache,
    rails: &crate::overlay::RailSet,
    composed: &mut crate::reuse::AreaCache,
) -> Area {
    use crate::overlay::{Cut, Scratch, VolIndex, cut};
    let t0 = std::time::Instant::now();
    let index = VolIndex::new(&rails.vols);
    let mut sc = Scratch::default();
    let mut tris: Vec<([[f32; 3]; 3], u32)> = Vec::with_capacity(input.tris.len() + rails.strips.len());
    let mut solid: Vec<bool> = Vec::with_capacity(tris.capacity());
    let (mut cut_n, mut pieces) = (0usize, 0usize);
    for (i, &(t, tag)) in input.tris.iter().enumerate() {
        let p = t.map(Vec3::from_array);
        if !usable(&p) {
            continue;
        }
        let was = base_cache.buried.contains(&crate::reuse::tri_key(&p));
        let ps = match (i < input.live_n).then_some(Cut::Whole).unwrap_or_else(|| cut(&p, &index, &mut sc)) {
            Cut::Whole => {
                tris.push((t, tag));
                solid.push(was);
                continue;
            }
            Cut::Pieces(ps) => ps,
        };
        cut_n += 1;
        for q in ps.into_iter().filter(usable) {
            tris.push((q.map(|v| v.to_array()), tag));
            solid.push(was);
            pieces += 1;
        }
    }
    for (t, m) in &rails.strips {
        if usable(&t.map(Vec3::from_array)) {
            tris.push((*t, crate::surfaces::tag(*m, None)));
            solid.push(false);
        }
    }
    let clip = t0.elapsed();
    if composed.boxes.is_empty() {
        *composed = base_cache.clone();
    }
    let copy = t0.elapsed() - clip;
    let mut area = build_core(center, tris.into_iter(), composed, None, Some(&|i| solid[i]));
    area.note = format!(
        "rail layer g{}: {} rails ({} volumes) cut {cut_n} triangles into {pieces} pieces, {} strip triangles; cut {} ms, cache copy {} ms, then {}",
        rails.generation,
        rails.rails.len(),
        rails.vols.len(),
        rails.strips.len(),
        clip.as_millis(),
        copy.as_millis(),
        area.note
    );
    area
}

/// Sorts triangles along a Z-order (Morton) curve of their centroids.
///
/// Skate groups imported triangles into 64-triangle query meshes in the order
/// given and builds its bounds hierarchy over those. GTA's soup arrives in
/// cache-tile order, so a chunk could span a whole tile and every probe
/// visited thousands of triangles (owner: 9..21 ms Skate ticks walking in
/// Rockford). Spatially coherent chunks keep the same triangles and tags and
/// let the existing hierarchy prune. GTA triangle order carries no meaning.
pub fn spatial_order<T>(tris: &mut Vec<([Vec3; 3], T)>) {
    if tris.is_empty() {
        return;
    }
    let (mut lo, mut hi) = (Vec3::splat(f32::MAX), Vec3::splat(f32::MIN));
    for (t, _) in tris.iter() {
        let c = (t[0] + t[1] + t[2]) / 3.0;
        lo = lo.min(c);
        hi = hi.max(c);
    }
    let span = (hi - lo).max(Vec3::splat(1e-3));
    // 21 bits per axis (63-bit key).
    let spread = |v: u64| {
        let mut x = v & 0x1f_ffff;
        x = (x | x << 32) & 0x1f_0000_0000_ffff;
        x = (x | x << 16) & 0x1f_0000_ff00_00ff;
        x = (x | x << 8) & 0x100f_00f0_0f00_f00f;
        x = (x | x << 4) & 0x10c3_0c30_c30c_30c3;
        x = (x | x << 2) & 0x1249_2492_4924_9249;
        x
    };
    let key = |t: &[Vec3; 3]| {
        let c = ((t[0] + t[1] + t[2]) / 3.0 - lo) / span * 2_097_151.0;
        spread(c.x as u64) | spread(c.y as u64) << 1 | spread(c.z as u64) << 2
    };
    tris.sort_by_cached_key(|(t, _)| key(t));
}

/// What an area feeds Skate, checked against the invariants Skate relies on.
#[derive(Debug, Default, Clone, Copy, PartialEq)]
pub struct AreaAudit {
    pub triangles: usize,
    /// Non-finite vertex (Skate rejects the whole build).
    pub non_finite: usize,
    /// Zero-area or zero-length-edge triangle in f32 Skate space (Skate's
    /// `WorldTriangle::from_vertices` / "Invalid SKATE collision triangle
    /// normal" reject the whole build).
    pub degenerate: usize,
    /// Packed wheel surface `(tag >> 7) & 31` of 16 or more: Skate's surface
    /// vote panics ("native surface histogram index exceeded").
    pub bad_surface: usize,
    /// Bits outside the packed surface and NO_GRIND_TAG.
    pub unknown_tag_bits: usize,
    pub tag_count_mismatch: bool,
    pub non_finite_rails: usize,
}

impl AreaAudit {
    pub fn ok(&self) -> bool {
        self.non_finite == 0
            && self.degenerate == 0
            && self.bad_surface == 0
            && self.unknown_tag_bits == 0
            && !self.tag_count_mismatch
            && self.non_finite_rails == 0
    }
}

impl std::fmt::Display for AreaAudit {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(
            f,
            "audit {}: {} triangles, {} non-finite, {} degenerate, {} bad surface, {} unknown tag bits, tags {}, {} non-finite rails",
            if self.ok() { "ok" } else { "FAILED" },
            self.triangles,
            self.non_finite,
            self.degenerate,
            self.bad_surface,
            self.unknown_tag_bits,
            if self.tag_count_mismatch { "MISMATCHED" } else { "matched" },
            self.non_finite_rails
        )
    }
}

/// Packed wheel surface Skate reads from a collision tag.
pub fn packed_surface(tag: u32) -> u32 {
    (tag >> 7) & 31
}

/// Checks a built area against what Skate requires of its input.
pub fn audit(area: &Area) -> AreaAudit {
    let mut a = AreaAudit {
        triangles: area.triangles.len(),
        tag_count_mismatch: area.tags.len() != area.triangles.len(),
        ..Default::default()
    };
    for t in &area.triangles {
        let p = t.map(Vec3::from_array);
        if !p.iter().all(|v| v.is_finite()) {
            a.non_finite += 1;
            continue;
        }
        let n = (p[1] - p[0]).cross(p[2] - p[0]);
        let edges = [p[1] - p[0], p[2] - p[1], p[0] - p[2]];
        if n.try_normalize().is_none() || edges.iter().any(|e| !(e.length() > 0.0)) {
            a.degenerate += 1;
        }
    }
    for &tag in &area.tags {
        if packed_surface(tag) >= 16 {
            a.bad_surface += 1;
        }
        if tag & !(skate_host::bridge::NO_GRIND_TAG | 0xf7ff) != 0 {
            a.unknown_tag_bits += 1;
        }
    }
    a.non_finite_rails = area
        .rails
        .iter()
        .filter(|r| r.iter().flatten().any(|v| !v.is_finite()))
        .count();
    a
}

pub fn needs_recentre(built: Vec3, skater: Vec3) -> bool {
    (skater - built).truncate().length() > RECENTRE
}

/// Builds are assumed to take this much longer than the recent average
/// before the next one is requested and placed.
const BUILD_LEAD: f32 = 1.3;
/// The next area's centre leads the skater by at most this much, so it
/// still covers the skater with room behind if they stop or turn. Sized
/// from the live floor (LIVE_HALF), not RADIUS: beyond it an area has only
/// the tiles the host happened to push (none in config A).
const MAX_LEAD: f32 = crate::static_bounds::LIVE_HALF * 0.75;
/// A moving skater is rebuilt for while still this far inside the live floor.
const COVER: f32 = crate::static_bounds::LIVE_HALF * 0.85;

/// As `needs_recentre`, for a skater moving at `velocity` (GTA m/s) while
/// builds take `build_secs`: the next area is requested once the point the
/// skater will reach while it builds leaves the covered square (a Backwards
/// Man launch at ~36 m/s ran off every area). Standing: drift beyond
/// RECENTRE. Moving: the predicted point, not the distance, so a skater
/// still behind a centre that leads them (up to MAX_LEAD) is not due: the
/// distance form was due right after every install at speed (69-77 builds
/// a minute on the 2026-12-11 roads).
pub fn needs_recentre_moving(built: Vec3, skater: Vec3, velocity: Vec3, build_secs: f32) -> bool {
    let ahead = velocity.truncate() * (build_secs * BUILD_LEAD);
    let d = (skater - built).truncate();
    // moving: also due when already outside COVER (a reset / respawn / stale velocity pointing back at the centre)
    if ahead.length() < 1.0 { d.length() > RECENTRE } else { d.length() > COVER || (d + ahead).length() > COVER }
}

/// A recentre whose new centre lands this close to the installed one rebuilds the same area: skipped (a stale
/// velocity on a skater lying still after a wipeout rebuilt one centre 15 times in 3 s, 2026-12-11).
const MIN_STEP: f32 = 8.0;

/// The next build's centre, or None. A due recentre leads the skater (`lead_centre`) unless that lands within
/// MIN_STEP of the installed centre; an asked rebuild (GTA streamed collision) rebuilds in place, reusing the rest.
pub fn request_centre(built: Vec3, skater: Vec3, velocity: Vec3, build_secs: f32, asked: bool) -> Option<Vec3> {
    if needs_recentre_moving(built, skater, velocity, build_secs) {
        let c = lead_centre(skater, velocity, build_secs);
        if (c - built).truncate().length() >= MIN_STEP {
            return Some(c);
        }
    }
    asked.then(|| Vec3::new(built.x, built.y, skater.z))
}

/// Where to centre the next area: ahead of the skater by the distance they
/// will travel while it builds, at most `MAX_LEAD`.
pub fn lead_centre(skater: Vec3, velocity: Vec3, build_secs: f32) -> Vec3 {
    lead_centre_max(skater, velocity, build_secs, MAX_LEAD)
}

fn lead_centre_max(skater: Vec3, velocity: Vec3, build_secs: f32, max: f32) -> Vec3 {
    let ahead = Vec3::new(velocity.x, velocity.y, 0.) * (build_secs * BUILD_LEAD);
    skater + ahead.clamp_length_max(max)
}

/// `request_centre` for a tiles-only area. Due when the area square rule is (`needs_recentre_moving` from the
/// installed centre: the square the area keeps triangles in), or when the floor
/// lacks a tile cell within FLOOR_MARGIN of the skater or of the point they reach while the next area builds, and
/// the latest host set (`latest`: its tile cells) has one of those cells: building on the same push adds no floor.
pub fn request_centre_floor(built: Vec3, floor: &Floor, latest: Option<&[(i32, i32)]>, skater: Vec3, velocity: Vec3, build_secs: f32, asked: bool) -> Option<Vec3> {
    request_centre_floor_with(built, floor, latest, skater, velocity, build_secs, asked, &tile_missing)
}

#[allow(clippy::too_many_arguments)]
fn request_centre_floor_with(built: Vec3, floor: &Floor, latest: Option<&[(i32, i32)]>, skater: Vec3, velocity: Vec3, build_secs: f32, asked: bool, empty: &dyn Fn((i32, i32)) -> bool) -> Option<Vec3> {
    let ahead = (velocity.truncate() * (build_secs * BUILD_LEAD)).clamp_length_max(MAX_LEAD);
    let pts = [skater.truncate(), skater.truncate() + ahead].map(|p| [p.x, p.y]);
    let floor_due = pts.iter().any(|&p| !covered(&floor.cells, p, FLOOR_MARGIN, empty))
        && latest.is_some_and(|l| {
            l.iter().any(|c| floor.cells.binary_search(c).is_err() && pts.iter().any(|&p| meets(*c, p, FLOOR_MARGIN)))
        });
    let area_due = needs_recentre_moving(built, skater, velocity, build_secs);
    if floor_due || area_due {
        let c = lead_centre(skater, velocity, build_secs);
        if floor_due || (c - built).truncate().length() >= MIN_STEP {
            return Some(c);
        }
    }
    asked.then(|| Vec3::new(built.x, built.y, skater.z))
}

/// The build-time estimate after a moved build took `took` s: a longer build counts at once, a shorter one eases it
/// down, never below 2 s. Eased both ways from 0.2 s, it sat at the drawbridge's 0.1-0.2 s builds while the next
/// areas took 1.4-2.4 s: requests came a build late and skaters at 34-52 m/s ran off the area (2026-12-11 falls).
pub fn next_build_secs(est: f32, took: f32) -> f32 {
    let took = took.clamp(2.0, 15.0);
    if took > est { took } else { est * 0.6 + took * 0.4 }
}

/// Whether a finished build centred at `built` should replace the installed
/// area at `installed` for a skater at `skater`: when it still covers them
/// well, or when it is nearer to them than what they are on now.
pub fn worth_installing(built: Vec3, installed: Vec3, skater: Vec3) -> bool {
    let to_new = (skater - built).truncate().length();
    to_new <= RADIUS * 0.75 || to_new < (skater - installed).truncate().length()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn tiles_only_recentres_follow_the_floor() {
        // live_static_bounds=tiles: the floor is the tile cells present; a recentre for floor needs a
        // missing cell near the skater (or ahead of them) that the latest push has
        let floor = Floor { cells: Arc::new(vec![(0, 0)]) };
        let none = |_: (i32, i32)| false;
        let (built, skater, v) = (Vec3::new(32.0, 32.0, 0.0), Vec3::new(40.0, 32.0, 0.0), Vec3::new(10.0, 0.0, 0.0));
        // 13 m ahead -> 53 +- 16 reaches cell (1, 0), missing: due only when the latest push has it
        assert_eq!(request_centre_floor_with(built, &floor, Some(&[(0, 0)]), skater, v, 1.0, false, &none), None);
        assert_eq!(request_centre_floor_with(built, &floor, None, skater, v, 1.0, false, &none), None);
        let c = request_centre_floor_with(built, &floor, Some(&[(0, 0), (1, 0)]), skater, v, 1.0, false, &none).unwrap();
        assert!((c.x - 53.0).abs() < 1e-3 && c.y == 32.0, "{c:?}");
        // a cell with no tile (water) counts as covered
        assert_eq!(request_centre_floor_with(built, &floor, Some(&[(0, 0), (1, 0)]), skater, v, 1.0, false, &|c| c == (1, 0)), None);
        // a pushed cell far from the skater does not ask
        let still = Vec3::new(32.0, 32.0, 0.0);
        assert_eq!(request_centre_floor_with(built, &floor, Some(&[(0, 0), (5, 5)]), still, Vec3::ZERO, 1.0, false, &none), None);
        // asked: in place
        assert_eq!(request_centre_floor_with(built, &floor, None, still, Vec3::ZERO, 1.0, true, &none), Some(built));
        // past the area rule (COVER from the installed centre) a recentre is due whatever the floor says, so in-place
        // builds do not keep re-anchoring the floor while the area square stays
        let full = Floor { cells: Arc::new((-3..=3).flat_map(|x| (-3..=3).map(move |y| (x, y))).collect()) };
        let slow = Vec3::new(3.0, 0.0, 0.0);
        assert_eq!(request_centre_floor_with(Vec3::ZERO, &full, None, Vec3::new(60.0, 0.0, 0.0), slow, 1.0, false, &none), None);
        assert!(request_centre_floor_with(Vec3::ZERO, &full, None, Vec3::new(85.0, 0.0, 0.0), slow, 1.0, false, &none).is_some());
        // no floor known yet (tiles mode before the first builder install): one build on a push near the skater
        assert!(request_centre_floor_with(built, &Floor::default(), Some(&[(0, 0)]), still, Vec3::ZERO, 1.0, false, &none).is_some());
    }

    #[test]
    fn fast_skaters_get_their_next_area_ahead_and_in_time() {
        let v = Vec3::new(36.0, 0.0, 0.0);
        // Standing still: the fixed drift rule.
        assert!(!needs_recentre_moving(Vec3::ZERO, Vec3::new(30.0, 0.0, 0.0), Vec3::ZERO, 3.0));
        assert!(needs_recentre_moving(Vec3::ZERO, Vec3::new(65.0, 0.0, 0.0), Vec3::ZERO, 3.0));
        // 36 m/s with 2.5 s builds: requested long before the 64 m drift.
        assert!(needs_recentre_moving(Vec3::ZERO, Vec3::new(10.0, 0.0, 0.0), v, 2.5));
        // The centre leads, capped so the skater stays well inside.
        let c = lead_centre(Vec3::ZERO, v, 2.5);
        assert!((c.x - MAX_LEAD).abs() < 1e-3 && c.y == 0.0);
        assert_eq!(lead_centre(Vec3::new(1.0, 2.0, 3.0), Vec3::ZERO, 2.5), Vec3::new(1.0, 2.0, 3.0));
        // Behind a centre that leads them: not due (the distance form was).
        assert!(!needs_recentre_moving(Vec3::new(70.0, 0.0, 0.0), Vec3::ZERO, v, 1.0));
        // Outside COVER, moving back toward the centre (respawn, stale velocity): due (review of a0cd2fb).
        assert!(needs_recentre_moving(Vec3::new(120.0, 0.0, 0.0), Vec3::ZERO, v, 1.0));
        // Loop guard: a stale 70 m/s on a skater lying still keeps "due", but the lead lands on the installed centre.
        let (still, stale) = (Vec3::ZERO, Vec3::new(70.0, 0.0, 0.0));
        let c = lead_centre(still, stale, 2.0);
        assert!(needs_recentre_moving(c, still, stale, 2.0));
        assert_eq!(request_centre(c, still, stale, 2.0, false), None);
        assert_eq!(request_centre(c, still, stale, 2.0, true), Some(c)); // an asked rebuild still runs, in place
        // Steady state at 36 m/s: each build lands before the skater leaves
        // the installed area.
        let (mut installed, mut at, build) = (Vec3::ZERO, Vec3::ZERO, 2.5);
        for _ in 0..20 {
            while !needs_recentre_moving(installed, at, v, build) {
                at += v / 60.0;
            }
            let centre = lead_centre(at, v, build);
            at += v * build;
            assert!((at - installed).truncate().length() < RADIUS, "ran off the area at {at}");
            assert!(worth_installing(centre, installed, at));
            installed = centre;
        }
        // The worker's loop at the speeds / build times of the 2026-12-11 road falls ((881,1378) 34 m/s 2.4 s,
        // (1681,502) 40 m/s 1.8 s, (1758,927) 52 m/s 1.4 s), starting from a cheap area's estimate: one build at a
        // time, a rebuild asked whenever the builder is idle (at speed pieces near the skater always change). The
        // skater stays on the live floor (LIVE_HALF square; beyond it only tiles the host happened to push).
        // shortcut: speed x build time above ~84 m (e.g. 36 m/s with 2.5 s builds) still outruns it; faster builds
        // or a larger LIVE_HALF if that shows up in game.
        let floor = crate::static_bounds::LIVE_HALF;
        for (speed, build) in [(34.0, 2.4), (40.0, 1.8), (52.0, 1.4)] {
            let v = Vec3::new(speed, 0.0, 0.0);
            let (mut installed, mut at, mut pending) = (Vec3::ZERO, Vec3::ZERO, None::<(Vec3, f32)>);
            let mut est = (0..10).fold(3.0, |e, _| next_build_secs(e, 0.15)); // after a run of 0.15 s builds
            for _ in 0..60 * 60 {
                at += v / 60.0;
                pending = match pending {
                    Some((c, left)) if left <= 0.0 => {
                        if c.truncate() != installed.truncate() {
                            est = next_build_secs(est, build);
                        }
                        if worth_installing(c, installed, at) {
                            installed = c;
                        }
                        None
                    }
                    Some((c, left)) => Some((c, left - 1.0 / 60.0)),
                    // the worker's request (worker.rs), a rebuild asked whenever idle
                    None => request_centre(installed, at, v, est, true).map(|c| (c, build)),
                };
                assert!((at - installed).x.abs() < floor, "{speed} m/s, {build} s: ran off the floor at {at}");
            }
        }
    }

    /// The worker's request loop over a skater path (t s, x, y; linear between samples), builds of `build` s:
    /// (builds, worst square distance from the installed centre). `rule` = request_centre or a stand-in.
    fn replay(path: &[(f32, f32, f32)], build: f32, rule: &dyn Fn(Vec3, Vec3, Vec3, f32) -> Option<Vec3>) -> (u32, f32) {
        let (t0, t1) = (path[0].0, path[path.len() - 1].0);
        let at = |t: f32| {
            let i = path.partition_point(|p| p.0 <= t).clamp(1, path.len() - 1);
            let (a, b) = (path[i - 1], path[i]);
            let f = ((t - a.0) / (b.0 - a.0)).clamp(0.0, 1.0);
            let p = Vec3::new(a.1 + (b.1 - a.1) * f, a.2 + (b.2 - a.2) * f, 0.0);
            (p, Vec3::new(b.1 - a.1, b.2 - a.2, 0.0) / (b.0 - a.0))
        };
        let (mut installed, mut pending, mut est, mut builds, mut worst) = (at(t0).0, None::<(Vec3, f32)>, 2.0, 0, 0.0f32);
        let mut t = t0;
        while t < t1 {
            let (p, v) = at(t);
            pending = match pending {
                Some((c, done)) if t >= done => {
                    est = next_build_secs(est, build);
                    installed = c;
                    None
                }
                Some(x) => Some(x),
                None => rule(installed, p, v, est).map(|c| {
                    builds += 1;
                    (c, t + build)
                }),
            };
            worst = worst.max((p - installed).x.abs().max((p - installed).y.abs()));
            t += 1.0 / 60.0;
        }
        (builds, worst)
    }

    /// The 2026-12-11 combined-test roads (rt 305-340 south road, 593-873 six passes at 30-66 m/s, positions every
    /// 2 s from run.log): SKATEV_REPLAY_TSV=extracted/_analysis/2026-12-11-road-builds/trajectory.tsv
    #[test]
    #[ignore = "needs SKATEV_REPLAY_TSV"]
    fn replay_of_a_logged_ride() {
        let Ok(f) = std::env::var("SKATEV_REPLAY_TSV") else { return };
        let all: Vec<(f32, f32, f32)> = std::fs::read_to_string(f)
            .unwrap()
            .lines()
            .filter_map(|l| {
                let c: Vec<f32> = l.split('\t').filter_map(|s| s.parse().ok()).collect();
                (c.len() >= 3).then(|| (c[0], c[1], c[2]))
            })
            .collect();
        // the rule before: distance + travel during a build, recentre-or-in-place, no loop guard
        let old = |b: Vec3, s: Vec3, v: Vec3, e: f32| {
            let d = (s - b).truncate().length();
            (d > RECENTRE || d + v.truncate().length() * e * BUILD_LEAD > COVER).then(|| lead_centre(s, v, e))
        };
        let new = |b: Vec3, s: Vec3, v: Vec3, e: f32| request_centre(b, s, v, e, false);
        for (name, a, z) in [("south road", 305.0, 340.0), ("y 1540 road", 593.0, 873.0)] {
            let seg: Vec<_> = all.iter().copied().filter(|p| p.0 >= a && p.0 <= z).collect();
            let min = (z - a) / 60.0;
            for build in [0.6, 1.0] {
                let (bo, wo) = replay(&seg, build, &old);
                let (bn, wn) = replay(&seg, build, &new);
                eprintln!(
                    "{name}, {build} s builds: before {:.0} builds/min (worst {wo:.0} m), now {:.0}/min (worst {wn:.0} m)",
                    bo as f32 / min,
                    bn as f32 / min
                );
                assert!(wn < crate::static_bounds::LIVE_HALF, "{name}: off the floor ({wn:.0} m)");
            }
        }
    }

    #[test]
    fn a_late_build_nearer_than_the_installed_area_is_still_installed() {
        let installed = Vec3::ZERO;
        let skater = Vec3::new(250.0, 0.0, 0.0);
        assert!(worth_installing(Vec3::new(120.0, 0.0, 0.0), installed, skater));
        assert!(!worth_installing(Vec3::new(-20.0, 0.0, 0.0), installed, skater));
        assert!(worth_installing(Vec3::new(10.0, 0.0, 0.0), installed, Vec3::new(20.0, 0.0, 0.0)));
    }

    #[test]
    fn spatial_order_keeps_every_triangle_with_its_tag_and_groups_neighbours() {
        let tri = |x: f32, y: f32| [Vec3::new(x, y, 0.0), Vec3::new(x + 0.5, y, 0.0), Vec3::new(x, y + 0.5, 0.0)];
        // Alternate far-apart triangles: source order interleaves two clusters.
        let mut t: Vec<([Vec3; 3], u32)> = (0..128)
            .map(|i| if i % 2 == 0 { (tri(i as f32 * 0.01, 0.0), i) } else { (tri(500.0 + i as f32 * 0.01, 500.0), i) })
            .collect();
        let before: std::collections::BTreeSet<u32> = t.iter().map(|(_, s)| *s).collect();
        super::spatial_order(&mut t);
        let after: std::collections::BTreeSet<u32> = t.iter().map(|(_, s)| *s).collect();
        assert_eq!(before, after);
        for (p, s) in &t {
            let near = if s % 2 == 0 { p[0].x < 10.0 } else { p[0].x > 400.0 };
            assert!(near, "tag {s} still belongs to its triangle");
        }
        // Each 64-triangle chunk now holds one cluster.
        for chunk in t.chunks(64) {
            let first = chunk[0].0[0].x > 400.0;
            assert!(chunk.iter().all(|(p, _)| (p[0].x > 400.0) == first), "chunk mixes clusters");
        }
    }

    /// A reusing build gives what a build from scratch gives.
    fn assert_same(a: &Area, full: &Area, what: &str) {
        assert_eq!(a.triangles, full.triangles, "{what}: triangles");
        assert_eq!(a.tags, full.tags, "{what}: tags");
        assert_eq!(a.rails, full.rails, "{what}: rails");
        let census = |b: &curbs::BevelCensus| [b.edges, b.bevels, b.buried, b.slopes, b.curbs];
        assert_eq!(census(&a.bevels), census(&full.bevels), "{what}: bevel census");
        assert_eq!((a.census.lips, a.census.runs, a.census.rails, a.census.narrow_tops), (full.census.lips, full.census.runs, full.census.rails, full.census.narrow_tops), "{what}: rail census");
    }

    /// Boxes (ledges and kerbs: rails, bevels) on stacked thin plies (interior faces), with abutting bars (caps), on a
    /// ground sheet: every reuse stage finds something.
    fn reuse_scene(moved: f32, extra: bool) -> Vec<([[f32; 3]; 3], u32)> {
        let mut out = Vec::new();
        let mut quad = |a: [f32; 3], b: [f32; 3], c: [f32; 3], d: [f32; 3], tag: u32| {
            out.push(([a, b, c], tag));
            out.push(([a, c, d], tag));
        };
        let mut cuboid = |lo: [f32; 3], hi: [f32; 3], tag: u32| {
            let [x0, y0, z0] = lo;
            let [x1, y1, z1] = hi;
            quad([x0, y0, z1], [x1, y0, z1], [x1, y1, z1], [x0, y1, z1], tag); // top
            quad([x0, y0, z0], [x0, y1, z0], [x1, y1, z0], [x1, y0, z0], tag); // bottom
            quad([x0, y0, z0], [x1, y0, z0], [x1, y0, z1], [x0, y0, z1], tag);
            quad([x1, y1, z0], [x0, y1, z0], [x0, y1, z1], [x1, y1, z1], tag);
            quad([x0, y1, z0], [x0, y0, z0], [x0, y0, z1], [x0, y1, z1], tag);
            quad([x1, y0, z0], [x1, y1, z0], [x1, y1, z1], [x1, y0, z1], tag);
        };
        for i in 0..12 {
            for j in 0..12 {
                let (x, y) = (i as f32 * 9.0, j as f32 * 9.0);
                let dz = if i == 3 && j == 4 { moved } else { 0.0 };
                cuboid([x, y, 0.0], [x + 4.0, y + 0.8, 0.5 + dz], i as u32); // ledge
                cuboid([x, y + 2.0, 0.0], [x + 3.0, y + 2.6, 0.1], 7); // kerb
                cuboid([x + 5.0, y, 0.0], [x + 7.0, y + 2.0, 0.3], 8); // ply under a sheet
                cuboid([x + 4.9, y - 0.1, 0.3], [x + 7.1, y + 2.1, 0.32], 9);
                cuboid([x, y + 4.0, 0.6], [x + 1.0, y + 4.1, 0.7], 10); // two bars abutting
                cuboid([x + 1.0, y + 4.0, 0.6], [x + 2.0, y + 4.1, 0.7], 10);
                cuboid([x, y + 6.0, 0.0], [x + 3.0, y + 6.076, 1.0], 12); // a narrow stair wall (one centre rail)
            }
        }
        if extra {
            cuboid([50.0, 50.0, 0.0], [56.0, 51.0, 0.6], 11);
        }
        out.push(([[-10.0, -10.0, 0.0], [120.0, -10.0, 0.0], [120.0, 120.0, 0.0]], 1));
        out.push(([[-10.0, -10.0, 0.0], [120.0, 120.0, 0.0], [-10.0, 120.0, 0.0]], 1));
        out.extend(out[..12].to_vec()); // duplicates, as GTA sets have them
        out
    }

    #[test]
    fn reusing_builds_match_builds_from_scratch() {
        let c = Vec3::new(50.0, 50.0, 0.0);
        let mut cache = crate::reuse::AreaCache::default();
        for (what, moved, extra) in [("first", 0.0, false), ("same", 0.0, false), ("one ledge raised", 0.2, false), ("a box added", 0.2, true), ("both undone", 0.0, false)] {
            let tris = reuse_scene(moved, extra);
            let a = build_area_reusing(c, tris.iter().copied(), &mut cache);
            let full = build_area_tagged(c, tris.iter().copied());
            assert!(!full.rails.is_empty() && full.bevels.curbs > 0, "the scene exercises rails and curbs: {:?} {:?}", full.census, full.bevels);
            assert!(full.census.narrow_tops >= 100, "the scene's narrow walls are centred: {:?}", full.census);
            assert_same(&a, &full, what);
            if what == "same" {
                assert_eq!(a.changed, Some(0), "duplicates are not changes");
            }
        }
    }

    /// Stage split of a real area build (2026-12-11 rebuild cost). SKATEV_BENCH_TRIS = a triangle file (40-byte
    /// SvHostTri records, e.g. the park census `park_structures.bin` or a "Rails: dump host world" file; game-derived,
    /// not in the repo). Builds it from scratch, then again after typical changes, each checked against a build from
    /// scratch (`assert_same`).
    /// cargo test --release -p skatev-runtime area_build_stage_split -- --ignored --nocapture
    #[test]
    #[ignore = "needs SKATEV_BENCH_TRIS"]
    fn area_build_stage_split() {
        let b = std::fs::read(std::env::var("SKATEV_BENCH_TRIS").expect("SKATEV_BENCH_TRIS")).expect("read");
        let f = |o: usize| f32::from_le_bytes(b[o..o + 4].try_into().unwrap());
        let mut tris: Vec<([[f32; 3]; 3], u32)> =
            (0..b.len() / 40).map(|i| (std::array::from_fn(|v| std::array::from_fn(|k| f(i * 40 + v * 12 + k * 4))), 0)).collect();
        // SKATEV_BENCH_COPIES = n: n copies side by side, 300 m apart (a 400k area from the 128k park: 3).
        let copies: usize = std::env::var("SKATEV_BENCH_COPIES").ok().and_then(|s| s.parse().ok()).unwrap_or(1);
        let one = tris.clone();
        for k in 1..copies {
            tris.extend(one.iter().map(|(t, s)| (t.map(|v| [v[0] + 300.0 * k as f32, v[1], v[2]]), *s)));
        }
        let c = Vec3::from_array(tris[0].0[0]);
        // A prop's worth of triangles nearest one spot (what a streamed piece changes).
        let mut near: Vec<usize> = (0..tris.len()).collect();
        near.sort_by(|&a, &b| Vec3::from_array(tris[a].0[0]).distance(c).total_cmp(&Vec3::from_array(tris[b].0[0]).distance(c)));
        near.truncate(240);
        // The area moving on: the west 64 m strip leaves, as if recentred 64 m east of the set's west edge.
        let west = tris.iter().map(|t| t.0[0][0]).fold(f32::MAX, f32::min);
        let mut cache = crate::reuse::AreaCache::default();
        let rounds =
            ["cold", "nothing changed", "240 near one spot moved", "the same moved back", "first 240 in file order moved", "west 64 m strip gone", "west strip back"];
        for round in rounds {
            match round {
                "240 near one spot moved" | "the same moved back" => near.iter().for_each(|&i| tris[i].0[0][2] += if round.ends_with("back") { -0.01 } else { 0.01 }),
                "first 240 in file order moved" => tris.iter_mut().take(240).for_each(|t| t.0[0][2] += 0.01),
                _ => {}
            }
            let input: Vec<_> = tris.iter().copied().filter(|t| round != "west 64 m strip gone" || t.0.iter().all(|v| v[0] > west + 64.0)).collect();
            let t = std::time::Instant::now();
            let a = build_area_reusing(c, input.iter().copied(), &mut cache);
            println!("{round}: {} triangles in, {} out, {:?} changed, {} ms total; {}", input.len(), a.triangles.len(), a.changed, t.elapsed().as_millis(), a.note);
            if std::env::var("SKATEV_BENCH_CHECK").is_ok_and(|v| v != "0") {
                assert_same(&a, &build_area_tagged(c, input.iter().copied()), round);
                println!("  = a build from scratch");
            }
        }
    }

    #[test]
    fn filtering_preserves_contact_material_alignment() {
        let floor = [[0.,0.,0.],[1.,0.,0.],[0.,1.,0.]];
        let area = build_area_materials(Vec3::ZERO, [(floor,55), ([[0.;3];3],1), (floor,174)].into_iter());
        assert_eq!(area.tags, vec![crate::materials::surface(55).packed(), crate::materials::surface(174).packed()]);
        assert!(audit(&area).ok());
    }

    #[test]
    fn no_grind_tag_keeps_surface_zero_and_audits_cleanly() {
        let mut area = build_area(Vec3::ZERO,
            [[[0., 0., 0.], [1., 0., 0.], [0., 1., 0.]]].into_iter());
        area.tags[0] = skate_host::bridge::NO_GRIND_TAG;
        assert_eq!(packed_surface(area.tags[0]), 0);
        assert!(audit(&area).ok());
        area.tags[0] |= 16 << 7;
        let result = audit(&area);
        assert_eq!(result.bad_surface, 1);
        assert_eq!(result.unknown_tag_bits, 1);
        assert!(!result.ok());
    }

    #[test]
    fn area_is_converted_to_skate_space_and_drops_degenerates() {
        let floor = [[0.0, 0.0, 5.0], [1.0, 0.0, 5.0], [0.0, 1.0, 5.0]];
        let degenerate = [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [2.0, 0.0, 0.0]];
        let area = build_area(Vec3::ZERO, [floor, degenerate].into_iter());
        assert_eq!(area.triangles.len(), 1);
        let t = area.triangles[0].map(Vec3::from_array);
        assert!(
            t.iter().all(|v| (v.y - 5.0).abs() < 1e-6),
            "GTA z becomes skate y"
        );
        assert!(
            (t[1] - t[0]).cross(t[2] - t[0]).y > 0.0,
            "upward floor stays upward"
        );
    }

    /// A flat host grid (GTA space) with a 0.5 m step at x >= 4.
    fn host_grid(generation: u32) -> HostWorld {
        let mut tris = Vec::new();
        let h = |x: f32| if x >= 4.0 { 0.5 } else { 0.0 };
        for i in -8..8 {
            for j in -8..8 {
                let (x0, y0, x1, y1) = (i as f32, j as f32, i as f32 + 1.0, j as f32 + 1.0);
                let z = h(x0);
                tris.push(svwc::Tri { v: [[x0, y0, z], [x1, y0, z], [x1, y1, z]], material: 0 });
                tris.push(svwc::Tri { v: [[x0, y0, z], [x1, y1, z], [x0, y1, z]], material: 0 });
            }
        }
        HostWorld { center: Vec3::ZERO, generation, tris, tile: Vec::new(), mover: Vec::new(), clipped: Vec::new(), cells: Vec::new() }
    }

    #[test]
    fn no_source_fails_without_spinning_and_host_triangles_build_an_area() {
        let mut w = StaticWorld::open(Path::new("Z:/definitely/missing/host-world.svwc"));
        assert!(!w.has_source());
        assert!(w.around(Vec3::ZERO).is_err(), "no live level and no host triangles: an error, not an area");
        w.set_host(Some(Arc::new(host_grid(7))));
        assert!(w.has_source());
        let area = w.around(Vec3::new(0.5, 0.5, 0.0)).expect("host area");
        crate::ground_at::promote(Vec3::new(0.5, 0.5, 0.0));
        assert!(!area.triangles.is_empty());
        assert!(audit(&area).ok(), "{}", audit(&area));
        assert!(area.note.contains("generation 7"), "{}", area.note);
        // ground_at answers from the host's triangles.
        let g = crate::ground_at::at(Vec3::new(0.5, 0.5, 1.0), 4.0).expect("ground under the grid");
        assert!(g.height.abs() < 1e-3 && g.normal.z > 0.9);
        let g = crate::ground_at::at(Vec3::new(6.5, 0.5, 1.0), 4.0).expect("ground on the step");
        assert!((g.height - 0.5).abs() < 1e-3);
        // Far away: no host triangles there.
        assert!(w.around(Vec3::new(5000.0, 0.0, 0.0)).is_err());
        // Withdrawn.
        w.set_host(None);
        assert!(w.around(Vec3::ZERO).is_err());
    }

    /// Modified 2026-12-08 for the GTA VI port: vise-skate 0.4.0 adds vertical wall quads (two triangles each,
    /// counterclockwise seen from the front, as world_walls.cpp builds them) to the host heightfield. The area must
    /// still build cleanly, and sv_ground_at must ignore the walls.
    #[test]
    fn host_world_with_vertical_wall_quads_builds_and_ground_ignores_walls() {
        let mut host = host_grid(9);
        // A wall facing -x at x = 2, y -3..3, from 0.3 m below the ground to 1.2 m above (a low ledge), in 0.5 m quads
        // like the plugin's column links, plus one 0.5 m end quad.
        let (x, bot, top) = (2.0f32, -0.3f32, 1.2f32);
        let mut y = -3.0f32;
        while y < 3.0 {
            // Normal -x: right as seen from the front = (-n) x up = (0, -1, 0): left = higher y.
            let (l, r) = (y + 0.5, y);
            let (lb, rb, rt, lt) = ([x, l, bot], [x, r, bot], [x, r, top], [x, l, top]);
            host.tris.push(svwc::Tri { v: [lb, rb, rt], material: 0 });
            host.tris.push(svwc::Tri { v: [lb, rt, lt], material: 0 });
            y += 0.5;
        }
        let mut w = StaticWorld::open(Path::new("Z:/definitely/missing/host-world-walls.svwc"));
        w.set_host(Some(Arc::new(host)));
        let area = w.around(Vec3::new(0.5, 0.5, 0.0)).expect("host area with walls");
        crate::ground_at::promote(Vec3::new(0.5, 0.5, 0.0));
        assert!(audit(&area).ok(), "{}", audit(&area));
        let floors = 2 * 16 * 16;
        assert_eq!(area.triangles.len() >= floors + 20, true, "walls kept: {} triangles", area.triangles.len());
        // Ground next to the wall is the floor, not the wall top.
        let g = crate::ground_at::at(Vec3::new(1.9, 0.2, 2.0), 4.0).expect("floor by the wall");
        assert!(g.height.abs() < 1e-3 && g.normal.z > 0.9, "{g:?}");
    }

    #[test]
    fn recentre_ignores_vertical_motion() {
        assert!(!needs_recentre(Vec3::ZERO, Vec3::new(0.0, 0.0, 500.0)));
        assert!(needs_recentre(
            Vec3::ZERO,
            Vec3::new(RECENTRE + 1.0, 0.0, 0.0)
        ));
    }
}

/// `f` over contiguous runs of `0..n` on helper threads at the caller's priority, the runs'
/// outputs concatenated in order: for per-item work whose items do not depend on each other (same output as one
/// loop). Small jobs run on the caller.
pub(crate) fn parallel_runs<T: Send>(n: usize, f: impl Fn(std::ops::Range<usize>) -> Vec<T> + Sync) -> Vec<T> {
    let threads = std::thread::available_parallelism().map_or(4, |c| c.get()).clamp(1, 8);
    if n < 1024 || threads == 1 || sequential() {
        return f(0..n);
    }
    let run = n.div_ceil(threads);
    let p = priority::current();
    std::thread::scope(|scope| {
        let f = &f;
        let handles: Vec<_> = (0..n)
            .step_by(run)
            .map(|lo| {
                scope.spawn(move || {
                    priority::set(p);
                    f(lo..(lo + run).min(n))
                })
            })
            .collect();
        handles.into_iter().flat_map(|h| h.join().expect("area build helper thread")).collect()
    })
}

#[cfg(test)]
thread_local! {
    /// Tests: this thread's area builds run every stage in sequence on it (the reference the threaded build matches).
    pub(crate) static SEQUENTIAL: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
}
#[cfg(test)]
fn sequential() -> bool {
    SEQUENTIAL.get()
}
#[cfg(not(test))]
fn sequential() -> bool {
    false
}

/// The calling thread's scheduling priority, for helper threads that work on its behalf (the area build
/// runs below normal so GTA and the step keep their cores). No-ops off Windows.
pub(crate) mod priority {
    #[cfg(windows)]
    unsafe extern "system" {
        fn GetCurrentThread() -> isize;
        fn GetThreadPriority(thread: isize) -> i32;
        fn SetThreadPriority(thread: isize, priority: i32) -> i32;
    }
    #[cfg(windows)]
    pub fn current() -> i32 {
        unsafe { GetThreadPriority(GetCurrentThread()) }
    }
    #[cfg(windows)]
    pub fn set(priority: i32) {
        // THREAD_PRIORITY_ERROR_RETURN: leave the default
        if priority != 0x7fff_ffff {
            unsafe { SetThreadPriority(GetCurrentThread(), priority) };
        }
    }
    #[cfg(not(windows))]
    pub fn current() -> i32 {
        0
    }
    #[cfg(not(windows))]
    pub fn set(_: i32) {}
}
