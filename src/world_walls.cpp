// vise-skate: walls for the runtime's host world. See world_walls.hpp and code/brain/world/skate/PORT.md section 12.
//
// Natives and evidence (2026-12-08):
//   START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE 0x5CE1AA79C886F927: v3 start, v3 end, i32 flags, h ignore,
//     i32 options -> i32 probe [vise-doc: natives-verified row "+0x0 v3, +0x10 v3, +0x20 i32, +0x28 h, +0x38 i32";
//     vise-menu trainer.cpp Fast Run uses it the same way]. Flags 1 = map only [static: the scripts' map line-of-sight
//     checks pass 1 with no ignore entity, e.g. `GET_SHAPE_TEST_RESULT(START_EXPENSIVE_...(a, b, 1, default, 7)) == 2
//     && hit == 1`; GTA V flag bits 1 map, 2 vehicles, 4/8 peds, 16 objects (guess that they carry over)].
//   GET_SHAPE_TEST_RESULT 0xAEF704E212175383: i32 probe, ptr i32 hit, ptr v3 coords, ptr v3 normal, ptr h entity,
//     b -> i32 status (2 = result ready) [vise-doc: "+0x0 i32, +0x8..+0x20 u64, +0x28 b"; scripts `(probe, &hit,
//     &coords, &normal, &entity, 0) == 2`]. Vector / handle outs 16-byte aligned (VISE: vmovaps stores).
//   GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD 0x9CE61954D5D63565: as the ground sampler (PORT.md section 3).
//   GET_ENTITY_COORDS 0x6C660BB25792A0F9: h, b -> v3.

#include "world_walls.hpp"

#include "world_rails.hpp"  // 2026-12-08: rail bars / posts are not walls (PORT.md section 18)
#include "world_bake.hpp"   // 0.8.0: baked cells replace live wall rays (PORT.md section 21)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace walls {
namespace {

namespace nh {
constexpr uint64_t LOS_PROBE_SYNC = 0x5CE1AA79C886F927ull;         // v3, v3, i32 flags, h ignore, i32 options -> i32
constexpr uint64_t GET_SHAPE_TEST_RESULT = 0xAEF704E212175383ull;  // i32, ptr i32, ptr v3, ptr v3, ptr h, b -> i32
constexpr uint64_t GET_GROUND_Z_AND_NORMAL = 0x9CE61954D5D63565ull;  // v3, ptr f32, ptr v3 -> b
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;        // h, b -> v3
}  // namespace nh

constexpr float kPi = 3.14159265358979f;
constexpr int kMaxBands = 6;

struct alignas(16) Out16 {
    float v[4];
};
struct alignas(16) OutHandle {
    uint64_t q[2];
};

struct Cfg {
    bool on = true;
    int rays_per_tick = 24;
    int directions = 48;
    float heights[kMaxBands] = {0.3f, 0.9f, 1.7f};
    int bands = 3;
    float range = 12.0f;
    float cell = 0.5f;
    float link = 2.0f;
    float tall = 5.0f;
    float below = 0.5f;
    float keep = 40.0f;
    int ttl_s = 60;
    int max_columns = 4096;
    int push_ms = 1000;
    int32_t flags = 1;
    int32_t options = 4;
    int probe_budget = 8;
    float max_normal_z = 0.3f;  // 0.6.0: was 0.7 (faces up to 45 deg from vertical); ramps are the heightfield's job
    // 0.6.0 (2026-12-08): obstacle height classes. H = probed top - ground in front of the face.
    float step_max = 0.5f;    // H <= this: a step / stair riser / curb: no wall (the fine heightfield has it)
    float top_up = 0.6f;      // first top probe starts this far above the highest hit
    bool top_face = true;     // low walls get a flat top strip (a convex 90 deg edge: a grindable lip)
    float top_depth = 0.3f;   // depth of that strip behind the face
    float ledge_max = 1.6f;   // top strips only on obstacles up to this H
    bool skip_thin = true;    // 2026-12-08: bars / posts / poles (open behind + open below or on both sides): no wall
};

// thin (2026-12-08, PORT.md section 18): a bar, post or pole: open space behind it (the top probe found a surface
// below the hit) and open below it or on both sides. Not a wall (it used to become a 5 m "tall" panel, which buried
// every rail it sat under).
enum class Kind : uint8_t { unprobed, step, low, tall, thin };

struct Column {
    float x = 0, y = 0;        // first hit point
    float nx = 0, ny = 0;      // summed horizontal normals (normalised on use)
    float zmin = 0, zmax = 0;  // hit heights
    float ground_hint = 0;     // ray origin's ground when first hit
    float ground = NAN;        // probed ground in front of the face (NaN: not probed / failed)
    float top = NAN;           // probed obstacle top behind the face (NaN: none)
    uint8_t bands = 0;
    bool probed = false;
    Kind kind = Kind::unprobed;
    ULONGLONG seen = 0;
    uint32_t hits = 0;
};

struct Stats {
    uint64_t rays = 0, hits = 0, slope = 0, too_close = 0, failed = 0, fresh = 0, grown = 0, probes = 0, evicted = 0;
    uint64_t steps = 0, lows = 0, talls = 0;  // 0.6.0: probe outcomes
    uint64_t thins = 0, thin_rays = 0, rail_hits = 0;  // 2026-12-08: thin columns, their test rays; hits on known rails
    uint64_t pushes = 0;
    uint64_t baked_rays = 0, baked_hits = 0;  // 0.8.0: rays skipped / hits dropped inside baked cells
    uint32_t last_push_total = 0, last_push_walls = 0, last_push_queued = 0;
    double us_sum = 0, us_max = 0;
    uint64_t ticks = 0;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    std::atomic<bool> toggle{true};
    bool was_enabled = true;
    std::unordered_map<uint64_t, Column> cols;
    std::vector<uint64_t> probe_queue;
    uint32_t cursor = 0, sweep = 0;
    bool dirty = false, built_dirty = true, push_pending = false;
    std::vector<SvHostTri> tris;
    std::vector<uint8_t> kinds;  // 0.8.0: per triangle 0 = wall quad, 1 = top strip (collision view colours)
    std::atomic<bool> rays{true};  // 0.8.0 A/B: rays paused (the cached walls stay)
    bool last_rays = true;
    // 0.8.0 bake: a full sweep from several origins (no eviction while it runs)
    bool bake = false;
    std::vector<vise::Vec3> bake_origins;  // ground points; the bands are added on top
    size_t bake_ray = 0, bake_total = 0;
    int bake_budget = 96;
    uint64_t bake_rays_done = 0, bake_hits = 0;
    uint32_t quads = 0, links = 0, ends = 0, tops = 0, skipped_steps = 0;
    ULONGLONG next_push = 0, next_evict = 0, next_log = 0;
    Stats sec, total;
    LARGE_INTEGER freq{};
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
    vise::Host(s.host).log(lvl, std::string("[skate] walls: ") + buf);
}
#define WLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define WLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

std::wstring wide(const char* s) {
    std::wstring w;
    for (; *s; ++s) w.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*s)));
    return w;
}
std::string ini_str(const std::wstring& path, const char* key, const char* def) {
    wchar_t buf[256] = {};
    GetPrivateProfileStringW(L"skate", wide(key).c_str(), wide(def).c_str(), buf, 256, path.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out.push_back(*p < 128 ? static_cast<char>(*p) : '?');
    return out;
}
double ini_num(const std::wstring& path, const char* key, double def) {
    const std::string v = ini_str(path, key, "");
    if (v.empty()) return def;
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    return end == v.c_str() ? def : d;
}

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;  // a status error every ray would flood the log
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            WLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        }
        return false;
    }
    return true;
}

