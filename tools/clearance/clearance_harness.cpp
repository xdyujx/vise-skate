// vise-skate tools: offline check + timing of the rail clearance pass (2026-12-09 clearfast; src/rail_clearance.*).
// Runs the old 0.8.2 pass (a verbatim copy of world_rails.cpp clear_volumes before clearfast, below as ref_clear) and
// the new passes (serial, chunked, chunked on a pool) on the same input and checks that every output is byte-identical:
// the composed set and its kinds, the audit snapshots (pre / post), the per-rail clip counts and kinds, the counters.
//
// Input, either:
//   replay <capture.skcl>            a capture written by the plugin (Rails page Dump: plugins\skate\clearance_<n>.skcl)
//   synth <skate_dir> <x> <y> <z>    a composed set built from the installed data around a point: world cache tiles
//                                    within 64 m (kind 21, as wcache_push_radius), a 1.5 m heightfield over the tile
//                                    surfaces (kind 0), the nearest 250 map rails within 60 m (rails\prebake cells) as
//                                    the emitted set, with the plugin's volumes (clr::make_vol, ini defaults)
// Options: --runs N (timing repeats, default 15), --threads N (pool workers, default 4), --chunk N (default 4096),
//          --write <file> (save the input as a capture).
// Not part of the plugin build.
//
// Build (x64 Native Tools prompt, from this folder):
//   cl /nologo /std:c++20 /EHsc /O2 /W4 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /I..\..\src /I<SK8V>\host\include clearance_harness.cpp ..\..\src\rail_clearance.cpp cabinet.lib
#define _CRT_SECURE_NO_WARNINGS
#include "rail_clearance.hpp"
#include "world_cache_core.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace clr;

// ---- input ------------------------------------------------------------------------------------------------------

struct Input {
    std::vector<SvHostTri> tris;
    std::vector<uint8_t> kinds;
    std::vector<SegNear> segs;
    std::vector<Vol> vols;
    float near_lo[2] = {INFINITY, INFINITY}, near_hi[2] = {-INFINITY, -INFINITY};
    uint32_t nrails = 0;
    Opts o;
};

#pragma pack(push, 1)
struct CapHeader {  // the plugin's capture (world_rails.cpp write_capture)
    char magic[4];  // "SKCL"
    uint32_t version;  // 1
    uint32_t ntris, nsegs, nvols, nrails, flags;  // flags: bit 0 clearance, bit 1 audit_before
    float near_lo[2], near_hi[2];
    uint32_t sz_tri, sz_seg, sz_vol;
    uint8_t rail_kind[256];
};
#pragma pack(pop)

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

static bool load_capture(const std::string& p, Input& in) {
    const auto b = slurp(p);
    CapHeader h;
    if (b.size() < sizeof(h)) return false;
    std::memcpy(&h, b.data(), sizeof(h));
    if (std::memcmp(h.magic, "SKCL", 4) != 0 || h.version != 1 || h.sz_tri != sizeof(SvHostTri) ||
        h.sz_seg != sizeof(SegNear) || h.sz_vol != sizeof(Vol))
        return std::printf("capture: bad header / struct sizes\n"), false;
    const size_t need = sizeof(h) + size_t(h.ntris) * (sizeof(SvHostTri) + 1) + size_t(h.nsegs) * sizeof(SegNear) +
                        size_t(h.nvols) * sizeof(Vol);
    if (b.size() != need) return std::printf("capture: size %zu, want %zu\n", b.size(), need), false;
    size_t o = sizeof(h);
    in.tris.resize(h.ntris), in.kinds.resize(h.ntris), in.segs.resize(h.nsegs), in.vols.resize(h.nvols);
    std::memcpy(in.tris.data(), b.data() + o, h.ntris * sizeof(SvHostTri)), o += h.ntris * sizeof(SvHostTri);
    std::memcpy(in.kinds.data(), b.data() + o, h.ntris), o += h.ntris;
    std::memcpy(in.segs.data(), b.data() + o, h.nsegs * sizeof(SegNear)), o += h.nsegs * sizeof(SegNear);
    std::memcpy(in.vols.data(), b.data() + o, h.nvols * sizeof(Vol));
    in.near_lo[0] = h.near_lo[0], in.near_lo[1] = h.near_lo[1], in.near_hi[0] = h.near_hi[0], in.near_hi[1] = h.near_hi[1];
    in.nrails = h.nrails;
    in.o.clearance = (h.flags & 1u) != 0, in.o.audit_before = (h.flags & 2u) != 0;
    for (int k = 0; k < 256; ++k) in.o.rail_kind[k] = h.rail_kind[k] != 0;
    return true;
}

