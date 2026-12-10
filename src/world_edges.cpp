// vise-skate: second-pass skatable edges (2026-12-09 automesh). See world_edges.hpp and
// code/brain/world/skate/notes/2026-12-09-automesh-pass2.md.
//
// Natives and evidence:
//   GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD 0x9CE61954D5D63565: v3, ptr f32, ptr v3 -> b; outputs 16-byte aligned
//     [as world_walls ground_probe / world_fine; in game since 0.6.0]. Returns the highest surface below the start
//     point [behaviour the fine grid relies on; the offline harness models it the same way].

#include "world_edges.hpp"

#include "edges_core.hpp"
#include "world_bake.hpp"
#include "world_fine.hpp"
#include "world_rails.hpp"
#include "world_walls.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace edges {
namespace {

namespace nh {
constexpr uint64_t GET_GROUND_Z_AND_NORMAL = 0x9CE61954D5D63565ull;  // v3, ptr f32, ptr v3 -> b
}  // namespace nh

using edges_core::Candidate;
using edges_core::CandRun;
using edges_core::Feature;
using edges_core::P3;

struct alignas(16) Out16 {
    float v[4];
};

struct Cfg {
    bool on = false;
    edges_core::Params p;
    int probes_per_tick = 40;
    float tick_us = 800.0f;
    float cache_s = 300.0f;  // a refined lattice point is not refined again for this long (0: until out of range)
    float keep = 60.0f;      // features / cache entries farther than this from the skater are dropped
    int max_queue = 48;
    float side_depth = 0.15f;
    uint32_t material = 0;   // 0: rails_material
    float dedupe_m = 0.15f, dedupe_dz = 0.08f, dedupe_share = 0.6f;
    bool rail_dedupe = true, wall_dedupe = true;
    int log = 1;             // 0 off, 1 one line per second while it works, 2 + every feature
};

struct Stored {
    Feature f;
    uint64_t key = 0;
    ULONGLONG t = 0;
    uint8_t dup = 0;  // 0 emitted, 1 a rail covers it, 2 a wall top strip covers it
    std::string dup_src;
};

struct Sec {
    uint32_t lattices = 0, cands = 0, queued = 0, runs = 0, transects = 0, valid = 0, probes = 0, failed = 0;
    uint32_t extended = 0, features = 0, merged = 0, soft = 0, height = 0, no_drop = 0;
    double us_sum = 0, us_max = 0;
    uint32_t ticks = 0;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    uint32_t last_gen = 0;
    std::vector<Candidate> queue;
    CandRun run;
    bool running = false;
    std::unordered_map<uint64_t, ULONGLONG> done;  // refined lattice point keys -> when
    std::vector<Stored> feats;
    std::vector<uint64_t> emitted_keys;
    bool emit_dirty = false;
    ULONGLONG next_log = 0, next_evict = 0, next_dedupe = 0;
    Sec sec;
    uint64_t total_probes = 0, total_runs = 0, total_features = 0;
    float sx = NAN, sy = NAN, sz = NAN;
    float step = 0.5f;  // the fine lattice step (keys)
    LARGE_INTEGER freq{};
    bool was_active = false;
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[900];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] edges: ") + buf);
}
#define ELOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define ELOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

std::wstring wide(const char* s) {
    std::wstring w;
    for (; *s; ++s) w.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*s)));
    return w;
}
double ini_num(const std::wstring& path, const char* key, double def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", wide(key).c_str(), L"", buf, 64, path.c_str());
    if (!buf[0]) return def;
    char nb[64] = {};
    for (int i = 0; i < 63 && buf[i]; ++i) nb[i] = buf[i] < 128 ? static_cast<char>(buf[i]) : '?';
    char* end = nullptr;
    const double d = std::strtod(nb, &end);
    return end == nb ? def : d;
}
float fnum(const std::wstring& ini, const char* key, float def, float lo, float hi) {
    return std::clamp(static_cast<float>(ini_num(ini, key, def)), lo, hi);
}