bool ground_probe(float x, float y, float z, float& gz) {
    Out16 zo{}, no{};
    zo.v[0] = NAN;
    vise::NativeCall c;
    c.push_vec3({x, y, z});
    c.push_u64(reinterpret_cast<uint64_t>(&zo));
    c.push_u64(reinterpret_cast<uint64_t>(&no));
    if (!nat(nh::GET_GROUND_Z_AND_NORMAL, c, "GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD")) return false;
    gz = zo.v[0];
    return c.return_bool(0) && std::isfinite(gz);
}

// One synchronous LOS ray. Returns 1 hit, 0 clear, -1 failed (no probe / status != 2).
int cast(const vise::Vec3& a, const vise::Vec3& b, const vise::NativeHandle& ignore, vise::Vec3& at, vise::Vec3& n) {
    const Cfg& cfg = S().cfg;
    vise::NativeCall c;
    c.push_vec3(a);
    c.push_vec3(b);
    c.push_i32(cfg.flags);
    c.push_handle(ignore);
    c.push_i32(cfg.options);
    if (!nat(nh::LOS_PROBE_SYNC, c, "START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE")) return -1;
    const int32_t probe = c.return_i32(0);
    if (probe == 0) return -1;
    Out16 hit{}, co{}, no{};
    OutHandle ent{};
    vise::NativeCall r;
    r.push_i32(probe);
    r.push_u64(reinterpret_cast<uint64_t>(&hit));
    r.push_u64(reinterpret_cast<uint64_t>(&co));
    r.push_u64(reinterpret_cast<uint64_t>(&no));
    r.push_u64(reinterpret_cast<uint64_t>(&ent));
    r.push_bool(false);
    if (!nat(nh::GET_SHAPE_TEST_RESULT, r, "GET_SHAPE_TEST_RESULT")) return -1;
    if (r.return_i32(0) != 2) return -1;
    int32_t h = 0;
    std::memcpy(&h, hit.v, 4);
    if (h == 0) return 0;
    at = {co.v[0], co.v[1], co.v[2]};
    n = {no.v[0], no.v[1], no.v[2]};
    return std::isfinite(at.x + at.y + at.z + n.x + n.y + n.z) ? 1 : -1;
}

uint64_t key_of(float x, float y, float nx, float ny) {
    const float cell = S().cfg.cell;
    const int32_t cx = static_cast<int32_t>(std::floor(x / cell)), cy = static_cast<int32_t>(std::floor(y / cell));
    float ang = std::atan2(ny, nx);
    if (ang < 0) ang += 2 * kPi;
    const uint32_t oct = static_cast<uint32_t>(ang / (2 * kPi) * 8.0f + 0.5f) & 7u;
    return (static_cast<uint64_t>(static_cast<uint32_t>(cx) & 0xFFFFFFu) << 40) |
           (static_cast<uint64_t>(static_cast<uint32_t>(cy) & 0xFFFFFFu) << 16) | oct;
}