static bool save_capture(const std::string& p, const Input& in) {
    CapHeader h{};
    std::memcpy(h.magic, "SKCL", 4);
    h.version = 1;
    h.ntris = static_cast<uint32_t>(in.tris.size()), h.nsegs = static_cast<uint32_t>(in.segs.size());
    h.nvols = static_cast<uint32_t>(in.vols.size()), h.nrails = in.nrails;
    h.flags = (in.o.clearance ? 1u : 0u) | (in.o.audit_before ? 2u : 0u);
    h.near_lo[0] = in.near_lo[0], h.near_lo[1] = in.near_lo[1], h.near_hi[0] = in.near_hi[0], h.near_hi[1] = in.near_hi[1];
    h.sz_tri = sizeof(SvHostTri), h.sz_seg = sizeof(SegNear), h.sz_vol = sizeof(Vol);
    for (int k = 0; k < 256; ++k) h.rail_kind[k] = in.o.rail_kind[k] ? 1 : 0;
    FILE* f = std::fopen(p.c_str(), "wb");
    if (!f) return false;
    std::fwrite(&h, sizeof(h), 1, f);
    std::fwrite(in.tris.data(), sizeof(SvHostTri), in.tris.size(), f);
    std::fwrite(in.kinds.data(), 1, in.kinds.size(), f);
    std::fwrite(in.segs.data(), sizeof(SegNear), in.segs.size(), f);
    std::fwrite(in.vols.data(), sizeof(Vol), in.vols.size(), f);
    std::fclose(f);
    return true;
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
    if (!wcache_core::parse(b.data(), b.size(), cx, cy, *t, why)) return nullptr;
    wcache_core::build_surfaces(*t, 0.5f);
    slot = std::move(t);
    return slot.get();
}

