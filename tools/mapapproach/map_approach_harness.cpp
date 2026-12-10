// vise-skate tools: offline check of the map rails approach filter (2026-12-09 dynobj2, world_rails.cpp
// map_approach). Reads the installed prebake rail cells (rails\prebake\<cx>_<cy>.bin, SKRL v1) and world cache tiles
// (worldcache\tiles\<cx>_<cy>.skwc) around a point and runs the same test as the plugin: a map rail is kept when a
// walkable tile surface lies at most max_h below it (under it or 0.35 / 0.7 m to either side, at the segment middles
// and 10 cm in from both ends), ignoring surfaces within `margin` under its top. Prints counts and samples.
// Not part of the plugin build.
//
// Build (x64 Native Tools prompt, from this folder):
//   cl /nologo /std:c++20 /EHsc /O2 /W4 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /I..\..\src /I<SK8V>\host\include map_approach_harness.cpp cabinet.lib
// Run:  map_approach_harness.exe <skate_dir> <x> <y> <z> [radius 60] [max_h 1.8] [margin 0.10]
#include "world_cache_core.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

struct Rec {
    uint8_t kind = 1, src = 1, prim = 0;
    float hw = 0;
    uint64_t arch = 0;
    std::vector<SvVec3> pts;
};

static std::vector<uint8_t> slurp(const std::string& p) {
    std::vector<uint8_t> b;
    FILE* f = std::fopen(p.c_str(), "rb");
    if (!f) return b;
    uint8_t buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) b.insert(b.end(), buf, buf + n);
    std::fclose(f);
    return b;
}

static std::map<std::pair<int, int>, std::unique_ptr<wcache_core::Tile>> g_tiles;
static std::string g_dir;

static const wcache_core::Tile* tile(int cx, int cy) {
    auto it = g_tiles.find({cx, cy});
    if (it != g_tiles.end()) return it->second.get();
    auto& slot = g_tiles[{cx, cy}];
    const auto b = slurp(g_dir + "\\worldcache\\tiles\\" + std::to_string(cx) + "_" + std::to_string(cy) + ".skwc");
    if (b.empty()) return nullptr;
    auto t = std::make_unique<wcache_core::Tile>();
    std::string why;
    if (!wcache_core::parse(b.data(), b.size(), cx, cy, *t, why)) {
        std::printf("tile %d_%d: %s\n", cx, cy, why.c_str());
        return nullptr;
    }
    wcache_core::build_surfaces(*t, 0.5f);
    slot = std::move(t);
    return slot.get();
}

static int below(float x, float y, float ztop, float& z) {
    const wcache_core::Tile* t = tile(static_cast<int>(std::floor(x / 64.0f)), static_cast<int>(std::floor(y / 64.0f)));
    if (!t) return -1;
    return wcache_core::surface_below(*t, x, y, ztop, z) ? 1 : 0;
}

