// vise-skate: fine local heightfield around the skater (2026-12-08, 0.6.0-exp). See code/brain/world/skate/PORT.md
// section 15.
//
// The coarse sampler (plugin_entry.cpp, 96 m at 1.5 m) misses step profiles, skips every cell whose corners differ by
// more than 2 m (steep ramps, quarter pipes: holes the skater falls through) and probes from player z + 6 m (upper
// floors, stairwell flights and decks above get picked). This grid covers +-fine_half (12 m) at fine_step (0.5 m) on a
// world-aligned lattice around the player:
//   - Probes go outward ring by ring from the player; each starts fine_probe_up (2.5 m) above its inward neighbour's
//     ground (plus the rise the two inward samples show, so ramps are followed up), so the surface found is the one
//     continuous with where the skater is, not the highest one.
//   - Samples are cached by lattice point (+ the start height used): a recentre (fine_recentre m) re-probes only the
//     new rows.
//   - Cells: flat -> 2 triangles; two flat levels with a clean gap (curb, single step, low ledge) -> a terrace: the
//     edge crossings are found by bisection probes (fine_refine probes per edge), then a flat top, a vertical riser
//     and a flat bottom are built (marching squares), so the top edge is a convex 90 degree corner the runtime's rail
//     finder can turn into a grind lip. A crossing whose midpoint is neither level is a slope (driveway, bank): smooth.
//     Steps whose neighbours keep rising (stairs) stay smooth (stairs read as a ramp, as Skate's own stair collision).
//     Anything else up to fine_max_cell_dz (2.5 m per 0.5 m: ~74 deg on the diagonal) stays a smooth, steep cell.
// The finished mesh replaces the coarse triangles it covers in each push (push_host_world).
// 0.7.1 (2026-12-08): only successful probes are cached (0.7.0 cached failures too: probes made while collision was
// still streaming after a teleport failed, were reused by every later pass and left a hole under the skater); a
// failed probe is retried from the coarse heightfield's ground + fine_probe_up; passes with failed cells near the
// centre are re-run (1, 2, 4, 8 s); the reference ground is the ped's probe only when it is not below the coarse
// surface (a falling skater's feet never set the start heights).
//
// Natives only from the tick. Log prefix "[skate] fine:".
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include <cstdint>
#include <string>
#include <vector>

namespace fine {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);

void set_enabled(bool on);
bool enabled();

// 0.7.1 (2026-12-08, PORT.md section 19): the coarse heightfield's ground under (x, y) (the last finished coarse
// sample; false where it has none). Used as the reference for probe starts (never a falling / sunk skater's feet) and
// as the retry start of a failed fine probe. Set by plugin_entry before the first tick.
using CoarseGroundFn = bool (*)(float x, float y, float& z);
void set_coarse_lookup(CoarseGroundFn fn);

// Tick. `ped` = the player. `active` = runtime live and skating (or auto-sampling). `freeze` = do not recentre (the
// fall guard says the skater is falling / below the world, or a teleport is still waiting for collision: keep the
// last good mesh). Returns true when a new mesh is ready and a push is due (rate-limited by fine_push_ms).
bool tick(const vise::NativeHandle& ped, bool active, bool freeze);

// 0.7.1: start a pass centred on (x, y) with `ground` as the reference ground (the fall guard's safe spot), at the
// next tick, whatever the phase and the freeze flag.
void force_pass(float x, float y, float ground);

// 0.7.1: true while a pass is running or forced and not built yet.
bool busy();

// The square the published mesh covers (world x/y); false when there is none.
bool square(float& x0, float& y0, float& x1, float& y1);

// Copies `coarse` into `out` without the coarse triangles the published fine mesh really covers; returns how many
// were left out. 0.7.1: a coarse triangle is dropped only when every fine cell its bounding box touches produced
// triangles (failed / too steep fine cells keep the coarse surface: 0.7.0 dropped everything inside the square and
// left a hole under the skater when the fine probes failed). Without a mesh: copies everything.
uint32_t filter_coarse(const std::vector<SvHostTri>& coarse, std::vector<SvHostTri>& out);

// 0.7.1: the published fine cell under (x, y) produced triangles; `z` = its ground there. False outside / uncovered.
bool covered_at(float x, float y, float& z);

// Appends the published mesh.
void append(std::vector<SvHostTri>& out);

// Ground under (x, y) from the published grid (bilinear on the lattice); false outside / unknown.
bool ground_at(float x, float y, float& z);

void log_stats(const char* why);

// 2026-12-09 automesh: the published lattice (world_edges). published_gen() changes on every publish (0: none);
// published_lattice copies it: (2R + 1)^2 heights (NaN unknown), row (j + R), column (i + R), world point
// ((cix + i) * step, (ciy + j) * step). No natives.
uint32_t published_gen();
bool published_lattice(int& cix, int& ciy, int& R, float& step, std::vector<float>& z);

}  // namespace fine
