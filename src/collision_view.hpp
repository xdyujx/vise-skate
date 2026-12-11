// vise-skate: collision view selection + projection (0.8.5-exp, 2026-12-08). See code/brain/world/skate/PORT.md
// section 27. Colours per push kind (incl. 9 object prims, 10 ramps, 17-19 map rails, 20 pass-2 edges) and the
// layer each kind belongs to: code/brain/world/skate/COLLISION.md section 6.
//
// Why (0.8.4 causes, PORT.md 27): the tick copied the composed set only on a push whose hash changed and only with
// "Show Skate collision" on (aim select / bake views had no triangles); it took the first debug_view_max_tris (3000)
// triangles within 15 m of the PLAYER in list order (heightfield rows south -> north, then fine, baked, walls, rails
// last), so rails and baked layers never made the budget and, with a close camera, the picked rows were mostly behind
// it; the projection (~0.9 ms a run) ran on the script thread; a segment with an end beyond 50 half-heights was
// dropped whole.
//
// Now:
// - push_host_world hands every composed set whose hash differs from the view's copy (sent or "same") to
//   publish_tris while the view is on; turning the view on asks for a compose (want_compose) so it never waits for the
//   world to change.
// - The tick publishes the camera (GET_FINAL_RENDERED_CAM_COORD / _ROT(2) / _FOV), the player position and the small
//   tool / rail / box / clearance line sets at debug_view_hz; it never selects or projects triangles.
// - The overlay thread (no natives) selects per layer, nearest first by plan distance to the triangle's bounds (not the
//   centroid): baked (kinds 5, 8, 13, 14, 15) and auto-generated (0, 1, 2, 3, 7) each have their own budget within
//   debug_view_radius; rails (4, 11) are always drawn within debug_view_rail_radius (cap 20000). The selection is
//   redone when the set, a toggle or the player (> 1 m) changes. Projection: near-plane clip in camera space, then a
//   2D clip to a guard rectangle (nothing dropped for being long).
// Toggles (menu atomics): baked, auto-generated, rails, rail clearance volumes, cars/peds boxes. All on by default.
#pragma once

#include "hud_overlay.hpp"

#include <vise.hpp>

#include <skatev_runtime.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace cview {

// 2026-12-09 debuglegend: kStatic = static object triangles (push kinds 9 object prims, 10 placed ramps; were in kAuto),
// kDynObj = props sent as dynamic bodies (world_dynamic kind 2; kDyn = cars / peds only). Values kept (menu user data).
// 2026-12-09 (user): kSkater / kBoard = the runtime's own collision primitives (sv_get_collision_shapes), off by default.
enum Layer : uint8_t {
    kBaked = 0, kAuto = 1, kRails = 2, kClear = 3, kDyn = 4, kTool = 5, kStatic = 6, kDynObj = 7, kSkater = 8,
    kBoard = 9, kGtaPed = 10, kLayerCount = 11  // kGtaPed: 2026-12-10 (user) the GTA ped's own collision (approximate)
};
// 2026-12-09 debuglegend: one legend colour per Debug row (hud_overlay kViewRgb index). With debug_view_legend_colours=1
// (default) the view draws every layer in its legend colour: world (baked + auto) light blue, rails pink, static
// objects amber, dynamic objects green, cars / NPCs red; 0 = the old per-kind palette (COLLISION.md section 6).
constexpr uint8_t kColWorld = 21, kColRails = 4, kColStatic = 19, kColDynObj = 20, kColDyn = 6;
constexpr uint8_t kColAuto = 17;  // 2026-12-09 (user): auto-generated collision deep orange, apart from the world
constexpr uint8_t kColSkater = 7, kColBoard = 3;  // 2026-12-09 (user): skater white, board yellow (existing palette)
uint8_t legend_colour(int layer);  // kViewRgb index (world = kBaked / kAuto); 0xFF = none (tools)
bool legend_colours();

void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// Menu callbacks (atomics only). user = Layer index.
void VISE_CALL menu_layer_toggle(void* user, int32_t on);
bool layer_on(int layer);
const char* layer_label(int layer);
const char* layer_desc(int layer);

// ---- tick (script thread) ----
void set_active(bool on);                 // the view is shown (any reason)
bool active();
bool want_tris(uint64_t hash);            // active and the view's copy differs from this composed set
void publish_tris(const std::vector<SvHostTri>& tris, const std::vector<uint8_t>& kinds, uint64_t hash);
bool want_compose();                      // the view is active and has no triangles yet (ask push_host_world once)
void compose_asked();
bool has_tris();                          // the view holds a composed set

struct Line {
    float a[3], b[3];
    uint8_t col, wide, layer;
};
struct FrameIn {
    float cam[3] = {}, rot[3] = {}, fov = 0;  // rot radians (order 2), fov radians (vertical)
    float player[3] = {};
};
// Hands over the camera, the world lines (swapped) and screen-space segments (swapped).
void publish_frame(const FrameIn& f, std::vector<Line>& lines, std::vector<hud_overlay::ViewSeg>& screen);
int refresh_ms();

// ---- overlay thread (no natives) ----
// Rebuilds `out` when a new frame came; gen / ms = the frame's generation / publish time (0 = none yet).
void thread_build(std::vector<hud_overlay::ViewSeg>& out, uint64_t& gen, unsigned long long& ms);

struct Stats {
    uint32_t sel[4] = {};       // selected triangles: baked, auto, rails, static objects (2026-12-09 debuglegend)
    uint32_t in_range[4] = {};  // triangles within range per layer before the budget
    uint32_t total = 0, lines = 0, segs = 0, behind = 0, clipped = 0;
    uint64_t builds = 0, selects = 0;
    double build_us = 0, build_us_max = 0, select_us = 0;  // summed since the last call (thread)
    double publish_us = 0, frame_us = 0;                    // summed since the last call (tick)
    uint64_t publishes = 0, frames = 0;
    size_t snap_tris = 0;
};
void stats(Stats& out);  // resets the sums
std::string legend();    // the colour legend for the log

// 2026-12-10 (user): Debug "Show directions" (last row): arrows at the player for the GTA ped heading and the Skate
// directions the animation and the aim use; plugin_entry's view_tick draws them and logs the values once a second.
inline std::atomic<bool> g_dirs{false};
}  // namespace cview
