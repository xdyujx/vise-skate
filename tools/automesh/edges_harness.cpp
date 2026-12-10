// 2026-12-09 automesh: offline harness for the skatable-edge pass (src/edges_core.*), against decoded GTA VI static
// collision (export_tris.py). Simulates the fine lattice (world_fine.cpp probe rule: ring order, each probe from its
// inward neighbour's ground + rise + 2.5 m) and GET_GROUND_Z (first surface below the start: a vertical ray, nearest
// hit below), runs candidate detection, transects and feature assembly exactly as the plugin does, and scores the
// emitted lips against (a) the mesh's own convex top edges (an up-facing triangle meeting a steep one that falls away)
// and (b) optionally the park's lip-pair table (generated/include/park_rails_data.hpp, kind 0).
//
// Build (VS 18 x64 tools):  cl /nologo /O2 /std:c++20 /EHsc /W4 /I..\..\src edges_harness.cpp ..\..\src\edges_core.cpp
// Run:  edges_harness <region.tris> <scenario file> [park_rails_data.hpp]
// Scenario file lines:  name x y z [hx hy] [near_r]   (# comments). One lattice pass per line; features of all lines
// are merged into one set at the end (as the plugin's store does over a ride).
#include "edges_core.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace edges_core;

struct Tri {
    float a[3], b[3], c[3];
};

struct World {
    std::vector<Tri> t;
    float cell = 1.0f;
    std::unordered_map<uint64_t, std::vector<uint32_t>> g;
    uint64_t probes = 0;
    static uint64_t key(int x, int y) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(y);
    }
    void build() {
        for (uint32_t i = 0; i < t.size(); ++i) {
            const Tri& q = t[i];
            const float x0 = std::min({q.a[0], q.b[0], q.c[0]}), x1 = std::max({q.a[0], q.b[0], q.c[0]});
            const float y0 = std::min({q.a[1], q.b[1], q.c[1]}), y1 = std::max({q.a[1], q.b[1], q.c[1]});
            for (int y = static_cast<int>(std::floor(y0 / cell)); y <= static_cast<int>(std::floor(y1 / cell)); ++y)
                for (int x = static_cast<int>(std::floor(x0 / cell)); x <= static_cast<int>(std::floor(x1 / cell)); ++x)
                    g[key(x, y)].push_back(i);
        }
    }
    // GET_GROUND_Z stand-in: highest surface at (x, y) not above z0.
    bool ground(float x, float y, float z0, float& out) {
        ++probes;
        auto it = g.find(key(static_cast<int>(std::floor(x / cell)), static_cast<int>(std::floor(y / cell))));
        if (it == g.end()) return false;
        float best = -INFINITY;
        for (uint32_t i : it->second) {
            const Tri& q = t[i];
            const float v0x = q.b[0] - q.a[0], v0y = q.b[1] - q.a[1], v1x = q.c[0] - q.a[0], v1y = q.c[1] - q.a[1];
            const float den = v0x * v1y - v1x * v0y;
            if (std::fabs(den) < 1e-9f) continue;
            const float px = x - q.a[0], py = y - q.a[1];
            const float u = (px * v1y - v1x * py) / den, v = (v0x * py - px * v0y) / den;
            if (u < -1e-6f || v < -1e-6f || u + v > 1.0f + 1e-6f) continue;
            const float z = q.a[2] + u * (q.b[2] - q.a[2]) + v * (q.c[2] - q.a[2]);
            if (z <= z0 && z > best) best = z;
        }
        if (!std::isfinite(best)) return false;
        out = best;
        return true;
    }
};

struct Seg3 {
    float a[3], b[3];
};

float seg_dist(const float p[3], const Seg3& s) {
    float v[3], w[3];
    for (int k = 0; k < 3; ++k) v[k] = s.b[k] - s.a[k], w[k] = p[k] - s.a[k];
    const float l2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
    float t = l2 > 1e-12f ? (w[0] * v[0] + w[1] * v[1] + w[2] * v[2]) / l2 : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    float d2 = 0;
    for (int k = 0; k < 3; ++k) {
        const float e = s.a[k] + v[k] * t - p[k];
        d2 += e * e;
    }
    return std::sqrt(d2);
}