void add_hit(const vise::Vec3& p, float nx, float ny, int band, float ground_hint, ULONGLONG now) {
    State& s = S();
    const float len = std::hypot(nx, ny);
    nx /= len;
    ny /= len;
    const uint64_t k = key_of(p.x, p.y, nx, ny);
    auto it = s.cols.find(k);
    if (it == s.cols.end()) {
        if (static_cast<int>(s.cols.size()) >= (s.bake ? 65536 : s.cfg.max_columns)) return;  // eviction frees room
        Column c;
        c.x = p.x;
        c.y = p.y;
        c.nx = nx;
        c.ny = ny;
        c.zmin = c.zmax = p.z;
        c.ground_hint = ground_hint;
        c.bands = static_cast<uint8_t>(1u << band);
        c.seen = now;
        c.hits = 1;
        s.cols.emplace(k, c);
        s.probe_queue.push_back(k);
        ++s.sec.fresh;
        s.dirty = true;
        return;
    }
    Column& c = it->second;
    c.seen = now;
    ++c.hits;
    if (c.hits < 64) {  // average the normal over the first hits only
        c.nx += nx;
        c.ny += ny;
    }
    const uint8_t bit = static_cast<uint8_t>(1u << band);
    if (!(c.bands & bit) || p.z < c.zmin - 0.05f || p.z > c.zmax + 0.05f) {
        c.bands |= bit;
        c.zmin = std::min(c.zmin, p.z);
        c.zmax = std::max(c.zmax, p.z);
        if (c.probed && c.kind != Kind::tall) {
            c.probed = false;  // a new height: probe the top again
            s.probe_queue.push_back(it->first);
        }
        ++s.sec.grown;
        s.dirty = true;
    }
}

void probe_column(uint64_t k) {
    State& s = S();
    auto it = s.cols.find(k);
    if (it == s.cols.end() || it->second.probed) return;
    Column& c = it->second;
    const float len = std::hypot(c.nx, c.ny);
    const float nx = c.nx / len, ny = c.ny / len;
    ++s.sec.probes;
    // Ground just in front of the face: 0.15 m out, from just above the lowest hit (0.6.0; was 0.4 m out from the
    // highest hit + 0.5, which on stairs landed one or two treads down). Fallback: the old probe.
    float g = NAN;
    if (ground_probe(c.x + nx * 0.15f, c.y + ny * 0.15f, c.zmin + 0.05f, g) && g >= c.ground_hint - 3.0f &&
        g <= c.zmin + 0.05f)
        c.ground = g;
    else if (ground_probe(c.x + nx * 0.4f, c.y + ny * 0.4f, c.zmax + 0.5f, g) && g >= c.ground_hint - 3.0f &&
             g <= c.zmin + 0.05f)
        c.ground = g;
    else
        c.ground = NAN;
    const float ref = std::isfinite(c.ground) ? c.ground : c.ground_hint;
    // 0.6.0 (2026-12-08): the obstacle's top just behind the face, ALWAYS probed. Up to 0.5.0 a hit of the head ray
    // (1.7 m above the PLAYER's ground) made a column a 5 m wall without a top probe: going up stairs, that ray hits
    // a riser ~2.8 m ahead just above its own tread, so every flight became a stack of 5 m walls. Now the class
    // comes from the obstacle height above its own front ground.
    c.top = NAN;
    const float start1 = c.zmax + s.cfg.top_up;
    float t = NAN;
    bool behind_lower = false;  // 2026-12-08: the surface 0.15 m behind the face lies below the hits (thin obstacle)
    if (ground_probe(c.x - nx * 0.15f, c.y - ny * 0.15f, start1, t) && t >= c.zmax - 0.02f && t < start1 - 0.02f) {
        c.top = t;
    } else {
        if (std::isfinite(t) && t < c.zmin - 0.10f) behind_lower = true;
        // Taller than zmax + top_up: once more from above the head band.
        const float start2 = std::max(start1 + 0.5f, ref + s.cfg.heights[s.cfg.bands - 1] + 1.0f);
        if (ground_probe(c.x - nx * 0.15f, c.y - ny * 0.15f, start2, t) && t >= c.zmax - 0.02f && t < start2 - 0.02f)
            c.top = t;
    }
    // 2026-12-08 (PORT.md section 18): a bar / post / pole. No top behind the face, the ground behind it below the
    // hits, and LOS rays find open space under it (bar, rail) or on both sides of it (post, pole): not a wall. Fences
    // and walls (solid below and to the sides) keep the old classes.
    if (s.cfg.skip_thin && !std::isfinite(c.top) && behind_lower) {
        const float rx = -ny, ry = nx;
        const vise::NativeHandle none{};
        vise::Vec3 at{}, n{};
        const float zl = std::min(ref + 0.15f, c.zmin - 0.15f);
        ++s.sec.thin_rays;
        const bool open_below = zl > ref + 0.05f &&
                                cast({c.x + nx * 0.3f, c.y + ny * 0.3f, zl}, {c.x - nx * 0.3f, c.y - ny * 0.3f, zl},
                                     none, at, n) == 0;
        bool open_sides = false;
        if (!open_below) {
            const float zh = c.zmax - 0.02f;
            s.sec.thin_rays += 2;
            open_sides = cast({c.x + nx * 0.3f + rx * 0.35f, c.y + ny * 0.3f + ry * 0.35f, zh},
                              {c.x - nx * 0.3f + rx * 0.35f, c.y - ny * 0.3f + ry * 0.35f, zh}, none, at, n) == 0 &&
                         cast({c.x + nx * 0.3f - rx * 0.35f, c.y + ny * 0.3f - ry * 0.35f, zh},
                              {c.x - nx * 0.3f - rx * 0.35f, c.y - ny * 0.3f - ry * 0.35f, zh}, none, at, n) == 0;
        }
        if (open_below || open_sides) {
            c.kind = Kind::thin;
            ++s.sec.thins;
            c.probed = true;
            s.dirty = true;
            return;
        }
    }
    if (std::isfinite(c.top) && c.top - ref <= s.cfg.step_max) {
        c.kind = Kind::step;  // stair riser / curb / single step: left to the fine heightfield
        ++s.sec.steps;
    } else if (std::isfinite(c.top)) {
        c.kind = Kind::low;
        ++s.sec.lows;
    } else {
        c.kind = Kind::tall;  // no top within reach (or the probe started inside the solid)
        ++s.sec.talls;
    }
    c.probed = true;
    s.dirty = true;
}

