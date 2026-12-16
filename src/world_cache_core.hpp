// vise-skate: world cache tiles, pure part (2026-12-09 worldcache; PORT.md section 44, COLLISION.md layer 3c).
//
// Exact static-world collision decoded offline from GTA VI's map bounds (.zbn) by code/tools/re/gen_skate_world_cache.py,
// one 'SKWC' tile per 64 m cell (the bake grid: cx = floor(x / 64)). This header parses a tile into world-space
// triangles and builds a 1 m "walkable surface" index used for coverage (where the tile replaces the live sampling).
// No VISE, no natives, no game memory: shared with tests/world_cache_test.cpp. Windows only for the decompressor
// (Compression API, Cabinet.lib), which the generator uses through ctypes.
//
// Tile file, little-endian, packed (the generator's docstring is the reference):
//   header (64 bytes): char magic[4] "SKWC"; u32 version 1; u32 image size; u32 timestamp; i32 cx, cy;
//                      u32 nverts, ntris, nmat; u32 flags (bit 0: u32 index codes); i32 zmin_mm, zmax_mm;
//                      u32 prop squares; u32 compression (0 none, 4 XPRESS_HUFF, 5 LZMS: Compression API buffer mode);
//                      u32 payload size raw; u32 payload size stored
//   payload (after decompression):
//     nmat x u64 material ids (GTA VI raw)
//     nverts x u16 x deltas, nverts x u16 y deltas (mod 65536), nverts x i32 z deltas: each vertex minus the previous
//       one (the first from 0); x, y in mm from the cell's south-west corner (0..64000), z in mm (world)
//     ntris x 3 x u16 (u32 with flag bit 0) index codes: 0 = the next new vertex (vertices are numbered in first use),
//       c > 0 = vertex (next new - c); game winding (counter-clockwise seen from outside)
//     ntris x u8 material index (255 = past the table)
//     512 bytes prop mask: 64 x 64 bits, square (ix, iy) at byte (iy * 64 + ix) >> 3, bit ix & 7 (1 = a placed prop
//     with its own collision overlaps the square: the map bounds lack it, live sampling stays on there)
#pragma once

#include <skatev_runtime.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <compressapi.h>
#endif

namespace wcache_core {

constexpr float kCell = 64.0f;
constexpr int kSq = 64;  // 1 m squares per cell side
constexpr uint32_t kImageSize = 0x0B06D000u, kTimestamp = 1794606036u;  // GTA VI Xbox Series 1.0.2.1

#pragma pack(push, 1)
struct Header {
    char magic[4];
    uint32_t version, image_size, timestamp;
    int32_t cx, cy;
    uint32_t nverts, ntris, nmat, flags;
    int32_t zmin_mm, zmax_mm;
    uint32_t prop_squares, compression, raw_size, stored_size;
};
#pragma pack(pop)
static_assert(sizeof(Header) == 64, "SKWC header");

struct Tile {
    int cx = 0, cy = 0;
    std::vector<SvHostTri> tris;   // world space, material 0 (the runtime's surface ids are not mapped yet)
    std::vector<uint8_t> mat;      // per triangle: index into mats (255 = past the table)
    std::vector<uint64_t> mats;    // GTA VI material ids (kept for a later surface mapping)
    std::array<uint8_t, 512> prop{};
    float zmin = 0, zmax = 0;
    uint32_t prop_squares = 0;
    // walkable surfaces per 1 m square (z at the square's centre, ascending): sq_z[sq_off[i] .. sq_off[i + 1])
    std::vector<uint32_t> sq_off;
    std::vector<float> sq_z;
    uint32_t walkable = 0;  // triangles that counted as walkable
    size_t bytes = 0;       // file size
    // 2026-12-12 perf: FNV-1a over the triangles (cell mixed in), set once by the reader thread. A loaded tile never
    // changes, so the push signature takes this instead of hashing the tile's triangles on every push.
    uint64_t hash = 0;
};

// FNV-1a over the triangles' bytes, continued from `h` (the push signature's hash).
inline uint64_t hash_tris(const SvHostTri* t, size_t n, uint64_t h) {
    h ^= static_cast<uint64_t>(n) * 0x9E3779B97F4A7C15ull;
    const uint64_t* w = reinterpret_cast<const uint64_t*>(t);
    const size_t words = n * sizeof(SvHostTri) / 8;
    for (size_t i = 0; i < words; ++i) h = (h ^ w[i]) * 1099511628211ull;
    return h;
}
inline uint64_t hash_mix(uint64_t h, uint64_t v) { return (h ^ (v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2))) * 1099511628211ull; }

inline bool prop_at(const Tile& t, int ix, int iy) {
    const int b = iy * kSq + ix;
    return ((t.prop[static_cast<size_t>(b >> 3)] >> (ix & 7)) & 1u) != 0;
}

