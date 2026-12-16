// Written by xdyujx for GTA VI (vise-skate), 2026-12-11: GTA VI 1.0.2.1 StaticBounds store reader + shadow comparison (Apache-2.0, see NOTICE).
// Modified by xdyujx for GTA VI (vise-skate), 2026-12-11: decode_bound with the prop rule set (every child, type 13 = 8-corner box) for prop_shapes.rs.
// Modified by worthlessnorms for GTA VI (vise-skate): the bound decode moved to svwc::zbn; props keep their primitives.
// Modified by xdyujx for GTA VI (vise-skate), 2026-12-11: host_sig mover bucket (still movers rebuild at once, not distance-gated; bridge-static).
//! The static map collision GTA VI has streamed in, read from its own
//! "StaticBounds" streaming module (`.zbn` resources; research:
//! code/brain/world/skate/notes/2026-12-10-live-physics-level-research.md, 2026-12-11 update).
//!
//! - image: the module whose PE size / timestamp are 1.0.2.1's (`larp-image-*.dll` under larp);
//! - module = `*(image + 0x764AA10 + 6 * 8)` (streaming module table, type 6 = .zbn), vtable RVA 0x61CF5A0, ASCII
//!   "StaticBounds" at `+0x18`, slot array `+0x38` (8-byte entries), entry size `+0x40`, capacity `+0x44`, count `+0x48`;
//! - a non-null slot is the resource root; map pieces are composites in world coordinates.
//!
//! The decode is `svwc::zbn` (the world-cache generator's walk: flag rule, primitive tessellation; shared with the
//! Setup prop bake), reading through [`Mem`]: live = `ReadProcessMemory` on this process (a freed page fails the read
//! instead of faulting), tests = an extracted `.zbn` virtual block. Every vtable is checked against image + RVA and
//! the root is re-read after its decode (stale = dropped). Every RVA / offset is this build's only.
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
pub use svwc::zbn::{decode_prop, decode_prop_checked, decode_root, FileMem, Mem, PropDecode, Stats, Tri3, V3};
use svwc::zbn::{rd, u16_at, u32_at, u64_at, vec3_at, IMAGE_SIZE, T_COMPOSITE, VT_BOUND};

const IMAGE_STAMP: u32 = 0x6AF7_83D4;
const MODULE_TABLE: u64 = 0x764_AA10;
const TYPE_ZBN: u64 = 6;
const VT_MODULE: u64 = 0x61C_F5A0;

/// This process's memory (ReadProcessMemory).
pub struct Live;
impl Mem for Live {
    fn read(&self, addr: u64, out: &mut [u8]) -> bool {
        crate::live::read_mem(addr as usize, out)
    }
}

#[cfg(windows)]
#[link(name = "kernel32")]
unsafe extern "system" {
    fn K32EnumProcessModules(process: isize, modules: *mut usize, cb: u32, needed: *mut u32) -> i32;
    fn GetCurrentProcess() -> isize;
}

/// The 1.0.2.1 image: a loaded module whose PE header has this build's size and timestamp.
#[cfg(windows)]
pub(crate) fn find_image() -> Option<u64> {
    let mut mods = vec![0usize; 1024];
    let mut need = 0u32;
    // SAFETY: the buffer holds 1024 handles and its size is passed.
    if unsafe { K32EnumProcessModules(GetCurrentProcess(), mods.as_mut_ptr(), (mods.len() * 8) as u32, &mut need) } == 0 {
        return None;
    }
    mods.truncate((need as usize / 8).min(1024));
    mods.into_iter().map(|b| b as u64).find(|&b| {
        let Ok(dos) = rd(&Live, b, 0x40) else { return false };
        if &dos[0..2] != b"MZ" {
            return false;
        }
        let Ok(nt) = rd(&Live, b + u32_at(&dos, 0x3C) as u64, 0x58) else { return false };
        &nt[0..4] == b"PE\0\0" && u32_at(&nt, 8) == IMAGE_STAMP && u16_at(&nt, 0x18) == 0x20B && u32_at(&nt, 0x50) == IMAGE_SIZE
    })
}
#[cfg(not(windows))]
pub(crate) fn find_image() -> Option<u64> {
    None
}

/// The StaticBounds module, located and checked.
#[derive(Clone, Copy, Debug)]
pub struct Store {
    pub image: u64,
    pub module: u64,
}

/// One store walk around a point.
#[derive(Default, Debug)]
pub struct Walk {
    pub slots: usize,
    pub loaded: usize,
    pub composites: usize,
    pub other: usize,
    pub in_reach: usize,
    pub decoded: usize,
    pub failed: usize,
    pub stale: usize,
    pub stats: Stats,
    pub tris: Vec<Tri3>,
    /// The composites decoded (for the changed-near check).
    pub pieces: Vec<Piece>,
    /// XY boxes (min x, min y, max x, max y) of composites in reach that failed or went stale: tiles stay there.
    pub fail_boxes: Vec<[f32; 4]>,
    /// Where the first few failed decodes stopped.
    pub fails: Vec<String>,
}

/// A composite in the store: slot, root and its XY box.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Piece {
    pub slot: u32,
    pub root: u64,
    pub lo: [f32; 2],
    pub hi: [f32; 2],
}

impl Piece {
    fn reaches(&self, c: [f32; 2], half: f32) -> bool {
        self.hi[0] >= c[0] - half && self.lo[0] <= c[0] + half && self.hi[1] >= c[1] - half && self.lo[1] <= c[1] + half
    }
}

/// The store changed near `c` since an area was built from `built`: a piece reaching `c +- half` now that the build
/// did not read, or one the build read there that is gone (unloaded, or its slot holds a new root). `now` = `near`.
pub fn changed_near(built: &[Piece], now: &[Piece], c: [f32; 2], half: f32) -> bool {
    let id = |p: &Piece| (p.slot, p.root);
    now.iter().filter(|p| p.reaches(c, half)).any(|p| !built.iter().any(|b| id(b) == id(p)))
        || built.iter().filter(|b| b.reaches(c, half)).any(|b| !now.iter().any(|p| id(p) == id(b)))
}

impl Store {
    pub fn locate() -> Result<Store, String> {
        let image = find_image().ok_or("no 1.0.2.1 image (PE size 0x0B06D000 / timestamp 0x6AF783D4) among the loaded modules")?;
        let module = rd(&Live, image + MODULE_TABLE + TYPE_ZBN * 8, 8).map_err(|_| "module table unreadable")?;
        let s = Store { image, module: u64_at(&module, 0) };
        s.header()?;
        Ok(s)
    }

    /// (slot array, count) after the module checks.
    fn header(&self) -> Result<(u64, usize), String> {
        let h = rd(&Live, self.module, 0x50).map_err(|_| format!("module {:#x} unreadable", self.module))?;
        let vt = u64_at(&h, 0);
        if vt != self.image + VT_MODULE {
            return Err(format!("module {:#x}: vtable {:#x} is not image + {VT_MODULE:#x}", self.module, vt.wrapping_sub(self.image)));
        }
        if &h[0x18..0x25] != b"StaticBounds\0" {
            return Err(format!("module {:#x}: name is not StaticBounds", self.module));
        }
        let (arr, esz, cap, n) = (u64_at(&h, 0x38), u32_at(&h, 0x40), u32_at(&h, 0x44), u32_at(&h, 0x48));
        if esz != 8 || n > cap || cap > 1_000_000 || arr == 0 {
            return Err(format!("module {:#x}: entry size {esz}, count {n}, capacity {cap}, array {arr:#x}", self.module));
        }
        Ok((arr, n as usize))
    }

    /// Composites whose bbox reaches the square `centre +- half` (headers only), with the walk's slot counts.
    fn scan(&self, centre: [f32; 2], half: f32, w: &mut Walk) -> Result<(u64, Vec<Piece>), String> {
        let (arr, n) = self.header()?;
        let slots = rd(&Live, arr, 8 * n).map_err(|_| "slot array unreadable")?;
        w.slots = n;
        let mut out = Vec::new();
        for i in 0..n {
            let p = u64_at(&slots, 8 * i) & !0xF;
            if p == 0 {
                continue;
            }
            w.loaded += 1;
            let Ok(h) = rd(&Live, p, 0x40) else {
                w.failed += 1;
                continue;
            };
            if u64_at(&h, 0) != self.image + VT_BOUND[5].1 || h[0x10] != T_COMPOSITE {
                w.other += 1;
                continue;
            }
            w.composites += 1;
            let (mx, mn) = (vec3_at(&h, 0x20), vec3_at(&h, 0x30));
            let piece = Piece { slot: i as u32, root: p, lo: [mn[0] as f32, mn[1] as f32], hi: [mx[0] as f32, mx[1] as f32] };
            if piece.reaches(centre, half) {
                out.push(piece);
            }
        }
        Ok((arr, out))
    }

