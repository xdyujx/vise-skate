// vise-skate: baked area cache (2026-12-08, 0.8.0-exp). See code/brain/world/skate/PORT.md section 21.
//
// "Bake this area (radius R)" (on foot, standing still): the walls module sweeps every direction and height from a
// grid of origins (every 12 m) and the fine module runs forced passes on a 22 m grid of centres (its 0.5 m terraces /
// stairs logic as is); the results inside the bake square are saved per 64 m cell to
// bin\plugins\skate\bake\<cellx>_<celly>.bin with a mask of 8 m sub-tiles that came out fully covered (every 1 m
// sample of the fine mesh produced ground). Flat 0.5 m cells are merged into rectangles (greedy, per height).
// While skating, cells within bake_load_radius are loaded: in a covered sub-tile the coarse heightfield, the live fine
// mesh and the live wall columns are left out and the baked triangles are pushed instead; wall rays whose start, middle
// and end lie in covered sub-tiles are not cast; fine probing pauses while its whole square is covered. Rails and the
// dynamic bodies stay live. A file is used only when its header has this format version and this game build.
//
// Natives only from the tick (through walls / fine). Log prefix "[skate] bake:".
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include <cstdint>
#include <string>
#include <vector>

namespace bake {

void init(const vise_host_api_v1* host, const std::wstring& ini_path, const std::wstring& skate_dir);

void set_enabled(bool on);  // menu "Bake: on/off" (atomic)
bool enabled();
void request_bake();   // menu (atomic): bake around the player at the next tick
void request_clear();  // menu (atomic): move the cell files around the player (radius()) to bake\_cleared\ and unload them

// Coarse ground lookup for the walls origins (plugin_entry's heightfield).
using GroundFn = bool (*)(float x, float y, float& z);
void set_ground_lookup(GroundFn fn);

// Tick. `skating` = riding (a bake request is refused while riding). Returns true when the loaded / covered set
// changed (a host world push is due).
bool tick(const vise::NativeHandle& ped, float px, float py, float pz, bool skating);
bool baking();  // a bake runs: fine / walls must tick (active) for it

bool covered(float x, float y);                               // a loaded cell covers this 8 m sub-tile
bool covers_square(float x0, float y0, float x1, float y1);  // every sub-tile of the square is covered
// Removes the triangles from `from` on whose centroid is covered (kinds kept in step when given); returns how many.
uint32_t filter(std::vector<SvHostTri>& v, size_t from, std::vector<uint8_t>* kinds);
// Appends the loaded cells' triangles (kinds: 5 = baked).
uint32_t append(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds);

// ---- 2026-12-09 worldcache (PORT.md section 44): covered() / covers_square() / filter() also count the world cache's
// tiles (world_cache.hpp). For the cache's push: which sources a loaded cell has (bit 0 user bake, bit 1 prebake) and
// whether a prebake layer (prebake = true) or the user's bake (base sub-tile or layer) covers (x, y).
int cell_sources(int cx, int cy);
bool covered_layer(float x, float y, bool prebake);

void log_stats(const char* why);

// ---- 2026-12-08 (PORT.md section 23): versatile bake tooling (bake_tool.cpp drives these) ----
// File format v2 = v1 + detail layers per cell (v1 files are still read: no layers). A layer piece = a rectangle of a
// cell with a coverage grid (cov_step m, 1 byte per square: 1 = every sample there produced ground), its triangles
// (kinds: 0 ground, 2 riser / wall, 3 top strip, 6 crest ridge) and detail (0 Low, 1 Medium, 2 High). At load the
// cell's triangles are merged: base triangles whose centroid a layer covers are left out; a layer's triangles whose
// centroid a higher-priority layer covers are left out (priority = detail, then bake time). Covered layer squares count
// as covered for filter() / covered() (live coarse / fine / wall triangles there are left out). Pushed kinds: 5 base,
// 8 High layers; 0.8.5 (PORT.md section 27): 13 Low, 14 Medium, 15 prebake layers (collision view colours only).
enum Detail : uint8_t { kLow = 0, kMedium = 1, kHigh = 2 };
const char* detail_name(int d);

struct LayerIn {
    float x0 = 0, y0 = 0;  // coverage grid origin (world)
    float cov_step = 1.0f;
    int cw = 0, ch = 0;    // coverage grid size (squares)
    std::vector<uint8_t> cov;
    uint8_t detail = kMedium;
    uint64_t model = 0;    // aimed entity model (0 = map / area)
    std::vector<SvHostTri> tris;
    std::vector<uint8_t> kinds;
};
// Splits the layer per 64 m cell, merges it into the cell files (older pieces fully inside a new piece are dropped),
// writes v2 files, unloads those cells (reloaded at the next scan). Tick (file IO only, no natives).
bool save_layer(const LayerIn& in, int& cells, size_t& tris, std::string& why);

void set_radius(float r);  // area bake radius (menu cycle)
float radius();
void request_cancel();     // menu (atomic): stops a running area bake (nothing saved)
void reload_cell(int cx, int cy);  // 0.8.5 (tick): the cell file was rewritten (bake_clean): reload at the next scan
// Loaded layer pieces whose rectangle intersects the square (for the selection outline in the collision view).
struct LayerRect {
    float x0, y0, x1, y1, z;
    uint8_t detail;
};
void layer_rects(float x0, float y0, float x1, float y1, std::vector<LayerRect>& out);

}  // namespace bake