static bool synth(float px, float py, float pz, Input& in) {
    // world cache tiles within 64 m, nearest first (world_cache.cpp push order), at most 400k triangles
    std::vector<std::pair<float, const wcache_core::Tile*>> tv;
    for (int cx = static_cast<int>(std::floor((px - 64) / 64)); cx <= static_cast<int>(std::floor((px + 64) / 64)); ++cx)
        for (int cy = static_cast<int>(std::floor((py - 64) / 64)); cy <= static_cast<int>(std::floor((py + 64) / 64)); ++cy) {
            const wcache_core::Tile* t = tile(cx, cy);
            if (!t) continue;
            const float qx = std::clamp(px, cx * 64.0f, cx * 64.0f + 64), qy = std::clamp(py, cy * 64.0f, cy * 64.0f + 64);
            const float d = std::hypot(qx - px, qy - py);
            if (d <= 64.0f) tv.push_back({d, t});
        }
    std::sort(tv.begin(), tv.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    // heightfield first (kind 0), as the push composes it: 57 x 57 points at 1.5 m on the tile surfaces
    const int N = 57;
    const float step = 1.5f, half = (N - 1) * step * 0.5f;
    std::vector<float> hz(static_cast<size_t>(N) * N, NAN);
    for (int j = 0; j < N; ++j)
        for (int i = 0; i < N; ++i) {
            const float x = px - half + i * step, y = py - half + j * step;
            const wcache_core::Tile* t = tile(static_cast<int>(std::floor(x / 64)), static_cast<int>(std::floor(y / 64)));
            float z = 0;
            if (t && wcache_core::surface_below(*t, x, y, pz + 2.0f, z)) hz[static_cast<size_t>(j) * N + i] = z;
        }
    for (int j = 0; j + 1 < N; ++j)
        for (int i = 0; i + 1 < N; ++i) {
            auto P = [&](int a, int b) {
                return SvVec3{px - half + a * step, py - half + b * step, hz[static_cast<size_t>(b) * N + a]};
            };
            const SvVec3 a = P(i, j), b = P(i + 1, j), c = P(i + 1, j + 1), d = P(i, j + 1);
            if (!std::isfinite(a.z + b.z + c.z + d.z)) continue;
            in.tris.push_back({a, b, c, 0});
            in.tris.push_back({a, c, d, 0});
        }
    in.kinds.resize(in.tris.size(), 0);
    size_t wc = 0;
    for (const auto& [d, t] : tv) {
        (void)d;
        if (wc + t->tris.size() > 400000 && wc) break;
        in.tris.insert(in.tris.end(), t->tris.begin(), t->tris.end());
        wc += t->tris.size();
    }
    in.kinds.resize(in.tris.size(), 21);
    // map rails within 60 m (|dz| < 40), nearest 250
    struct MR {
        float d;
        uint8_t kind;
        std::vector<P3> pts;
    };
    std::vector<MR> mr;
    for (int cx = static_cast<int>(std::floor((px - 60) / 64)); cx <= static_cast<int>(std::floor((px + 60) / 64)); ++cx)
        for (int cy = static_cast<int>(std::floor((py - 60) / 64)); cy <= static_cast<int>(std::floor((py + 60) / 64)); ++cy) {
            const auto b = slurp(g_dir + "\\rails\\prebake\\" + std::to_string(cx) + "_" + std::to_string(cy) + ".bin");
            if (b.size() < 24) continue;
            uint32_t count = 0;
            std::memcpy(&count, b.data() + 16, 4);
            size_t o = 24;
            for (uint32_t i = 0; i < count && o + 16 <= b.size(); ++i) {
                MR r;
                r.kind = b[o];
                const uint8_t np = b[o + 2];
                o += 16;
                r.pts.resize(np);
                for (uint8_t k = 0; k < np; ++k, o += 12) std::memcpy(&r.pts[k], b.data() + o, 12);
                if (np < 2) continue;
                float best = INFINITY;
                for (const P3& p : r.pts)
                    if (std::fabs(p.z - pz) < 40.0f) best = std::min(best, std::hypot(p.x - px, p.y - py));
                if (best > 60.0f) continue;
                r.d = best;
                mr.push_back(std::move(r));
            }
        }
    std::sort(mr.begin(), mr.end(), [](const MR& a, const MR& b) { return a.d < b.d; });
    if (mr.size() > 250) mr.resize(250);
    // volumes as world_rails.cpp rebuild() (ini defaults: rails_box_width 0.05, clear_side 0.11, below 0.086, above
    // 0.48, end 0.05, clear_lips_below 0; map rails are open on both sides)
    const float hw = 0.025f, side = hw + 0.11f;
    for (uint32_t ri = 0; ri < mr.size(); ++ri) {
        const MR& r = mr[ri];
        for (size_t k = 0; k + 1 < r.pts.size(); ++k) {
            Seg sg{r.pts[k], r.pts[k + 1], 0, 0, 0};
            sg.L = std::hypot(sg.b.x - sg.a.x, sg.b.y - sg.a.y);
            if (sg.L > 1e-5f) sg.ux = (sg.b.x - sg.a.x) / sg.L, sg.uy = (sg.b.y - sg.a.y) / sg.L;
            if (sg.L < 1e-5f) continue;
            SegNear sn{};
            sn.vol0 = static_cast<uint32_t>(in.vols.size());
            if (r.kind == 0) in.vols.push_back(make_vol(sg, side, side, 0.008f, 0.48f, 0.05f, ri));
            else in.vols.push_back(make_vol(sg, side, side, -0.086f, 0.48f, 0.05f, ri));
            sn.nvol = static_cast<uint32_t>(in.vols.size()) - sn.vol0;
            sn.lo[0] = std::min(sg.a.x, sg.b.x) - 0.25f, sn.hi[0] = std::max(sg.a.x, sg.b.x) + 0.25f;
            sn.lo[1] = std::min(sg.a.y, sg.b.y) - 0.25f, sn.hi[1] = std::max(sg.a.y, sg.b.y) + 0.25f;
            sn.lo[2] = std::min(sg.a.z, sg.b.z) - 0.30f, sn.hi[2] = std::max(sg.a.z, sg.b.z) + 0.60f;
            for (uint32_t v = sn.vol0; v < sn.vol0 + sn.nvol; ++v)
                for (int a = 0; a < 3; ++a)
                    sn.lo[a] = std::min(sn.lo[a], in.vols[v].lo[a]), sn.hi[a] = std::max(sn.hi[a], in.vols[v].hi[a]);
            for (int a = 0; a < 2; ++a)
                in.near_lo[a] = std::min(in.near_lo[a], sn.lo[a]), in.near_hi[a] = std::max(in.near_hi[a], sn.hi[a]);
            in.segs.push_back(sn);
        }
    }
    in.nrails = static_cast<uint32_t>(mr.size());
    for (int k : {4, 11, 17, 18, 19, 20}) in.o.rail_kind[k] = true;
    std::printf("synth at (%.1f, %.1f, %.1f): %zu tiles, %zu triangles (%zu heightfield, %zu world cache), %u map rails, "
                "%zu segments, %zu volumes\n",
                px, py, pz, tv.size(), in.tris.size(), in.tris.size() - wc, wc, in.nrails, in.segs.size(), in.vols.size());
    return !in.tris.empty();
}

// ---- the old pass (world_rails.cpp clear_volumes at main 738eb82, State replaced by explicit inputs) ------------

struct RefOut {
    std::vector<SvHostTri> out, pre_t, post_t;
    std::vector<uint8_t> out_k, pre_k, post_k;
    std::vector<uint32_t> clear_n, clear_kinds;  // per rail
    uint32_t c_removed = 0, c_clipped = 0, c_pieces = 0, c_kinds = 0, c_intruded = 0;
};

static void ref_clear(const Input& in, std::vector<SvHostTri> all, std::vector<uint8_t> kinds, RefOut& s) {
    s.pre_t.clear(), s.pre_k.clear(), s.post_t.clear(), s.post_k.clear();
    s.clear_n.assign(in.nrails, 0), s.clear_kinds.assign(in.nrails, 0);
    s.c_removed = s.c_clipped = s.c_pieces = s.c_kinds = s.c_intruded = 0;
    if (in.segs.empty()) {
        s.out = all, s.out_k = kinds;
        return;
    }
    kinds.resize(all.size(), 0);
    const float ext = std::max(in.near_hi[0] - in.near_lo[0], in.near_hi[1] - in.near_lo[1]);
    const float cell = std::max(1.0f, ext / 256.0f);
    const int gw = std::max(1, static_cast<int>(std::ceil((in.near_hi[0] - in.near_lo[0]) / cell)) + 1);
    const int gh = std::max(1, static_cast<int>(std::ceil((in.near_hi[1] - in.near_lo[1]) / cell)) + 1);
    static std::vector<uint32_t> start, items, stamp;
    start.assign(static_cast<size_t>(gw) * gh + 1, 0);
    auto cells = [&](float lx, float ly, float hx, float hy, int& x0, int& y0, int& x1, int& y1) {
        x0 = std::clamp(static_cast<int>(std::floor((lx - in.near_lo[0]) / cell)), 0, gw - 1);
        y0 = std::clamp(static_cast<int>(std::floor((ly - in.near_lo[1]) / cell)), 0, gh - 1);
        x1 = std::clamp(static_cast<int>(std::floor((hx - in.near_lo[0]) / cell)), 0, gw - 1);
        y1 = std::clamp(static_cast<int>(std::floor((hy - in.near_lo[1]) / cell)), 0, gh - 1);
    };
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<uint32_t> fill;
        if (pass == 1) {
            for (size_t i = 1; i < start.size(); ++i) start[i] += start[i - 1];
            items.assign(start.back(), 0);
            fill.assign(start.begin(), start.end() - 1);
        }
        for (uint32_t k = 0; k < in.segs.size(); ++k) {
            const SegNear& sn = in.segs[k];
            int x0, y0, x1, y1;
            cells(sn.lo[0], sn.lo[1], sn.hi[0], sn.hi[1], x0, y0, x1, y1);
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const size_t c = static_cast<size_t>(y) * gw + x;
                    if (pass == 0) ++start[c + 1];
                    else items[fill[c]++] = k;
                }
        }
    }
    stamp.assign(in.segs.size(), 0);
    uint32_t tag = 0;
    std::vector<SvHostTri>& out = s.out;
    std::vector<uint8_t>& out_k = s.out_k;
    out.clear();
    out_k.clear();
    out.reserve(all.size() + 256);
    out_k.reserve(all.size() + 256);
    std::vector<uint32_t> cand;
    std::vector<Poly> a, b;
    for (size_t i = 0; i < all.size(); ++i) {
        const SvHostTri& t = all[i];
        const uint8_t kd = kinds[i];
        const float lo[3] = {std::min({t.a.x, t.b.x, t.c.x}), std::min({t.a.y, t.b.y, t.c.y}), std::min({t.a.z, t.b.z, t.c.z})};
        const float hi[3] = {std::max({t.a.x, t.b.x, t.c.x}), std::max({t.a.y, t.b.y, t.c.y}), std::max({t.a.z, t.b.z, t.c.z})};
        if (in.o.rail_kind[kd] || !std::isfinite(lo[0] + lo[1] + lo[2] + hi[0] + hi[1] + hi[2]) ||
            hi[0] < in.near_lo[0] || lo[0] > in.near_hi[0] || hi[1] < in.near_lo[1] || lo[1] > in.near_hi[1]) {
            out.push_back(t);
            out_k.push_back(kd);
            continue;
        }
        int x0, y0, x1, y1;
        cells(lo[0], lo[1], hi[0], hi[1], x0, y0, x1, y1);
        cand.clear();
        ++tag;
        const bool scan_all = static_cast<size_t>(x1 - x0 + 1) * static_cast<size_t>(y1 - y0 + 1) > in.segs.size();
        auto consider = [&](uint32_t k) {
            if (stamp[k] == tag) return;
            stamp[k] = tag;
            const SegNear& sn = in.segs[k];
            for (int ax = 0; ax < 3; ++ax)
                if (hi[ax] < sn.lo[ax] || lo[ax] > sn.hi[ax]) return;
            cand.push_back(k);
        };
        if (scan_all) {
            for (uint32_t k = 0; k < in.segs.size(); ++k) consider(k);
        } else {
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const size_t c = static_cast<size_t>(y) * gw + x;
                    for (uint32_t q = start[c]; q < start[c + 1]; ++q) consider(items[q]);
                }
        }
        if (cand.empty()) {
            out.push_back(t);
            out_k.push_back(kd);
            continue;
        }
        if (in.o.audit_before) s.pre_t.push_back(t), s.pre_k.push_back(kd);
        bool touched = false;
        if (in.o.clearance) {
            a.clear();
            Poly p0;
            p0.n = 3;
            p0.v[0] = {t.a.x, t.a.y, t.a.z}, p0.v[1] = {t.b.x, t.b.y, t.b.z}, p0.v[2] = {t.c.x, t.c.y, t.c.z};
            a.push_back(p0);
            for (uint32_t k : cand) {
                const SegNear& sn = in.segs[k];
                for (uint32_t v = sn.vol0; v < sn.vol0 + sn.nvol; ++v) {
                    const Vol& vol = in.vols[v];
                    b.clear();
                    bool hit = false;
                    for (const Poly& p : a) {
                        if (!box_overlap(p, vol.lo, vol.hi)) {
                            b.push_back(p);
                            continue;
                        }
                        if (subtract(p, vol, b)) hit = true;
                    }
                    if (hit) {
                        touched = true;
                        ++s.clear_n[vol.rail];
                        s.clear_kinds[vol.rail] |= 1u << std::min<uint32_t>(kd, 15u);
                    }
                    a.swap(b);
                    if (a.size() > 512) break;
                }
                if (a.size() > 512) break;
            }
        }
        if (!touched) {
            out.push_back(t);
            out_k.push_back(kd);
            s.post_t.push_back(t), s.post_k.push_back(kd);
            continue;
        }
        ++s.c_intruded;
        s.c_kinds |= 1u << std::min<uint32_t>(kd, 15u);
        uint32_t made = 0;
        for (const Poly& p : a)
            for (int k = 1; k + 1 < p.n; ++k) {
                const SvHostTri nt{{p.v[0].x, p.v[0].y, p.v[0].z}, {p.v[k].x, p.v[k].y, p.v[k].z},
                                   {p.v[k + 1].x, p.v[k + 1].y, p.v[k + 1].z}, t.material};
                Poly tp;
                tp.n = 3, tp.v[0] = p.v[0], tp.v[1] = p.v[k], tp.v[2] = p.v[k + 1];
                if (poly_area(tp) < 1e-7f) continue;
                out.push_back(nt);
                out_k.push_back(kd);
                s.post_t.push_back(nt), s.post_k.push_back(kd);
                ++made;
            }
        if (made) ++s.c_clipped, s.c_pieces += made;
        else ++s.c_removed;
    }
}

