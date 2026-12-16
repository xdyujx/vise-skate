// vise-skate: exact static-world collision from an offline world cache (2026-12-09 worldcache; PORT.md section 44,
// COLLISION.md layer 3c, code/brain/world/skate/notes/2026-12-09-world-cache.md).
//
// The SK8V GTA V mod ships an offline world cache (YBN -> SVWC tiles) so the skater meets the game's own triangles.
// This is the GTA VI counterpart: code/tools/re/gen_skate_world_cache.py decodes the map's static bounds (.zbn mover
// set, children a ped collides with) into one 'SKWC' tile per 64 m cell (world_cache_core.hpp). Here:
//   - a worker thread reads + parses the tiles within wcache_radius of the player (file IO and decompression never on
//     the script thread); the tick swaps finished tiles in and drops tiles past wcache_radius + 64 m;
//   - push: the tiles within wcache_push_radius go into the host world as exact triangles (push kind 21), nearest tile
//     first up to wcache_max_tris; where a prebake layer covers (the ss_24 park, which also has its props) the tile's
//     triangles are left out; user bake triangles under the cache's coverage are dropped (wcache_wins=1);
//   - coverage: a 1 m square counts as covered when the tile has a walkable surface (normal z >= wcache_walk_nz) within
//     wcache_band_below / wcache_band_above of the player's height there and no placed prop overlaps it (prop mask);
//     world_bake's covered() / filter() then leave the coarse / fine / wall sampling out there, as for baked cells.
//     Elsewhere (no tile, props, interiors, other heights) the probe sampler keeps working as before.
// No natives, no engine calls, no game memory. Log prefix "[skate] wcache:".
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace wcache {

void init(const vise_host_api_v1* host, const std::wstring& ini_path, const std::wstring& skate_dir);

// Tick (script thread): (px, py, pz) = the skater's point (the player's feet off the board). `active` = the host world
// is in use (logs the 1 s line). Returns true when the pushed set changed (a host world push is due).
bool tick(float px, float py, float pz, bool active);

bool enabled();             // ini wcache and the menu toggle
void set_enabled(bool on);  // menu (atomic)
bool active();              // enabled and at least one tile loaded

// A loaded tile covers the 1 m square at (x, y) at the current height (see above).
bool covered(float x, float y);
// 2026-12-09 dynobj2: highest walkable surface at or below z_top in the loaded tile's 1 m square at (x, y) (tick only;
// independent of the push set and the menu toggle). -1 no tile loaded there, 0 none, 1 found.
int surface_below(float x, float y, float z_top, float& z);
// Counts live triangles world_bake::filter dropped because of the cache (for the 1 s line).
void note_replaced(uint32_t n);
// Drops user-bake triangles (push kinds 5 base, 8 High, 13 Low, 14 Medium) from index `from` whose centroid the cache
// covers (wcache_wins=1). Returns how many.
uint32_t filter_baked(std::vector<SvHostTri>& v, size_t from, std::vector<uint8_t>& kinds);
// Appends the pushed tiles' triangles (kind 21). Returns how many.
uint32_t append(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds);

// 2026-12-12 perf: the host world push without copying the tiles on the script thread. A loaded tile never changes,
// so the push lists the pushed tiles (kept alive by `keep`, with the hash the reader computed once) and their
// triangles are inserted by the push job (any thread). snapshot(): like append(), except a whole tile is only listed
// in `snap`; a tile a bake layer cuts is still appended to `out` now (kind 21). Returns the triangles appended plus
// listed. insert(): the listed tiles' triangles (kind 21) into `v` at index `at`, in snapshot order.
constexpr float kCellM = 64.0f;  // tile size (wcache_core::kCell)
struct SnapTile {
    int cx = 0, cy = 0;
    const std::vector<SvHostTri>* tris = nullptr;
    uint64_t hash = 0;
};
struct Snap {
    std::vector<std::shared_ptr<const void>> keep;
    std::vector<SnapTile> tiles;
    size_t tris = 0;
    void clear() { keep.clear(), tiles.clear(), tris = 0; }
};
uint32_t snapshot(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds, Snap& snap);
void insert(const Snap& snap, std::vector<SvHostTri>& v, std::vector<uint8_t>& kinds, size_t at);

void log_stats(const char* why);

}  // namespace wcache
