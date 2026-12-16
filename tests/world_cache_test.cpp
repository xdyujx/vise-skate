// 2026-12-09 worldcache: standalone checks of world_cache_core.hpp (SKWC tile parser, delta / index-code decoding, the
// walkable surface index, coverage). No VISE, no game. Build: cmake -DVISE_SKATE_TESTS=ON, target world_cache_test.
//   world_cache_test                       self tests (synthetic tiles, corrupt files)
//   world_cache_test <file.skwc> ...       parses real tiles; prints "tile cx_cy tris N verts-sum S walkable W ..." (the
//                                          sum of every vertex coordinate, compared with the generator's own reader
//                                          by gen_skate_world_cache.py --check)
//   world_cache_test --probe <tiles dir> x y z_top   highest walkable surface at (x, y) at or below z_top
//                                          (the coverage index: one height per 1 m square, sampled at its centre;
//                                          the pushed triangles themselves are exact)
// 2026-12-09 whole-map run: --check (gen_skate_world_cache.py) on 200 tiles incl. the 20 largest: all agree.
#include "../src/world_cache_core.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>

using namespace wcache_core;

static int g_fail = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                                \
        }                                                            \
    } while (0)

static bool close_to(float a, float b, float e = 1e-3f) { return std::fabs(a - b) <= e; }

template <class T>
static void put(std::vector<uint8_t>& b, T v) {
    const auto* p = reinterpret_cast<const uint8_t*>(&v);
    b.insert(b.end(), p, p + sizeof(T));
}

// A synthetic uncompressed tile: an up-facing 10 m square at z = 2 m (local 0..10) and a 1 m box-top at z = 2.15 m
// (local 20..21), a downward copy of the square (a ceiling) at z = 8 m, one prop square at (30, 30).
static std::vector<uint8_t> make_tile(int cx, int cy) {
    struct V { uint16_t x, y; int32_t z; };
    const std::vector<V> verts = {{0, 0, 2000},      {10000, 0, 2000},  {10000, 10000, 2000}, {0, 10000, 2000},
                                  {20000, 20000, 2150}, {21000, 20000, 2150}, {21000, 21000, 2150},
                                  {0, 0, 8000},      {10000, 10000, 8000}, {10000, 0, 8000}};
    // triangles in first-use order of the vertices (index codes: 0 = new, c = hw - idx)
    const std::vector<std::array<uint32_t, 3>> tris = {{0, 1, 2}, {0, 2, 3}, {4, 5, 6}, {7, 8, 9}};  // the last one faces down
    std::vector<uint8_t> pay;
    put<uint64_t>(pay, 0x1234ull);
    uint16_t lx = 0, ly = 0;
    int32_t lz = 0;
    for (const V& v : verts) put<uint16_t>(pay, static_cast<uint16_t>(v.x - lx)), lx = v.x;
    for (const V& v : verts) put<uint16_t>(pay, static_cast<uint16_t>(v.y - ly)), ly = v.y;
    for (const V& v : verts) put<int32_t>(pay, v.z - lz), lz = v.z;
    uint32_t hw = 0;
    for (const auto& t : tris)
        for (uint32_t i : t) {
            if (i == hw) put<uint16_t>(pay, 0), ++hw;
            else put<uint16_t>(pay, static_cast<uint16_t>(hw - i));
        }
    for (size_t i = 0; i < tris.size(); ++i) pay.push_back(0);
    std::vector<uint8_t> mask(512, 0);
    mask[(30 * 64 + 30) >> 3] |= 1u << (30 & 7);
    pay.insert(pay.end(), mask.begin(), mask.end());
    Header h{};
    std::memcpy(h.magic, "SKWC", 4);
    h.version = 1, h.image_size = kImageSize, h.timestamp = kTimestamp, h.cx = cx, h.cy = cy;
    h.nverts = static_cast<uint32_t>(verts.size()), h.ntris = static_cast<uint32_t>(tris.size()), h.nmat = 1;
    h.zmin_mm = 2000, h.zmax_mm = 8000, h.prop_squares = 1, h.compression = 0;
    h.raw_size = h.stored_size = static_cast<uint32_t>(pay.size());
    std::vector<uint8_t> out(sizeof(h));
    std::memcpy(out.data(), &h, sizeof(h));
    out.insert(out.end(), pay.begin(), pay.end());
    return out;
}

