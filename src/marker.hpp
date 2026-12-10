// vise-skate: Skate 3 session markers, host side (2026-12-08, 0.5.0-exp). See code/brain/world/skate/PORT.md section 14
// and code/brain/world/skate/notes/2026-12-08-markers-gameui.md section 1.
//
// The marker logic itself is Skate 3's and already runs inside the runtime (skate-host session_marker, fed the raw pad
// through sv_step): LB held + d-pad DOWN press = place, LB + d-pad UP held = go to the marker (Skate's own teleport).
// The runtime exports nothing about it, so the host can't see whether a place was accepted (refused unless on the
// board with >= 2 wheels down or standing, plus ground / slope / clearance checks).
//
// What the host adds:
//   1. Collision at the marker: on the LB + d-pad-down edge while skating, the current host world (last heightfield
//      sample + the wall triangles from world_walls) is copied as the "marker tile" with the skater position as our
//      best guess of the marker. Every later sv_set_host_world push (plugin_entry.cpp push_host_world) sends current +
//      tile; the tile is left out while the marker lies well inside the current sample, and tile triangles inside the
//      current square are left out.
//   2. Teleport follow: a skater jump > marker_jump_m (5 m) in one tick = a teleport (marker return): the plugin
//      starts a resample at the new spot, probing from the marker's z + sampler_probe_up when the jump landed near the
//      marker (not from a possibly fallen player z).
//
// No natives here (walls::append only reads the wall cache). Log prefix "[skate] marker:".
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include <cstdint>
#include <string>
#include <vector>

namespace marker {

// Plugin entry: ini marker_tile=1, marker_jump_m=5, marker_dedupe_margin=16.
void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// The current host-world heightfield (plugin_entry.cpp Sampler, last finished pass).
struct Current {
    const std::vector<SvHostTri>* tris = nullptr;
    bool have = false;
    float cx = 0, cy = 0, cz = 0;
    float half = 48.0f;  // half side of the sampled square (m)
    uint32_t generation = 0;
};

struct Step {
    bool placed = false;    // a place chord was seen (acceptance unknown)
    bool teleport = false;  // the skater jumped: resample at (x, y), probing down from probe_z
    float x = 0, y = 0, probe_z = 0;
};

// Tick, every frame while the runtime is ACTIVE, after sv_get_output. `pad` = what sv_step got this tick (neutral
// while the skate menu is open, so no edges then).
Step on_active(const SvPad& pad, const SvOutput& out, const Current& cur, float probe_up);

// Tick: not ACTIVE (stopped, activating): forget the pad edges and the last position (no false jump on restart).
void on_inactive();

// push_host_world: appends the marker tile (see above). Returns the triangles added.
uint32_t append(std::vector<SvHostTri>& out, const Current& cur);

bool has_tile();

// 0.7.0 (legend): place chords seen so far, whether the last one looked doubtful (airborne / bailing), and the 2D
// distance from `p` to our marker guess (-1 = no marker this session).
uint32_t place_count();
bool last_place_doubtful();
float distance_from(const SvVec3& p);

}  // namespace marker