// ---- compare ----------------------------------------------------------------------------------------------------

template <class T>
static bool same(const std::vector<T>& a, const std::vector<T>& b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0);
}

static bool check(const char* name, const Input& in, const RefOut& ref, const Result& r) {
    std::vector<uint32_t> n(in.nrails, 0), k(in.nrails, 0);
    for (const RailHit& h : r.hits) ++n[h.rail], k[h.rail] |= h.kind_bit;
    const bool ok_out = same(ref.out, r.out) && same(ref.out_k, r.out_k);
    const bool ok_snap = same(ref.pre_t, r.pre_t) && same(ref.pre_k, r.pre_k) && same(ref.post_t, r.post_t) &&
                         same(ref.post_k, r.post_k);
    const bool ok_rail = n == ref.clear_n && k == ref.clear_kinds;
    const bool ok_cnt = ref.c_removed == r.removed && ref.c_clipped == r.clipped && ref.c_pieces == r.pieces &&
                        ref.c_kinds == r.kinds && ref.c_intruded == r.intruded;
    std::printf("  %-22s output %s (%zu tris), snapshots %s (pre %zu, post %zu), per-rail counts %s, counters %s\n", name,
                ok_out ? "SAME" : "DIFFERENT", r.out.size(), ok_snap ? "SAME" : "DIFFERENT", r.pre_t.size(),
                r.post_t.size(), ok_rail ? "SAME" : "DIFFERENT", ok_cnt ? "SAME" : "DIFFERENT");
    return ok_out && ok_snap && ok_rail && ok_cnt;
}