// One vertical ground probe. false: the native failed or found nothing.
bool ground_probe(float x, float y, float z, float& gz) {
    Out16 zo{}, no{};
    zo.v[0] = NAN;
    vise::NativeCall c;
    c.push_vec3({x, y, z});
    c.push_u64(reinterpret_cast<uint64_t>(&zo));
    c.push_u64(reinterpret_cast<uint64_t>(&no));
    const vise_status_t st = vise::Host(S().host).invoke_native(nh::GET_GROUND_Z_AND_NORMAL, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            ELOGW("GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD: invoke_native status %s (%d)", vise_status_name(st),
                  static_cast<int>(st));
        }
        return false;
    }
    gz = zo.v[0];
    return c.return_bool(0) && std::isfinite(gz);
}

int32_t sext28(uint64_t v) {
    const uint32_t u = static_cast<uint32_t>(v & 0x0FFFFFFFu);
    return (u & 0x08000000u) ? static_cast<int32_t>(u | 0xF0000000u) : static_cast<int32_t>(u);
}

double qpc_us(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
    return S().freq.QuadPart ? static_cast<double>(b.QuadPart - a.QuadPart) * 1e6 / static_cast<double>(S().freq.QuadPart)
                             : 0.0;
}

uint64_t feature_key(const Feature& f) {
    auto q = [](float v) { return static_cast<uint64_t>(static_cast<int64_t>(std::lround(v * 10.0f)) & 0xFFFFF); };
    uint64_t h = 1469598103934665603ull;
    auto mix = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    for (const P3& p : f.line) mix(q(p.x)), mix(q(p.y)), mix(q(p.z));
    mix(f.type), mix(f.open), mix(q(f.w));
    return h;
}

// Lip sample points (every 0.25 m along each open long edge) as x, y, z triples.
std::vector<float> lip_samples(const Feature& f) {
    std::vector<std::vector<P3>> ls;
    edges_core::lips(f, ls);
    std::vector<float> out;
    for (const auto& l : ls)
        for (size_t k = 0; k + 1 < l.size(); ++k) {
            const P3 a = l[k], b = l[k + 1];
            const float L = std::hypot(b.x - a.x, b.y - a.y);
            const int n = std::max(1, static_cast<int>(L / 0.25f));
            for (int i = (k == 0 ? 0 : 1); i <= n; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(n);
                out.push_back(a.x + (b.x - a.x) * t);
                out.push_back(a.y + (b.y - a.y) * t);
                out.push_back(a.z + (b.z - a.z) * t);
            }
        }
    return out;
}

// Duplicate check against known rails and wall top strips (both change over time: re-run every 2 s).
void dedupe(Stored& st) {
    const Cfg& c = S().cfg;
    const std::vector<float> xyz = lip_samples(st.f);
    st.dup = 0;
    st.dup_src.clear();
    if (xyz.empty()) return;
    if (c.rail_dedupe) {
        std::string src;
        if (rails::coverage(xyz, c.dedupe_m, c.dedupe_dz, &src) >= c.dedupe_share) {
            st.dup = 1;
            st.dup_src = src;
            return;
        }
    }
    if (c.wall_dedupe) {  // wall columns sit every 0.5 m on the face, tops probed behind it: looser than rails
        if (walls::cap_share(xyz, 0.35f, 0.12f) >= c.dedupe_share) {
            st.dup = 2;
            st.dup_src = "wall top strip";
        }
    }
}

const char* type_name(const Feature& f) { return f.type == 0 ? "ridge" : "ledge"; }