// Convex top edges of the mesh: an edge shared by an up-facing triangle (|nz| >= 0.65) and a steep one
// (|nz| <= 0.4) whose third vertex lies below the edge.
std::vector<Seg3> truth_edges(const World& w) {
    struct E {
        int up = -1, steep = -1;
    };
    auto q = [](float v) { return static_cast<int64_t>(std::llround(v * 1000.0)); };
    auto vk = [&](const float* p) {
        return (static_cast<uint64_t>(q(p[0]) & 0x1FFFFF) << 42) | (static_cast<uint64_t>(q(p[1]) & 0x1FFFFF) << 21) |
               static_cast<uint64_t>(q(p[2]) & 0x1FFFFF);
    };
    std::unordered_map<uint64_t, std::vector<std::pair<uint32_t, int>>> edges;  // key(min,max) -> (tri, third vertex)
    auto ek = [&](uint64_t a, uint64_t b) { return a < b ? a * 1000003ull ^ b : b * 1000003ull ^ a; };
    for (uint32_t i = 0; i < w.t.size(); ++i) {
        const Tri& t = w.t[i];
        const float* v[3] = {t.a, t.b, t.c};
        for (int k = 0; k < 3; ++k) edges[ek(vk(v[k]), vk(v[(k + 1) % 3]))].push_back({i, (k + 2) % 3});
    }
    std::vector<Seg3> out;
    for (auto& kv : edges) {
        if (kv.second.size() < 2) continue;
        int up = -1, st = -1;
        for (auto [ti, third] : kv.second) {
            const Tri& t = w.t[ti];
            const float ux = t.b[0] - t.a[0], uy = t.b[1] - t.a[1], uz = t.b[2] - t.a[2];
            const float vx = t.c[0] - t.a[0], vy = t.c[1] - t.a[1], vz = t.c[2] - t.a[2];
            const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
            const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (nl < 1e-9f) continue;
            const float az = std::fabs(nz / nl);
            if (az >= 0.65f) up = static_cast<int>(ti);
            else if (az <= 0.4f) {
                const float* v[3] = {t.a, t.b, t.c};
                const float* e0 = v[(third + 1) % 3];
                const float* e1 = v[(third + 2) % 3];
                if (v[third][2] < std::min(e0[2], e1[2]) - 0.03f) st = static_cast<int>(ti);
            }
            if (up >= 0 && st >= 0) {
                const Tri& s = w.t[static_cast<uint32_t>(st)];
                const float* v[3] = {s.a, s.b, s.c};
                int th = 0;
                for (auto [ti2, th2] : kv.second)
                    if (ti2 == static_cast<uint32_t>(st)) th = th2;
                Seg3 sg{};
                for (int k = 0; k < 3; ++k) sg.a[k] = v[(th + 1) % 3][k], sg.b[k] = v[(th + 2) % 3][k];
                out.push_back(sg);
                break;
            }
        }
    }
    return out;
}

struct SegGrid {
    float cell = 1.0f;
    std::unordered_map<uint64_t, std::vector<uint32_t>> g;
    const std::vector<Seg3>* s = nullptr;
    void build(const std::vector<Seg3>& v) {
        s = &v;
        for (uint32_t i = 0; i < v.size(); ++i) {
            const int x0 = static_cast<int>(std::floor(std::min(v[i].a[0], v[i].b[0]) / cell));
            const int x1 = static_cast<int>(std::floor(std::max(v[i].a[0], v[i].b[0]) / cell));
            const int y0 = static_cast<int>(std::floor(std::min(v[i].a[1], v[i].b[1]) / cell));
            const int y1 = static_cast<int>(std::floor(std::max(v[i].a[1], v[i].b[1]) / cell));
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) g[World::key(x, y)].push_back(i);
        }
    }
    float nearest(const float p[3]) const {
        float best = INFINITY;
        const int cx = static_cast<int>(std::floor(p[0] / cell)), cy = static_cast<int>(std::floor(p[1] / cell));
        for (int y = cy - 1; y <= cy + 1; ++y)
            for (int x = cx - 1; x <= cx + 1; ++x) {
                auto it = g.find(World::key(x, y));
                if (it == g.end()) continue;
                for (uint32_t i : it->second) best = std::min(best, seg_dist(p, (*s)[i]));
            }
        return best;
    }
};