int main(int argc, char** argv) {
    if (argc < 5) {
        std::printf("usage: %s <skate_dir> <x> <y> <z> [radius] [max_h] [margin]\n", argv[0]);
        return 2;
    }
    g_dir = argv[1];
    const float px = static_cast<float>(std::atof(argv[2])), py = static_cast<float>(std::atof(argv[3]));
    const float pz = static_cast<float>(std::atof(argv[4]));
    const float R = argc > 5 ? static_cast<float>(std::atof(argv[5])) : 60.0f;
    const float max_h = argc > 6 ? static_cast<float>(std::atof(argv[6])) : 1.8f;
    const float margin = argc > 7 ? static_cast<float>(std::atof(argv[7])) : 0.10f;
    int kept = 0, dropped = 0, unknown = 0, total = 0;
    int hist[8] = {};  // dropped by height over the street: <3, 3-6, 6-10, 10-20, >20, none
    for (int cx = static_cast<int>(std::floor((px - R) / 64)); cx <= static_cast<int>(std::floor((px + R) / 64)); ++cx)
        for (int cy = static_cast<int>(std::floor((py - R) / 64)); cy <= static_cast<int>(std::floor((py + R) / 64)); ++cy) {
            const auto b = slurp(g_dir + "\\rails\\prebake\\" + std::to_string(cx) + "_" + std::to_string(cy) + ".bin");
            if (b.size() < 24) continue;
            uint32_t count = 0;
            std::memcpy(&count, b.data() + 16, 4);
            size_t o = 24;
            for (uint32_t i = 0; i < count && o + 16 <= b.size(); ++i) {
                Rec r;
                r.kind = b[o], r.src = b[o + 1];
                const uint8_t np = b[o + 2];
                r.prim = b[o + 3];
                std::memcpy(&r.hw, b.data() + o + 4, 4);
                std::memcpy(&r.arch, b.data() + o + 8, 8);
                o += 16;
                r.pts.resize(np);
                for (uint8_t k = 0; k < np; ++k, o += 12) std::memcpy(&r.pts[k], b.data() + o, 12);
                if (np < 2) continue;
                const SvVec3& a0 = r.pts.front();
                if (std::hypot(a0.x - px, a0.y - py) > R || std::fabs(a0.z - pz) > 40.0f) continue;
                ++total;
                // same sampling as world_rails.cpp map_approach
                std::vector<std::pair<SvVec3, std::pair<float, float>>> sp;
                auto add = [&](const SvVec3& a, const SvVec3& c, float u) {
                    const float dx = c.x - a.x, dy = c.y - a.y, l = std::sqrt(dx * dx + dy * dy);
                    sp.push_back({{a.x + dx * u, a.y + dy * u, a.z + (c.z - a.z) * u},
                                  {l > 1e-4f ? dx / l : 1.0f, l > 1e-4f ? dy / l : 0.0f}});
                };
                for (size_t k = 0; k + 1 < r.pts.size() && sp.size() < 6; ++k) add(r.pts[k], r.pts[k + 1], 0.5f);
                {
                    const SvVec3 &a = r.pts[0], &c = r.pts[1];
                    const float l = std::hypot(c.x - a.x, c.y - a.y);
                    add(a, c, l > 0.2f ? 0.1f / l : 0.0f);
                    const SvVec3 &e = r.pts[r.pts.size() - 2], &f = r.pts.back();
                    const float l2 = std::hypot(f.x - e.x, f.y - e.y);
                    add(e, f, l2 > 0.2f ? 1.0f - 0.1f / l2 : 1.0f);
                }
                float best = INFINITY;
                bool unk = false;
                for (const auto& s : sp) {
                    const float nx = -s.second.second, ny = s.second.first;
                    for (float off : {0.0f, 0.35f, -0.35f, 0.7f, -0.7f}) {
                        float z = 0;
                        const int g = below(s.first.x + nx * off, s.first.y + ny * off, s.first.z - margin, z);
                        if (g < 0) unk = true;
                        else if (g > 0) best = std::min(best, s.first.z - z);
                    }
                }
                if (best <= max_h) {
                    ++kept;
                } else if (unk) {
                    ++unknown;
                } else {
                    ++dropped;
                    hist[!std::isfinite(best) ? 5 : best < 3 ? 0 : best < 6 ? 1 : best < 10 ? 2 : best < 20 ? 3 : 4]++;
                    if (dropped <= 8)
                        std::printf("dropped: kind %u src %u prim %u at (%.1f, %.1f, %.1f) len pts %zu: %s %.1f m\n", r.kind, r.src,
                                    r.prim, a0.x, a0.y, a0.z, r.pts.size(), std::isfinite(best) ? "surface" : "none",
                                    std::isfinite(best) ? best : 0.0f);
                }
            }
        }
    std::printf("within %.0f m of (%.1f, %.1f, %.1f): %d map rails: %d kept, %d dropped, %d unknown (no tile)\n", R, px,
                py, pz, total, kept, dropped, unknown);
    std::printf("dropped by height over the nearest walkable surface: <3 m %d, 3-6 m %d, 6-10 m %d, 10-20 m %d, >20 m %d, "
                "none below %d\n", hist[0], hist[1], hist[2], hist[3], hist[4], hist[5]);
    return 0;
}
