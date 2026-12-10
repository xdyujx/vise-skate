// vise-skate: second-pass skatable edges (2026-12-09 automesh; off by default, ini edges=0). PORT.md section 43;
// design and offline validation: code/brain/world/skate/notes/2026-12-09-automesh-pass2.md. Pure part:
// edges_core.{hpp,cpp}.
//
// The first pass (world_fine's 0.5 m lattice, world_walls' rays) finds raised features but not their exact top edges:
// the lattice steps over a 20 cm barrier top or spikes onto it, the chord between a top sample and a ground sample is
// a ramp, not a lip, and the walls' top strips sit where the column probe landed. This pass:
//   1. on every new fine lattice, flags candidates (cheap, no natives): long narrow raised features with a flat-ish
//      top 0.2..1.3 m over the ground beyond a sharp drop, near the skater or ahead of him (edges_core::find_candidates);
//      lattice points already refined (cache per lattice point, edges_cache_s) and baked cells are skipped;
//   2. refines candidates nearest / ahead first with dense vertical ground probes across the edge (transects every
//      edges_along m, bisected to ~1 cm), extending past the candidate's ends while the edge continues, within
//      edges_probes_per_tick probes and edges_tick_us per tick;
//   3. keeps the features (ridge: both long edges measured, ledge: the drop side) and hands them to world_rails as
//      kind 5 "edge" rails: a top strip at the measured height, its long edge(s) a lip the runtime accepts (never at the
//      base). Features a known rail (park table, map prebake, props, custom, entity) or a wall top strip already
//      covers are not emitted (counted as duplicates).
// Collision view: push kind 20, deep orange (thick). Stats line every second while it works (edges_log=1).
//
// Natives (tick only): GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD 0x9CE61954D5D63565 (as world_walls / world_fine).
// Default off (ini edges=0). Log prefix "[skate] edges:".
#pragma once

#include <vise.hpp>

#include <cstdint>
#include <string>

namespace edges {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);

bool enabled();  // ini edges

// Tick. `active` = world collision on (as rails / walls); (sx, sy, sz) = the skater (or the ped on foot), (vx, vy) =
// his plan velocity (the "ahead" filter). `paused`: a bake runs (no probes). Returns true when the emitted edge set
// changed (world_rails has it; a host-world push is due).
bool tick(bool active, bool paused, float sx, float sy, float sz, float vx, float vy);

void log_stats(const char* why);

}  // namespace edges
