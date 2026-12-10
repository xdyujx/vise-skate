// vise-skate: walls and other vertical static surfaces for the runtime's host world (2026-12-08, 0.4.0-exp).
// See code/brain/world/skate/PORT.md section 13 (0.6.0 classes: section 15); the layer order of the host world:
// code/brain/world/skate/COLLISION.md section 2.
//
// The ground sampler (plugin_entry.cpp) gives the runtime a heightfield only: no walls. Here, horizontal LOS rays
// (SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE, map flag 1 = static map only, + GET_SHAPE_TEST_RESULT)
// are cast on rings around the player at a few heights above the ground (knee / waist / head), a budget per tick.
// Hits with a mostly horizontal normal become "columns" in a world cell cache (0.5 m cells x 8 normal octants), each
// refined by two ground probes (ground in front of the face, the obstacle's top just behind it). Neighbouring columns
// on the same surface are joined into vertical quads (bottom = local ground - 0.3 m, top = obstacle top, or ground +
// walls_tall when the head ray hit); isolated columns get a 0.5 m wide quad. The quads are added to the heightfield
// triangles in the same sv_set_host_world push (plugin_entry.cpp push_host_world), at most every walls_push_ms.
//
// 0.6.0 (2026-12-08, PORT.md section 15): every column's top is probed; its class comes from the obstacle height H
// above its own front ground: H <= walls_step_max = step (stair riser / curb: no wall, world_fine.cpp models it),
// top found = low wall (top strip walls_top_depth deep when H <= walls_ledge_max: a grindable convex edge), no top =
// tall (ground + walls_tall). Hits with |normal z| > walls_max_normal_z (0.3) are ramps left to the heightfield.
//
// Natives only from the tick (walls::tick). Everything is logged with the prefix "[skate] walls:".
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include <cstdint>
#include <string>
#include <vector>

namespace walls {

// Plugin entry (no natives): reads the ini keys world_walls / walls_*.
void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// Master switch (menu toggle "World: ..."; the callback only stores an atomic). The ini world_walls=0 keeps the
// walls off whatever the toggle says.
void set_enabled(bool on);
bool enabled();     // toggle && ini
bool configured();  // ini world_walls

// Tick. `ped`: the player ped (ignored by the rays). `active`: cast rays now (runtime live and skating, or
// auto-sampling while walking). Returns true when the wall set changed and a push is due (rate-limited).
bool tick(const vise::NativeHandle& ped, bool active);

// Appends the current wall triangles (none while disabled). Rebuilds the quads if the cache changed.
// 0.8.0: `kinds` (optional) gets one byte per triangle: 0 wall quad, 1 top strip. Columns in baked cells are left out.
void append(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds = nullptr);

// ---- 0.8.0 (2026-12-08, PORT.md section 21) ----
void set_rays(bool on);  // A/B: pause the live rays (cached walls stay); menu (atomic)
bool rays();
void invalidate();       // the baked-cell set changed: rebuild + push
// Bake: a full sweep (directions x heights, walls_range) from each origin (ground points), `rays_per_tick` a tick,
// no eviction meanwhile. bake_take() builds the quads of every column (baked cells included) and returns those whose
// centroid lies in [x0, x1) x [y0, y1).
void bake_begin(const std::vector<vise::Vec3>& origins, int rays_per_tick);
bool bake_done();
float bake_progress();
void bake_take(float x0, float y0, float x1, float y1, std::vector<SvHostTri>& out, std::vector<uint8_t>& kinds,
               uint32_t& columns);
void bake_cancel();

// plugin_entry reports each sv_set_host_world push (for the per-second log).
void note_push(uint32_t total_tris, uint32_t wall_tris, uint32_t queued);

// Menu "World stats (logged)".
void log_stats(const char* why);

// 2026-12-09 automesh: share of the points (x, y, z triples) near a capped low wall column (a top strip: a lip the
// runtime finds): face point within plan_m, top within dz_m. No natives.
float cap_share(const std::vector<float>& xyz, float plan_m, float dz_m);

}  // namespace walls
