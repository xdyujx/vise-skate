// vise-skate: live stats record (2026-12-11). One JSON line a second in plugins\skate\skate-stats.jsonl for
// tools/debug-view (the file restarts at plugin load and at 16 MB). The tick only fills a plain struct from counters
// it already keeps and hands it over once a second; formatting and file writes happen on the writer thread.
#pragma once

#include <skatev_runtime.h>

#include <cstdint>
#include <string>

namespace stats {

struct Rec {
    double t = 0;  // seconds since the plugin loaded
    bool riding = false;
    // the tick, this second (perf.cpp's window)
    uint32_t ticks = 0, skip = 0, dup = 0;  // skip / dup: ticks after 2+ / 0 game frames (riding only)
    double frame_avg_ms = 0, frame_max_ms = 0, gap_avg_ms = 0, gap_max_ms = 0, tick_avg_us = 0, tick_max_us = 0;
    // host world pushes: this second's counts, and the last one sent
    uint32_t push_sent = 0, push_same = 0, push_deferred = 0;
    uint32_t push_gen = 0, push_tris = 0, push_hf = 0, push_fine = 0, push_baked = 0, push_walls = 0, push_rails = 0;
    const char* push_why = "";  // a string literal
    // the runtime (sv_get_stats): now and one second ago
    bool have_sk = false;
    SvStats sk{}, sk_prev{};
    // rails (world_rails.cpp's 1 s block)
    bool have_rails = false;
    uint32_t r_in_range = 0, r_total = 0, r_emitted = 0, r_tris = 0;
    // cars / peds / props / movers (world_dynamic.cpp's 1 s block)
    bool have_dyn = false;
    uint32_t d_scans = 0, d_veh = 0, d_peds = 0, d_tracked = 0, d_listed = 0, d_oscans = 0, d_ofail = 0, d_mreads = 0,
             d_mlost = 0;
    double d_bodies = 0, d_props = 0, d_us_avg = 0, d_us_max = 0;
    // 2026-12-11 bnd_props_all: candidates scanned / refused (cover) / loaded / unloaded this second, avg extra bodies
    // and triangles per tick, prop scan time this second (us)
    bool pa_on = false;
    uint32_t pa_seen = 0, pa_excluded = 0, pa_refused = 0, pa_new = 0, pa_dropped = 0;
    double pa_bodies = 0, pa_tris = 0, pa_scan_us = 0;
    double stats_us = 0;  // what filling this record cost the tick
};

std::string to_json(const Rec& r);  // one line, no newline

bool init(const std::wstring& path);  // opens the file (truncated), starts the writer; false: stats off
Rec& cur();                           // tick thread: the record being filled
void submit();                        // tick thread, once a second: cur() goes to the writer and starts again
unsigned long write_error();          // tick thread: the first failed write's error code, once; else 0
void shutdown();

}  // namespace stats