// New features from a finished run: merged with the stored ones (duplicates of the same edge, end-to-end pieces).
void add_features(std::vector<Feature>&& fresh) {
    State& s = S();
    if (fresh.empty()) return;
    const ULONGLONG now = GetTickCount64();
    std::vector<Feature> all;
    all.reserve(s.feats.size() + fresh.size());
    for (const Stored& st : s.feats) all.push_back(st.f);
    all.insert(all.end(), fresh.begin(), fresh.end());
    s.sec.merged += edges_core::merge(all, s.cfg.p);
    std::unordered_map<uint64_t, const Stored*> prev;
    for (const Stored& st : s.feats) prev[st.key] = &st;
    std::vector<Stored> next;
    for (Feature& f : all) {
        Stored st;
        st.key = feature_key(f);
        auto it = prev.find(st.key);
        st.t = it != prev.end() ? it->second->t : now;
        st.f = std::move(f);
        dedupe(st);
        if (it == prev.end() && s.cfg.log >= 2)
            ELOGI("feature %s w %.2f h %.2f len %.2f m (%u transects) (%.2f, %.2f, %.2f)->(%.2f, %.2f, %.2f)%s%s",
                  type_name(st.f), st.f.w, st.f.h, st.f.len, st.f.transects, st.f.line.front().x, st.f.line.front().y,
                  st.f.line.front().z, st.f.line.back().x, st.f.line.back().y, st.f.line.back().z,
                  st.dup ? " - duplicate of " : "", st.dup ? st.dup_src.c_str() : "");
        next.push_back(std::move(st));
    }
    s.feats.swap(next);
    s.emit_dirty = true;
}

// Hands the non-duplicate features to world_rails when the set changed. Returns true when it changed.
bool emit() {
    State& s = S();
    std::vector<uint64_t> keys;
    std::vector<rails::EdgeRail> out;
    for (const Stored& st : s.feats) {
        if (st.dup || st.f.line.size() < 2) continue;
        rails::EdgeRail e;
        for (const P3& q : st.f.line) e.pts.push_back({q.x, q.y, q.z});
        e.width = st.f.w;
        e.depth = std::max(0.02f, std::min(s.cfg.side_depth, st.f.h - 0.02f));
        e.open = st.f.open;
        e.material = s.cfg.material;
        e.key = st.key;
        char b[48];
        std::snprintf(b, sizeof(b), "%s h%.2f", type_name(st.f), st.f.h);
        e.src = b;
        keys.push_back(st.key);
        out.push_back(std::move(e));
    }
    std::sort(keys.begin(), keys.end());
    if (keys == s.emitted_keys) return false;
    s.emitted_keys.swap(keys);
    rails::set_edge_rails(out);
    return true;
}

void new_lattice(float sx, float sy, float vx, float vy) {
    State& s = S();
    edges_core::Lattice L;
    if (!fine::published_lattice(L.cix, L.ciy, L.R, L.step, L.z)) return;
    ++s.sec.lattices;
    s.step = L.step;
    std::unordered_set<uint64_t> queued;
    if (s.running)
        for (uint64_t k : s.run.cand().keys) queued.insert(k);
    auto skip = [&](float x, float y, uint64_t key) {
        return s.done.count(key) != 0 || queued.count(key) != 0 || bake::covered(x, y);
    };
    const float sp = std::hypot(vx, vy);
    const bool heading = sp > 1.0f;
    edges_core::CandStats cs;
    std::vector<Candidate> c =
        edges_core::find_candidates(L, s.cfg.p, sx, sy, heading, heading ? vx / sp : 0.0f, heading ? vy / sp : 0.0f, skip, &cs);
    s.sec.cands += static_cast<uint32_t>(c.size());
    if (c.size() > static_cast<size_t>(s.cfg.max_queue)) c.resize(static_cast<size_t>(s.cfg.max_queue));
    s.queue.swap(c);  // a fresh lattice re-ranks everything from the skater's new position
    s.sec.queued += static_cast<uint32_t>(s.queue.size());
}

void finish_run() {
    State& s = S();
    CandRun& r = s.run;
    s.running = false;
    ++s.sec.runs;
    ++s.total_runs;
    s.sec.transects += r.transects();
    s.sec.valid += r.valid();
    s.sec.extended += r.extended();
    s.sec.soft += r.why_count(edges_core::TResult::soft);
    s.sec.height += r.why_count(edges_core::TResult::height);
    s.sec.no_drop += r.why_count(edges_core::TResult::no_drop);
    const ULONGLONG now = GetTickCount64();
    float t0 = 0, t1 = 0;
    if (r.covered(t0, t1))
        for (uint64_t k : edges_core::covered_keys(r.cand(), t0, t1, s.step)) s.done[k] = now;
    std::vector<Feature> f = r.features();
    s.sec.features += static_cast<uint32_t>(f.size());
    s.total_features += f.size();
    add_features(std::move(f));
}