    /// The composites reaching `centre +- half` now (no decode).
    pub fn near(&self, centre: [f32; 2], half: f32) -> Result<Vec<Piece>, String> {
        self.scan(centre, half, &mut Walk::default()).map(|(_, p)| p)
    }

    /// Composites whose bbox reaches the square `centre +- half`, decoded (kept children, world triangles).
    pub fn walk(&self, centre: [f32; 2], half: f32) -> Result<Walk, String> {
        let mut w = Walk::default();
        let (arr, reach) = self.scan(centre, half, &mut w)?;
        for piece in reach {
            let (i, p) = (piece.slot as u64, piece.root);
            w.in_reach += 1;
            let failed_box = [piece.lo[0], piece.lo[1], piece.hi[0], piece.hi[1]];
            let mut st = Stats::default();
            let Ok(tris) = decode_root(&Live, Some(self.image), p, &mut st) else {
                w.failed += 1;
                w.fail_boxes.push(failed_box);
                if w.fails.len() < 4 {
                    w.fails.push(format!("slot {i} root {p:#x}: {}", st.fail));
                }
                continue;
            };
            // freed or reused while read: the slot or the root changed
            let again = rd(&Live, arr + 8 * i, 8).ok().map(|b| u64_at(&b, 0) & !0xF);
            let root_vt = rd(&Live, p, 8).ok().map(|b| u64_at(&b, 0));
            if again != Some(p) || root_vt != Some(self.image + VT_BOUND[5].1) {
                w.stale += 1;
                w.fail_boxes.push(failed_box);
                continue;
            }
            w.decoded += 1;
            w.pieces.push(piece);
            // only what reaches the square: a city piece spans far beyond it (a 128 m area read 1M triangles unclipped)
            let (x0, x1, y0, y1) = (centre[0] - half, centre[0] + half, centre[1] - half, centre[1] + half);
            let tris: Vec<[V3; 3]> = tris
                .into_iter()
                .filter(|t| {
                    let (lx, hx) = (t[0][0].min(t[1][0]).min(t[2][0]) as f32, t[0][0].max(t[1][0]).max(t[2][0]) as f32);
                    let (ly, hy) = (t[0][1].min(t[1][1]).min(t[2][1]) as f32, t[0][1].max(t[1][1]).max(t[2][1]) as f32);
                    hx >= x0 && lx <= x1 && hy >= y0 && ly <= y1
                })
                .collect();
            w.stats.child_kept += st.child_kept;
            w.stats.child_dropped += st.child_dropped;
            w.stats.tris += st.tris;
            w.stats.primitives += st.primitives;
            w.stats.bad_index += st.bad_index;
            w.stats.unknown_type += st.unknown_type;
            w.tris.extend(tris.iter().map(|t| t.map(|v| v.map(|c| c as f32))));
        }
        Ok(w)
    }
}

// ---- shadow mode ----

/// `SKATEV_LIVE_STATIC_BOUNDS` (the plugin sets it from vise-skate.ini `[skate] live_static_bounds`).
pub fn mode() -> &'static str {
    match std::env::var("SKATEV_LIVE_STATIC_BOUNDS").as_deref() {
        Ok("shadow") => "shadow",
        Ok("on") => "on",
        Ok("tiles") => "tiles",
        _ => "off",
    }
}

const SHADOW_EVERY: Duration = Duration::from_secs(5);
/// Half-size of the compared square (the host set is built around the same centre).
const SHADOW_HALF: f32 = 64.0;
const GRID: f32 = 2.0;

/// The shadow thread's input: the latest host world the worker received.
pub struct Shadow {
    latest: Arc<Mutex<Option<Arc<crate::world::HostWorld>>>>,
}

impl Shadow {
    /// Started only in shadow mode.
    pub fn start(log: crate::worker::Log) -> Option<Shadow> {
        let mode = mode();
        if mode != "shadow" {
            return None;
        }
        let latest: Arc<Mutex<Option<Arc<crate::world::HostWorld>>>> = Arc::default();
        let input = latest.clone();
        let started = std::thread::Builder::new().name("skatev-live-bounds".into()).spawn(move || {
            // the runtime starts before GTA fills its streaming module table (module 0 at 0.2 s, 2026-12-11): retry
            // each period for a while, the build check first (a wrong build stops at once)
            if find_image().is_none() {
                return log("live static bounds OFF: no 1.0.2.1 image (PE size 0x0B06D000 / timestamp 0x6AF783D4) among the loaded modules");
            }
            let mut tries = 0;
            let store = loop {
                std::thread::sleep(SHADOW_EVERY);
                match Store::locate() {
                    Ok(s) => break s,
                    Err(e) if tries >= 120 => return log(&format!("live static bounds OFF: {e} (after {tries} tries)")),
                    Err(_) => tries += 1,
                }
            };
            log(&format!("live static bounds ({mode}): store at {:#x} (image {:#x}) after {tries} retries; comparing with the host world every {} s", store.module, store.image, SHADOW_EVERY.as_secs()));
            let mut last_gen = u32::MAX;
            loop {
                std::thread::sleep(SHADOW_EVERY);
                let Some(host) = input.lock().unwrap().clone() else { continue };
                let c = [host.center.x, host.center.y];
                let t0 = Instant::now();
                match store.walk(c, SHADOW_HALF) {
                    Ok(w) => {
                        let ms = t0.elapsed().as_secs_f64() * 1000.0;
                        log(&compare(&w, &host, c, SHADOW_HALF, ms, host.generation != last_gen));
                    }
                    Err(e) => return log(&format!("live static bounds OFF: {e}")),
                }
                last_gen = host.generation;
            }
        });
        started.ok().map(|_| Shadow { latest })
    }

    pub fn offer(&self, host: &Option<Arc<crate::world::HostWorld>>) {
        if let Some(h) = host {
            *self.latest.lock().unwrap() = Some(h.clone());
        }
    }
}

// ---- on mode: live pieces + the host world, world-cache tiles only where live has no floor ----

/// How often the on thread checks the store near the skater.
const ON_EVERY: Duration = Duration::from_secs(1);
/// Pieces reaching this far from the skater are watched (streaming further out waits for the next recentre).
pub const NEAR: f32 = 48.0;
/// Half-size of the square live pieces replace the tiles in (beyond it the area keeps the host's tiles).
pub const LIVE_HALF: f32 = 96.0;
/// The store counts as settled once no watched piece vanished for this long (and after start / a teleport).
const STABLE: Duration = Duration::from_secs(5);
/// A jump of the skater larger than this in one check is a teleport.
const TELEPORT: f32 = 200.0;
/// Walk failures in a row that switch the live source off for the session.
const MAX_WALK_FAILS: u32 = 3;
const CELL: f32 = 64.0;
/// A piece loaded, gone or replaced this close to the skater rebuilds at once, whatever the gap (floor under them).
pub const URGENT: f32 = 8.0;

/// Least time between two asked rebuilds (pieces or host set changed; recentres, settles and teleports are not
/// asked here and never wait): `SKATEV_LIVE_REBUILD_GAP_S`, from vise-skate.ini `live_rebuild_gap_s` (0 = no gap,
/// the old ask-after-every-build). 2026-12-11 logs: asks came every 1-2 s, 90% for a few hundred triangles, while a
/// build costs 0.4-1.6 s whatever the change; 5 s caps asked builds at 12 / min.
pub fn rebuild_gap() -> Duration {
    let s = std::env::var("SKATEV_LIVE_REBUILD_GAP_S").ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|s| s.is_finite() && *s >= 0.0).unwrap_or(5.0);
    Duration::from_secs_f32(s.clamp(0.0, 60.0))
}

/// Whether an asked rebuild goes now: the gap since the last ask has passed, or the change is under the skater.
pub fn ask_now(since_last: Option<Duration>, gap: Duration, urgent: bool) -> bool {
    urgent || since_last.is_none_or(|d| d >= gap)
}

fn centroid(t: &Tri3) -> [f32; 2] {
    [(t[0][0] + t[1][0] + t[2][0]) / 3.0, (t[0][1] + t[1][1] + t[2][1]) / 3.0]
}
fn cell_of(p: [f32; 2]) -> (i32, i32) {
    ((p[0] / CELL).floor() as i32, (p[1] / CELL).floor() as i32)
}