static void self_tests() {
    const int cx = -7, cy = -1;
    const std::vector<uint8_t> f = make_tile(cx, cy);
    Tile t;
    std::string why;
    CHECK(parse(f.data(), f.size(), cx, cy, t, why));
    CHECK(t.tris.size() == 4);
    const float ox = cx * kCell, oy = cy * kCell;
    CHECK(close_to(t.tris[0].a.x, ox) && close_to(t.tris[0].a.y, oy) && close_to(t.tris[0].a.z, 2.0f));
    CHECK(close_to(t.tris[1].c.x, ox) && close_to(t.tris[1].c.y, oy + 10.0f));
    CHECK(close_to(t.tris[2].b.x, ox + 21.0f) && close_to(t.tris[2].b.z, 2.15f));
    CHECK(close_to(t.tris[3].b.x, ox + 10.0f) && close_to(t.tris[3].b.y, oy + 10.0f) && close_to(t.tris[3].b.z, 8.0f));
    CHECK(t.mats.size() == 1 && t.mats[0] == 0x1234ull);
    build_surfaces(t, 0.5f);
    CHECK(t.walkable == 3);  // the ceiling faces down
    float z = 0;
    CHECK(surface_below(t, ox + 5.2f, oy + 5.7f, 100.0f, z) && close_to(z, 2.0f));
    CHECK(surface_below(t, ox + 20.5f, oy + 20.2f, 100.0f, z) && close_to(z, 2.15f));  // centre (20.5, 20.5) is inside
    CHECK(!surface_below(t, ox + 20.5f, oy + 20.2f, 2.0f, z));
    CHECK(!surface_below(t, ox + 15.5f, oy + 5.5f, 100.0f, z));
    CHECK(covers(t, ox + 5.5f, oy + 5.5f, 2.0f, 4.0f, 2.0f));
    CHECK(covers(t, ox + 5.5f, oy + 5.5f, 5.5f, 4.0f, 2.0f));
    CHECK(!covers(t, ox + 5.5f, oy + 5.5f, 6.5f, 4.0f, 2.0f));  // ground 4.5 m below: outside the band
    CHECK(!covers(t, ox + 5.5f, oy + 5.5f, -1.0f, 4.0f, 2.0f));  // ground 3 m above
    CHECK(!covers(t, ox + 30.5f, oy + 30.5f, 2.0f, 4.0f, 2.0f));  // prop square (no surface either)
    CHECK(prop_at(t, 30, 30) && !prop_at(t, 31, 30));
    // corrupt files
    auto bad = [&](std::vector<uint8_t> g, const char* expect) {
        Tile u;
        std::string w;
        const bool ok = parse(g.data(), g.size(), cx, cy, u, w);
        CHECK(!ok);
        if (ok || w.find(expect) == std::string::npos) std::printf("  expected '%s', got '%s'\n", expect, w.c_str());
    };
    {
        auto g = f;
        g[0] = 'X';
        bad(g, "magic");
    }
    {
        auto g = f;
        g.resize(g.size() - 10);
        bad(g, "payload size");
    }
    {
        Tile u;
        std::string w;
        CHECK(!parse(f.data(), f.size(), cx + 1, cy, u, w));
    }
    {
        auto g = f;  // first index code of the first triangle: 7 (no vertex yet)
        const size_t at = sizeof(Header) + 8 + 10 * 8;
        g[at] = 7;
        bad(g, "index code");
    }
    {
        auto g = f;  // x delta pushes the first vertex out of the cell
        const size_t at = sizeof(Header) + 8;
        g[at] = 0xFF, g[at + 1] = 0xFF;
        bad(g, "outside");
    }
    std::printf("self tests: %s\n", g_fail ? "FAILED" : "ok");
}