#ifdef _WIN32
// Compression API buffer mode (what the generator writes through cabinet.dll). False on any failure.
inline bool decompress(uint32_t algo, const uint8_t* src, size_t n, std::vector<uint8_t>& out, size_t want) {
    DECOMPRESSOR_HANDLE h = nullptr;
    if (!CreateDecompressor(algo, nullptr, &h)) return false;
    out.resize(want);
    SIZE_T got = 0;
    const BOOL ok = Decompress(h, src, n, out.data(), out.size(), &got);
    CloseDecompressor(h);
    return ok && got == want;
}
#endif

// Parses a whole tile file. `why` gets the reason on failure. Triangles come out in world space.
inline bool parse(const uint8_t* data, size_t n, int cx, int cy, Tile& t, std::string& why) {
    if (n < sizeof(Header)) return why = "short header", false;
    Header h;
    std::memcpy(&h, data, sizeof(h));
    if (std::memcmp(h.magic, "SKWC", 4) != 0) return why = "bad magic", false;
    if (h.version != 1) return why = "version " + std::to_string(h.version) + " (want 1)", false;
    if (h.image_size != kImageSize || h.timestamp != kTimestamp) return why = "other game build", false;
    if (h.cx != cx || h.cy != cy) return why = "cell coordinates differ from the name", false;
    if (h.ntris > 4000000u || h.nverts > 12000000u || h.nmat > 255u) return why = "counts not sane", false;
    if (h.stored_size != n - sizeof(Header)) return why = "payload size differs from the file", false;
    const bool wide = (h.flags & 1u) != 0;
    const uint64_t need = uint64_t(h.nmat) * 8 + uint64_t(h.nverts) * 8 + uint64_t(h.ntris) * (wide ? 12 : 6) +
                          uint64_t(h.ntris) + 512;
    if (h.raw_size != need) return why = "payload size differs from the counts", false;
    std::vector<uint8_t> buf;
    const uint8_t* p = data + sizeof(Header);
    if (h.compression != 0) {
#ifdef _WIN32
        if (h.compression != COMPRESS_ALGORITHM_XPRESS_HUFF && h.compression != COMPRESS_ALGORITHM_LZMS &&
            h.compression != COMPRESS_ALGORITHM_XPRESS && h.compression != COMPRESS_ALGORITHM_MSZIP)
            return why = "unknown compression " + std::to_string(h.compression), false;
        if (!decompress(h.compression, p, h.stored_size, buf, h.raw_size)) return why = "decompression failed", false;
        p = buf.data();
#else
        return why = "compressed tile (Windows only)", false;
#endif
    } else if (h.stored_size != h.raw_size) {
        return why = "raw payload size mismatch", false;
    }
    t = Tile{};
    t.cx = cx, t.cy = cy, t.bytes = n;
    t.zmin = h.zmin_mm * 0.001f, t.zmax = h.zmax_mm * 0.001f, t.prop_squares = h.prop_squares;
    t.mats.resize(h.nmat);
    if (h.nmat) std::memcpy(t.mats.data(), p, size_t(h.nmat) * 8);
    p += size_t(h.nmat) * 8;
    const uint8_t* px = p;
    const uint8_t* py = px + size_t(h.nverts) * 2;
    const uint8_t* pz = py + size_t(h.nverts) * 2;
    const uint8_t* pi = pz + size_t(h.nverts) * 4;
    const uint8_t* pm = pi + size_t(h.ntris) * (wide ? 12 : 6);
    const uint8_t* pp = pm + h.ntris;
    std::vector<SvVec3> V(h.nverts);
    const double ox = double(cx) * kCell, oy = double(cy) * kCell;
    uint16_t x = 0, y = 0;
    int64_t z = 0;
    for (uint32_t i = 0; i < h.nverts; ++i) {
        uint16_t ddx, ddy;
        int32_t ddz;
        std::memcpy(&ddx, px + 2 * size_t(i), 2);
        std::memcpy(&ddy, py + 2 * size_t(i), 2);
        std::memcpy(&ddz, pz + 4 * size_t(i), 4);
        x = static_cast<uint16_t>(x + ddx), y = static_cast<uint16_t>(y + ddy), z += ddz;
        if (x > 64000 || y > 64000 || z < -2000000 || z > 2000000) return why = "vertex outside the cell", false;
        V[i] = {static_cast<float>(ox + x * 0.001), static_cast<float>(oy + y * 0.001), static_cast<float>(z * 0.001)};
    }
    t.tris.resize(h.ntris);
    t.mat.assign(pm, pm + h.ntris);
    uint32_t hw = 0;  // the next new vertex
    for (uint32_t i = 0; i < h.ntris; ++i) {
        uint32_t v[3];
        for (int k = 0; k < 3; ++k) {
            uint32_t code;
            if (wide) {
                std::memcpy(&code, pi + 12 * size_t(i) + 4 * size_t(k), 4);
            } else {
                uint16_t c16;
                std::memcpy(&c16, pi + 6 * size_t(i) + 2 * size_t(k), 2);
                code = c16;
            }
            if (code == 0) {
                v[k] = hw++;
            } else {
                if (code > hw) return why = "index code out of range", false;
                v[k] = hw - code;
            }
            if (v[k] >= h.nverts) return why = "vertex index out of range", false;
        }
        t.tris[i] = {V[v[0]], V[v[1]], V[v[2]], 0u};
    }
    if (hw != h.nverts) return why = "vertex count differs from the index codes", false;
    std::memcpy(t.prop.data(), pp, 512);
    return true;
}