static double now_us() {
    return static_cast<double>(
               std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()) *
           1e-3;
}

struct Stat {
    std::vector<double> v;
    void add(double x) { v.push_back(x); }
    double med() {
        std::sort(v.begin(), v.end());
        return v.empty() ? 0 : v[v.size() / 2];
    }
    double max() const { return v.empty() ? 0 : *std::max_element(v.begin(), v.end()); }
};

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("usage: %s replay <capture.skcl> | synth <skate_dir> <x> <y> <z>  [--runs N] [--threads N] [--chunk N] "
                    "[--write file]\n",
                    argv[0]);
        return 2;
    }
    Input in;
    int ai = 0;
    if (std::strcmp(argv[1], "replay") == 0) {
        if (!load_capture(argv[2], in)) return 1;
        std::printf("capture %s: %zu triangles, %zu segments, %zu volumes, %u rails\n", argv[2], in.tris.size(),
                    in.segs.size(), in.vols.size(), in.nrails);
        ai = 3;
    } else if (std::strcmp(argv[1], "synth") == 0 && argc >= 6) {
        g_dir = argv[2];
        if (!synth(static_cast<float>(std::atof(argv[3])), static_cast<float>(std::atof(argv[4])),
                   static_cast<float>(std::atof(argv[5])), in))
            return 1;
        ai = 6;
    } else {
        return 2;
    }
    int runs = 15, threads = 4;
    uint32_t chunk = 4096;
    for (; ai + 1 < argc; ai += 2) {
        if (!std::strcmp(argv[ai], "--runs")) runs = std::atoi(argv[ai + 1]);
        else if (!std::strcmp(argv[ai], "--threads")) threads = std::atoi(argv[ai + 1]);
        else if (!std::strcmp(argv[ai], "--chunk")) chunk = static_cast<uint32_t>(std::atoi(argv[ai + 1]));
        else if (!std::strcmp(argv[ai], "--clip")) in.o.clearance = std::atoi(argv[ai + 1]) != 0;
        else if (!std::strcmp(argv[ai], "--write"))
            std::printf("capture written: %s\n", save_capture(argv[ai + 1], in) ? argv[ai + 1] : "FAILED");
    }
    Index idx;
    const double ti = now_us();
    idx.build(in.segs, in.near_lo, in.near_hi);
    const double idx_us = now_us() - ti;
    Volumes v;
    v.segs = in.segs.data(), v.nsegs = in.segs.size(), v.vols = in.vols.data(), v.idx = &idx;
    v.near_lo[0] = in.near_lo[0], v.near_lo[1] = in.near_lo[1], v.near_hi[0] = in.near_hi[0], v.near_hi[1] = in.near_hi[1];

    if (std::getenv("CLR_PROBE")) {  // where the time goes: the bbox + near box + tree test alone
        for (int rep = 0; rep < 3; ++rep) {
            double t0 = now_us();
            size_t nnear = 0, anyc = 0;
            for (const SvHostTri& t : in.tris) {
                const float lo[3] = {std::min({t.a.x, t.b.x, t.c.x}), std::min({t.a.y, t.b.y, t.c.y}), std::min({t.a.z, t.b.z, t.c.z})};
                const float hi[3] = {std::max({t.a.x, t.b.x, t.c.x}), std::max({t.a.y, t.b.y, t.c.y}), std::max({t.a.z, t.b.z, t.c.z})};
                if (!std::isfinite(lo[0] + lo[1] + lo[2] + hi[0] + hi[1] + hi[2]) || hi[0] < in.near_lo[0] ||
                    lo[0] > in.near_hi[0] || hi[1] < in.near_lo[1] || lo[1] > in.near_hi[1])
                    continue;
                ++nnear;
                if (idx.any(lo, hi)) ++anyc;
            }
            std::printf("probe: %zu near the rails' box, %zu meet a near box: %.0f us\n", nnear, anyc, now_us() - t0);
            t0 = now_us();
            size_t c2 = 0;
            for (const SvHostTri& t : in.tris) {
                const float lo0 = std::min(std::min(t.a.x, t.b.x), t.c.x), hi0 = std::max(std::max(t.a.x, t.b.x), t.c.x);
                const float lo1 = std::min(std::min(t.a.y, t.b.y), t.c.y), hi1 = std::max(std::max(t.a.y, t.b.y), t.c.y);
                c2 += !(hi0 < in.near_lo[0] || lo0 > in.near_hi[0] || hi1 < in.near_lo[1] || lo1 > in.near_hi[1]);
            }
            std::printf("probe: plain 2D box test %zu: %.0f us\n", c2, now_us() - t0);
            t0 = now_us();
            size_t c4 = 0;
            for (const SvHostTri& t : in.tris) {
                const float lo[3] = {std::min(std::min(t.a.x, t.b.x), t.c.x), std::min(std::min(t.a.y, t.b.y), t.c.y), std::min(std::min(t.a.z, t.b.z), t.c.z)};
                const float hi[3] = {std::max(std::max(t.a.x, t.b.x), t.c.x), std::max(std::max(t.a.y, t.b.y), t.c.y), std::max(std::max(t.a.z, t.b.z), t.c.z)};
                if (hi[0] < in.near_lo[0] || lo[0] > in.near_hi[0] || hi[1] < in.near_lo[1] || lo[1] > in.near_hi[1]) continue;
                c4 += idx.any(lo, hi);
            }
            std::printf("probe: 3D bbox + near + tree %zu: %.0f us\n", c4, now_us() - t0);
            t0 = now_us();
            size_t c3 = 0;
            for (const SvHostTri& t : in.tris) {
                const float lo[3] = {std::min({t.a.x, t.b.x, t.c.x}), std::min({t.a.y, t.b.y, t.c.y}), std::min({t.a.z, t.b.z, t.c.z})};
                const float hi[3] = {std::max({t.a.x, t.b.x, t.c.x}), std::max({t.a.y, t.b.y, t.c.y}), std::max({t.a.z, t.b.z, t.c.z})};
                c3 += std::isfinite(lo[0] + lo[1] + lo[2] + hi[0] + hi[1] + hi[2]);
            }
            std::printf("probe: init-list bbox + isfinite %zu: %.0f us\n", c3, now_us() - t0);
        }
    }
    RefOut ref;
    Stat t_ref, t_ser, t_chk, t_pool, t_pool_p1, t_pool_p2, t_pool_join, t_pool_work;
    Result r;
    Pool* pool = threads > 0 ? new Pool(threads) : nullptr;
    bool ok = true;
    for (int it = 0; it < runs; ++it) {
        double t0 = now_us();
        ref_clear(in, in.tris, in.kinds, ref);
        t_ref.add(now_us() - t0);
        // (the copies of the input inside ref_clear are part of its call here: measured separately below)
        t0 = now_us();
        run_serial(in.tris.data(), in.kinds.data(), in.tris.size(), v, in.o, r);
        t_ser.add(now_us() - t0);
        if (it == 0) {
            std::printf("results vs the old pass (%u triangles intruded, %u clipped into %u pieces, %u removed):\n",
                        ref.c_intruded, ref.c_clipped, ref.c_pieces, ref.c_removed);
            ok &= check("serial", in, ref, r);
        }
        t0 = now_us();
        run_chunked(in.tris.data(), in.kinds.data(), in.tris.size(), v, in.o, r, nullptr, chunk);
        t_chk.add(now_us() - t0);
        if (it == 0) ok &= check("chunked, 1 thread", in, ref, r);
        if (pool) {
            t0 = now_us();
            run_chunked(in.tris.data(), in.kinds.data(), in.tris.size(), v, in.o, r, pool, chunk);
            t_pool.add(now_us() - t0);
            t_pool_p1.add(r.phase1_us), t_pool_p2.add(r.phase2_us), t_pool_join.add(r.join_us), t_pool_work.add(r.worker_us);
            if (it == 0) {
                char nm[64];
                std::snprintf(nm, sizeof(nm), "pool, %d+1 threads", threads);
                ok &= check(nm, in, ref, r);
            }
        }
    }
    // the copy the old pass did not make (ref_clear takes its inputs by value)
    Stat t_copy;
    for (int it = 0; it < runs; ++it) {
        const double t0 = now_us();
        std::vector<SvHostTri> c1 = in.tris;
        std::vector<uint8_t> c2 = in.kinds;
        t_copy.add(now_us() - t0);
        if (c1.size() != in.tris.size() || c2.size() != in.kinds.size()) return 3;
    }
    const double copy = t_copy.med();
    std::printf("timing, median of %d runs (max):\n", runs);
    std::printf("  old pass (incl. its grid build)   %8.0f us (%.0f)\n", t_ref.med() - copy, t_ref.max() - copy);
    std::printf("  grid build once per rail set      %8.0f us\n", idx_us);
    std::printf("  serial                            %8.0f us (%.0f)\n", t_ser.med(), t_ser.max());
    std::printf("  chunked, 1 thread (chunk %u)    %8.0f us (%.0f)\n", chunk, t_chk.med(), t_chk.max());
    if (pool)
        std::printf("  pool %d+1 threads                  %8.0f us (%.0f) = phase 1 %.0f + join %.0f + phase 2 %.0f; busy "
                    "time summed %.0f us\n",
                    threads, t_pool.med(), t_pool.max(), t_pool_p1.med(), t_pool_join.med(), t_pool_p2.med(), t_pool_work.med());
    std::printf("%s\n", ok ? "ALL SAME" : "MISMATCH");
    return ok ? 0 : 1;
}