/// What a merged build kept.
#[derive(Default, Debug, Clone, PartialEq)]
pub struct Merge {
    pub live: usize,
    /// Host triangles that are not world-cache tiles (rails, walls, ramps, props, bakes, patches): always kept.
    pub host: usize,
    pub tiles_kept: usize,
    pub tiles_dropped: usize,
    /// 64 m cells where tiles stay whole: no live floor there, or a piece reaching it failed to decode.
    pub untrusted: usize,
    /// Cells (sorted) where tiles can matter: untrusted, or a lattice point without live floor. A host push that
    /// changes tiles elsewhere changes nothing in the merged area.
    pub fallback: Vec<(i32, i32)>,
}

/// The merge rule (pure). Every live triangle and every non-tile host triangle is kept. A world-cache tile triangle
/// (`host.tile`) is kept when its 64 m cell is untrusted (no live floor in the cell, or a failed / stale piece reaches
/// it), or when it is floor over a lattice point (GRID m, square `c +- half`; or the point nearest its centroid)
/// where live has no floor. Tile walls and tile floor that live already covers are dropped. Per 2 m point rather than
/// per cell: a single missing piece then costs only its own footprint in tiles, and duplicate floor stays rare.
pub fn merge(live: &[Tri3], fail_boxes: &[[f32; 4]], host: &crate::world::HostWorld, c: [f32; 2], half: f32) -> (Vec<svwc::Tri>, Merge) {
    // Every live floor level per lattice point, not only the top one: a tile floor goes only where live has a floor at
    // its own height (MERGE_DZ), so a ceiling or roof above does not drop the tile floor over a hole in the live floor.
    let levels = floor_levels(live.iter().copied(), c, half);
    let has = |k: usize| !levels[k][0].is_nan();
    let near = |k: usize, z: f32| levels[k].iter().any(|l| (l - z).abs() <= MERGE_DZ);
    let n = (2.0 * half / GRID) as usize;
    let point = |k: usize| [c[0] - half + GRID * (0.5 + (k % n) as f32), c[1] - half + GRID * (0.5 + (k / n) as f32)];
    let mut live_cells = std::collections::BTreeSet::new();
    let mut fallback = std::collections::BTreeSet::new();
    for k in 0..levels.len() {
        if !has(k) {
            fallback.insert(cell_of(point(k)));
        } else {
            live_cells.insert(cell_of(point(k)));
        }
    }
    let failed = |cell: (i32, i32)| {
        let (x0, y0) = (cell.0 as f32 * CELL, cell.1 as f32 * CELL);
        fail_boxes.iter().any(|b| b[2] >= x0 && b[0] <= x0 + CELL && b[3] >= y0 && b[1] <= y0 + CELL)
    };
    let mut m = Merge { live: live.len(), ..Default::default() };
    let mut out: Vec<svwc::Tri> = live.iter().map(|&v| svwc::Tri { v, material: 0 }).collect();
    let mut untrusted = std::collections::BTreeSet::new();
    for (i, t) in host.tris.iter().enumerate() {
        if !host.tile.get(i).copied().unwrap_or(false) {
            m.host += 1;
            out.push(*t);
            continue;
        }
        let cc = cell_of(centroid(&t.v));
        let keep = if !live_cells.contains(&cc) || failed(cc) {
            untrusted.insert(cc);
            true
        } else {
            let mut hole = false;
            let floor = floor_points(&t.v, c, half, |k, z| hole |= !near(k, z));
            match point_at(centroid(&t.v), c, half) {
                // compare at the lattice point itself: the tile's plane height there, not its centroid's (up to 1.4 m
                // away: on banks and bowl walls small tile copies of live floor would be kept)
                Some(k) => floor && (hole || !near(k, plane_z(&t.v, point(k)))),
                None => true, // beyond the lattice: the area's outer edge, keep
            }
        };
        if keep {
            m.tiles_kept += 1;
            out.push(*t);
        } else {
            m.tiles_dropped += 1;
        }
    }
    m.untrusted = untrusted.len();
    fallback.extend(untrusted);
    m.fallback = fallback.into_iter().collect();
    (out, m)
}

/// The height of `t`'s plane over `p` (the centroid's for a vertical triangle: those are not floor anyway).
fn plane_z(t: &Tri3, p: [f32; 2]) -> f32 {
    let (a, b, c) = (t[0], t[1], t[2]);
    let (u, v) = ([b[0] - a[0], b[1] - a[1], b[2] - a[2]], [c[0] - a[0], c[1] - a[1], c[2] - a[2]]);
    let n = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]];
    if n[2].abs() < 1e-6 {
        return (a[2] + b[2] + c[2]) / 3.0;
    }
    a[2] - (n[0] * (p[0] - a[0]) + n[1] * (p[1] - a[1])) / n[2]
}

fn tri_hash(t: &svwc::Tri) -> u64 {
    let mut h = t.material as u64 ^ 0x9E37_79B9_7F4A_7C15;
    for c in t.v.iter().flatten() {
        h = (h ^ ((c * 1000.0).round() as i64 as u64)).wrapping_mul(0xff51_afd7_ed55_8ccd);
        h ^= h >> 29;
    }
    h
}

/// Non-tile host changes (rails, props, ramps) count only this close (XY) to the skater. The host's rails (60 m
/// range) and entity rails are windows that follow the skater, so riding inside one park swapped a few rails at their
/// edges every few seconds: 120 asked park rebuilds in one park ride, none of them near the skater.
/// Tiles are not gated: tile floor where live has none is asked as soon as it is pushed (ahead of the skater); the
/// plugin's sticky tile window keeps it from churning. Tile pieces the plugin's rail clearance cut (material bit 29)
/// are gated here: they change with the rails.
pub const HOST_NEAR: f32 = 24.0;

/// The rebuild reason of a still mover added or removed (asked at once, no gap: the plugin keeps or drops the leaf's
/// dynamic body by the installed build's host generation).
const MOVERS_CHANGED: &str = "still movers changed (bridge-static)";

/// What of a host set a merged area depends on: (non-tile triangles within `HOST_NEAR` of `at`, tile triangles in
/// `cells`, still movers' static copies anywhere), order-independent. Compare the built host's and the current host's
/// signatures at the same `at`. Movers are not distance-gated: the plugin swaps a drawbridge leaf between its dynamic
/// body and this copy and waits for the build (2026-12-11 bridge-static).
pub fn host_sig(host: &crate::world::HostWorld, cells: &[(i32, i32)], at: [f32; 2]) -> (u64, u64, u64) {
    let (mut other, mut tiles, mut movers) = (0u64, 0u64, 0u64);
    for (i, t) in host.tris.iter().enumerate() {
        let near = |k: usize| {
            let (lo, hi) = (t.v.iter().map(|p| p[k]).fold(f32::MAX, f32::min), t.v.iter().map(|p| p[k]).fold(f32::MIN, f32::max));
            (at[k] - at[k].clamp(lo, hi)).abs()
        };
        if host.mover.get(i).copied().unwrap_or(false) {
            movers = movers.wrapping_add(tri_hash(t));
        } else if !host.tile.get(i).copied().unwrap_or(false) {
            if near(0).hypot(near(1)) > HOST_NEAR {
                continue;
            }
            other = other.wrapping_add(tri_hash(t));
        } else if cells.binary_search(&cell_of(centroid(&t.v))).is_ok() {
            // a tile piece cut by the plugin's rail clearance changes whenever the rails do: gated like them
            if host.clipped.get(i).copied().unwrap_or(false) && near(0).hypot(near(1)) > HOST_NEAR {
                continue;
            }
            tiles = tiles.wrapping_add(tri_hash(t));
        }
    }
    (other, tiles, movers)
}

/// live_static_bounds=tiles: world-cache tile triangles the plugin did not cut count only this close (XY)
/// to the skater. Tiles entering the push ahead of the skater are picked up by the recentre (`request_centre_floor`);
/// a tile change here is a tile loaded or capped where they ride.
pub const TILE_NEAR: f32 = 40.0;
/// Tiles mode: tile floor changing this close to the skater rebuilds at once, whatever the gap (a tile loaded under
/// them after a start / teleport, or pushed only as they crossed into its cell; the tiles are the only floor).
pub const TILE_URGENT: f32 = 16.0;