void column_span(const Column& c, float& bot, float& top) {
    const Cfg& cfg = S().cfg;
    const float ref = std::isfinite(c.ground) ? c.ground : c.ground_hint;
    bot = std::isfinite(c.ground) ? c.ground - 0.3f : c.ground_hint - cfg.below;
    bot = std::min(bot, c.zmin - 0.2f);
    if (c.kind == Kind::tall) top = std::max(ref + cfg.tall, c.zmax + 0.4f);
    else if (std::isfinite(c.top)) top = std::max(c.top, c.zmax + 0.02f);
    else top = c.zmax + 0.4f;
    top = std::max(top, bot + 0.1f);
}

void evict(const vise::Vec3& o, ULONGLONG now) {
    State& s = S();
    if (s.bake) return;  // 0.8.0: the bake keeps every column until it is saved
    const float keep2 = s.cfg.keep * s.cfg.keep;
    const ULONGLONG ttl = static_cast<ULONGLONG>(s.cfg.ttl_s) * 1000ull;
    for (auto it = s.cols.begin(); it != s.cols.end();) {
        const float dx = it->second.x - o.x, dy = it->second.y - o.y;
        if (dx * dx + dy * dy > keep2 || now - it->second.seen > ttl) {
            it = s.cols.erase(it);
            ++s.sec.evicted;
            s.dirty = true;
        } else {
            ++it;
        }
    }
}

void rebuild(bool keep_baked = false) {
    State& s = S();
    s.tris.clear();
    s.kinds.clear();
    s.quads = s.links = s.ends = s.tops = s.skipped_steps = 0;
    struct C {
        float x, y, nx, ny, rx, ry, bot, top;
        int right = -1;
        bool has_left = false;
        bool cap = false;  // 0.6.0: flat top strip (low wall / ledge)
    };
    std::vector<C> cs;
    cs.reserve(s.cols.size());
    for (const auto& kv : s.cols) {
        const Column& c = kv.second;
        const float len = std::hypot(c.nx, c.ny);
        if (!(len > 1e-4f)) continue;
        // 0.6.0: only probed columns, and no steps (stairs and curbs come from the fine heightfield).
        if (c.kind == Kind::unprobed || c.kind == Kind::thin) continue;  // thin: bar / post / pole (2026-12-08)
        if (rails::owns_wall_hit(c.x, c.y, c.zmax)) continue;  // cached before the rail came in range
        if (!keep_baked && bake::covered(c.x, c.y)) continue;   // 0.8.0: a baked cell has its own walls
        if (c.kind == Kind::step) {
            ++s.skipped_steps;
            continue;
        }
        C e{};
        const float ref = std::isfinite(c.ground) ? c.ground : c.ground_hint;
        e.cap = s.cfg.top_face && c.kind == Kind::low && c.top - ref <= s.cfg.ledge_max;
        e.x = c.x;
        e.y = c.y;
        e.nx = c.nx / len;
        e.ny = c.ny / len;
        e.rx = -e.ny;  // right as seen from in front of the face: (-n) x up
        e.ry = e.nx;
        column_span(c, e.bot, e.top);
        cs.push_back(e);
    }
    // Spatial hash on link-sized cells.
    const float hc = std::max(s.cfg.link, 0.5f);
    auto hk = [&](int32_t ix, int32_t iy) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(ix)) << 32) | static_cast<uint32_t>(iy);
    };
    std::unordered_map<uint64_t, std::vector<int>> grid;
    grid.reserve(cs.size());
    for (int i = 0; i < static_cast<int>(cs.size()); ++i)
        grid[hk(static_cast<int32_t>(std::floor(cs[i].x / hc)), static_cast<int32_t>(std::floor(cs[i].y / hc)))]
            .push_back(i);
    for (int i = 0; i < static_cast<int>(cs.size()); ++i) {
        C& a = cs[i];
        const int32_t ix = static_cast<int32_t>(std::floor(a.x / hc)), iy = static_cast<int32_t>(std::floor(a.y / hc));
        float best = 1e9f;
        for (int32_t dy = -1; dy <= 1; ++dy) {
            for (int32_t dx = -1; dx <= 1; ++dx) {
                auto it = grid.find(hk(ix + dx, iy + dy));
                if (it == grid.end()) continue;
                for (int j : it->second) {
                    if (j == i) continue;
                    const C& b = cs[j];
                    if (a.nx * b.nx + a.ny * b.ny < 0.85f) continue;  // same surface: similar normals
                    const float vx = b.x - a.x, vy = b.y - a.y;
                    if (std::fabs(a.nx * vx + a.ny * vy) > 0.3f) continue;  // on a's plane
                    const float along = a.rx * vx + a.ry * vy;
                    if (along <= 0.05f || along > s.cfg.link) continue;
                    if (along < best) best = along, a.right = j;
                }
            }
        }
        if (a.right >= 0) cs[a.right].has_left = true;
    }
    auto quad = [&](float lx, float ly, float lbot, float ltop, float rx, float ry, float rbot, float rtop) {
        // Counterclockwise seen from in front of the face (normal = right x up = n), as box_triangles in SK8V.
        const SvVec3 lb{lx, ly, lbot}, rb{rx, ry, rbot}, rt{rx, ry, rtop}, lt{lx, ly, ltop};
        s.tris.push_back({lb, rb, rt, 0});
        s.tris.push_back({lb, rt, lt, 0});
        s.kinds.push_back(0);
        s.kinds.push_back(0);
        ++s.quads;
    };
    // 0.6.0: the flat top strip behind a low wall's top edge: front edge = the wall quad's top edge (shared vertices,
    // so the runtime's rail finder sees a convex 90 degree edge), back edge `top_depth` behind it. Counterclockwise
    // seen from above (up-facing): r x (-n) = +z.
    const float depth = s.cfg.top_depth;
    auto cap = [&](float lx, float ly, float lnx, float lny, float ltop, float rx, float ry, float rnx, float rny,
                   float rtop) {
        const SvVec3 a{lx, ly, ltop}, b{rx, ry, rtop}, bb{rx - rnx * depth, ry - rny * depth, rtop},
            ab{lx - lnx * depth, ly - lny * depth, ltop};
        s.tris.push_back({a, b, bb, 0});
        s.tris.push_back({a, bb, ab, 0});
        s.kinds.push_back(1);
        s.kinds.push_back(1);
        ++s.tops;
    };
    const float half = s.cfg.cell * 0.5f;
    for (const C& a : cs) {
        if (a.right >= 0) {
            const C& b = cs[a.right];
            quad(a.x, a.y, a.bot, a.top, b.x, b.y, b.bot, b.top);
            if (a.cap && b.cap) cap(a.x, a.y, a.nx, a.ny, a.top, b.x, b.y, b.nx, b.ny, b.top);
            ++s.links;
        } else {  // end of a wall: extend half a cell
            const float ex = a.x + a.rx * half, ey = a.y + a.ry * half;
            quad(a.x, a.y, a.bot, a.top, ex, ey, a.bot, a.top);
            if (a.cap) cap(a.x, a.y, a.nx, a.ny, a.top, ex, ey, a.nx, a.ny, a.top);
            ++s.ends;
        }
        if (!a.has_left) {
            const float ex = a.x - a.rx * half, ey = a.y - a.ry * half;
            quad(ex, ey, a.bot, a.top, a.x, a.y, a.bot, a.top);
            if (a.cap) cap(ex, ey, a.nx, a.ny, a.top, a.x, a.y, a.nx, a.ny, a.top);
            ++s.ends;
        }
    }
    s.built_dirty = !keep_baked ? false : true;  // a bake build leaves the live set to be rebuilt
}