static bool read_file(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

static bool cell_from_name(const std::string& path, int& cx, int& cy) {
    const size_t s = path.find_last_of("/\\");
    const std::string n = path.substr(s == std::string::npos ? 0 : s + 1);
    return sscanf_s(n.c_str(), "%d_%d.skwc", &cx, &cy) == 2;
}

int main(int argc, char** argv) {
    if (argc == 1) {
        self_tests();
        return g_fail ? 1 : 0;
    }
    if (std::string(argv[1]) == "--probe" && argc >= 6) {
        const float x = std::stof(argv[3]), y = std::stof(argv[4]), zt = std::stof(argv[5]);
        const int cx = static_cast<int>(std::floor(x / kCell)), cy = static_cast<int>(std::floor(y / kCell));
        char name[64];
        std::snprintf(name, sizeof(name), "/%d_%d.skwc", cx, cy);
        std::vector<uint8_t> b;
        Tile t;
        std::string why;
        if (!read_file(std::string(argv[2]) + name, b) || !parse(b.data(), b.size(), cx, cy, t, why)) {
            std::printf("probe %.3f %.3f: no tile (%s)\n", x, y, why.c_str());
            return 1;
        }
        build_surfaces(t, 0.5f);
        float z = 0;
        if (surface_below(t, x, y, zt, z)) std::printf("probe %.3f %.3f: %.3f\n", x, y, z);
        else std::printf("probe %.3f %.3f: none\n", x, y);
        return 0;
    }
    // Stage 2 bake: --bits <tile>...: FNV-1a over every decoded float's bits, in triangle order, for the
    // runtime's tiles.rs decoder to match (its test bits_match_the_plugin prints the same line)
    if (std::string(argv[1]) == "--bits") {
        for (int i = 2; i < argc; ++i) {
            int cx = 0, cy = 0;
            std::vector<uint8_t> b;
            Tile t;
            std::string why;
            if (!cell_from_name(argv[i], cx, cy) || !read_file(argv[i], b) || !parse(b.data(), b.size(), cx, cy, t, why)) {
                std::printf("tile %s: BAD %s\n", argv[i], why.c_str());
                continue;
            }
            uint64_t h = 0xCBF29CE484222325ull;
            for (const SvHostTri& tr : t.tris)
                for (float f : {tr.a.x, tr.a.y, tr.a.z, tr.b.x, tr.b.y, tr.b.z, tr.c.x, tr.c.y, tr.c.z}) {
                    uint32_t u;
                    std::memcpy(&u, &f, 4);
                    h = (h ^ u) * 0x100000001B3ull;
                }
            std::printf("bits %d_%d %zu %016llX\n", cx, cy, t.tris.size(), static_cast<unsigned long long>(h));
        }
        return 0;
    }
    int bad = 0;
    for (int i = 1; i < argc; ++i) {
        int cx = 0, cy = 0;
        std::vector<uint8_t> b;
        if (!cell_from_name(argv[i], cx, cy) || !read_file(argv[i], b)) {
            std::printf("tile %s: unreadable\n", argv[i]);
            ++bad;
            continue;
        }
        Tile t;
        std::string why;
        const auto t0 = std::chrono::steady_clock::now();
        if (!parse(b.data(), b.size(), cx, cy, t, why)) {
            std::printf("tile %d_%d: BAD %s\n", cx, cy, why.c_str());
            ++bad;
            continue;
        }
        build_surfaces(t, 0.5f);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        double sum = 0;
        for (const SvHostTri& tr : t.tris) sum += double(tr.a.x) + tr.a.y + tr.a.z + tr.b.x + tr.b.y + tr.b.z + tr.c.x + tr.c.y + tr.c.z;
        std::printf("tile %d_%d tris %zu sum %.1f walkable %u surfaces %zu props %u mats %zu bytes %zu parse+index %.2f ms\n",
                    cx, cy, t.tris.size(), sum, t.walkable, t.sq_z.size(), t.prop_squares, t.mats.size(), t.bytes, ms);
    }
    return bad ? 1 : 0;
}