void evict(float sx, float sy) {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    const float keep2 = s.cfg.keep * s.cfg.keep;
    const ULONGLONG ttl = static_cast<ULONGLONG>(s.cfg.cache_s * 1000.0f);
    for (auto it = s.done.begin(); it != s.done.end();) {
        const float x = static_cast<float>(sext28(it->first >> 32)) * s.step;
        const float y = static_cast<float>(sext28(it->first >> 3)) * s.step;
        const bool gone = (x - sx) * (x - sx) + (y - sy) * (y - sy) > keep2;
        if (gone || (ttl && now - it->second > ttl)) it = s.done.erase(it);
        else ++it;
    }
    const size_t n = s.feats.size();
    s.feats.erase(std::remove_if(s.feats.begin(), s.feats.end(),
                                 [&](const Stored& st) {
                                     float z = 0;
                                     return edges_core::line_dist(st.f.line, sx, sy, z) > s.cfg.keep;
                                 }),
                  s.feats.end());
    if (s.feats.size() != n) s.emit_dirty = true;
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    QueryPerformanceFrequency(&s.freq);
    Cfg& c = s.cfg;
    edges_core::Params& p = c.p;
    c.on = ini_num(ini, "edges", 0) != 0;
    p.h_min = fnum(ini, "edges_h_min", p.h_min, 0.05f, 2.0f);
    p.h_max = fnum(ini, "edges_h_max", p.h_max, p.h_min, 3.0f);
    p.cand_drop = fnum(ini, "edges_cand_drop", p.cand_drop, 0.05f, 1.0f);
    p.near_r = fnum(ini, "edges_near", p.near_r, 1.0f, 24.0f);
    p.ahead_r = fnum(ini, "edges_ahead", p.ahead_r, 0.0f, 24.0f);
    p.ahead_cos = std::cos(fnum(ini, "edges_ahead_deg", 60.0f, 5.0f, 180.0f) * 3.14159265f / 180.0f);
    p.min_chain = static_cast<int>(fnum(ini, "edges_min_chain", static_cast<float>(p.min_chain), 2.0f, 16.0f));
    p.max_chain = static_cast<int>(fnum(ini, "edges_max_chain", static_cast<float>(p.max_chain), 4.0f, 64.0f));
    p.skip_terraces = ini_num(ini, "edges_skip_terraces", 1) != 0;
    p.ledges = ini_num(ini, "edges_ledges", 1) != 0;
    p.along = fnum(ini, "edges_along", p.along, 0.1f, 1.0f);
    p.across = fnum(ini, "edges_across", p.across, 0.03f, 0.25f);
    p.span_in = fnum(ini, "edges_span_in", p.span_in, 0.2f, 1.5f);
    p.span_out = fnum(ini, "edges_span_out", p.span_out, 0.2f, 1.5f);
    p.probe_up = fnum(ini, "edges_probe_up", p.probe_up, 0.2f, 3.0f);
    p.bisect = static_cast<int>(fnum(ini, "edges_bisect", static_cast<float>(p.bisect), 0.0f, 6.0f));
    p.top_tol = fnum(ini, "edges_top_tol", p.top_tol, 0.01f, 0.2f);
    p.sharp = fnum(ini, "edges_sharp", p.sharp, 0.01f, 0.3f);
    p.face_dx = fnum(ini, "edges_face_dx", p.face_dx, 0.02f, 0.3f);
    p.face_dz = fnum(ini, "edges_face_dz", p.face_dz, 0.05f, 1.0f);
    p.ext_max = fnum(ini, "edges_extend", p.ext_max, 0.0f, 12.0f);
    p.strip_max = fnum(ini, "edges_strip_max", p.strip_max, 0.05f, 1.5f);
    p.strip_w = fnum(ini, "edges_strip_w", p.strip_w, 0.05f, 0.6f);
    p.min_len = fnum(ini, "edges_min_len", p.min_len, 0.3f, 5.0f);
    p.join_gap = fnum(ini, "edges_join_gap", p.join_gap, 0.0f, 2.0f);
    c.side_depth = fnum(ini, "edges_side_depth", c.side_depth, 0.02f, 1.0f);
    c.material = static_cast<uint32_t>(fnum(ini, "edges_material", 0.0f, 0.0f, 1000.0f));
    c.probes_per_tick = static_cast<int>(fnum(ini, "edges_probes_per_tick", static_cast<float>(c.probes_per_tick), 1.0f, 400.0f));
    c.tick_us = fnum(ini, "edges_tick_us", c.tick_us, 50.0f, 10000.0f);
    c.cache_s = fnum(ini, "edges_cache_s", c.cache_s, 0.0f, 86400.0f);
    c.keep = fnum(ini, "edges_keep", c.keep, 10.0f, 500.0f);
    c.max_queue = static_cast<int>(fnum(ini, "edges_max_queue", static_cast<float>(c.max_queue), 1.0f, 512.0f));
    c.dedupe_m = fnum(ini, "edges_dedupe_m", c.dedupe_m, 0.0f, 1.0f);
    c.dedupe_dz = fnum(ini, "edges_dedupe_dz", c.dedupe_dz, 0.0f, 1.0f);
    c.rail_dedupe = ini_num(ini, "edges_rail_dedupe", 1) != 0;
    c.wall_dedupe = ini_num(ini, "edges_wall_dedupe", 1) != 0;
    c.log = static_cast<int>(fnum(ini, "edges_log", static_cast<float>(c.log), 0.0f, 2.0f));
    ELOGI("%s: features h %.2f..%.2f m (lattice drop >= %.2f), near %.0f m / ahead %.0f m, chains %d..%d points, "
          "terraces %s, ledges %s | refine: transects every %.2f m, samples every %.2f m (in %.2f / out %.2f), %d "
          "bisections, sharp %.2f m, face %.2f m / %.2f m, extend %.1f m | strips: ridge <= %.2f m wide, ledge %.2f m, "
          "min %.2f m long, sides %.2f m deep, material %u | budget %d probes / %.0f us per tick, cache %.0f s, keep "
          "%.0f m | dedupe: rails %s, wall top strips %s (%.2f m, dz %.2f m)",
          c.on ? "ON" : "off (ini edges=0)", p.h_min, p.h_max, p.cand_drop, p.near_r, p.ahead_r, p.min_chain,
          p.max_chain, p.skip_terraces ? "skipped" : "used", p.ledges ? "on" : "off (ridges only)", p.along, p.across,
          p.span_in, p.span_out, p.bisect, p.sharp, p.face_dx, p.face_dz, p.ext_max, p.strip_max, p.strip_w, p.min_len,
          c.side_depth, c.material, c.probes_per_tick, c.tick_us, c.cache_s, c.keep, c.rail_dedupe ? "on" : "off",
          c.wall_dedupe ? "on" : "off", c.dedupe_m, c.dedupe_dz);
}

