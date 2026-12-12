// Added by xdyujx for GTA VI (vise-skate), 2026-12-11: live stats counters (optional export sv_get_stats).
//! Counters the host reads once a second for its stats record (tools/debug-view). Atomics only: the step thread,
//! the build threads and the host's tick never wait on each other for these. One set per process, like VERBOSE_LOG.

use std::sync::OnceLock;
use std::sync::atomic::{AtomicU64, Ordering::Relaxed};
use std::time::{Duration, Instant};

pub const LOG_START_NS: usize = 0; // the runtime log's clock zero, on EPOCH
pub const STEPS: usize = 1;
pub const STEP_NS: usize = 2;
pub const STEP_MAX_NS: usize = 3; // since the last sv_get_stats
pub const INSTALLS: usize = 4;
pub const INSTALL_NS: usize = 5;
pub const INSTALL_MAX_NS: usize = 6; // since the last sv_get_stats
pub const BUILDS: usize = 7;
pub const BUILD_NS: usize = 8;
pub const BUILD_LAST_NS: usize = 9;
pub const WALK_LAST_NS: usize = 10;
pub const AREA_TRIS: usize = 11;
pub const STREAM_TRIS: usize = 12;
pub const STREAM_RAILS: usize = 13;
pub const LIVE_PIECES: usize = 14;
pub const LIVE_FAILED: usize = 15;
pub const LIVE_STALE: usize = 16;
pub const LIVE_TRIS: usize = 17;
pub const HOST_TRIS: usize = 18;
pub const TILE_TRIS: usize = 19;
pub const HOST_GEN: usize = 20;
pub const HOST_WORLD_TRIS: usize = 21;
pub const INSTALLED_HOST_GEN: usize = 22; // 2026-12-11 bridge-static: export sv_installed_host_generation, not in SvStats
const N: usize = 23;

static C: [AtomicU64; N] = [const { AtomicU64::new(0) }; N];
static EPOCH: OnceLock<Instant> = OnceLock::new();

fn now_ns() -> u64 {
    EPOCH.get_or_init(Instant::now).elapsed().as_nanos() as u64
}

pub fn set(i: usize, v: u64) {
    C[i].store(v, Relaxed);
}

pub fn get(i: usize) -> u64 {
    C[i].load(Relaxed)
}

/// A new runtime log starts its clock now (`file_logger`).
pub fn log_started() {
    set(LOG_START_NS, now_ns());
}

/// One timed event: count, total and the max since the last read.
fn timed(n: usize, total: usize, max: usize, d: Duration) {
    let ns = d.as_nanos() as u64;
    C[n].fetch_add(1, Relaxed);
    C[total].fetch_add(ns, Relaxed);
    C[max].fetch_max(ns, Relaxed);
}

pub fn step(d: Duration) {
    timed(STEPS, STEP_NS, STEP_MAX_NS, d);
}

pub fn install(d: Duration, tris: usize, rails: usize) {
    timed(INSTALLS, INSTALL_NS, INSTALL_MAX_NS, d);
    set(STREAM_TRIS, tris as u64);
    set(STREAM_RAILS, rails as u64);
}

/// One area build (read + build) of `tris` triangles.
pub fn build(d: Duration, tris: usize) {
    let ns = d.as_nanos() as u64;
    C[BUILDS].fetch_add(1, Relaxed);
    C[BUILD_NS].fetch_add(ns, Relaxed);
    set(BUILD_LAST_NS, ns);
    set(AREA_TRIS, tris as u64);
}

/// Mirrors `SvStats` in skatev_runtime.h (144 bytes).
#[repr(C)]
#[derive(Clone, Copy, Default, Debug)]
pub struct SvStats {
    pub size: u32,
    pub _pad: u32,
    pub log_time_s: f64,
    pub steps: u64,
    pub step_ms_total: f64,
    pub step_ms_max: f64,
    pub installs: u64,
    pub install_ms_total: f64,
    pub install_ms_max: f64,
    pub builds: u64,
    pub build_ms_total: f64,
    pub build_ms_last: f64,
    pub walk_ms_last: f64,
    pub area_tris: u32,
    pub stream_tris: u32,
    pub stream_rails: u32,
    pub live_pieces: u32,
    pub live_failed: u32,
    pub live_stale: u32,
    pub live_tris: u32,
    pub host_tris: u32,
    pub tile_tris: u32,
    pub host_gen: u32,
    pub host_world_tris: u32,
    pub _pad2: u32,
}

/// The counters now; the two maxima restart.
pub fn read() -> SvStats {
    let g = |i: usize| C[i].load(Relaxed);
    let ms = |ns: u64| ns as f64 / 1e6;
    SvStats {
        size: size_of::<SvStats>() as u32,
        _pad: 0,
        log_time_s: now_ns().saturating_sub(g(LOG_START_NS)) as f64 / 1e9,
        steps: g(STEPS),
        step_ms_total: ms(g(STEP_NS)),
        step_ms_max: ms(C[STEP_MAX_NS].swap(0, Relaxed)),
        installs: g(INSTALLS),
        install_ms_total: ms(g(INSTALL_NS)),
        install_ms_max: ms(C[INSTALL_MAX_NS].swap(0, Relaxed)),
        builds: g(BUILDS),
        build_ms_total: ms(g(BUILD_NS)),
        build_ms_last: ms(g(BUILD_LAST_NS)),
        walk_ms_last: ms(g(WALK_LAST_NS)),
        area_tris: g(AREA_TRIS) as u32,
        stream_tris: g(STREAM_TRIS) as u32,
        stream_rails: g(STREAM_RAILS) as u32,
        live_pieces: g(LIVE_PIECES) as u32,
        live_failed: g(LIVE_FAILED) as u32,
        live_stale: g(LIVE_STALE) as u32,
        live_tris: g(LIVE_TRIS) as u32,
        host_tris: g(HOST_TRIS) as u32,
        tile_tris: g(TILE_TRIS) as u32,
        host_gen: g(HOST_GEN) as u32,
        host_world_tris: g(HOST_WORLD_TRIS) as u32,
        _pad2: 0,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn layout_and_counters() {
        assert_eq!(size_of::<SvStats>(), 144); // header static_assert
        let a = read();
        step(Duration::from_millis(2));
        step(Duration::from_millis(5));
        install(Duration::from_millis(1), 100, 7);
        build(Duration::from_millis(30), 100);
        let b = read();
        assert_eq!(b.steps - a.steps, 2);
        assert!((b.step_ms_total - a.step_ms_total - 7.0).abs() < 1e-6);
        assert!((b.step_ms_max - 5.0).abs() < 1e-6);
        assert_eq!((b.stream_tris, b.stream_rails, b.area_tris), (100, 7, 100));
        assert!((b.build_ms_last - 30.0).abs() < 1e-6);
        assert_eq!(read().step_ms_max, 0.0); // the max restarts on a read
    }
}