/// `host_sig` for tiles-only areas: (non-tile triangles and cut tile pieces within `HOST_NEAR` of `at`, other tile
/// triangles within `TILE_NEAR`, still movers anywhere, other tile triangles within `TILE_URGENT`).
pub fn host_sig_tiles(host: &crate::world::HostWorld, at: [f32; 2]) -> (u64, u64, u64, u64) {
    let (mut other, mut tiles, mut movers, mut urgent) = (0u64, 0u64, 0u64, 0u64);
    // a loaded tile never changes, so the tile parts are the set of tile cells near the skater (a
    // clearance cut moves triangles out of a tile, which `other` sees within HOST_NEAR, gap-limited like rails)
    for &(cx, cy) in &host.cells {
        let (lo, hi) = ([cx as f32 * CELL, cy as f32 * CELL], [(cx + 1) as f32 * CELL, (cy + 1) as f32 * CELL]);
        let d = (at[0] - at[0].clamp(lo[0], hi[0])).hypot(at[1] - at[1].clamp(lo[1], hi[1]));
        let h = ((cx as u32 as u64) << 32 | cy as u32 as u64).wrapping_mul(0x9E37_79B9_7F4A_7C15) ^ 0xC2B2_AE3D_27D4_EB4F;
        let h = (h ^ (h >> 31)).wrapping_mul(0xff51_afd7_ed55_8ccd);
        if d <= TILE_NEAR {
            tiles = tiles.wrapping_add(h);
            if d <= TILE_URGENT {
                urgent = urgent.wrapping_add(h);
            }
        }
    }
    for (i, t) in host.tris.iter().enumerate() {
        if host.mover.get(i).copied().unwrap_or(false) {
            movers = movers.wrapping_add(tri_hash(t));
            continue;
        }
        let near = |k: usize| {
            let (lo, hi) = (t.v.iter().map(|p| p[k]).fold(f32::MAX, f32::min), t.v.iter().map(|p| p[k]).fold(f32::MIN, f32::max));
            (at[k] - at[k].clamp(lo, hi)).abs()
        };
        let d = near(0).hypot(near(1));
        let tile = host.tile.get(i).copied().unwrap_or(false);
        let cut = host.clipped.get(i).copied().unwrap_or(false);
        if (!tile || cut) && d <= HOST_NEAR {
            other = other.wrapping_add(tri_hash(t));
        }
    }
    (other, tiles, movers, urgent)
}

/// The last merged build: what it read and what of the host set it depends on.
#[derive(Clone, Debug)]
pub struct Built {
    pub pieces: Vec<Piece>,
    pub cells: Vec<(i32, i32)>,
    /// The host set the build merged (its signature is taken near the skater at each check).
    pub host: Arc<crate::world::HostWorld>,
}

#[derive(Default)]
struct OnState {
    store: Option<Store>,
    disabled: bool,
    stable: bool,
    walk_fails: u32,
    target: Option<[f32; 2]>,
    host: Option<Arc<crate::world::HostWorld>>,
    built: Option<Built>,
    /// live_static_bounds=tiles: no store; areas are tiles-only and host pushes are gated by `host_sig_tiles`.
    tiles_only: bool,
    /// Builds recorded so far (a rebuild is asked at most once per build).
    builds: u64,
}

/// `live_static_bounds=on`: the store, its settle state and the last merged build, shared by the worker, the area
/// builder and the `skatev-live-bounds` thread. Any failure switches it off for the session: plain host builds.
pub struct On {
    state: Mutex<OnState>,
    rebuild: std::sync::atomic::AtomicBool,
    log: crate::worker::Log,
}

impl On {
    pub fn start(log: crate::worker::Log) -> Option<Arc<On>> {
        let tiles_only = match mode() {
            "on" => false,
            "tiles" => true,
            _ => return None,
        };
        let on = Arc::new(On { state: Default::default(), rebuild: Default::default(), log });
        on.state.lock().unwrap().tiles_only = tiles_only;
        let me = on.clone();
        let spawned = std::thread::Builder::new().name("skatev-live-bounds".into()).spawn(move || me.run());
        if let Err(e) = spawned {
            on.off(&format!("thread not started: {e}"));
        }
        Some(on)
    }

    fn off(&self, why: &str) {
        let mut s = self.state.lock().unwrap();
        if !s.disabled {
            s.disabled = true;
            s.built = None;
            (self.log)(&format!("live static bounds OFF for this session: {why}; areas use the host world (tiles) only"));
            self.rebuild.store(true, std::sync::atomic::Ordering::Relaxed);
        }
    }

    fn run(self: Arc<Self>) {
        if self.tiles_only() {
            return self.run_tiles();
        }
        if find_image().is_none() {
            return self.off("no 1.0.2.1 image (PE size 0x0B06D000 / timestamp 0x6AF783D4) among the loaded modules");
        }
        let mut tries = 0;
        let store = loop {
            std::thread::sleep(ON_EVERY);
            match Store::locate() {
                Ok(s) => break s,
                Err(e) if tries >= 600 => return self.off(&format!("{e} (after {tries} tries)")),
                Err(_) => tries += 1,
            }
        };
        (self.log)(&format!("live static bounds (on): store at {:#x} (image {:#x}) after {tries} retries; areas merge live pieces over the tiles once it settles", store.module, store.image));
        self.state.lock().unwrap().store = Some(store);
        let mut prev: Vec<Piece> = Vec::new();
        let mut prev_at: Option<[f32; 2]> = None;
        let mut settled_since = Instant::now();
        // (host generation, built host generation) last checked and where the skater was then
        let mut host_checked = ((u32::MAX, u32::MAX), [f32::NAN; 2]);
        let mut asked = u64::MAX;
        let (gap, mut last_ask, mut waited) = (rebuild_gap(), None, 0u32);
        (self.log)(&format!("live static bounds: asked rebuilds at most every {:.1} s, except within {URGENT:.0} m of the skater", gap.as_secs_f32()));
        loop {
            std::thread::sleep(ON_EVERY);
            let (target, host, built, disabled, builds) = {
                let s = self.state.lock().unwrap();
                (s.target, s.host.clone(), s.built.clone(), s.disabled, s.builds)
            };
            if disabled {
                return;
            }
            let Some(t) = target else { continue };
            let now = match store.near(t, NEAR) {
                Ok(v) => v,
                Err(e) => return self.off(&e),
            };
            let jumped = prev_at.is_some_and(|p| (p[0] - t[0]).hypot(p[1] - t[1]) > TELEPORT);
            if jumped || vanished(&prev, &now, t) {
                settled_since = Instant::now();
            }
            prev = now.clone();
            prev_at = Some(t);
            let stable = settled_since.elapsed() >= STABLE;
            let was = std::mem::replace(&mut self.state.lock().unwrap().stable, stable);
            if stable != was {
                (self.log)(&format!(
                    "live static bounds: store {} around ({:.0}, {:.0}) ({} pieces within {NEAR:.0} m){}",
                    if stable { "settled" } else { "changing" },
                    t[0],
                    t[1],
                    now.len(),
                    if stable { "; rebuilding with live pieces" } else { "; areas use the tiles until it settles" }
                ));
                if stable {
                    self.rebuild.store(true, std::sync::atomic::Ordering::Relaxed);
                }
            }
            // one request per build: the next check after it is installed decides again
            let (Some(b), true, false) = (built, stable, asked == builds) else { continue };
            // a host generation counts as checked only once it is asked for or changes nothing (a change that waits
            // for the gap is checked again next time)
            let mut host_seen = None;
            let why = if changed_near(&b.pieces, &now, t, NEAR) {
                Some("pieces near the skater changed")
            } else if let Some(h) = host.filter(|h| (h.generation, b.host.generation) != host_checked.0 || (host_checked.1[0] - t[0]).hypot(host_checked.1[1] - t[1]) > 4.0) {
                host_seen = Some(((h.generation, b.host.generation), t));
                let (sig, was) = (host_sig(&h, &b.cells, t), host_sig(&b.host, &b.cells, t));
                // checked for this spot only: a rail change beyond HOST_NEAR is looked at again once the skater is near it
                if sig == was {
                    host_checked = ((h.generation, b.host.generation), t);
                }
                (sig != was).then_some(if sig.2 != was.2 {
                    MOVERS_CHANGED
                } else if sig.0 != was.0 {
                    "host set changed near the skater (non-tile)"
                } else {
                    "host tiles changed where live has no floor"
                })
            } else {
                None
            };
            let Some(why) = why else { continue };
            // shortcut: only live pieces and still movers bypass the gap; another host change (a rail within HOST_NEAR,
            // tile floor) waits up to it, make that urgent too if falls or missed grinds show up there
            let urgent = why == MOVERS_CHANGED || changed_near(&b.pieces, &now, t, URGENT);
            if !ask_now(last_ask.map(|a: Instant| a.elapsed()), gap, urgent) {
                waited += 1;
                continue;
            }
            asked = builds;
            last_ask = Some(Instant::now());
            if let Some(g) = host_seen {
                host_checked = g;
            }
            (self.log)(&format!(
                "live static bounds: rebuild asked: {why}{} ({waited} checks waited for the {:.1} s gap)",
                if urgent { " (under the skater: no gap)" } else { "" },
                gap.as_secs_f32()
            ));
            waited = 0;
            self.rebuild.store(true, std::sync::atomic::Ordering::Relaxed);
        }
    }

