// vise-skate: user-authored grind rails and extra collision per world object (2026-12-09 rail-editor).
// See code/brain/world/skate/PORT.md section 41 and code/brain/world/skate/notes/2026-12-09-rail-editor.md; file
// formats (review.json, object_rails.json): code/brain/world/skate/COLLISION.md 3.6 / 3.7; the editor:
// code/tools/skate-rail-editor/README.md.
//
// Loop: in game, the skate menu row "Mark for rail review" -> the tick casts the camera ray (sync LOS probe, material
// result), reads the hit entity's model key + pose when there is one, and appends an entry to
// plugins\skate\rails\review.json (+ a log line). Outside the game, code/tools/re/gen_skate_object_rails.py resolves
// each entry to a mesh (model space for entities and placed props, world space for map collision), the editor
// (code/tools/skate-rail-editor) draws rails / boxes / wedges / quads on it and saves plugins\skate\rails\object_rails.json
// (per model key in model space, map geometry in world space, static placements of the authored models pre-expanded).
// This module reads that file (hot reload by mtime) and, while the world is on:
//   - static: "world" rails / prims and every "placed" placement within orails_static_radius -> world rails / tris
//     (computed once per load; no natives);
//   - dynamic: an itemset scan (objects, optionally vehicles) every orails_scan_ms within orails_radius; an entity whose
//     model has rails or prims and that kept its pose since the last scan gets them at its pose (axes from
//     GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS, scale included). An entity standing on a "placed" position is left to
//     the static copy.
// Rails go to world_rails as kind 3 "object:" rails (rails::set_object_rails); prims become host-world triangles
// (push kind 9, appended before the rails' clearance so rails stay clean). Natives only from tick().
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include <cstdint>
#include <string>
#include <vector>

namespace orails {

// Plugin entry (no natives): ini block orails_*, reads object_rails.json and review.json's entry count.
void init(const vise_host_api_v1* host, const std::wstring& ini_path, const std::wstring& skate_dir);

// Skate menu row / any menu callback: atomics only; the next tick captures.
void request_mark();

// Tick (script thread). `active`: the host world is on (same gate as rails). Returns true when the extra collision
// changed (push the host world).
bool tick(const vise::NativeHandle& ped, bool active);

// Host-world compose (push_host_world / the collision view): appends the current extra collision triangles with push
// kind 9. No natives.
void append_collision(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds);

// world_dynamic: the user asked to replace the auto lips of this model ("replace_auto": true).
bool replaces_auto(uint64_t model);

void log_stats(const char* why);

}  // namespace orails