// world_fine.cpp's probe rule (no cache, no retries).
Lattice simulate_lattice(World& w, float x, float y, float feet, int R, float step) {
    Lattice L;
    L.R = R;
    L.step = step;
    L.cix = static_cast<int>(std::lround(x / step));
    L.ciy = static_cast<int>(std::lround(y / step));
    const int N = 2 * R + 1;
    L.z.assign(static_cast<size_t>(N) * N, NAN);
    std::vector<float> start(L.z.size(), NAN);
    auto idx = [&](int i, int j) { return static_cast<size_t>(j + R) * N + static_cast<size_t>(i + R); };
    auto sgn = [](int v) { return (v > 0) - (v < 0); };
    for (int r = 0; r <= R; ++r)
        for (int dy = -r; dy <= r; ++dy)
            for (int dx = -r; dx <= r; ++dx) {
                if (std::max(std::abs(dx), std::abs(dy)) != r) continue;
                float st0 = feet + 2.5f;
                if (dx || dy) {
                    const int ix = dx - sgn(dx), iy = dy - sgn(dy);
                    const float zin = L.z[idx(ix, iy)];
                    if (std::isfinite(zin)) {
                        float rise = 0;
                        if (ix || iy) {
                            const float zin2 = L.z[idx(ix - sgn(ix), iy - sgn(iy))];
                            if (std::isfinite(zin2)) rise = std::clamp(zin - zin2, 0.0f, 4.0f);
                        }
                        st0 = zin + rise + 2.5f;
                    } else {
                        st0 = start[idx(ix, iy)];
                    }
                }
                start[idx(dx, dy)] = st0;
                float z = NAN;
                if (std::isfinite(st0) &&
                    w.ground(static_cast<float>(L.cix + dx) * step, static_cast<float>(L.ciy + dy) * step, st0, z))
                    L.z[idx(dx, dy)] = z;
            }
    return L;
}

struct ParkLip {
    float a[3], b[3], w;
};

std::vector<ParkLip> read_park(const char* path) {
    std::vector<ParkLip> out;
    std::ifstream f(path);
    std::string line;
    bool in = false;
    while (std::getline(f, line)) {
        if (line.find("kParkRails[]") != std::string::npos) in = true;
        else if (in && line.find("};") != std::string::npos) break;
        if (!in) continue;
        const size_t b = line.find('{');
        if (b == std::string::npos || line.find("\"lip\"") == std::string::npos) continue;
        ParkLip p{};
        if (std::sscanf(line.c_str() + b, "{%ff, %ff, %ff, %ff, %ff, %ff, %ff", &p.a[0], &p.a[1], &p.a[2], &p.b[0],
                        &p.b[1], &p.b[2], &p.w) == 7 &&
            line.find(", 0}") != std::string::npos)
            out.push_back(p);
    }
    return out;
}