    /// The store, when areas should use it (located, settled, not off).
    pub fn usable(&self) -> Option<Store> {
        let s = self.state.lock().unwrap();
        s.store.filter(|_| s.stable && !s.disabled)
    }

    /// Host pushes rebuild only through this thread's signature check (a merged area is installed and usable; tiles
    /// mode: a tiles-only area is built).
    pub fn gates_host(&self) -> bool {
        let s = self.state.lock().unwrap();
        (s.tiles_only || s.store.is_some() && s.stable) && !s.disabled && s.built.is_some()
    }

    /// Whether live_static_bounds=tiles.
    pub fn tiles_only(&self) -> bool {
        self.state.lock().unwrap().tiles_only
    }

    /// Tiles mode: the gating half of `run` (no store, no pieces): once a second, a host set that changes what the
    /// built area depends on near the skater (`host_sig_tiles`) asks a rebuild, at most every `rebuild_gap` except
    /// still movers (asked at once, as in live mode).
    fn run_tiles(self: Arc<Self>) {
        let mut host_checked = ((u32::MAX, u32::MAX), [f32::NAN; 2]);
        let mut asked = u64::MAX;
        let (gap, mut last_ask, mut waited) = (rebuild_gap(), None, 0u32);
        (self.log)(&format!(
            "static bounds: tiles only (live_static_bounds=tiles): areas are built from the host set; host changes rebuild within {HOST_NEAR:.0} m (tiles {TILE_NEAR:.0} m) of the skater, at most every {:.1} s",
            gap.as_secs_f32()
        ));
        loop {
            std::thread::sleep(ON_EVERY);
            let (target, host, built, disabled, builds) = {
                let s = self.state.lock().unwrap();
                (s.target, s.host.clone(), s.built.clone(), s.disabled, s.builds)
            };
            if disabled {
                return;
            }
            let (Some(t), Some(b), Some(h)) = (target, built, host) else { continue };
            // an asked build that never got recorded (it failed): ask again after 10 s
            if asked == builds && last_ask.is_some_and(|a: Instant| a.elapsed() < Duration::from_secs(10)) {
                continue;
            }
            let key = (h.generation, b.host.generation);
            if key == host_checked.0 && (host_checked.1[0] - t[0]).hypot(host_checked.1[1] - t[1]) <= 4.0 {
                continue;
            }
            let (sig, was) = (host_sig_tiles(&h, t), host_sig_tiles(&b.host, t));
            if sig == was {
                host_checked = (key, t);
                continue;
            }
            let why = if sig.2 != was.2 {
                MOVERS_CHANGED
            } else if sig.3 != was.3 {
                "tiles changed under the skater"
            } else if sig.0 != was.0 {
                "host set changed near the skater (non-tile)"
            } else {
                "tiles changed near the skater"
            };
            // no tile floor under the skater (no tile file, a bad tile, the world cache off): the host's own floor
            // (bakes, ramps, sampler ground) is all there is, so its changes go at once (as live_static_bounds=off)
            let tile_floor = h.cells.contains(&crate::reuse::seed_cell(t[0], t[1]));
            let urgent = why == MOVERS_CHANGED || sig.3 != was.3 || (!tile_floor && sig.0 != was.0);
            if !ask_now(last_ask.map(|a: Instant| a.elapsed()), gap, urgent) {
                waited += 1;
                continue;
            }
            asked = builds;
            last_ask = Some(Instant::now());
            host_checked = (key, t);
            (self.log)(&format!("static bounds (tiles): rebuild asked: {why} ({waited} checks waited for the {:.1} s gap)", gap.as_secs_f32()));
            waited = 0;
            self.rebuild.store(true, std::sync::atomic::Ordering::Relaxed);
        }
    }

    pub fn set_target(&self, t: [f32; 2]) {
        self.state.lock().unwrap().target = Some(t);
    }

    pub fn offer(&self, host: &Option<Arc<crate::world::HostWorld>>) {
        if let Some(h) = host {
            self.state.lock().unwrap().host = Some(h.clone());
        }
    }

    pub fn take_rebuild(&self) -> bool {
        self.rebuild.swap(false, std::sync::atomic::Ordering::Relaxed)
    }

    /// The area builder's report: a merged build (Some) or a plain host build (None).
    pub fn record_build(&self, built: Option<Built>) {
        let mut s = self.state.lock().unwrap();
        s.built = built;
        s.builds += 1;
    }

    /// A walk result: failures in a row switch the source off.
    pub fn walk_result(&self, err: Option<&str>) {
        let fails = {
            let mut s = self.state.lock().unwrap();
            s.walk_fails = if err.is_some() { s.walk_fails + 1 } else { 0 };
            s.walk_fails
        };
        if let Some(e) = err
            && fails >= MAX_WALK_FAILS
        {
            self.off(&format!("{fails} walks failed in a row ({e})"));
        }
    }

    pub fn log(&self, line: &str) {
        (self.log)(line);
    }
}

/// A piece that reached `t +- NEAR` and vanished (unloaded, or its slot holds a new root): the store is churning.
pub fn vanished(prev: &[Piece], now: &[Piece], t: [f32; 2]) -> bool {
    prev.iter().filter(|p| p.reaches(t, NEAR)).any(|p| !now.iter().any(|q| (q.slot, q.root) == (p.slot, p.root)))
}

/// A tile floor matches a live floor level within this (m): the same surface in both sets.
const MERGE_DZ: f32 = 0.5;
/// Floor levels kept per lattice point (more distinct levels over one point are not recorded).
const LEVELS: usize = 6;

/// Per lattice point (of `coverage`), the distinct z levels of the floor triangles over it, NaN-padded (a level within
/// 5 cm of a recorded one is the same).
fn floor_levels(tris: impl Iterator<Item = Tri3>, c: [f32; 2], half: f32) -> Vec<[f32; LEVELS]> {
    let n = (2.0 * half / GRID) as usize;
    let mut lv = vec![[f32::NAN; LEVELS]; n * n];
    for t in tris {
        floor_points(&t, c, half, |k, z| {
            let p = &mut lv[k];
            if p.iter().any(|l| (l - z).abs() <= 0.05) {
                return;
            }
            if let Some(slot) = p.iter_mut().find(|l| l.is_nan()) {
                *slot = z;
            }
        });
    }
    lv
}

/// Floor coverage of a triangle set on a GRID-metre lattice over the square: per point, the top z of the upward
/// facing triangles over it (NaN = none).
fn coverage(tris: impl Iterator<Item = Tri3>, c: [f32; 2], half: f32) -> Vec<f32> {
    let n = (2.0 * half / GRID) as usize;
    let mut top = vec![f32::NAN; n * n];
    for t in tris {
        floor_points(&t, c, half, |k, z| {
            let p = &mut top[k];
            if p.is_nan() || z > *p {
                *p = z;
            }
        });
    }
    top
}

