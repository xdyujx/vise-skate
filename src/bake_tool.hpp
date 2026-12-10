// vise-skate: versatile bake tooling (2026-12-08, PORT.md section 23). Built on world_bake.cpp's cell files.
//
// - Aim select (toggle): a LOS ray from the final rendered camera through the screen centre (map + objects, the player
//   ignored) every 100 ms; the hit point, normal and hit entity (DOES_ENTITY_EXIST, GET_ENTITY_TYPE, GET_ENTITY_MODEL,
//   GET_MODEL_DIMENSIONS, GET_ENTITY_COORDS / _HEADING) give the planned region: an object's rotated bounds + 0.5 m, or
//   a box of "Bake size" around a map hit. Drawn in the collision view (crosshair, hit, region box).
// - Layer bakes (aimed object / area, Low / Medium / High; marks): a dense top-down LOS grid inside the region (+1 m
//   margin), edge refinement (bisection of every cell edge whose two samples are on different surfaces, so the step
//   edge sits where the surface really ends; flat top, vertical riser, flat bottom per cell = a sharp convex edge),
//   horizontal rays between lattice neighbours for walls the top-down grid cannot see (started inside a building, thin
//   posts), a thin-feature pass for aimed tops (horizontal sweeps at the aimed height; rail crests found with 1 cm
//   top-down probes, emitted as ridges whose sides drop 10 cm within 3 cm), and on High probes along the normal of
//   steep cells (bowls, quarter pipes). Probes are spread over ticks (bake_tick_ms of ray time a tick), progress on the
//   bake panel and in the log, cancellable. The result goes to world_bake as a detail layer (file format v2).
// - Area bake at Medium = the 0.8.0 pipeline (walls sweep + fine passes) at the cycled radius; Low / High area bakes are
//   layer bakes over the square (High refused above bake_max_samples).
// - Marks: plugins\skate\bake\marks.json (region, detail, model, time); "Bake all marks" runs them one by one.
//
// Natives only from tick(). Menu callbacks only set atomics. Log prefix "[skate] bake:".
#pragma once

#include <vise.hpp>

#include "hud_overlay.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bake_tool {

void init(const vise_host_api_v1* host, const std::wstring& ini_path, const std::wstring& skate_dir);

// Tick (script thread). Returns true when baked cells changed (a host world push is due).
bool tick(const vise::NativeHandle& ped, float px, float py, float pz, bool skating);
bool busy();        // a layer bake runs
bool wants_view();  // aim select on, a bake runs, or a fresh preview: the collision view should draw

// Collision view (tick): world-space lines (col = hud_overlay view colour 8/9/10) and screen-space crosshair.
using Line3 = std::function<void(const float a[3], const float b[3], uint8_t col)>;
void view_lines(const Line3& line, float px, float py);
void view_screen(std::vector<hud_overlay::ViewSeg>& segs);

// ---- menu rows (Skate: debug), registered by plugin_entry in this order (0.8.2: without the detail / size / radius
// cycles, which moved to the radio pages below) ----
struct RowInfo {
    const char* label;
    const char* desc;
    bool toggle;
    bool on;
};
int row_count();
RowInfo row(int i);
void VISE_CALL menu_action(void* user);            // user = row index
void VISE_CALL menu_toggle(void* user, int32_t on);  // user = row index
using SetItemTextFn = vise_status_t(VISE_CALL*)(uint64_t item, const char* label, const char* description);
void set_row_item(int i, uint64_t item, SetItemTextFn fn);

// ---- 0.8.2 (2026-12-08, PORT.md section 24): radio pages for detail / size / radius ----
// Upstream vise-menu (ext ABI 1.0) cannot relabel a row, so the 0.8.x cycling rows looked stuck. Each value is now a
// toggle on its own page ("Skate: bake detail" / "Skate: bake size" / "Skate: bake radius"); the tick keeps exactly
// one toggle of a group on through set_toggle_state (the on toggle shows the current value).
constexpr int kRadioGroups = 3;
const char* radio_page_id(int group);
const char* radio_page_title(int group);
const char* radio_page_desc(int group);
struct RadioInfo {
    int group;
    const char* label;
    const char* desc;
    bool on;
};
int radio_count();
RadioInfo radio(int i);
void VISE_CALL menu_radio(void* user, int32_t on);  // user = radio index
using SetToggleFn = vise_status_t(VISE_CALL*)(uint64_t item, int32_t on);
void set_radio_item(int i, uint64_t item, SetToggleFn fn);

// 0.8.2: the camera-centre aim (as "Aim select"), for the rails editor: hit point, surface normal, camera forward.
// Tick only (natives).
bool aim_point(const vise::NativeHandle& ped, float hit[3], float normal[3], float fw[3]);

}  // namespace bake_tool

namespace bake_tool {
// 2026-12-10 (user): Debug "Mark aimed object" on static map geometry: adds a map-area mark (current size and detail)
// around `hit` to plugins\skate\bake\marks.json, as "Mark aimed region". Tick only. Returns the mark id (0 = not added).
int add_map_mark(const float hit[3], const float normal[3], const char* note);
}  // namespace bake_tool
