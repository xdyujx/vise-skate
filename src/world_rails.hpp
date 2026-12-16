// vise-skate: grind rails for the runtime's host world (2026-12-08). See code/brain/world/skate/PORT.md section 18
// (table v2: 22; clearance / custom: 24; map rails: 36; entity rails: 35b; object rails: 41; pass-2 edges, push
// kind 20: 43). Rail sources, push kinds (4, 11, 17-20) and the SKRL / custom.json formats:
// code/brain/world/skate/COLLISION.md sections 2 and 3.
//
// Why: the runtime finds rails only as lips of up-facing triangles with a clean drop on both sides (rails.rs). Our
// host world (coarse heightfield + fine 0.5 m grid + wall quads) never contains a 5 cm bar: GET_GROUND_Z lattices step
// over it (or spike onto it), and the horizontal wall rays turn its posts and bars into 5 m "tall" wall panels (the
// top probe behind a thin bar finds the ground below, so the column had no top).
//
// What: the ss_24 skate park's rails come from a table generated from the park's own drawables
// (tools/gen/gen_skate_park_rails.py -> park_rails.bin, read at startup by skate_data.cpp: top line + width per rail). Each rail near the
// player is emitted as a thin box (rails_box_width wide, rails_box_depth deep, metal material) whose top edge is the
// rail's top: a convex lip with a clean drop on both sides that rails.rs accepts.
// Live checks (natives, from the tick): once per rail in range, a few downward LOS probes across its top line say
// whether GTA's collision has the rail there (logged: the table is the VISUAL mesh).
// Helpers for world_walls / world_fine (no natives): skip wall columns on a rail's bars / posts, and re-probe fine
// lattice samples that landed on a rail top.
//
// 0.8.1 (PORT.md section 22): table v2 (lip pairs, tubes, static props), live props scan, alignment verdict, runtime
// check of every emitted rail against the composed host world, "Rails: log nearest 5", "Rails: dump host world".
//
// 0.8.2 (2026-12-08, PORT.md section 24):
// - Clearance: before the rails are appended, every other triangle (heightfield, fine, walls, top strips, baked base and
//   layers, High crest ridges, marker tile) is clipped against each emitted rail's acceptance volume (the runtime's lip
//   zone: 5 cm outside each edge down to 7.6 cm, and the burial zone: 0.46 m above the top, 10 cm either side of each
//   edge). Exact convex subtraction (Sutherland-Hodgman against 6 planes per rail segment), pieces re-fanned.
//   One-sided profiles (ledge edge, coping) keep the flush surface on the closed side.
// - The runtime check runs off the hot path: push_host_world hands over a snapshot of the triangles near rails
//   (before and after clearance); the tick checks it in slices (rails_audit_budget_us) and only when the emitted set
//   or the near-rail triangles changed.
// - Custom rails: plugins\skate\rails\custom.json (polylines / Catmull-Rom splines, profile, optional model frame),
//   hot-reloaded (mtime polled every 2 s), emitted like table rails as a mitred strip (kind 11 in the push, chartreuse
//   in the collision view); validated per rail (length, max bend, slope). In-game editor page "Skate: rails editor".
// - High bakes skip crest ridges that duplicate a known rail (covers_ridge).
//
// 2026-12-09 map rails (PORT.md section 36): pre-baked rail cells for the whole map (code/tools/re/
// gen_skate_map_rails.py: capsule / cylinder / thin-box rails from the static collision + rail-named prop placements),
// plugins/skate/rails/prebake/<cx>_<cy>.bin (64 m cells). A worker thread reads the cells within
// rails_prebake_radius; the tick swaps them into the rail list (kind 1 tube / 2 prop), where they follow the table
// rails' path (range, verify, clearance, runtime check); the nearest rails_prebake_max in range are kept. Push kinds
// 17 / 18 / 19 (geometry / named prop / both) for the collision view.
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <array>  // 2026-12-09 rail-editor
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace rails {

// Plugin entry (no natives): ini world_rails / rails_*; logs the config and the table; reads custom.json.
void init(const vise_host_api_v1* host, const std::wstring& ini_path);

void set_enabled(bool on);  // the "World" menu toggle (atomic only)

// 2026-12-13 rail layer: with the runtime's sv_set_host_rails the rails go to it as their own set: the host world push
// then has no clearance pass, no strips and no rail signature (clear_async / clear_sync_wanted false, append nothing).
void set_layer(bool on);
bool layer_on();
// The emitted rails as the runtime's rail layer (strips; clearance volumes when rails_clearance is on). Returns the
// content hash (never 0); empty when rails are off.
// 2026-12-13: bumped whenever the emitted rails are rebuilt (layer() content can only change with it).
uint32_t version();
uint64_t layer(std::vector<SvHostTri>& strips, std::vector<SvRailVol>& vols);
bool enabled();             // toggle && ini world_rails

// Tick. `active`: runtime live and skating / auto-sampling (the same gate as walls). Also: custom.json polling, the
// rails editor's requests (aim + snap probes), the budgeted runtime check.
// Returns true when the emitted rail set changed and a host-world push is due.
bool tick(const vise::NativeHandle& ped, bool active, HMODULE rt_mod, void* rt);

// 0.8.2: clips every triangle of `all` (kinds in step) out of the emitted rails' acceptance volumes; call it after
// everything but the rails is composed. Returns the number of triangles that intruded. No natives.
uint32_t clear_volumes(std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds);

// 2026-12-09 clearfast (rail_clearance.hpp): the same pass off the script thread. clear_async(): ini rails_clear_async
// and there is something to clear (else call clear_volumes). clear_submit() moves the composed set (kinds in step) to
// the job thread (`all` / `kinds` come back empty); clear_poll() (each tick) returns 0 while it runs, 1 when the
// clipped set is back in `all` / `kinds` (`hits` = triangles that intruded), -1 when the rails changed meanwhile (the
// result was dropped, `all` is empty: compose and push again). clear_busy(): a set is out. One job at a time.
bool clear_async();
bool clear_busy();
// 2026-12-12 perf: `pre` runs on the job thread on the handed-over set before the pass, `post` on the result after it
// (the host world push inserts the world-cache tiles in `pre` and drops degenerate triangles / sets material bits in
// `post`, all off the script thread). Without rails to clear (!clear_async()) the job still runs: the hooks only, the
// set passes through unclipped, as clear_volumes() would leave it. clear_sync_wanted(): there are rails to clear but
// rails_clear_async=0: the caller runs clear_volumes() itself.
using ClearHook = std::function<void(std::vector<SvHostTri>&, std::vector<uint8_t>&)>;
bool clear_sync_wanted();
void clear_submit(std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds, ClearHook pre = {}, ClearHook post = {});
int clear_poll(std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds, uint32_t& hits);
// 2026-12-12 perf: hash of what append() would add now (strips, kinds, rail version); `count` = its triangles. The
// host world push signature includes it: same inputs, same set, nothing to compose again.
uint64_t tail_sig(size_t* count);

// Appends the rail strips in range (none while disabled); kinds: 4 table / prop rails, 11 custom rails, 2026-12-09:
// 17 / 18 / 19 map rails (geometry / named prop / both).
void append(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds);

// world_walls: true when a wall hit at (x, y, z) belongs to a known rail (its bar or a post under it).
bool owns_wall_hit(float x, float y, float z);

// world_fine / world_walls ground probes: true when a ground hit at (x, y, z) is a known rail's top; `below` is a
// start height just under the rail to re-probe from.
bool on_rail_top(float x, float y, float z, float& below);

// Counters the helpers' callers report (for the per-second line).
void note_wall_skip();
void note_reprobe(bool landed_lower);

void log_stats(const char* why);

// The composed host world right before it is sent (push_host_world): takes the near-rail snapshot for the runtime
// check (run later in tick(), budgeted) and writes plugins\skate\hostworld_<n>.bin when a dump was requested.
void audit_push(const std::vector<SvHostTri>& all, const std::vector<uint8_t>& kinds);

// 0.8.2 High bakes: true when a known rail (table, prop or custom) covers the crest segment a-b within
// rails_bake_dedupe_m / _deg; `src`, `dz`, `dplan` describe it. No natives.
bool covers_ridge(const float a[3], const float b[3], std::string* src, float* dz, float* dplan);

// Collision view (tick): custom rails (colour 11), the editor's draft points + spline preview (12), the last snap (10).
using Line3 = std::function<void(const float a[3], const float b[3], uint8_t col)>;
void view_lines(const Line3& line, float px, float py);
bool wants_view();  // a draft is being edited
// 0.8.5 (PORT.md section 27): the emitted rails' clearance volumes (colour 16) within `radius` of (px, py). Tick only.
void view_volumes(const Line3& line, float px, float py, float radius);

// Debug menu rows (atomics only; the tick acts).
void VISE_CALL menu_log_nearest(void* user);
void VISE_CALL menu_dump(void* user);
void VISE_CALL menu_props_toggle(void* user, int32_t on);
bool props_scan_enabled();

// 2026-12-09 entity bounds: grind lips derived from exact entity templates (entity_bounds.cpp, world_dynamic.cpp):
// car roof / hood edges and divider tops of cars and props that stand still, in world space. The set replaces the
// previous one (matched by key); rails are kind 3 ("live prop"), src "entity:<src>", emitted without the open-side
// probes (the template already says the lip drops away on both sides). Tick only; no natives.
struct EntityRail {
    float a[3], b[3];
    float width;
    uint64_t key;
    std::string src;
};
void set_entity_rails(const std::vector<EntityRail>& rails);
// end 2026-12-09 entity bounds

// 2026-12-09 rail-editor: user-authored rails per world object (object_rails.cpp, code/tools/skate-rail-editor):
// polylines in world space with their profile; the set replaces the previous one (matched by key). Rails are kind 3,
// src "object:<src>", emitted without the open-side probes (the user drew them; lips carry their open side from the
// editor). Tick only; no natives.
struct ObjectRail {
    std::vector<std::array<float, 3>> pts;
    float width = 0.05f;
    uint8_t profile = 0;    // 0 tube (rail), 1 ledge edge (lip)
    uint8_t open_side = 3;  // bit 0 left open, bit 1 right open (left = (-dy, dx) of the travel a -> b)
    uint64_t key = 0;
    std::string src;
};
void set_object_rails(const std::vector<ObjectRail>& rails);
// end 2026-12-09 rail-editor

// 2026-12-09 automesh: second-pass skatable edges (world_edges.cpp): measured top strips of raised features (ridge:
// both long edges open; ledge: the drop side only). Rail kind 5 "edge", push kind 20 (collision view: orange).
// The set replaces the previous one (matched by key); emitted without a verify pass (the refine probes measured it),
// within rails_range like every rail, through the clearance and the runtime check. Edges never own wall hits, never
// re-probe fine samples and never suppress bake ridges (their faces and tops are real geometry). Tick only.
struct EdgeRail {
    struct Pt {
        float x, y, z;
    };
    std::vector<Pt> pts;  // top centre line, >= 2 points
    float width = 0.3f;   // strip width
    float depth = 0.15f;  // strip side depth
    uint8_t open = 3;     // bit 0 left (of the line direction) drops, bit 1 right
    uint32_t material = 0;
    uint64_t key = 0;
    std::string src;
};
void set_edge_rails(const std::vector<EdgeRail>& rails);
// Share of the points (x, y, z triples) within plan_m (+ the rail's half width) and dz_m of a known non-edge rail
// (table, prop, custom, map, entity; loaded, whatever its range); `src` = the first such rail. No natives.
float coverage(const std::vector<float>& xyz, float plan_m, float dz_m, std::string* src = nullptr);
// end 2026-12-09 automesh

// 0.8.2 rails editor page ("Skate: rails editor"), registered by plugin_entry in this order.
struct EditorRow {
    const char* label;
    const char* desc;
    bool toggle;
    bool on;
};
int editor_row_count();
EditorRow editor_row(int i);
void VISE_CALL menu_editor_action(void* user);            // user = row index
void VISE_CALL menu_editor_toggle(void* user, int32_t on);  // user = row index

}  // namespace rails
