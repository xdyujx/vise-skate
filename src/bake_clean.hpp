// vise-skate: baked cell cleanup (0.8.5-exp, 2026-12-08). See code/brain/world/skate/PORT.md section 27.
//
// 1. Bake time (drop_bad): before a layer (bake_tool finish_save) or an area bake's cells (world_bake bake_save) are
//    saved, triangles with a non-finite vertex, an edge under 1 mm, an area under 1 mm^2 (the rule of plugin_entry's
//    drop_degenerate) or a needle shape (min angle < 0.5 deg AND smallest altitude < bake_clean_needle_mm, 5 mm: a
//    64 x 0.5 m merged rectangle has 0.45 deg corners but 0.5 m altitudes and is kept) are dropped. Counts are logged.
// 2. File cleanup (worker thread, file IO only, no natives, no game memory): for a user cell file bake\<cx>_<cy>.bin
//    (v1 / v2; never bake\prebake\, never _backup / _cleared):
//    - weld vertices within 1 mm (across the base and every layer of the file),
//    - drop the bad triangles above,
//    - drop exact and near duplicates (the same 3 vertices within 2 mm, any order), keeping the copy in the
//      higher-priority list (layers by detail, then bake time, then file order; the base last),
//    - drop a triangle that a higher-priority layer both covers (its coverage grid) and reproduces coplanar (a
//      non-vertical triangle of that layer contains its centroid in plan, normals within 2 deg, all 3 vertices within
//      2 mm of that triangle's plane): at load merge_cell hides it anyway, so the pushed set is unchanged.
//    - Coplanar run merging: NOT done (world_bake merge_flat and bake_tool's rectangle merge already merge at bake time;
//      a post-hoc merge across layer pieces would need T-junction repair at the piece borders).
//    The file is backed up to bake\_backup\<cell>.<yyyymmdd-hhmmss>.bin first (last 3 kept per cell), written through a
//    .tmp and replaced only if the file did not change meanwhile; then the cell is reloaded (tick). A stamp in the
//    header's plugin string (plugin[14] = 'C', plugin[15] = cleaner version) marks the file as cleaned; world_bake's own
//    save zero-fills those bytes, so a cell rewritten by a bake is cleaned again. v1 readers ignore the bytes.
//    Runs: menu "Clean up baked cells (all)" / "(here)" (Skate: bake), automatically on the cells a bake wrote, and on
//    load when the stamp is older (ini bake_clean_on_load=1).
// Log prefix "[skate] bake: clean". Worker log lines are queued and written by the tick.
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include <cstdint>
#include <string>
#include <vector>

namespace bake_clean {

void init(const vise_host_api_v1* host, const std::wstring& ini_path, const std::wstring& skate_dir);
void shutdown();  // plugin unload: stops the worker (no natives)

struct DropCounts {
    uint32_t nonfinite = 0, edge = 0, area = 0, needle = 0;
    uint32_t total() const { return nonfinite + edge + area + needle; }
};
// Removes bad triangles in place (kinds kept in step when given). Any thread.
uint32_t drop_bad(std::vector<SvHostTri>& tris, std::vector<uint8_t>* kinds, DropCounts& c);
std::string counts_text(const DropCounts& c);

// Tick (script thread): queue a user cell for cleaning (after a bake wrote it).
void queue_cell(int cx, int cy, const char* why);
// Tick: world_bake loaded a user cell file; cleaned when its stamp is older than the cleaner (bake_clean_on_load=1).
void note_loaded(int cx, int cy);

// Menu callbacks (atomics only).
void VISE_CALL menu_clean_all(void* user);
void VISE_CALL menu_clean_here(void* user);

// Tick: drains the worker's log, turns menu requests into jobs (here = cells within `radius` of (px, py)), reloads
// cleaned cells (bake::reload_cell).
void tick(float px, float py, float radius);

}  // namespace bake_clean