// Walkable surface index: every triangle whose normal has z >= walk_nz (unit normal, up-facing) puts its height at the
// centre of each 1 m square it covers (point in the triangle's plan) into that square's list.
inline void build_surfaces(Tile& t, float walk_nz) {
    std::vector<std::pair<uint32_t, float>> hits;
    hits.reserve(t.tris.size() * 2);
    const float ox = t.cx * kCell, oy = t.cy * kCell;
    t.walkable = 0;
    for (const SvHostTri& tr : t.tris) {
        const float ux = tr.b.x - tr.a.x, uy = tr.b.y - tr.a.y, uz = tr.b.z - tr.a.z;
        const float vx = tr.c.x - tr.a.x, vy = tr.c.y - tr.a.y, vz = tr.c.z - tr.a.z;
        const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (!(nl > 1e-9f) || nz < walk_nz * nl) continue;
        ++t.walkable;
        const float lx = std::min({tr.a.x, tr.b.x, tr.c.x}) - ox, hx = std::max({tr.a.x, tr.b.x, tr.c.x}) - ox;
        const float ly = std::min({tr.a.y, tr.b.y, tr.c.y}) - oy, hy = std::max({tr.a.y, tr.b.y, tr.c.y}) - oy;
        const int ix0 = std::max(0, static_cast<int>(std::ceil(lx - 0.5f))), ix1 = std::min(kSq - 1, static_cast<int>(std::floor(hx - 0.5f)));
        const int iy0 = std::max(0, static_cast<int>(std::ceil(ly - 0.5f))), iy1 = std::min(kSq - 1, static_cast<int>(std::floor(hy - 0.5f)));
        if (ix0 > ix1 || iy0 > iy1) continue;
        // plan barycentrics (2 x signed area > 0: counter-clockwise from above, as an up-facing triangle is)
        const float det = ux * vy - uy * vx;
        if (std::fabs(det) < 1e-12f) continue;
        for (int iy = iy0; iy <= iy1; ++iy)
            for (int ix = ix0; ix <= ix1; ++ix) {
                const float px = ox + ix + 0.5f - tr.a.x, py = oy + iy + 0.5f - tr.a.y;
                const float s = (px * vy - py * vx) / det, r = (ux * py - uy * px) / det;
                if (s < -1e-5f || r < -1e-5f || s + r > 1.00001f) continue;
                hits.push_back({static_cast<uint32_t>(iy * kSq + ix), tr.a.z + s * uz + r * vz});
            }
    }
    std::sort(hits.begin(), hits.end());
    t.sq_off.assign(kSq * kSq + 1, 0);
    t.sq_z.resize(hits.size());
    for (size_t i = 0; i < hits.size(); ++i) {
        ++t.sq_off[hits[i].first + 1];
        t.sq_z[i] = hits[i].second;
    }
    for (int i = 0; i < kSq * kSq; ++i) t.sq_off[i + 1] += t.sq_off[i];
}

// Highest walkable surface of the square at (x, y) at or below z_top; false when there is none.
inline bool surface_below(const Tile& t, float x, float y, float z_top, float& z) {
    const int ix = static_cast<int>(std::floor(x - t.cx * kCell)), iy = static_cast<int>(std::floor(y - t.cy * kCell));
    if (ix < 0 || iy < 0 || ix >= kSq || iy >= kSq || t.sq_off.size() != size_t(kSq * kSq + 1)) return false;
    const size_t s = static_cast<size_t>(iy * kSq + ix);
    bool got = false;
    for (uint32_t k = t.sq_off[s]; k < t.sq_off[s + 1]; ++k)
        if (t.sq_z[k] <= z_top) z = t.sq_z[k], got = true;
    return got;
}

// Coverage: the tile stands in for live sampling at (x, y) when the square holds a walkable surface within
// [ref_z - below, ref_z + above] and no placed prop overlaps it.
inline bool covers(const Tile& t, float x, float y, float ref_z, float below, float above) {
    const int ix = static_cast<int>(std::floor(x - t.cx * kCell)), iy = static_cast<int>(std::floor(y - t.cy * kCell));
    if (ix < 0 || iy < 0 || ix >= kSq || iy >= kSq || t.sq_off.size() != size_t(kSq * kSq + 1)) return false;
    if (prop_at(t, ix, iy)) return false;
    const size_t s = static_cast<size_t>(iy * kSq + ix);
    for (uint32_t k = t.sq_off[s]; k < t.sq_off[s + 1]; ++k)
        if (t.sq_z[k] >= ref_z - below && t.sq_z[k] <= ref_z + above) return true;
    return false;
}

}  // namespace wcache_core