/// Calls `each(index, z)` for the lattice points (of `coverage`) a floor triangle lies over; false when `t` is not
/// floor (walls and steep faces, |normal z| < 0.5).
fn floor_points(t: &Tri3, c: [f32; 2], half: f32, mut each: impl FnMut(usize, f32)) -> bool {
    let n = (2.0 * half / GRID) as usize;
    let (ox, oy) = (c[0] - half + GRID * 0.5, c[1] - half + GRID * 0.5);
    let [a, b, d] = *t;
    let nz = (b[0] - a[0]) * (d[1] - a[1]) - (b[1] - a[1]) * (d[0] - a[0]);
    let len = {
        let u = [b[0] - a[0], b[1] - a[1], b[2] - a[2]];
        let v = [d[0] - a[0], d[1] - a[1], d[2] - a[2]];
        let x = [u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], nz];
        (x[0] * x[0] + x[1] * x[1] + x[2] * x[2]).sqrt()
    };
    if len <= 1e-9 || (nz / len).abs() < 0.5 {
        return false;
    }
    let lo = |k: usize, o: f32| (((a[k].min(b[k]).min(d[k]) - o) / GRID).ceil().max(0.0)) as usize;
    let hi = |k: usize, o: f32| ((a[k].max(b[k]).max(d[k]) - o) / GRID).floor();
    let (hx, hy) = (hi(0, ox), hi(1, oy));
    if hx < 0.0 || hy < 0.0 {
        return true;
    }
    for j in lo(1, oy)..=(hy as usize).min(n - 1) {
        for i in lo(0, ox)..=(hx as usize).min(n - 1) {
            let (px, py) = (ox + i as f32 * GRID, oy + j as f32 * GRID);
            let w0 = ((b[0] - px) * (d[1] - py) - (b[1] - py) * (d[0] - px)) / nz;
            let w1 = ((d[0] - px) * (a[1] - py) - (d[1] - py) * (a[0] - px)) / nz;
            let w2 = 1.0 - w0 - w1;
            if w0 < -1e-5 || w1 < -1e-5 || w2 < -1e-5 {
                continue;
            }
            each(j * n + i, w0 * a[2] + w1 * b[2] + w2 * d[2]);
        }
    }
    true
}

/// The lattice point nearest `p` (None outside the square).
fn point_at(p: [f32; 2], c: [f32; 2], half: f32) -> Option<usize> {
    let n = (2.0 * half / GRID) as usize;
    let i = ((p[0] - (c[0] - half)) / GRID).floor();
    let j = ((p[1] - (c[1] - half)) / GRID).floor();
    (i >= 0.0 && j >= 0.0 && (i as usize) < n && (j as usize) < n).then(|| j as usize * n + i as usize)
}

fn inside(t: &Tri3, c: [f32; 2], half: f32) -> bool {
    let (x, y) = ((t[0][0] + t[1][0] + t[2][0]) / 3.0, (t[0][1] + t[1][1] + t[2][1]) / 3.0);
    (x - c[0]).abs() <= half && (y - c[1]).abs() <= half
}