bool enabled() { return S().cfg.on; }

bool tick(bool active, bool paused, float sx, float sy, float sz, float vx, float vy) {
    State& s = S();
    if (!s.cfg.on) return false;
    if (!active || !std::isfinite(sx + sy + sz)) {
        if (s.was_active) {  // world collision off: nothing of ours stays in the rail list
            s.was_active = false;
            s.running = false;
            s.queue.clear();
            s.emitted_keys.clear();
            s.emit_dirty = true;  // re-emitted when the world comes back on
            rails::set_edge_rails({});
            return true;
        }
        return false;
    }
    s.was_active = true;
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    s.sx = sx, s.sy = sy, s.sz = sz;
    const ULONGLONG now = GetTickCount64();
    if (const uint32_t g = fine::published_gen(); g && g != s.last_gen) {
        s.last_gen = g;
        new_lattice(sx, sy, vx, vy);
    }
    if (now >= s.next_evict) {
        s.next_evict = now + 2000;
        evict(sx, sy);
    }
    if (now >= s.next_dedupe) {  // rails (map cells, props) and walls come and go: re-check the duplicates
        s.next_dedupe = now + 2000;
        for (Stored& st : s.feats) {
            const uint8_t was = st.dup;
            dedupe(st);
            if (st.dup != was) s.emit_dirty = true;
        }
    }
    if (!paused) {
        int probes = 0;
        for (;;) {
            if (!s.running) {
                if (s.queue.empty()) break;
                Candidate c = std::move(s.queue.front());
                s.queue.erase(s.queue.begin());
                bool all_done = true;  // refined meanwhile (an extension of another run covered it)
                for (uint64_t k : c.keys) all_done = all_done && s.done.count(k) != 0;
                if (all_done) continue;
                for (uint64_t k : c.keys) s.done[k] = now;
                s.run.begin(c, s.cfg.p);
                s.running = true;
            }
            if (probes >= s.cfg.probes_per_tick) break;
            QueryPerformanceCounter(&t1);
            if (qpc_us(t0, t1) >= s.cfg.tick_us) break;
            float x = 0, y = 0, z = 0;
            if (!s.run.next(x, y, z)) {
                finish_run();
                continue;
            }
            float g = NAN;
            const bool ok = ground_probe(x, y, z, g);
            ++probes;
            ++s.sec.probes;
            ++s.total_probes;
            if (!ok) ++s.sec.failed;
            s.run.feed(ok, g);
            if (s.run.done()) finish_run();
        }
    }
    bool changed = false;
    if (s.emit_dirty) {
        s.emit_dirty = false;
        changed = emit();
    }
    QueryPerformanceCounter(&t1);
    const double us = qpc_us(t0, t1);
    s.sec.us_sum += us;
    s.sec.us_max = std::max(s.sec.us_max, us);
    ++s.sec.ticks;
    if (now >= s.next_log) {
        s.next_log = now + 1000;
        if (s.cfg.log >= 1 && (s.sec.probes || s.sec.cands || s.sec.runs || changed)) log_stats("1 s");
        s.sec = Sec{};
    }
    return changed;
}