const char* why_name(TResult::Why w) {
    static const char* n[] = {"ok", "fail", "no_top", "no_drop", "height", "soft", "closed"};
    return n[static_cast<int>(w)];
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: edges_harness <region.tris> <scenarios.txt> [park_rails_data.hpp] [key=value ...]\n");
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    World w;
    {
        std::ifstream f(argv[1], std::ios::binary);
        char m[4];
        uint32_t n = 0;
        f.read(m, 4);
        f.read(reinterpret_cast<char*>(&n), 4);
        if (std::memcmp(m, "TRIS", 4) != 0) return std::fprintf(stderr, "bad tris file\n"), 2;
        w.t.resize(n);
        f.read(reinterpret_cast<char*>(w.t.data()), static_cast<std::streamsize>(n) * 36);
    }
    w.build();
    Params p;
    std::vector<ParkLip> park;
    int argi = 3;
    if (argc > 3 && std::strchr(argv[3], '=') == nullptr) park = read_park(argv[argi++]);
    for (; argi < argc; ++argi) {  // key=value overrides
        char k[64] = {};
        float v = 0;
        if (std::sscanf(argv[argi], "%63[^=]=%f", k, &v) != 2) continue;
        const std::string key = k;
        if (key == "cand_drop") p.cand_drop = v;
        else if (key == "h_min") p.h_min = v;
        else if (key == "h_max") p.h_max = v;
        else if (key == "along") p.along = v;
        else if (key == "across") p.across = v;
        else if (key == "bisect") p.bisect = static_cast<int>(v);
        else if (key == "min_chain") p.min_chain = static_cast<int>(v);
        else if (key == "skip_terraces") p.skip_terraces = v != 0;
        else if (key == "ledges") p.ledges = v != 0;
        else if (key == "sharp") p.sharp = v;
        else if (key == "strip_max") p.strip_max = v;
        else if (key == "low_flat") p.low_flat = v;
        else if (key == "top_flat") p.top_flat = v;
        else std::printf("unknown key %s\n", k);
    }
    std::printf("world: %zu triangles\n", w.t.size());
    // Truth = the mesh's lips by the runtime's own rule (rails.rs is_lip): an edge of an up-facing triangle
    // (|nz| >= 0.65) where a ray down from 2.5 cm above the edge, 5 cm outside it, meets nothing within 7.6 cm below
    // the edge (2 of 3 samples). The shared-edge set (truth_edges) is printed for reference only.
    std::vector<Seg3> truth;
    {
        const size_t shared = truth_edges(w).size();
        const uint64_t p0 = w.probes;
        for (const Tri& t : w.t) {
            const float* v[3] = {t.a, t.b, t.c};
            const float ux = t.b[0] - t.a[0], uy = t.b[1] - t.a[1], uz = t.b[2] - t.a[2];
            const float vx = t.c[0] - t.a[0], vy = t.c[1] - t.a[1], vz = t.c[2] - t.a[2];
            const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
            const float nl = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (nl < 1e-9f || std::fabs(nz / nl) < 0.65f) continue;
            for (int k = 0; k < 3; ++k) {
                const float* a = v[k];
                const float* b = v[(k + 1) % 3];
                const float* c = v[(k + 2) % 3];
                const float ex = b[0] - a[0], ey = b[1] - a[1], L = std::hypot(ex, ey);
                if (L < 0.10f) continue;
                float ox = ey / L, oy = -ex / L;  // plan perpendicular, away from the third vertex
                if ((c[0] - a[0]) * ox + (c[1] - a[1]) * oy > 0) ox = -ox, oy = -oy;
                int lip = 0;
                for (int s = 1; s <= 3; ++s) {
                    const float f = static_cast<float>(s) * 0.25f;
                    const float px = a[0] + ex * f, py = a[1] + ey * f, pz = a[2] + (b[2] - a[2]) * f;
                    float g = NAN;
                    if (!w.ground(px + ox * 0.05f, py + oy * 0.05f, pz + 0.025f, g) || g < pz - 0.076f) ++lip;
                }
                if (lip >= 2) {
                    Seg3 sg{};
                    for (int q = 0; q < 3; ++q) sg.a[q] = a[q], sg.b[q] = b[q];
                    truth.push_back(sg);
                }
            }
        }
        std::printf("truth: %zu mesh lip edges (runtime lip rule, %llu probes); %zu shared convex edges (reference)\n",
                    truth.size(), static_cast<unsigned long long>(w.probes - p0), shared);
        w.probes = p0;
    }
    SegGrid tg;
    tg.build(truth);

    std::ifstream sc(argv[2]);
    std::string line;
    std::vector<Feature> all;
    std::unordered_set<uint64_t> done;  // the plugin's per-lattice-point cache
    uint64_t total_probes = 0, total_lattice = 0, total_transects = 0, total_cands = 0, ext_total = 0;
    std::map<std::string, uint32_t> why_count;
    auto t_start = std::chrono::steady_clock::now();
    std::vector<std::pair<float, float>> visited;
    while (std::getline(sc, line)) {
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("prof ", 0) == 0) {  // prof x y nx ny half step zstart: a height profile across a line
            float x = 0, y = 0, nx = 0, ny = 0, half = 1, stp = 0.05f, zs = 0;
            std::sscanf(line.c_str() + 5, "%f %f %f %f %f %f %f", &x, &y, &nx, &ny, &half, &stp, &zs);
            const float nl = std::hypot(nx, ny);
            nx /= nl, ny /= nl;
            std::printf("profile at (%.2f, %.2f) along (%.2f, %.2f), start z %.2f:\n ", x, y, nx, ny, zs);
            for (float s = -half; s <= half + 1e-4f; s += stp) {
                float g = NAN;
                if (!w.ground(x + nx * s, y + ny * s, zs, g)) g = NAN;
                std::printf(" %+.2f:%.3f", s, g);
            }
            std::printf("\n");
            continue;
        }
        std::istringstream is(line);
        std::string name;
        float x = 0, y = 0, z = 0, hx = 0, hy = 0, near_r = 12.0f;
        is >> name >> x >> y >> z;
        bool heading = false;
        if (is >> hx >> hy) heading = std::hypot(hx, hy) > 0;
        if (!(is >> near_r)) near_r = 12.0f;
        visited.push_back({x, y});
        Params q = p;
        q.near_r = near_r;
        const uint64_t p0 = w.probes;
        const Lattice L = simulate_lattice(w, x, y, z, 24, 0.5f);
        const uint64_t lat = w.probes - p0;
        total_lattice += lat;
        CandStats cs;
        auto skip = [&](float, float, uint64_t k) { return done.count(k) != 0; };
        std::vector<Candidate> cands = find_candidates(L, q, x, y, heading, hx, hy, skip, &cs);
        total_cands += cands.size();
        uint64_t pr = 0, tr = 0;
        std::vector<Feature> here;
        for (const Candidate& c : cands) {
            bool all_done = true;  // as the plugin: a candidate refined meanwhile (covered keys) is skipped
            for (uint64_t k : c.keys) all_done = all_done && done.count(k) != 0;
            if (all_done) continue;
            for (uint64_t k : c.keys) done.insert(k);
            CandRun run;
            run.begin(c, q);
            float px, py, pz;
            while (run.next(px, py, pz)) {
                float g = NAN;
                const bool ok = w.ground(px, py, pz, g);
                run.feed(ok, g);
            }
            for (int wy = 0; wy <= 6; ++wy)
                why_count[why_name(static_cast<TResult::Why>(wy))] += run.why_count(static_cast<TResult::Why>(wy));
            pr += run.probes();
            tr += run.transects();
            ext_total += run.extended();
            float t0 = 0, t1 = 0;
            if (run.covered(t0, t1))
                for (uint64_t k : covered_keys(c, t0, t1, L.step)) done.insert(k);
            std::vector<Feature> f = run.features();
            here.insert(here.end(), f.begin(), f.end());
        }
        total_probes += pr;
        total_transects += tr;
        std::printf("%-14s (%.1f, %.1f, %.2f): lattice %llu probes | %u edge points (%u terrace cells skipped, %u cached), "
                    "%u chains (%u short, %u wide, %u far) -> %zu candidates, %llu transects, %llu refine probes -> %zu "
                    "features\n",
                    name.c_str(), x, y, z, static_cast<unsigned long long>(lat), cs.points, cs.terrace_skips, cs.skipped,
                    cs.chains, cs.short_chains, cs.wide_chains, cs.far, cands.size(),
                    static_cast<unsigned long long>(tr), static_cast<unsigned long long>(pr), here.size());
        all.insert(all.end(), here.begin(), here.end());
    }
    const size_t before = all.size();
    const uint32_t dups = merge(all, p);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_start).count();
    std::printf("\ntransect outcomes:");
    for (auto& kv : why_count) std::printf(" %s %u", kv.first.c_str(), kv.second);
    std::printf("\nfeatures: %zu raw -> %u duplicates dropped -> %zu after joins | candidates %llu, transects %llu, refine "
                "probes %llu (%.1f per transect), %llu extension transects, lattice probes %llu | %.0f ms\n",
                before, dups, all.size(), static_cast<unsigned long long>(total_cands),
                static_cast<unsigned long long>(total_transects), static_cast<unsigned long long>(total_probes),
                total_transects ? static_cast<double>(total_probes) / static_cast<double>(total_transects) : 0.0,
                static_cast<unsigned long long>(ext_total), static_cast<unsigned long long>(total_lattice), ms);

    // accuracy: every lip sample vs the mesh's convex top edges
    std::vector<float> d;
    float len_r = 0, len_l = 0;
    uint32_t nr = 0, nl = 0;
    for (const Feature& f : all) {
        (f.type == 0 ? len_r : len_l) += f.len;
        (f.type == 0 ? nr : nl) += 1;
        std::vector<std::vector<P3>> ls;
        lips(f, ls);
        for (const auto& l : ls)
            for (size_t k = 0; k + 1 < l.size(); ++k) {
                const float L = std::hypot(l[k + 1].x - l[k].x, l[k + 1].y - l[k].y);
                const int n = std::max(1, static_cast<int>(L / 0.1f));
                for (int s = 0; s <= n; ++s) {
                    const float t = static_cast<float>(s) / static_cast<float>(n);
                    const float q3[3] = {l[k].x + (l[k + 1].x - l[k].x) * t, l[k].y + (l[k + 1].y - l[k].y) * t,
                                         l[k].z + (l[k + 1].z - l[k].z) * t};
                    d.push_back(tg.nearest(q3));
                }
            }
    }
    std::sort(d.begin(), d.end());
    auto pct = [&](float f) { return d.empty() ? NAN : d[std::min(d.size() - 1, static_cast<size_t>(f * d.size()))]; };
    size_t w3 = 0, w5 = 0, w10 = 0;
    for (float v : d) w3 += v <= 0.03f, w5 += v <= 0.05f, w10 += v <= 0.10f;
    std::printf("emitted: %u ridges (%.1f m), %u ledges (%.1f m); lip samples vs mesh convex top edges: %zu samples, "
                "median %.3f m, p90 %.3f m, within 3 cm %.0f %%, 5 cm %.0f %%, 10 cm %.0f %%\n",
                nr, len_r, nl, len_l, d.size(), pct(0.5f), pct(0.9f), d.empty() ? 0.0 : 100.0 * w3 / d.size(),
                d.empty() ? 0.0 : 100.0 * w5 / d.size(), d.empty() ? 0.0 : 100.0 * w10 / d.size());

    if (!park.empty()) {  // recall against the park's lip pairs near the visited points
        float tot = 0, cov = 0;
        uint32_t considered = 0;
        for (const ParkLip& pl : park) {
            const float L = std::hypot(pl.b[0] - pl.a[0], pl.b[1] - pl.a[1]);
            const int n = std::max(1, static_cast<int>(L / 0.1f));
            bool any = false;
            for (int s = 0; s <= n; ++s) {
                const float t = static_cast<float>(s) / static_cast<float>(n);
                const float q3[3] = {pl.a[0] + (pl.b[0] - pl.a[0]) * t, pl.a[1] + (pl.b[1] - pl.a[1]) * t,
                                     pl.a[2] + (pl.b[2] - pl.a[2]) * t};
                bool near_visit = false;
                for (auto& v : visited) near_visit |= std::hypot(q3[0] - v.first, q3[1] - v.second) <= 10.0f;
                if (!near_visit) continue;
                any = true;
                tot += L / static_cast<float>(n + 1);
                for (const Feature& f : all) {
                    float zz = 0;
                    if (line_dist(f.line, q3[0], q3[1], zz) <= std::max(0.10f, 0.5f * f.w + 0.05f) &&
                        std::fabs(zz - q3[2]) <= 0.08f) {
                        cov += L / static_cast<float>(n + 1);
                        break;
                    }
                }
            }
            considered += any;
        }
        std::printf("park lip pairs (table, kind 0) within 10 m of the visited points: %u, %.1f m; covered by an emitted "
                    "strip (plan <= max(0.10, w/2 + 0.05), |dz| <= 0.08): %.1f m = %.0f %%\n",
                    considered, tot, cov, tot > 0 ? 100.0 * cov / tot : 0.0);
    }
    std::printf("\nfeature list (type w h len transects: first -> last point):\n");
    for (const Feature& f : all) {
        std::vector<std::vector<P3>> ls;
        lips(f, ls);
        std::vector<float> fd;
        for (const auto& l : ls)
            for (const P3& q : l) {
                const float q3[3] = {q.x, q.y, q.z};
                fd.push_back(tg.nearest(q3));
            }
        std::sort(fd.begin(), fd.end());
        std::printf("  [lip-edge %.3f m] ", fd.empty() ? -1.0f : fd[fd.size() / 2]);
        std::printf("%s w %.2f h %.2f len %5.2f n %3u open %u: (%.2f, %.2f, %.2f) -> (%.2f, %.2f, %.2f) [%zu pts]\n",
                    f.type == 0 ? "ridge" : "ledge", f.w, f.h, f.len, f.transects, f.open, f.line.front().x,
                    f.line.front().y, f.line.front().z, f.line.back().x, f.line.back().y, f.line.back().z, f.line.size());
    }
    return 0;
}