double qpc_us(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
    return S().freq.QuadPart ? static_cast<double>(b.QuadPart - a.QuadPart) * 1e6 / static_cast<double>(S().freq.QuadPart)
                             : 0.0;
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    QueryPerformanceFrequency(&s.freq);
    Cfg& c = s.cfg;
    c.on = ini_num(ini, "world_walls", 1) != 0;
    c.rays_per_tick = std::clamp(static_cast<int>(ini_num(ini, "walls_rays_per_tick", 24)), 1, 256);
    c.directions = std::clamp(static_cast<int>(ini_num(ini, "walls_directions", 48)), 8, 360);
    {
        const std::string hs = ini_str(ini, "walls_heights", "0.3,0.9,1.7");
        c.bands = 0;
        const char* p = hs.c_str();
        while (*p && c.bands < kMaxBands) {
            char* end = nullptr;
            const float v = std::strtof(p, &end);
            if (end == p) break;
            c.heights[c.bands++] = std::clamp(v, 0.05f, 4.0f);
            p = end;
            while (*p == ',' || *p == ' ') ++p;
        }
        if (c.bands == 0) c.heights[0] = 0.3f, c.heights[1] = 0.9f, c.heights[2] = 1.7f, c.bands = 3;
        std::sort(c.heights, c.heights + c.bands);
    }
    c.range = std::clamp(static_cast<float>(ini_num(ini, "walls_range", 12)), 2.0f, 50.0f);
    c.cell = std::clamp(static_cast<float>(ini_num(ini, "walls_cell", 0.5)), 0.1f, 4.0f);
    c.link = std::clamp(static_cast<float>(ini_num(ini, "walls_link", 2.0)), 0.2f, 8.0f);
    c.tall = std::clamp(static_cast<float>(ini_num(ini, "walls_tall", 5.0)), 1.0f, 50.0f);
    c.below = std::clamp(static_cast<float>(ini_num(ini, "walls_below", 0.5)), 0.0f, 5.0f);
    c.keep = std::clamp(static_cast<float>(ini_num(ini, "walls_keep", 40)), 5.0f, 200.0f);
    c.ttl_s = std::clamp(static_cast<int>(ini_num(ini, "walls_ttl", 60)), 5, 3600);
    c.max_columns = std::clamp(static_cast<int>(ini_num(ini, "walls_max_columns", 4096)), 64, 65536);
    c.push_ms = std::clamp(static_cast<int>(ini_num(ini, "walls_push_ms", 1000)), 100, 60000);
    c.flags = static_cast<int32_t>(ini_num(ini, "walls_flags", 1));
    c.options = static_cast<int32_t>(ini_num(ini, "walls_options", 4));
    c.probe_budget = std::clamp(static_cast<int>(ini_num(ini, "walls_probe_budget", 8)), 0, 128);
    c.max_normal_z = std::clamp(static_cast<float>(ini_num(ini, "walls_max_normal_z", 0.3)), 0.0f, 0.99f);
    c.step_max = std::clamp(static_cast<float>(ini_num(ini, "walls_step_max", 0.5)), 0.0f, 2.0f);
    c.top_up = std::clamp(static_cast<float>(ini_num(ini, "walls_top_up", 0.6)), 0.1f, 3.0f);
    c.top_face = ini_num(ini, "walls_top_face", 1) != 0;
    c.top_depth = std::clamp(static_cast<float>(ini_num(ini, "walls_top_depth", 0.3)), 0.05f, 2.0f);
    c.ledge_max = std::clamp(static_cast<float>(ini_num(ini, "walls_ledge_max", 1.6)), 0.1f, 10.0f);
    c.skip_thin = ini_num(ini, "walls_skip_thin", 1) != 0;
    WLOGI("config 0.6.0: faces with |normal z| > %.2f are left to the heightfield; obstacles up to %.2f m above their "
          "front ground are steps (no wall); top probe from highest hit + %.2f m; top strips %s (%.2f m deep, obstacles "
          "up to %.2f m)",
          c.max_normal_z, c.step_max, c.top_up, c.top_face ? "on" : "off", c.top_depth, c.ledge_max);
    WLOGI("config 2026-12-08: thin columns (no top, open behind, open below or on both sides: bars, posts, poles) %s; "
          "hits on known rails (world_rails) skipped", c.skip_thin ? "are not walls (ini walls_skip_thin=1)" : "stay walls");
    s.toggle = true;
    s.was_enabled = c.on;
    WLOGI("config: %s; %d rays/tick, %d directions x %d heights (%.2f%s%.2f%s%.2f m), range %.1f m, cell %.2f m, link "
          "%.1f m, tall %.1f m, keep %.0f m / %d s, push every %d ms, shape test flags %d options %d",
          c.on ? "on" : "OFF (ini world_walls=0)", c.rays_per_tick, c.directions, c.bands, c.heights[0],
          c.bands > 1 ? ", " : "", c.bands > 1 ? c.heights[1] : 0.0f, c.bands > 2 ? ", " : "",
          c.bands > 2 ? c.heights[2] : 0.0f, c.range, c.cell, c.link, c.tall, c.keep, c.ttl_s, c.push_ms, c.flags,
          c.options);
}