void log_stats(const char* why) {
    State& s = S();
    const Sec& q = s.sec;
    uint32_t emitted = 0, dup_r = 0, dup_w = 0, ridges = 0;
    float len = 0;
    for (const Stored& st : s.feats) {
        if (st.dup == 1) ++dup_r;
        else if (st.dup == 2) ++dup_w;
        else ++emitted, len += st.f.len, ridges += st.f.type == 0 ? 1u : 0u;
    }
    ELOGI("[%s] %s | lattices %u, candidates %u (queued %u, waiting %zu%s) | refined %u candidates: %u transects (%u "
          "valid, %u extension; soft %u, height %u, no drop %u), %u probes (%u failed, %.1f per transect) | features "
          "+%u (merged %u) -> %zu kept: %u emitted (%u ridges, %u ledges, %.1f m), duplicates %u rail / %u wall | cache "
          "%zu points | %.0f us/tick avg, %.0f max (%u ticks) | totals %llu runs, %llu probes, %llu features",
          why, s.cfg.on ? "ON" : "off", q.lattices, q.cands, q.queued, s.queue.size(), s.running ? ", 1 running" : "",
          q.runs, q.transects, q.valid, q.extended, q.soft, q.height, q.no_drop, q.probes, q.failed,
          q.transects ? static_cast<double>(q.probes) / q.transects : 0.0, q.features, q.merged, s.feats.size(),
          emitted, ridges, emitted - ridges, len, dup_r, dup_w, s.done.size(),
          q.ticks ? q.us_sum / q.ticks : 0.0, q.us_max, q.ticks, static_cast<unsigned long long>(s.total_runs),
          static_cast<unsigned long long>(s.total_probes), static_cast<unsigned long long>(s.total_features));
}

}  // namespace edges