/// The shadow log line: live store vs host world in the same square.
fn compare(w: &Walk, host: &crate::world::HostWorld, c: [f32; 2], half: f32, ms: f64, new_host: bool) -> String {
    let live: Vec<Tri3> = w.tris.iter().filter(|t| inside(t, c, half)).copied().collect();
    let hostv: Vec<Tri3> = host.tris.iter().map(|t| t.v).filter(|t| inside(t, c, half)).collect();
    let (lc, hc) = (coverage(live.iter().copied(), c, half), coverage(hostv.iter().copied(), c, half));
    let (mut both, mut only_l, mut only_h, mut zdiff) = (0, 0, 0, 0);
    for (l, h) in lc.iter().zip(&hc) {
        match (l.is_nan(), h.is_nan()) {
            (false, false) => {
                both += 1;
                if (l - h).abs() > 0.25 {
                    zdiff += 1;
                }
            }
            (false, true) => only_l += 1,
            (true, false) => only_h += 1,
            _ => {}
        }
    }
    // per 64 m world cell (the world-cache tile grid): live / host triangles by centroid
    let mut cells: std::collections::BTreeMap<(i32, i32), (usize, usize)> = Default::default();
    let key = |t: &Tri3| (((t[0][0] + t[1][0] + t[2][0]) / 3.0 / 64.0).floor() as i32, ((t[0][1] + t[1][1] + t[2][1]) / 3.0 / 64.0).floor() as i32);
    live.iter().for_each(|t| cells.entry(key(t)).or_default().0 += 1);
    hostv.iter().for_each(|t| cells.entry(key(t)).or_default().1 += 1);
    let cells: Vec<String> = cells.iter().map(|((x, y), (l, h))| format!("{x}_{y} {l}/{h}")).collect();
    let pts = lc.len();
    format!(
        "live static bounds shadow around ({:.0}, {:.0}) +-{half:.0} m{}: read {ms:.1} ms; store {} slots, {} loaded, {} composites ({} other), {} in reach: {} decoded, {} failed, {} stale; \
         children {} kept / {} dropped by flags, {} triangles + {} primitives, {} bad indices, {} unknown types | triangles in the square: live {} vs host {} (host set g{} has {}) | \
         floor coverage on a {GRID:.0} m grid ({pts} points): both {both}, live only {only_l}, host only {only_h}, neither {}, top z differs > 0.25 m at {zdiff}; live covers {:.1}% of the host's floor | per 64 m cell live/host: {}",
        c[0],
        c[1],
        if new_host { "" } else { " (same host set)" },
        w.slots,
        w.loaded,
        w.composites,
        w.other,
        w.in_reach,
        w.decoded,
        w.failed,
        w.stale,
        w.stats.child_kept,
        w.stats.child_dropped,
        w.stats.tris,
        w.stats.primitives,
        w.stats.bad_index,
        w.stats.unknown_type,
        live.len(),
        hostv.len(),
        host.generation,
        host.tris.len(),
        pts - both - only_l - only_h,
        if both + only_h > 0 { 100.0 * both as f64 / (both + only_h) as f64 } else { 0.0 },
        cells.join(", ")
    )
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

    const AN: &str = r"C:\Users\Chris\games\GTA6\extracted\_analysis";
    const REF: &str = r"C:\Users\Chris\games\GTA6\extracted\_analysis\engine-decomp\2026-12-11-live-static-bounds";

    /// Decodes extracted .zbn files through the live decoder path (FileMem) and compares with the world-cache
    /// generator's own walk (ref_counts.py output). Skips when the game-derived files are absent.
    fn check(tsv: &str, dir: &str) {
        let Ok(text) = std::fs::read_to_string(Path::new(REF).join(tsv)) else {
            eprintln!("skipped: {tsv} absent");
            return;
        };
        let mut n = 0;
        for line in text.lines().skip(1) {
            let f: Vec<&str> = line.split('\t').collect();
            let bytes = std::fs::read(Path::new(AN).join(dir).join(f[0])).expect("zbn file");
            let mut st = Stats::default();
            let got = decode_root(&FileMem { base: 0x5000_0000, bytes }, None, 0x5000_0000, &mut st);
            if f[1] == "error" {
                continue;
            }
            let tris = got.unwrap_or_else(|_| panic!("{} failed to decode", f[0]));
            let sum: f64 = tris.iter().flatten().flatten().sum();
            assert_eq!(tris.len(), f[1].parse::<usize>().unwrap(), "{} triangles", f[0]);
            assert_eq!((st.child_kept, st.child_dropped), (f[2].parse().unwrap(), f[3].parse().unwrap()), "{} children", f[0]);
            let want: f64 = f[4].parse().unwrap();
            assert!((sum - want).abs() <= 1e-6 * want.abs().max(1.0), "{} coordinate sum {sum} vs {want}", f[0]);
            n += 1;
        }
        assert!(n > 0);
    }

    #[test]
    fn decodes_ss24_files_like_the_world_cache_generator() {
        check("ref_counts_ss24.tsv", r"objrails\zbn\levels.rpf_levels_americas_map_environment_island_01_city_suburbs_south_ss_merged.rpf\levels.rpf\levels\americas\map\environment\island_01\city\suburbs_south\ss_merged.rpf");
    }

    #[test]
    fn decodes_dn11_files_like_the_world_cache_generator() {
        check("ref_counts_dn11.tsv", r"automesh\raw\levels.rpf_levels_americas_map_environment_island_01_city_downtown_north_dn_merged.rpf\levels.rpf\levels\americas\map\environment\island_01\city\downtown_north\dn_merged.rpf");
    }

    #[test]
    fn a_bad_pointer_fails_soft_and_a_vtable_mismatch_is_refused() {
        let mut bytes = vec![0u8; 0x200];
        bytes[0x10] = T_COMPOSITE;
        bytes[0x9A] = 1;
        bytes[0x70..0x78].copy_from_slice(&0xDEAD_0000u64.to_le_bytes()); // child array outside the block
        let m = FileMem { base: 0x5000_0000, bytes };
        assert!(decode_root(&m, None, 0x5000_0000, &mut Stats::default()).is_err());
        let mut st = Stats::default();
        assert!(decode_root(&m, Some(0x1_4000_0000), 0x5000_0000, &mut st).is_err());
        assert_eq!(st.bad_vtable, 1);
    }

    fn quad(x0: f32, y0: f32, x1: f32, y1: f32, z: f32) -> [Tri3; 2] {
        [[[x0, y0, z], [x1, y0, z], [x1, y1, z]], [[x0, y0, z], [x1, y1, z], [x0, y1, z]]]
    }
    fn host(tiles: &[Tri3], other: &[Tri3]) -> crate::world::HostWorld {
        let tris: Vec<svwc::Tri> = tiles.iter().chain(other).map(|&v| svwc::Tri { v, material: 0 }).collect();
        let tile = (0..tris.len()).map(|i| i < tiles.len()).collect();
        crate::world::HostWorld { center: Default::default(), generation: 1, tris, tile, mover: Vec::new(), clipped: Vec::new(), cells: Vec::new() }
    }

    #[test]
    fn merge_keeps_tiles_only_where_live_has_no_floor() {
        // live floor over x 0..64 of cell (0, 0); tiles cover the whole cell in 8 m quads; a wall tile; a rail
        let live: Vec<Tri3> = quad(0.0, 0.0, 64.0, 64.0, 1.0).to_vec();
        let mut tiles = Vec::new();
        for i in 0..16 {
            for j in 0..8 {
                tiles.extend(quad(i as f32 * 8.0, j as f32 * 8.0, i as f32 * 8.0 + 8.0, j as f32 * 8.0 + 8.0, 1.0));
            }
        }
        tiles.push([[10.0, 10.0, 0.0], [12.0, 10.0, 0.0], [10.0, 10.0, 3.0]]); // tile wall inside live floor
        let rail: Tri3 = [[5.0, 5.0, 1.5], [6.0, 5.0, 1.5], [5.0, 5.1, 1.6]];
        let h = host(&tiles, &[rail]);
        let (out, m) = merge(&live, &[], &h, [64.0, 32.0], 80.0);
        // cell (0,0) is covered by live: its 128 tile tris + the wall go; cell (1,0) has no live floor: its 128 stay
        assert_eq!((m.live, m.host, m.tiles_kept, m.tiles_dropped), (2, 1, 128, 129), "{m:?}");
        assert_eq!(out.len(), 2 + 1 + 128);
        assert!(m.fallback.contains(&(1, 0)) && !m.fallback.contains(&(0, 0)));
        // a failed piece reaching cell (0, 0): its tiles stay whole
        let (_, m) = merge(&live, &[[10.0, 10.0, 20.0, 20.0]], &h, [64.0, 32.0], 80.0);
        assert_eq!((m.tiles_kept, m.untrusted), (257, 2), "{m:?}");
        assert!(m.fallback.contains(&(0, 0)));
        // a hole in live floor: the tile quads over it stay, the rest of the cell goes
        let holed: Vec<Tri3> = [quad(0.0, 0.0, 32.0, 64.0, 1.0), quad(40.0, 0.0, 64.0, 64.0, 1.0)].concat();
        let (_, m) = merge(&holed, &[], &h, [64.0, 32.0], 80.0);
        assert_eq!(m.tiles_kept, 128 + 16, "{m:?}"); // cell (1, 0) + the 8 quads (16 tris) over x 32..40
    }

    #[test]
    fn tiles_signature_gates_by_distance() {
        // live_static_bounds=tiles: the tile parts are the tile cells near the skater (TILE_NEAR, urgent
        // within TILE_URGENT); rails / cut tile pieces count within HOST_NEAR
        let with_cells = |mut h: crate::world::HostWorld, cells: &[(i32, i32)]| {
            h.cells = cells.to_vec();
            h
        };
        let base = || host(&quad(0.0, 0.0, 8.0, 8.0, 1.0), &quad(100.0, 0.0, 108.0, 8.0, 2.0));
        let a = with_cells(base(), &[(0, 0)]);
        let next = with_cells(base(), &[(0, 0), (1, 0)]); // cell (1, 0) (x 64..128) arrives
        assert_ne!(host_sig_tiles(&a, [40.0, 4.0]), host_sig_tiles(&next, [40.0, 4.0])); // 24 m from it: within TILE_NEAR
        assert_eq!(host_sig_tiles(&a, [40.0, 4.0]).3, host_sig_tiles(&next, [40.0, 4.0]).3); // not urgent yet
        assert_ne!(host_sig_tiles(&a, [50.0, 4.0]).3, host_sig_tiles(&next, [50.0, 4.0]).3); // 14 m: urgent
        assert_eq!(host_sig_tiles(&a, [-30.0, 4.0]), host_sig_tiles(&next, [-30.0, 4.0])); // 94 m: the recentre takes it
        // a tile triangle's content never counts (loaded tiles do not change); a rail does, within HOST_NEAR
        let moved_tile = with_cells(host(&quad(0.0, 0.0, 8.0, 8.0, 1.5), &quad(100.0, 0.0, 108.0, 8.0, 2.0)), &[(0, 0)]);
        assert_eq!(host_sig_tiles(&a, [4.0, 4.0]), host_sig_tiles(&moved_tile, [4.0, 4.0]));
        let moved_rail = with_cells(host(&quad(0.0, 0.0, 8.0, 8.0, 1.0), &quad(100.0, 0.0, 108.0, 8.0, 2.5)), &[(0, 0)]);
        assert_ne!(host_sig_tiles(&a, [90.0, 4.0]), host_sig_tiles(&moved_rail, [90.0, 4.0]));
        assert_eq!(host_sig_tiles(&a, [70.0, 4.0]), host_sig_tiles(&moved_rail, [70.0, 4.0])); // 30 m: past HOST_NEAR
        // cut tile pieces count like rails (HOST_NEAR), never as urgent tile floor
        let (mut was_cut, mut cut) = (a.clone(), moved_tile.clone());
        was_cut.clipped = vec![true, true, false, false];
        cut.clipped = vec![true, true, false, false];
        assert_eq!(host_sig_tiles(&was_cut, [35.0, 4.0]), host_sig_tiles(&cut, [35.0, 4.0]));
        assert_ne!(host_sig_tiles(&was_cut, [4.0, 4.0]), host_sig_tiles(&cut, [4.0, 4.0]));
        assert_eq!(host_sig_tiles(&was_cut, [4.0, 4.0]).3, host_sig_tiles(&cut, [4.0, 4.0]).3);
        let mut reordered = a.clone();
        reordered.tris.reverse();
        reordered.tile.reverse();
        assert_eq!(host_sig_tiles(&a, [4.0, 4.0]), host_sig_tiles(&reordered, [4.0, 4.0]));
    }

    #[test]
    fn host_signature_ignores_tiles_outside_fallback_cells() {
        let a = host(&quad(0.0, 0.0, 8.0, 8.0, 1.0), &quad(100.0, 0.0, 108.0, 8.0, 2.0));
        let moved_tile = host(&quad(0.0, 0.0, 8.0, 8.0, 1.5), &quad(100.0, 0.0, 108.0, 8.0, 2.0));
        let moved_rail = host(&quad(0.0, 0.0, 8.0, 8.0, 1.0), &quad(100.0, 0.0, 108.0, 8.0, 2.5));
        let (at_tile, at_rail) = ([4.0, 4.0], [90.0, 4.0]);
        assert_eq!(host_sig(&a, &[], at_tile), host_sig(&moved_tile, &[], at_tile)); // tile change where live covers: no rebuild
        assert_ne!(host_sig(&a, &[(0, 0)], at_tile), host_sig(&moved_tile, &[(0, 0)], at_tile)); // in a fallback cell: rebuild
        assert_ne!(host_sig(&a, &[], at_rail), host_sig(&moved_rail, &[], at_rail)); // a non-tile change near (10 m): rebuild
        // beyond HOST_NEAR of the skater: a rail change does not count (the window edge of the host's rails), tile
        // floor in a fallback cell does (asked ahead of the skater)
        assert_eq!(host_sig(&a, &[(0, 0)], [60.0, 4.0]), host_sig(&moved_rail, &[(0, 0)], [60.0, 4.0]));
        assert_ne!(host_sig(&a, &[(0, 0)], [60.0, 4.0]), host_sig(&moved_tile, &[(0, 0)], [60.0, 4.0]));
        // a rail the host dropped (out of its range) counts only near the skater
        let no_rail = host(&quad(0.0, 0.0, 8.0, 8.0, 1.0), &[]);
        assert_eq!(host_sig(&a, &[], at_tile), host_sig(&no_rail, &[], at_tile));
        assert_ne!(host_sig(&a, &[], at_rail), host_sig(&no_rail, &[], at_rail));
        // a tile piece the plugin's rail clearance cut (material bit 29) changes with the rails: in a fallback cell it
        // counts only within HOST_NEAR like them
        let (mut was_cut, mut cut) = (a.clone(), moved_tile.clone());
        was_cut.clipped = vec![true, true, false, false];
        cut.clipped = vec![true, true, false, false];
        assert_eq!(host_sig(&was_cut, &[(0, 0)], [60.0, 4.0]), host_sig(&cut, &[(0, 0)], [60.0, 4.0]));
        assert_ne!(host_sig(&was_cut, &[(0, 0)], at_tile), host_sig(&cut, &[(0, 0)], at_tile));
        let mut reordered = a.clone();
        reordered.tris.reverse();
        reordered.tile.reverse();
        assert_eq!(host_sig(&a, &[(0, 0)], at_tile), host_sig(&reordered, &[(0, 0)], at_tile));
        // a still mover's static copy (bridge-static) counts at any distance, in its own bucket, added or removed
        let mut leaf = a.clone();
        leaf.tris.extend(quad(200.0, 0.0, 208.0, 8.0, 6.5).map(|v| svwc::Tri { v, material: 0 }));
        leaf.tile.extend([false; 2]);
        leaf.mover = (0..leaf.tris.len()).map(|i| i >= a.tris.len()).collect();
        let (s, w) = (host_sig(&leaf, &[], at_tile), host_sig(&a, &[], at_tile));
        assert!(s.2 != w.2 && (s.0, s.1) == (w.0, w.1), "{s:?} {w:?}");
        assert_ne!(host_sig(&a, &[], at_rail).2, host_sig(&leaf, &[], at_rail).2);
    }

    #[test]
    fn change_detection_sees_new_gone_and_replaced_pieces_near_the_skater_only() {
        let p = |slot, root, x: f32| Piece { slot, root, lo: [x, 0.0], hi: [x + 50.0, 50.0] };
        let built = vec![p(1, 0x1000, 0.0), p(2, 0x2000, 500.0)];
        assert!(!changed_near(&built, &[p(1, 0x1000, 0.0)], [10.0, 10.0], NEAR)); // far piece gone: not near
        assert!(changed_near(&built, &[], [10.0, 10.0], NEAR)); // near piece gone
        assert!(changed_near(&built, &[p(1, 0x9000, 0.0)], [10.0, 10.0], NEAR)); // slot holds a new root
        assert!(changed_near(&built, &[p(1, 0x1000, 0.0), p(3, 0x3000, 20.0)], [10.0, 10.0], NEAR)); // new piece
        assert!(vanished(&[p(1, 0x1000, 0.0)], &[], [10.0, 10.0]));
        assert!(!vanished(&[p(2, 0x2000, 500.0)], &[], [10.0, 10.0]));
    }

    #[test]
    fn asked_rebuilds_wait_for_the_gap_unless_the_change_is_under_the_skater() {
        let gap = Duration::from_secs(5);
        assert!(ask_now(None, gap, false)); // first ask
        assert!(!ask_now(Some(Duration::from_secs(2)), gap, false));
        assert!(ask_now(Some(Duration::from_secs(5)), gap, false));
        assert!(ask_now(Some(Duration::ZERO), gap, true));
        assert!(ask_now(Some(Duration::ZERO), Duration::ZERO, false)); // gap 0 = the old behaviour
        // a piece 30 m off changes the area (near) but is not urgent; one under the skater is
        let p = |slot, root, x: f32| Piece { slot, root, lo: [x, 0.0], hi: [x + 10.0, 10.0] };
        let built = vec![p(1, 0x1000, 0.0)];
        let far = [p(1, 0x1000, 0.0), p(2, 0x2000, 40.0)];
        assert!(changed_near(&built, &far, [5.0, 5.0], NEAR) && !changed_near(&built, &far, [5.0, 5.0], URGENT));
        assert!(changed_near(&built, &[p(1, 0x9000, 0.0)], [5.0, 5.0], URGENT));
    }

    #[test]
    fn merge_keeps_tile_floor_under_a_ceiling_where_live_floor_is_missing() {
        // a live ceiling at 8 m and a roof at 10 m over the whole cell are not floor: the tile floor at 1 m stays over a
        // hole in the live floor
        let mut live: Vec<Tri3> = [quad(0.0, 0.0, 32.0, 64.0, 1.0), quad(40.0, 0.0, 64.0, 64.0, 1.0)].concat();
        let ceiling: Vec<Tri3> = quad(0.0, 0.0, 64.0, 64.0, 8.0).iter().map(|t| [t[0], t[2], t[1]]).collect(); // faces down
        live.extend(ceiling);
        live.extend(quad(0.0, 0.0, 64.0, 64.0, 10.0)); // roof, faces up
        let mut tiles = Vec::new();
        for i in 0..8 {
            for j in 0..8 {
                tiles.extend(quad(i as f32 * 8.0, j as f32 * 8.0, i as f32 * 8.0 + 8.0, j as f32 * 8.0 + 8.0, 1.0));
            }
        }
        let h = host(&tiles, &[]);
        let (_, m) = merge(&live, &[], &h, [32.0, 32.0], 48.0);
        assert_eq!(m.tiles_kept, 16, "{m:?}"); // the 8 quads over x 32..40, as without the ceiling
        // a tile floor 3 m under the live floor (a lower level the live store lacks) stays too
        let low: Vec<Tri3> = quad(8.0, 8.0, 16.0, 16.0, -2.0).to_vec();
        let h = host(&low, &[]);
        let (_, m) = merge(&live, &[], &h, [32.0, 32.0], 48.0);
        assert_eq!(m.tiles_kept, 2, "{m:?}");
        // the same floor in both (within MERGE_DZ): the tile goes
        let same: Vec<Tri3> = quad(8.0, 8.0, 16.0, 16.0, 1.2).to_vec();
        let h = host(&same, &[]);
        let (_, m) = merge(&live, &[], &h, [32.0, 32.0], 48.0);
        assert_eq!((m.tiles_kept, m.tiles_dropped), (0, 2), "{m:?}");
    }

    #[test]
    fn merge_drops_small_tile_copies_on_a_slope() {
        // a tile triangle smaller than the 2 m lattice, on a 40 degree bank the live store has too, goes: its centroid's
        // height against the live floor at the nearest lattice point (up to 1.4 m away, so up to 1.2 m lower or higher
        // on that slope) would keep it, and surfaces would double up on banks and bowl walls
        let z = |x: f32| x * 40f32.to_radians().tan();
        let bank = |x0: f32, y0: f32, x1: f32, y1: f32| -> [Tri3; 2] {
            [[[x0, y0, z(x0)], [x1, y0, z(x1)], [x1, y1, z(x1)]], [[x0, y0, z(x0)], [x1, y1, z(x1)], [x0, y1, z(x0)]]]
        };
        let live: Vec<Tri3> = bank(0.0, 0.0, 64.0, 64.0).to_vec();
        // small tile pieces of the same bank, away from lattice points (cells 2 m, points at odd metres)
        let mut tiles = Vec::new();
        for i in 0..10 {
            // centred on even x / y: halfway between lattice points (odd metres), the farthest a centroid gets
            let x = 10.0 + i as f32 * 2.0 - 0.4;
            tiles.extend(bank(x, 19.6, x + 0.8, 20.4));
        }
        let h = host(&tiles, &[]);
        let (_, m) = merge(&live, &[], &h, [32.0, 32.0], 48.0);
        assert_eq!((m.tiles_kept, m.tiles_dropped), (0, 20), "{m:?}");
    }

    #[test]
    fn coverage_marks_floor_points_and_skips_walls() {
        let floor: Tri3 = [[-10.0, -10.0, 1.0], [10.0, -10.0, 1.0], [-10.0, 10.0, 1.0]];
        let wall: Tri3 = [[0.0, 0.0, 0.0], [5.0, 0.0, 0.0], [0.0, 0.0, 5.0]];
        let top = coverage([floor, wall].into_iter(), [0.0, 0.0], 8.0);
        let hit = top.iter().filter(|z| !z.is_nan()).count();
        assert!(hit > 20 && hit < 64, "{hit}");
        assert!(top.iter().filter(|z| !z.is_nan()).all(|&z| (z - 1.0).abs() < 1e-5));
    }
}