void set_enabled(bool on) { S().toggle = on; }
bool configured() { return S().cfg.on; }
bool enabled() { return S().cfg.on && S().toggle.load(); }

bool tick(const vise::NativeHandle& ped, bool active) {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    const bool en = enabled();
    if (en != s.was_enabled) {
        s.was_enabled = en;
        s.built_dirty = true;
        s.push_pending = true;  // push the heightfield without (or again with) the walls
        WLOGI("%s (%zu columns cached)", en ? "on" : "off: walls withdrawn at the next push", s.cols.size());
    }
    const bool rays_on = s.rays.load();
    if (rays_on != s.last_rays) {
        s.last_rays = rays_on;
        WLOGI("rays %s (debug toggle; the %zu cached columns stay in the host world)", rays_on ? "ON" : "PAUSED",
              s.cols.size());
    }
    if (s.bake && s.cfg.on && ped.valid()) {  // 0.8.0: bake sweep from the bake's origins (live rays wait)
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        const int per_sweep = s.cfg.directions * s.cfg.bands;
        for (int k = 0; k < s.bake_budget && s.bake_ray < s.bake_total; ++k, ++s.bake_ray) {
            const size_t oi = s.bake_ray / static_cast<size_t>(per_sweep);
            const int r = static_cast<int>(s.bake_ray % static_cast<size_t>(per_sweep));
            const int dir = r / s.cfg.bands, band = r % s.cfg.bands;
            const vise::Vec3& o = s.bake_origins[oi];
            const float ang = (static_cast<float>(dir) + 0.5f * static_cast<float>(oi & 1)) * 2.0f * kPi /
                              static_cast<float>(s.cfg.directions);
            const vise::Vec3 a{o.x, o.y, o.z + s.cfg.heights[band]};
            const vise::Vec3 b{a.x + std::cos(ang) * s.cfg.range, a.y + std::sin(ang) * s.cfg.range, a.z};
            vise::Vec3 at{}, n{};
            ++s.bake_rays_done;
            if (cast(a, b, ped, at, n) != 1) continue;
            if (std::fabs(n.z) > s.cfg.max_normal_z || std::hypot(n.x, n.y) < 0.2f) continue;
            if (std::hypot(at.x - a.x, at.y - a.y) < 0.1f) continue;
            if (rails::owns_wall_hit(at.x, at.y, at.z)) continue;
            ++s.bake_hits;
            add_hit(at, n.x, n.y, band, o.z, now);
        }
        for (int k = 0; k < s.cfg.probe_budget * 4 && !s.probe_queue.empty(); ++k) {
            const uint64_t key = s.probe_queue.back();
            s.probe_queue.pop_back();
            probe_column(key);
        }
        QueryPerformanceCounter(&t1);
        const double us = qpc_us(t0, t1);
        s.sec.us_sum += us;
        s.sec.us_max = std::max(s.sec.us_max, us);
        ++s.sec.ticks;
    } else if (en && active && ped.valid() && rays_on) {
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        vise::NativeCall c;
        c.push_handle(ped);
        c.push_bool(false);
        const vise::Vec3 o = nat(nh::GET_ENTITY_COORDS, c, "GET_ENTITY_COORDS") ? c.return_vec3(0)
                                                                                : vise::Vec3{NAN, NAN, NAN};
        if (std::isfinite(o.x + o.y + o.z)) {
            float gz = NAN;
            if (!ground_probe(o.x, o.y, o.z + 0.5f, gz) || gz > o.z + 0.5f || gz < o.z - 3.0f) gz = o.z - 1.0f;
            const int per_sweep = s.cfg.directions * s.cfg.bands;
            for (int k = 0; k < s.cfg.rays_per_tick; ++k) {
                const int r = static_cast<int>(s.cursor % static_cast<uint32_t>(per_sweep));
                const int dir = r / s.cfg.bands, band = r % s.cfg.bands;
                const float jitter = static_cast<float>(s.sweep % 4u) * 0.25f;
                const float ang = (static_cast<float>(dir) + jitter) * 2.0f * kPi / static_cast<float>(s.cfg.directions);
                const vise::Vec3 a{o.x, o.y, gz + s.cfg.heights[band]};
                const vise::Vec3 b{a.x + std::cos(ang) * s.cfg.range, a.y + std::sin(ang) * s.cfg.range, a.z};
                if (++s.cursor % static_cast<uint32_t>(per_sweep) == 0) ++s.sweep;
                vise::Vec3 at{}, n{};
                // 0.8.0: a ray whose start, middle and end lie in baked cells is not cast (the bake has those walls)
                if (bake::covered(a.x, a.y) && bake::covered(b.x, b.y) &&
                    bake::covered((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f)) {
                    ++s.sec.baked_rays;
                    continue;
                }
                ++s.sec.rays;
                const int hit = cast(a, b, ped, at, n);
                if (hit < 0) {
                    ++s.sec.failed;
                    continue;
                }
                if (hit == 0) continue;
                ++s.sec.hits;
                if (std::fabs(n.z) > s.cfg.max_normal_z || std::hypot(n.x, n.y) < 0.2f) {
                    ++s.sec.slope;  // a slope / step top: the heightfield's job
                    continue;
                }
                if (std::hypot(at.x - a.x, at.y - a.y) < 0.1f) {
                    ++s.sec.too_close;
                    continue;
                }
                if (rails::owns_wall_hit(at.x, at.y, at.z)) {  // 2026-12-08: a known rail's bar / post
                    ++s.sec.rail_hits;
                    rails::note_wall_skip();
                    continue;
                }
                if (bake::covered(at.x, at.y)) {  // 0.8.0
                    ++s.sec.baked_hits;
                    continue;
                }
                add_hit(at, n.x, n.y, band, gz, now);
            }
            for (int k = 0; k < s.cfg.probe_budget && !s.probe_queue.empty(); ++k) {
                const uint64_t key = s.probe_queue.back();
                s.probe_queue.pop_back();
                probe_column(key);
            }
            if (now >= s.next_evict) {
                s.next_evict = now + 1000;
                evict(o, now);
            }
        }
        QueryPerformanceCounter(&t1);
        const double us = qpc_us(t0, t1);
        s.sec.us_sum += us;
        s.sec.us_max = std::max(s.sec.us_max, us);
        ++s.sec.ticks;
    }
    if (s.dirty) {
        s.dirty = false;
        s.built_dirty = true;
        s.push_pending = true;
    }
    if (now >= s.next_log && s.sec.ticks) {
        s.next_log = now + 1000;
        WLOGI("1 s: %llu rays (%llu hit, %llu slope/top, %llu failed), %llu new columns, %llu grown, %llu probed (%llu "
              "steps, %llu low, %llu tall, %llu thin by %llu rays), %llu rail hits skipped, %llu evicted | %zu columns, %u quads (%u links, %u ends), %u top strips, %u "
              "step columns left out | %llu pushes, last %u tris (%u walls) -> %u | baked cells: %llu rays not cast, %llu hits dropped | %.0f us per tick avg, %.0f max",
              static_cast<unsigned long long>(s.sec.rays), static_cast<unsigned long long>(s.sec.hits),
              static_cast<unsigned long long>(s.sec.slope), static_cast<unsigned long long>(s.sec.failed),
              static_cast<unsigned long long>(s.sec.fresh), static_cast<unsigned long long>(s.sec.grown),
              static_cast<unsigned long long>(s.sec.probes), static_cast<unsigned long long>(s.sec.steps),
              static_cast<unsigned long long>(s.sec.lows), static_cast<unsigned long long>(s.sec.talls),
              static_cast<unsigned long long>(s.sec.thins), static_cast<unsigned long long>(s.sec.thin_rays),
              static_cast<unsigned long long>(s.sec.rail_hits), static_cast<unsigned long long>(s.sec.evicted),
              s.cols.size(), s.quads, s.links, s.ends, s.tops,
              s.skipped_steps, static_cast<unsigned long long>(s.sec.pushes),
              s.sec.last_push_total, s.sec.last_push_walls, s.sec.last_push_queued,
              static_cast<unsigned long long>(s.sec.baked_rays), static_cast<unsigned long long>(s.sec.baked_hits),
              s.sec.us_sum / s.sec.ticks,
              s.sec.us_max);
        s.total.rays += s.sec.rays;
        s.total.hits += s.sec.hits;
        s.total.pushes += s.sec.pushes;
        const uint32_t lt = s.sec.last_push_total, lw = s.sec.last_push_walls, lq = s.sec.last_push_queued;
        s.sec = {};
        s.sec.last_push_total = lt, s.sec.last_push_walls = lw, s.sec.last_push_queued = lq;
    }
    if (s.push_pending && now >= s.next_push) {
        s.push_pending = false;
        s.next_push = now + static_cast<ULONGLONG>(s.cfg.push_ms);
        return true;
    }
    return false;
}

void append(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds) {
    State& s = S();
    if (!enabled()) return;
    if (s.built_dirty) rebuild();
    out.insert(out.end(), s.tris.begin(), s.tris.end());
    if (kinds) kinds->insert(kinds->end(), s.kinds.begin(), s.kinds.end());
}

// 2026-12-09 automesh: share of the points (x, y, z triples) that have a capped low wall column (a top strip, as
// rebuild() caps it) whose face point is within plan_m and whose top is within dz_m. One pass over the columns.
float cap_share(const std::vector<float>& xyz, float plan_m, float dz_m) {
    const State& s = S();
    const size_t n = xyz.size() / 3;
    if (!n || !enabled() || !s.cfg.top_face) return 0.0f;
    float lo[2] = {INFINITY, INFINITY}, hi[2] = {-INFINITY, -INFINITY};
    for (size_t k = 0; k < n; ++k)
        for (int a = 0; a < 2; ++a) lo[a] = std::min(lo[a], xyz[3 * k + a]), hi[a] = std::max(hi[a], xyz[3 * k + a]);
    std::vector<uint8_t> hit(n, 0);
    for (const auto& kv : s.cols) {
        const Column& c = kv.second;
        if (c.kind != Kind::low || !std::isfinite(c.top) || c.x < lo[0] - plan_m || c.x > hi[0] + plan_m ||
            c.y < lo[1] - plan_m || c.y > hi[1] + plan_m)
            continue;
        const float ref = std::isfinite(c.ground) ? c.ground : c.ground_hint;
        if (c.top - ref > s.cfg.ledge_max || bake::covered(c.x, c.y)) continue;
        for (size_t k = 0; k < n; ++k)
            if (!hit[k] && std::hypot(c.x - xyz[3 * k], c.y - xyz[3 * k + 1]) <= plan_m &&
                std::fabs(c.top - xyz[3 * k + 2]) <= dz_m)
                hit[k] = 1;
    }
    size_t m = 0;
    for (uint8_t h : hit) m += h;
    return static_cast<float>(m) / static_cast<float>(n);
}
// end 2026-12-09 automesh

void set_rays(bool on) { S().rays.store(on); }
bool rays() { return S().rays.load(); }

void invalidate() {
    State& s = S();
    s.built_dirty = true;
    s.push_pending = true;
}

void bake_begin(const std::vector<vise::Vec3>& origins, int rays_per_tick) {
    State& s = S();
    s.bake = true;
    s.bake_origins = origins;
    s.bake_ray = 0;
    s.bake_total = origins.size() * static_cast<size_t>(s.cfg.directions * s.cfg.bands);
    s.bake_budget = std::clamp(rays_per_tick, 8, 2048);
    s.bake_rays_done = s.bake_hits = 0;
    WLOGI("bake: sweep from %zu origins x %d directions x %d heights = %zu rays, %d per tick (range %.1f m)",
          origins.size(), s.cfg.directions, s.cfg.bands, s.bake_total, s.bake_budget, s.cfg.range);
}

bool bake_done() {
    const State& s = S();
    return !s.bake || (s.bake_ray >= s.bake_total && s.probe_queue.empty());
}

float bake_progress() {
    const State& s = S();
    return s.bake_total ? static_cast<float>(s.bake_ray) / static_cast<float>(s.bake_total) : 1.0f;
}

void bake_take(float x0, float y0, float x1, float y1, std::vector<SvHostTri>& out, std::vector<uint8_t>& kinds,
               uint32_t& columns) {
    State& s = S();
    columns = static_cast<uint32_t>(s.cols.size());
    rebuild(true);  // every column, baked cells included
    for (size_t i = 0; i < s.tris.size(); ++i) {
        const SvHostTri& t = s.tris[i];
        const float cx = (t.a.x + t.b.x + t.c.x) / 3.0f, cy = (t.a.y + t.b.y + t.c.y) / 3.0f;
        if (cx < x0 || cx >= x1 || cy < y0 || cy >= y1) continue;
        out.push_back(t);
        kinds.push_back(s.kinds[i]);
    }
    WLOGI("bake: sweep done: %llu rays, %llu wall hits, %zu columns -> %zu triangles inside the bake square",
          static_cast<unsigned long long>(s.bake_rays_done), static_cast<unsigned long long>(s.bake_hits), s.cols.size(),
          out.size());
    s.bake = false;
    s.built_dirty = true;
    s.push_pending = true;
}

void bake_cancel() {
    State& s = S();
    if (!s.bake) return;
    s.bake = false;
    s.built_dirty = true;
}

void note_push(uint32_t total_tris, uint32_t wall_tris, uint32_t queued) {
    State& s = S();
    ++s.sec.pushes;
    s.sec.last_push_total = total_tris;
    s.sec.last_push_walls = wall_tris;
    s.sec.last_push_queued = queued;
    // A push included the walls: the next change waits push_ms.
    s.next_push = std::max(s.next_push, GetTickCount64() + static_cast<ULONGLONG>(s.cfg.push_ms));
}

void log_stats(const char* why) {
    State& s = S();
    uint32_t probed = 0, head = 0, topped = 0, grounded = 0, steps = 0, lows = 0;
    for (const auto& kv : s.cols) {
        probed += kv.second.probed;
        head += kv.second.kind == Kind::tall;
        steps += kv.second.kind == Kind::step;
        lows += kv.second.kind == Kind::low;
        topped += std::isfinite(kv.second.top);
        grounded += std::isfinite(kv.second.ground);
    }
    WLOGI("stats (%s): %s; %zu columns (%u probed: %u ground found, %u top found; classes %u step, %u low, %u tall), %u "
          "quads + %u top strips / %zu tris (%u links, %u ends), probe queue %zu; totals %llu rays, %llu hits, %llu "
          "pushes; sweep %u",
          why, enabled() ? "ON" : (configured() ? "off (menu)" : "OFF (ini)"), s.cols.size(), probed, grounded, topped,
          steps, lows, head, s.quads, s.tops, s.tris.size(), s.links, s.ends, s.probe_queue.size(),
          static_cast<unsigned long long>(s.total.rays + s.sec.rays),
          static_cast<unsigned long long>(s.total.hits + s.sec.hits),
          static_cast<unsigned long long>(s.total.pushes + s.sec.pushes), s.sweep);
}

}  // namespace walls
