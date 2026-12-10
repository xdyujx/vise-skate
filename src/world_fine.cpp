// vise-skate: fine local heightfield. See world_fine.hpp and code/brain/world/skate/PORT.md section 15.
//
// Natives (2026-12-08): GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD 0x9CE61954D5D63565 (v3, ptr f32, ptr v3 -> b; outs
// 16-byte aligned) and GET_ENTITY_COORDS 0x6C660BB25792A0F9 (h, b -> v3), as the coarse sampler (PORT.md section 3).
// [static/guess] GET_GROUND_Z returns the first surface below the start point; [us 2026-12-08] coarse sampler
// readbacks match sv_ground_at.

#include "world_fine.hpp"

#include "world_rails.hpp"  // 2026-12-08: samples on a rail top are re-probed under it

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

namespace fine {
namespace {

namespace nh {
constexpr uint64_t GET_GROUND_Z_AND_NORMAL = 0x9CE61954D5D63565ull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;
}  // namespace nh

struct alignas(16) Out16 {
    float v[4];
};

struct Cfg {
    bool on = true;
    float half = 12.0f;
    float step = 0.5f;
    int budget = 96;
    float up = 2.5f;
    float recentre = 3.0f;
    float vertical = 1.2f;
    float restart = 1.0f;
    float max_cell_dz = 2.5f;
    float curb_min = 0.06f;
    float step_max = 0.5f;  // = walls_step_max: steps up to this height may be stairs (neighbour test)
    float terrace_max = 3.0f;
    float flat_tol = 0.05f;
    int refine = 4;
    int push_ms = 500;
};

struct Sample {
    float z = NAN;
    float start = NAN;
};

struct Edge {  // crossing on a lattice edge (cached; valid while both corner heights match)
    float za = NAN, zb = NAN;
    float t = NAN;      // fraction from corner A (lower index) to B
    bool ramp = false;  // the midpoint is neither level: a slope, not a riser
};

// Lattice edge between corners k and k+1 of cell (i, j): key + which end is A (lower index).
struct EdgeRef {
    uint64_t key;
    int ax, ay, bx, by;  // grid offsets of A and B
};

enum class Phase { idle, probing, refining };

struct Stats {
    uint64_t probes = 0, reused = 0, failed = 0, refine_probes = 0, passes = 0, pushes = 0;
    uint64_t retried = 0, retry_ok = 0, sunk_fixed = 0;  // 0.7.1: failed probes retried from the coarse start
    double us_sum = 0, us_max = 0;
    uint64_t ticks = 0;
};

struct Census {  // last built mesh
    uint32_t cells = 0, flat = 0, smooth = 0, terraces = 0, stairs = 0, ramps = 0, skipped_fail = 0, skipped_dz = 0;
    uint32_t tris = 0, risers = 0;
    float max_slope_deg = 0, nearest_skip = INFINITY;
    uint32_t skip_near = 0;  // skipped cells within 4 m of the centre
    uint32_t fail_near = 0;  // 0.7.1: of those, failed probes (a retry pass is scheduled)
    bool centre_covered = false;
    float centre_z = NAN;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    std::atomic<bool> toggle{true};
    bool was_enabled = true;
    int R = 24, N = 49;
    std::vector<std::pair<int, int>> order;  // ring order offsets
    std::unordered_map<uint64_t, Sample> cache;
    std::unordered_map<uint64_t, Edge> edges;
    // pass
    Phase phase = Phase::idle;
    int cix = 0, ciy = 0;
    float feet = 0;
    const char* feet_src = "";  // 0.7.1: where the reference ground came from
    uint64_t pass_retried = 0, pass_retry_ok = 0, pass_sunk = 0;
    // 0.7.1: coarse lookup, forced pass (fall guard respawn), retry of failed passes
    CoarseGroundFn coarse = nullptr;
    bool force = false;
    float force_x = 0, force_y = 0, force_ground = 0;
    ULONGLONG retry_at = 0;
    uint32_t retry_n = 0;
    ULONGLONG next_ref_warn = 0;
    size_t next = 0;
    std::vector<float> z, start;
    std::vector<EdgeRef> pending;  // edges to refine
    size_t pending_next = 0;
    ULONGLONG pass_t0 = 0;
    uint64_t pass_ticks = 0;
    // published
    bool have = false;
    int pix = 0, piy = 0;
    float pfeet = 0;
    std::vector<float> pz;
    std::vector<uint8_t> pcov;  // 0.7.1: per published cell (2R x 2R, row j + R, column i + R): produced triangles
    uint32_t pgen = 0;          // 2026-12-09 automesh: bumped on every publish (world_edges reads the lattice)
    std::vector<SvHostTri> tris;
    Census census;
    bool push_pending = false;
    ULONGLONG next_push = 0, next_log = 0;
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
    char buf[1600];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] fine: ") + buf);
}
#define FLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define FLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

std::wstring wide(const char* s) {
    std::wstring w;
    for (; *s; ++s) w.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*s)));
    return w;
}
double ini_num(const std::wstring& path, const char* key, double def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", wide(key).c_str(), L"", buf, 64, path.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double v = std::wcstod(buf, &end);
    return end == buf ? def : v;
}

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            FLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        }
        return false;
    }
    return true;
}

bool ground_probe_raw(float x, float y, float z, float& gz) {
    Out16 zo{}, no{};
    zo.v[0] = NAN;
    vise::NativeCall c;
    c.push_vec3({x, y, z});
    c.push_u64(reinterpret_cast<uint64_t>(&zo));
    c.push_u64(reinterpret_cast<uint64_t>(&no));
    if (!nat(nh::GET_GROUND_Z_AND_NORMAL, c, "GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD")) return false;
    gz = zo.v[0];
    return c.return_bool(0) && std::isfinite(gz) && gz <= z + 0.01f;
}

// 2026-12-08 (PORT.md section 18): a sample that lands on a known rail's top (world_rails) is probed again from
// just under the rail, so the lattice gets the ground below it (a spike up to the rail would ramp into the rail box
// and spoil its clean drop).
bool ground_probe(float x, float y, float z, float& gz) {
    if (!ground_probe_raw(x, y, z, gz)) return false;
    float below = NAN;
    if (rails::on_rail_top(x, y, gz, below) && below < z) {
        float g2 = NAN;
        const bool lower = ground_probe_raw(x, y, below, g2) && g2 < gz - 0.10f;
        rails::note_reprobe(lower);
        if (lower) gz = g2;
    }
    return true;
}

uint64_t key2(int ix, int iy) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(ix)) << 32) | static_cast<uint32_t>(iy);
}
uint64_t ekey(int ix, int iy, int dir) {  // dir 0: (ix,iy)-(ix+1,iy); 1: (ix,iy)-(ix,iy+1)
    return (key2(ix, iy) << 1) ^ static_cast<uint64_t>(dir) ^ (static_cast<uint64_t>(dir) << 63);
}

int sgn(int v) { return (v > 0) - (v < 0); }

size_t idx(int dx, int dy) {  // offsets -R..R -> grid index
    const State& s = S();
    return static_cast<size_t>(dy + s.R) * static_cast<size_t>(s.N) + static_cast<size_t>(dx + s.R);
}

void build_order() {
    State& s = S();
    s.order.clear();
    s.order.reserve(static_cast<size_t>(s.N) * static_cast<size_t>(s.N));
    for (int r = 0; r <= s.R; ++r)
        for (int dy = -r; dy <= r; ++dy)
            for (int dx = -r; dx <= r; ++dx)
                if (std::max(std::abs(dx), std::abs(dy)) == r) s.order.emplace_back(dx, dy);
}

void begin_pass(int cix, int ciy, float feet, const char* src) {
    State& s = S();
    s.phase = Phase::probing;
    s.cix = cix;
    s.ciy = ciy;
    s.feet = feet;
    s.feet_src = src;
    s.pass_retried = s.pass_retry_ok = s.pass_sunk = 0;
    s.next = 0;
    s.z.assign(static_cast<size_t>(s.N) * static_cast<size_t>(s.N), NAN);
    s.start.assign(s.z.size(), NAN);
    s.pending.clear();
    s.pending_next = 0;
    s.pass_t0 = GetTickCount64();
    s.pass_ticks = 0;
}

// --- cell classification (shared by the refine collection and the mesh build) --------------------------------------

struct CellInfo {
    enum Type { fail, flat, smooth, terrace, skip_dz } type = fail;
    bool high[4] = {};  // corners a b c d (CCW from above)
    float gap = 0, dz = 0;
    bool stairs = false;
};

// Corner k of cell (i, j) (grid offsets): a (0,0), b (1,0), c (1,1), d (0,1).
constexpr int kCx[4] = {0, 1, 1, 0}, kCy[4] = {0, 0, 1, 1};

float gz(int dx, int dy) {
    const State& s = S();
    if (dx < -s.R || dx > s.R || dy < -s.R || dy > s.R) return NAN;
    return s.z[idx(dx, dy)];
}

CellInfo classify(int i, int j) {
    const State& s = S();
    const Cfg& cfg = s.cfg;
    CellInfo ci;
    float zc[4];
    for (int k = 0; k < 4; ++k) {
        zc[k] = gz(i + kCx[k], j + kCy[k]);
        if (!std::isfinite(zc[k])) return ci;  // fail
    }
    const float lo = std::min(std::min(zc[0], zc[1]), std::min(zc[2], zc[3]));
    const float hi = std::max(std::max(zc[0], zc[1]), std::max(zc[2], zc[3]));
    ci.dz = hi - lo;
    if (ci.dz <= cfg.curb_min) {
        ci.type = CellInfo::flat;
        return ci;
    }
    // Two flat levels? Largest gap between the sorted heights.
    float sorted[4] = {zc[0], zc[1], zc[2], zc[3]};
    std::sort(sorted, sorted + 4);
    int cut = 0;
    float gap = 0;
    for (int k = 0; k < 3; ++k)
        if (sorted[k + 1] - sorted[k] > gap) gap = sorted[k + 1] - sorted[k], cut = k;
    const bool levels = gap >= cfg.curb_min && sorted[cut] - sorted[0] <= cfg.flat_tol &&
                        sorted[3] - sorted[cut + 1] <= cfg.flat_tol && gap <= cfg.terrace_max;
    if (levels) {
        const float split = (sorted[cut] + sorted[cut + 1]) * 0.5f;
        for (int k = 0; k < 4; ++k) ci.high[k] = zc[k] > split;
        const bool diagonal = ci.high[0] == ci.high[2] && ci.high[1] == ci.high[3];  // saddle: ambiguous
        if (!diagonal) {
            // Direction from the low side to the high side (lattice units).
            float hx = 0, hy = 0, lx = 0, ly = 0;
            int nh = 0, nl = 0;
            for (int k = 0; k < 4; ++k) {
                if (ci.high[k]) hx += static_cast<float>(kCx[k]), hy += static_cast<float>(kCy[k]), ++nh;
                else lx += static_cast<float>(kCx[k]), ly += static_cast<float>(kCy[k]), ++nl;
            }
            const float vx = hx / static_cast<float>(nh) - lx / static_cast<float>(nl);
            const float vy = hy / static_cast<float>(nh) - ly / static_cast<float>(nl);
            const int sx = std::fabs(vx) > 0.25f ? (vx > 0 ? 1 : -1) : 0;
            const int sy = std::fabs(vy) > 0.25f ? (vy > 0 ? 1 : -1) : 0;
            // Stairs test: one more lattice step beyond each side must stay on that level (unknown = fine).
            bool flat_beyond = true;
            const float zh = sorted[3], zl = sorted[0];
            for (int k = 0; k < 4 && flat_beyond; ++k) {
                const int ox = i + kCx[k] + (ci.high[k] ? sx : -sx), oy = j + kCy[k] + (ci.high[k] ? sy : -sy);
                const float zo = gz(ox, oy);
                if (!std::isfinite(zo)) continue;
                const float want = ci.high[k] ? zh : zl;
                if (std::fabs(zo - want) > 2.0f * cfg.flat_tol) flat_beyond = false;
            }
            if (!flat_beyond && gap <= cfg.step_max) {
                ci.stairs = true;  // repeated steps: smooth ramp
            } else {
                ci.type = CellInfo::terrace;
                ci.gap = gap;
                return ci;
            }
        }
    }
    ci.type = ci.dz <= cfg.max_cell_dz ? CellInfo::smooth : CellInfo::skip_dz;
    return ci;
}

EdgeRef edge_of(int i, int j, int k) {
    const int x0 = i + kCx[k], y0 = j + kCy[k], x1 = i + kCx[(k + 1) & 3], y1 = j + kCy[(k + 1) & 3];
    const int ax = std::min(x0, x1), ay = std::min(y0, y1);
    const int dir = (x0 != x1) ? 0 : 1;
    const State& s = S();
    EdgeRef e{};
    e.key = ekey(s.cix + ax, s.ciy + ay, dir);
    e.ax = ax, e.ay = ay;
    e.bx = dir == 0 ? ax + 1 : ax;
    e.by = dir == 0 ? ay : ay + 1;
    return e;
}

const Edge* edge_ready(const EdgeRef& e) {
    const State& s = S();
    auto it = s.edges.find(e.key);
    if (it == s.edges.end()) return nullptr;
    const float za = gz(e.ax, e.ay), zb = gz(e.bx, e.by);
    if (std::fabs(it->second.za - za) > 0.01f || std::fabs(it->second.zb - zb) > 0.01f) return nullptr;
    return &it->second;
}

void collect_pending() {
    State& s = S();
    s.pending.clear();
    s.pending_next = 0;
    std::unordered_map<uint64_t, bool> seen;
    for (int j = -s.R; j < s.R; ++j)
        for (int i = -s.R; i < s.R; ++i) {
            const CellInfo ci = classify(i, j);
            if (ci.type != CellInfo::terrace) continue;
            for (int k = 0; k < 4; ++k) {
                if (ci.high[k] == ci.high[(k + 1) & 3]) continue;
                const EdgeRef e = edge_of(i, j, k);
                if (edge_ready(e) || !seen.emplace(e.key, true).second) continue;
                s.pending.push_back(e);
            }
        }
}

// Bisection along one edge whose ends lie on two levels. Returns probes used.
int refine_one(const EdgeRef& e) {
    State& s = S();
    const float za = gz(e.ax, e.ay), zb = gz(e.bx, e.by);
    Edge out;
    out.za = za;
    out.zb = zb;
    if (!std::isfinite(za + zb)) {
        out.ramp = true;
        s.edges[e.key] = out;
        return 0;
    }
    const bool a_high = za > zb;
    const float zh = a_high ? za : zb, zl = a_high ? zb : za;
    const float tol = std::min(0.05f, (zh - zl) * 0.3f);
    const float st = s.cfg.step;
    const float x0 = static_cast<float>(s.cix + e.ax) * st, y0 = static_cast<float>(s.ciy + e.ay) * st;
    const float dxw = static_cast<float>(e.bx - e.ax) * st, dyw = static_cast<float>(e.by - e.ay) * st;
    float lo = 0, hi = 1;  // fraction from the HIGH corner
    int used = 0;
    for (int it = 0; it < s.cfg.refine; ++it) {
        const float m = (lo + hi) * 0.5f;
        const float f = a_high ? m : 1.0f - m;  // fraction from A
        float r = NAN;
        ++used;
        if (!ground_probe(x0 + dxw * f, y0 + dyw * f, zh + 0.3f, r)) r = NAN;
        if (std::isfinite(r) && std::fabs(r - zh) <= tol) lo = m;
        else if (std::isfinite(r) && std::fabs(r - zl) <= tol) hi = m;
        else {
            out.ramp = true;  // neither level half-way: a slope (driveway, bank), not a riser
            break;
        }
    }
    const float m = std::clamp((lo + hi) * 0.5f, 0.04f, 0.96f);
    out.t = a_high ? m : 1.0f - m;
    s.edges[e.key] = out;
    return used;
}

// --- mesh -------------------------------------------------------------------------------------------------------

struct V2 {
    float x, y;
};

void push_tri(std::vector<SvHostTri>& out, const SvVec3& a, const SvVec3& b, const SvVec3& c) {
    const float ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z, vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
    const float cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;
    if (cx * cx + cy * cy + cz * cz < 1e-8f) return;  // degenerate (the runtime drops < 1e-10 anyway)
    out.push_back({a, b, c, 0});
}

void build_mesh() {
    State& s = S();
    const float st = s.cfg.step;
    Census cs;
    std::vector<SvHostTri> out;
    out.reserve(static_cast<size_t>(s.N) * static_cast<size_t>(s.N) * 2 + 256);
    const int side = 2 * s.R;
    std::vector<uint8_t> cov(static_cast<size_t>(side) * static_cast<size_t>(side), 0);
    auto P = [&](int dx, int dy) {
        return SvVec3{static_cast<float>(s.cix + dx) * st, static_cast<float>(s.ciy + dy) * st, gz(dx, dy)};
    };
    for (int j = -s.R; j < s.R; ++j) {
        for (int i = -s.R; i < s.R; ++i) {
            ++cs.cells;
            const size_t before = out.size();
            struct Mark {  // 0.7.1: cell produced triangles -> coverage (filter_coarse keeps the coarse surface elsewhere)
                uint8_t* cell;
                const std::vector<SvHostTri>* out;
                size_t before;
                ~Mark() { *cell = out->size() > before ? 1 : 0; }
            } mark{&cov[static_cast<size_t>(j + s.R) * static_cast<size_t>(side) + static_cast<size_t>(i + s.R)], &out,
                   before};
            CellInfo ci = classify(i, j);
            const float cdist = std::hypot(static_cast<float>(i) + 0.5f, static_cast<float>(j) + 0.5f) * st;
            if (ci.type == CellInfo::terrace) {
                // All crossing edges refined as risers? Otherwise smooth (or skip).
                float t[4] = {NAN, NAN, NAN, NAN};
                bool ok = true;
                for (int k = 0; k < 4 && ok; ++k) {
                    if (ci.high[k] == ci.high[(k + 1) & 3]) continue;
                    const EdgeRef e = edge_of(i, j, k);
                    const Edge* ed = edge_ready(e);
                    if (!ed || ed->ramp || !std::isfinite(ed->t)) {
                        ok = false;
                        if (ed && ed->ramp) ++cs.ramps;
                        break;
                    }
                    // fraction along k -> k+1
                    const int x0 = i + kCx[k], y0 = j + kCy[k];
                    t[k] = (x0 == e.ax && y0 == e.ay) ? ed->t : 1.0f - ed->t;
                }
                if (ok) {
                    ++cs.terraces;
                    SvVec3 c[4];
                    for (int k = 0; k < 4; ++k) c[k] = P(i + kCx[k], j + kCy[k]);
                    std::vector<SvVec3> hp, lp;
                    SvVec3 rh[2], rl[2];
                    int nr = 0;
                    for (int k = 0; k < 4; ++k) {
                        (ci.high[k] ? hp : lp).push_back(c[k]);
                        if (std::isfinite(t[k])) {
                            const SvVec3& a = c[k];
                            const SvVec3& b = c[(k + 1) & 3];
                            const float x = a.x + (b.x - a.x) * t[k], y = a.y + (b.y - a.y) * t[k];
                            const float zh = ci.high[k] ? a.z : b.z, zl = ci.high[k] ? b.z : a.z;
                            hp.push_back({x, y, zh});
                            lp.push_back({x, y, zl});
                            if (nr < 2) rh[nr] = {x, y, zh}, rl[nr] = {x, y, zl}, ++nr;
                        }
                    }
                    for (size_t k = 1; k + 1 < hp.size(); ++k) push_tri(out, hp[0], hp[k], hp[k + 1]);
                    for (size_t k = 1; k + 1 < lp.size(); ++k) push_tri(out, lp[0], lp[k], lp[k + 1]);
                    if (nr == 2) {
                        // Riser facing the low side.
                        float hx = 0, hy = 0, lx = 0, ly = 0;
                        for (const SvVec3& v : hp) hx += v.x, hy += v.y;
                        for (const SvVec3& v : lp) lx += v.x, ly += v.y;
                        hx /= static_cast<float>(hp.size()), hy /= static_cast<float>(hp.size());
                        lx /= static_cast<float>(lp.size()), ly /= static_cast<float>(lp.size());
                        const float ex = rl[1].x - rl[0].x, ey = rl[1].y - rl[0].y;
                        // normal of (rl0, rl1, rh1) is horizontal: (ey, -ex) * up-dir sign
                        const float nx = ey, ny = -ex;
                        const bool facing = nx * (lx - hx) + ny * (ly - hy) > 0;
                        if (facing) {
                            push_tri(out, rl[0], rl[1], rh[1]);
                            push_tri(out, rl[0], rh[1], rh[0]);
                        } else {
                            push_tri(out, rl[1], rl[0], rh[0]);
                            push_tri(out, rl[1], rh[0], rh[1]);
                        }
                        ++cs.risers;
                    }
                    continue;
                }
                ci.type = ci.dz <= s.cfg.max_cell_dz ? CellInfo::smooth : CellInfo::skip_dz;
            }
            if (ci.stairs) ++cs.stairs;
            if (ci.type == CellInfo::fail || ci.type == CellInfo::skip_dz) {
                (ci.type == CellInfo::fail ? cs.skipped_fail : cs.skipped_dz) += 1;
                cs.nearest_skip = std::min(cs.nearest_skip, cdist);
                if (cdist <= 4.0f) {
                    ++cs.skip_near;
                    if (ci.type == CellInfo::fail) ++cs.fail_near;
                }
                continue;
            }
            (ci.type == CellInfo::flat ? cs.flat : cs.smooth) += 1;
            const SvVec3 a = P(i, j), b = P(i + 1, j), c = P(i + 1, j + 1), d = P(i, j + 1);
            // Split along the diagonal whose ends are closer in height (follows ridges and ramp creases).
            if (std::fabs(a.z - c.z) <= std::fabs(b.z - d.z)) {
                push_tri(out, a, b, c);
                push_tri(out, a, c, d);
            } else {
                push_tri(out, a, b, d);
                push_tri(out, b, c, d);
            }
            const float slope = std::atan(ci.dz / st) * 57.29578f;
            cs.max_slope_deg = std::max(cs.max_slope_deg, slope);
        }
    }
    cs.tris = static_cast<uint32_t>(out.size());
    {
        auto c = [&](int i, int j) {
            return cov[static_cast<size_t>(j + s.R) * static_cast<size_t>(side) + static_cast<size_t>(i + s.R)] != 0;
        };
        cs.centre_covered = c(-1, -1) && c(0, -1) && c(-1, 0) && c(0, 0);
        cs.centre_z = gz(0, 0);
    }
    s.tris.swap(out);
    s.pcov.swap(cov);
    s.pz = s.z;
    s.pix = s.cix;
    s.piy = s.ciy;
    s.pfeet = s.feet;
    s.have = true;
    ++s.pgen;  // 2026-12-09 automesh
    s.census = cs;
    s.push_pending = true;
    ++s.sec.passes;
    // 0.7.1: failed cells near the centre (collision still streaming, a start under the surface): run the pass again
    // after 1, 2, 4, 8 s (failures are not cached, so only those points are probed again)
    const ULONGLONG now = GetTickCount64();
    if (cs.fail_near > 0) {
        const uint32_t k = std::min<uint32_t>(s.retry_n, 3u);
        s.retry_at = now + (1000ull << k);
        ++s.retry_n;
    } else {
        s.retry_at = 0;
        s.retry_n = 0;
    }
    FLOGI("pass done in %llu ms / %llu ticks around lattice (%d, %d) = (%.1f, %.1f), reference ground z %.2f (%s): %u "
          "cells = %u flat + %u smooth (%u stairs) + %u terraces (%u risers) | skipped %u (probe failed) + %u (dz > %.1f "
          "m), nearest skipped cell %.1f m from the centre, %u within 4 m (%u failed) | %u slopes refined as ramps | "
          "steepest kept cell %.0f deg | %u triangles | cells at the centre %s (z %.2f) | failed probes retried from the "
          "coarse start %llu (%llu found ground), sunk starts re-probed %llu%s",
          now - s.pass_t0, static_cast<unsigned long long>(s.pass_ticks), s.cix, s.ciy, static_cast<float>(s.cix) * st,
          static_cast<float>(s.ciy) * st, s.feet, s.feet_src, cs.cells, cs.flat, cs.smooth, cs.stairs, cs.terraces,
          cs.risers, cs.skipped_fail, cs.skipped_dz, s.cfg.max_cell_dz,
          std::isfinite(cs.nearest_skip) ? cs.nearest_skip : -1.0f, cs.skip_near, cs.fail_near, cs.ramps,
          cs.max_slope_deg, cs.tris, cs.centre_covered ? "covered" : "EMPTY (the coarse surface stays there)",
          cs.centre_z, static_cast<unsigned long long>(s.pass_retried), static_cast<unsigned long long>(s.pass_retry_ok),
          static_cast<unsigned long long>(s.pass_sunk),
          s.retry_at ? " | failed cells near the centre: pass re-run scheduled" : "");
    s.phase = Phase::idle;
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
    c.on = ini_num(ini, "world_fine", 1) != 0;
    c.half = std::clamp(static_cast<float>(ini_num(ini, "fine_half", 12)), 2.0f, 40.0f);
    c.step = std::clamp(static_cast<float>(ini_num(ini, "fine_step", 0.5)), 0.2f, 2.0f);
    c.budget = std::clamp(static_cast<int>(ini_num(ini, "fine_budget", 96)), 4, 2048);
    c.up = std::clamp(static_cast<float>(ini_num(ini, "fine_probe_up", 2.5)), 0.3f, 20.0f);
    c.recentre = std::clamp(static_cast<float>(ini_num(ini, "fine_recentre", 3)), 0.5f, 20.0f);
    c.vertical = std::clamp(static_cast<float>(ini_num(ini, "fine_vertical", 1.2)), 0.3f, 20.0f);
    c.restart = std::clamp(static_cast<float>(ini_num(ini, "fine_restart", 1.0)), 0.1f, 20.0f);
    c.max_cell_dz = std::clamp(static_cast<float>(ini_num(ini, "fine_max_cell_dz", 2.5)), 0.1f, 50.0f);
    c.curb_min = std::clamp(static_cast<float>(ini_num(ini, "fine_curb_min", 0.06)), 0.01f, 1.0f);
    c.step_max = std::clamp(static_cast<float>(ini_num(ini, "walls_step_max", 0.5)), 0.0f, 2.0f);
    c.terrace_max = std::clamp(static_cast<float>(ini_num(ini, "fine_terrace_max", 3.0)), 0.1f, 20.0f);
    c.flat_tol = std::clamp(static_cast<float>(ini_num(ini, "fine_flat_tol", 0.05)), 0.005f, 0.5f);
    c.refine = std::clamp(static_cast<int>(ini_num(ini, "fine_refine", 4)), 1, 8);
    c.push_ms = std::clamp(static_cast<int>(ini_num(ini, "fine_push_ms", 500)), 100, 60000);
    s.R = std::max(2, static_cast<int>(std::lround(c.half / c.step)));
    s.N = 2 * s.R + 1;
    build_order();
    s.toggle = true;
    s.was_enabled = c.on;
    FLOGI("config: %s; +-%.1f m at %.2f m (%dx%d lattice), %d probes/tick, probes from inward ground + %.1f m, recentre "
          "%.1f m / %.1f m vertical; cells kept up to dz %.1f m; terraces for gaps %.2f..%.1f m (flat within %.2f m, "
          "%d bisection probes per edge; gaps <= %.2f m followed by more steps = stairs, smooth); push every >= %d ms",
          c.on ? "on" : "OFF (ini world_fine=0)", c.half, c.step, s.N, s.N, c.budget, c.up, c.recentre, c.vertical,
          c.max_cell_dz, c.curb_min, c.terrace_max, c.flat_tol, c.refine, c.step_max, c.push_ms);
}

void set_enabled(bool on) { S().toggle = on; }
bool enabled() { return S().cfg.on && S().toggle.load(); }

bool tick(const vise::NativeHandle& ped, bool active, bool freeze) {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    const bool en = enabled();
    if (en != s.was_enabled) {
        s.was_enabled = en;
        s.push_pending = true;  // withdraw / restore at the next push
        FLOGI("%s", en ? "on" : "off: the coarse heightfield covers everything at the next push");
    }
    if (en && active && ped.valid()) {
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        vise::NativeCall c;
        c.push_handle(ped);
        c.push_bool(false);
        const vise::Vec3 o = nat(nh::GET_ENTITY_COORDS, c, "GET_ENTITY_COORDS") ? c.return_vec3(0)
                                                                                : vise::Vec3{NAN, NAN, NAN};
        if (std::isfinite(o.x + o.y + o.z)) {
            const float st = s.cfg.step;
            const int cix = static_cast<int>(std::lround(o.x / st)), ciy = static_cast<int>(std::lround(o.y / st));
            // 0.7.1 reference ground for the probe starts. 0.7.0 used the ped's probe, else origin - 1 m: after a
            // teleport (collision not streamed yet) that was the hold height - 1 m, and for a skater falling through
            // the world it was below the ground (feet z 0.24 / -3.11 while the ground is 1.81: every probe failed).
            // Now: the ped's probe when it is not more than 1 m under the coarse heightfield there; else the coarse
            // ground; nothing known = no pass yet.
            const char* ref_src = "";
            auto ref_now = [&]() {
                float g = NAN, cz = NAN;
                const bool ok = ground_probe(o.x, o.y, o.z + 0.5f, g) && g >= o.z - 3.0f;
                const bool cok = s.coarse && s.coarse(o.x, o.y, cz) && std::isfinite(cz);
                if (ok && cok && g < cz - 1.0f) return ref_src = "coarse heightfield: the ped is under it", cz;
                if (ok) return ref_src = "ped ground probe", g;
                if (cok) return ref_src = "coarse heightfield (ped probe failed)", cz;
                ref_src = "none";
                return NAN;
            };
            auto start_pass = [&](int x, int y, float ref) {
                if (std::isfinite(ref)) return begin_pass(x, y, ref, ref_src), true;
                if (now >= s.next_ref_warn) {
                    s.next_ref_warn = now + 5000;
                    FLOGW("no pass at (%.1f, %.1f, %.1f): no reference ground (ped probe failed, no coarse heightfield "
                          "there yet); waiting",
                          o.x, o.y, o.z);
                }
                return false;
            };
            if (s.force) {  // 0.7.1: the fall guard's respawn spot, whatever the phase / freeze
                s.force = false;
                ref_src = "forced: fall guard safe spot";
                begin_pass(static_cast<int>(std::lround(s.force_x / st)), static_cast<int>(std::lround(s.force_y / st)),
                           s.force_ground, ref_src);
                FLOGI("forced pass at (%.1f, %.1f), reference ground z %.2f", s.force_x, s.force_y, s.force_ground);
            } else if (s.phase == Phase::idle && !freeze) {
                const float ref_x = static_cast<float>(s.have ? s.pix : cix) * st;
                const float ref_y = static_cast<float>(s.have ? s.piy : ciy) * st;
                const float moved = std::hypot(o.x - ref_x, o.y - ref_y);
                if (!s.have || moved > s.cfg.recentre) {
                    start_pass(cix, ciy, ref_now());
                } else {
                    const float f = ref_now();
                    if (std::isfinite(f) && std::fabs(f - s.pfeet) > s.cfg.vertical) start_pass(cix, ciy, f);
                    else if (s.retry_at && now >= s.retry_at && start_pass(cix, ciy, std::isfinite(f) ? f : s.pfeet))
                        FLOGI("re-running the pass (#%u): failed cells near the centre last time", s.retry_n);
                }
            } else if (s.phase != Phase::idle && !freeze) {
                // Ran far from a pass still running: start over where the skater is.
                const float moved = std::hypot(o.x - static_cast<float>(s.cix) * st, o.y - static_cast<float>(s.ciy) * st);
                if (moved > 2.5f * s.cfg.recentre) start_pass(cix, ciy, ref_now());
            }
            int budget = s.cfg.budget;
            if (s.phase == Phase::probing) {
                ++s.pass_ticks;
                while (s.next < s.order.size() && budget > 0) {
                    const auto [dx, dy] = s.order[s.next++];
                    const size_t ii = idx(dx, dy);
                    float st0 = s.feet + s.cfg.up;
                    if (dx || dy) {
                        const int ix = dx - sgn(dx), iy = dy - sgn(dy);
                        const size_t in = idx(ix, iy);
                        const float zin = s.z[in];
                        if (std::isfinite(zin)) {
                            // follow the rise of the two inward samples up ramps
                            float rise = 0;
                            if (ix || iy) {
                                const float zin2 = s.z[idx(ix - sgn(ix), iy - sgn(iy))];
                                if (std::isfinite(zin2)) rise = std::clamp(zin - zin2, 0.0f, 4.0f);
                            }
                            st0 = zin + rise + s.cfg.up;
                        } else {
                            st0 = s.start[in];
                        }
                    }
                    s.start[ii] = st0;
                    const uint64_t k = key2(s.cix + dx, s.ciy + dy);
                    auto it = s.cache.find(k);
                    if (it != s.cache.end() && std::isfinite(it->second.z) &&
                        std::fabs(it->second.start - st0) < s.cfg.restart) {
                        s.z[ii] = it->second.z;
                        ++s.sec.reused;
                        continue;
                    }
                    const float px = static_cast<float>(s.cix + dx) * st, py = static_cast<float>(s.ciy + dy) * st;
                    float z = NAN;
                    --budget;
                    ++s.sec.probes;
                    if (!ground_probe(px, py, st0, z)) z = NAN;
                    // 0.7.1: the coarse heightfield's ground here = a second opinion on the start height
                    float cz = NAN;
                    const bool cok = s.coarse && s.coarse(px, py, cz) && std::isfinite(cz);
                    const float alt = cok ? cz + s.cfg.up : NAN;
                    if (!std::isfinite(z) && std::isfinite(alt) && std::fabs(alt - st0) > 0.25f) {
                        // failed: retry from the coarse sampler's start (ground there + fine_probe_up)
                        --budget;
                        ++s.sec.probes;
                        ++s.sec.retried;
                        ++s.pass_retried;
                        float z2 = NAN;
                        if (ground_probe(px, py, alt, z2)) {
                            z = z2;
                            ++s.sec.retry_ok;
                            ++s.pass_retry_ok;
                        }
                    } else if (std::isfinite(z) && cok && st0 < cz && z < cz - 1.0f) {
                        // started under the coarse surface and found something lower (a floor below, the world's
                        // underside): probe again from above the coarse surface and keep that when it lands near it
                        --budget;
                        ++s.sec.probes;
                        float z2 = NAN;
                        if (ground_probe(px, py, alt, z2) && std::fabs(z2 - cz) < 0.75f) {
                            z = z2;
                            ++s.sec.sunk_fixed;
                            ++s.pass_sunk;
                        }
                    }
                    if (!std::isfinite(z)) ++s.sec.failed;
                    s.z[ii] = z;
                    if (std::isfinite(z)) s.cache[k] = {z, st0};  // 0.7.1: failures are never reused
                    else s.cache.erase(k);
                }
                if (s.next >= s.order.size()) {
                    collect_pending();
                    s.phase = Phase::refining;
                }
            }
            if (s.phase == Phase::refining) {
                if (budget == s.cfg.budget) ++s.pass_ticks;
                while (s.pending_next < s.pending.size() && budget > 0) {
                    const int used = refine_one(s.pending[s.pending_next++]);
                    budget -= used;
                    s.sec.refine_probes += static_cast<uint64_t>(used);
                }
                if (s.pending_next >= s.pending.size()) build_mesh();
            }
            // Keep the caches bounded: forget lattice points far from the current centre.
            if (s.cache.size() > static_cast<size_t>(s.N) * static_cast<size_t>(s.N) * 4) {
                const int keep = s.R * 3;
                for (auto it = s.cache.begin(); it != s.cache.end();) {
                    const int ix = static_cast<int>(static_cast<int32_t>(it->first >> 32)),
                              iy = static_cast<int>(static_cast<int32_t>(it->first & 0xFFFFFFFFu));
                    if (std::abs(ix - cix) > keep || std::abs(iy - ciy) > keep) it = s.cache.erase(it);
                    else ++it;
                }
            }
            if (s.edges.size() > 20000) s.edges.clear();
        }
        QueryPerformanceCounter(&t1);
        const double us = qpc_us(t0, t1);
        s.sec.us_sum += us;
        s.sec.us_max = std::max(s.sec.us_max, us);
        ++s.sec.ticks;
    }
    if (now >= s.next_log && s.sec.ticks) {
        s.next_log = now + 1000;
        FLOGI("1 s: %llu probes (%llu failed; %llu retried from the coarse start, %llu found ground; %llu sunk starts "
              "fixed), %llu reused from the cache, %llu bisection probes, %llu passes, %llu pushes | phase %s | cache %zu "
              "points, %zu edges | %.0f us per tick avg, %.0f max",
              static_cast<unsigned long long>(s.sec.probes), static_cast<unsigned long long>(s.sec.failed),
              static_cast<unsigned long long>(s.sec.retried), static_cast<unsigned long long>(s.sec.retry_ok),
              static_cast<unsigned long long>(s.sec.sunk_fixed),
              static_cast<unsigned long long>(s.sec.reused), static_cast<unsigned long long>(s.sec.refine_probes),
              static_cast<unsigned long long>(s.sec.passes), static_cast<unsigned long long>(s.sec.pushes),
              s.phase == Phase::idle ? "idle" : (s.phase == Phase::probing ? "probing" : "refining"), s.cache.size(),
              s.edges.size(), s.sec.us_sum / static_cast<double>(s.sec.ticks), s.sec.us_max);
        s.total.probes += s.sec.probes;
        s.total.passes += s.sec.passes;
        s.total.pushes += s.sec.pushes;
        s.sec = {};
    }
    if (s.push_pending && now >= s.next_push) {
        s.push_pending = false;
        s.next_push = now + static_cast<ULONGLONG>(s.cfg.push_ms);
        ++s.sec.pushes;
        return true;
    }
    return false;
}

bool square(float& x0, float& y0, float& x1, float& y1) {
    const State& s = S();
    if (!enabled() || !s.have) return false;
    const float st = s.cfg.step;
    x0 = static_cast<float>(s.pix - s.R) * st;
    x1 = static_cast<float>(s.pix + s.R) * st;
    y0 = static_cast<float>(s.piy - s.R) * st;
    y1 = static_cast<float>(s.piy + s.R) * st;
    return true;
}

uint32_t filter_coarse(const std::vector<SvHostTri>& coarse, std::vector<SvHostTri>& out) {
    float x0, y0, x1, y1;
    const State& s = S();
    const int side = 2 * s.R;
    if (!square(x0, y0, x1, y1) || s.pcov.size() != static_cast<size_t>(side) * static_cast<size_t>(side)) {
        out.insert(out.end(), coarse.begin(), coarse.end());
        return 0;
    }
    const float st = s.cfg.step;
    // 0.7.1: drop a coarse triangle only when every fine cell under its bounding box produced triangles
    auto covered = [&](const SvHostTri& t) {
        const float mnx = std::min(std::min(t.a.x, t.b.x), t.c.x), mxx = std::max(std::max(t.a.x, t.b.x), t.c.x);
        const float mny = std::min(std::min(t.a.y, t.b.y), t.c.y), mxy = std::max(std::max(t.a.y, t.b.y), t.c.y);
        if (mnx < x0 - 0.01f || mxx > x1 + 0.01f || mny < y0 - 0.01f || mxy > y1 + 0.01f) return false;
        const int i0 = std::max(0, static_cast<int>(std::floor((mnx - x0) / st + 0.02f)));
        const int i1 = std::min(side - 1, static_cast<int>(std::ceil((mxx - x0) / st - 0.02f)) - 1);
        const int j0 = std::max(0, static_cast<int>(std::floor((mny - y0) / st + 0.02f)));
        const int j1 = std::min(side - 1, static_cast<int>(std::ceil((mxy - y0) / st - 0.02f)) - 1);
        if (i1 < i0 || j1 < j0) return false;
        for (int j = j0; j <= j1; ++j)
            for (int i = i0; i <= i1; ++i)
                if (!s.pcov[static_cast<size_t>(j) * static_cast<size_t>(side) + static_cast<size_t>(i)]) return false;
        return true;
    };
    uint32_t dropped = 0;
    for (const SvHostTri& t : coarse) {
        if (covered(t)) {
            ++dropped;
            continue;
        }
        out.push_back(t);
    }
    return dropped;
}

bool covered_at(float x, float y, float& z) {
    const State& s = S();
    const int side = 2 * s.R;
    if (!enabled() || !s.have || s.pz.empty() || s.pcov.size() != static_cast<size_t>(side) * static_cast<size_t>(side))
        return false;
    const float st = s.cfg.step;
    const float fx = x / st - static_cast<float>(s.pix), fy = y / st - static_cast<float>(s.piy);
    const int i = static_cast<int>(std::floor(fx)), j = static_cast<int>(std::floor(fy));
    if (i < -s.R || j < -s.R || i >= s.R || j >= s.R) return false;
    if (!s.pcov[static_cast<size_t>(j + s.R) * static_cast<size_t>(side) + static_cast<size_t>(i + s.R)]) return false;
    auto at = [&](int dx, int dy) { return s.pz[idx(dx, dy)]; };
    const float a = at(i, j), b = at(i + 1, j), c = at(i + 1, j + 1), d = at(i, j + 1);
    if (!std::isfinite(a + b + c + d)) return false;
    const float u = fx - static_cast<float>(i), v = fy - static_cast<float>(j);
    z = (a * (1 - u) + b * u) * (1 - v) + (d * (1 - u) + c * u) * v;
    return true;
}

void set_coarse_lookup(CoarseGroundFn fn) { S().coarse = fn; }

void force_pass(float x, float y, float ground) {
    State& s = S();
    s.force = true;
    s.force_x = x;
    s.force_y = y;
    s.force_ground = ground;
}

bool busy() {
    const State& s = S();
    return s.force || s.phase != Phase::idle;
}

void append(std::vector<SvHostTri>& out) {
    const State& s = S();
    if (!enabled() || !s.have) return;
    out.insert(out.end(), s.tris.begin(), s.tris.end());
}

bool ground_at(float x, float y, float& z) {
    const State& s = S();
    if (!enabled() || !s.have || s.pz.empty()) return false;
    const float st = s.cfg.step;
    const float fx = x / st - static_cast<float>(s.pix), fy = y / st - static_cast<float>(s.piy);
    const int i = static_cast<int>(std::floor(fx)), j = static_cast<int>(std::floor(fy));
    if (i < -s.R || j < -s.R || i + 1 > s.R || j + 1 > s.R) return false;
    auto at = [&](int dx, int dy) { return s.pz[idx(dx, dy)]; };
    const float a = at(i, j), b = at(i + 1, j), c = at(i + 1, j + 1), d = at(i, j + 1);
    if (!std::isfinite(a + b + c + d)) return false;
    const float u = fx - static_cast<float>(i), v = fy - static_cast<float>(j);
    z = (a * (1 - u) + b * u) * (1 - v) + (d * (1 - u) + c * u) * v;
    return true;
}

// 2026-12-09 automesh: the published lattice for the second-pass edge finder (world_edges).
uint32_t published_gen() { return S().have ? S().pgen : 0; }

bool published_lattice(int& cix, int& ciy, int& R, float& step, std::vector<float>& z) {
    const State& s = S();
    if (!s.have || s.pz.empty()) return false;
    cix = s.pix, ciy = s.piy, R = s.R, step = s.cfg.step;
    z = s.pz;  // (2R + 1)^2, row (j + R), column (i + R): the layout edges_core::Lattice expects
    return true;
}
// end 2026-12-09 automesh

void log_stats(const char* why) {
    const State& s = S();
    const Census& c = s.census;
    FLOGI("stats (%s): %s; mesh %s around lattice (%d, %d), %u triangles: %u flat, %u smooth (%u stairs), %u terraces "
          "(%u risers), skipped %u failed + %u dz, %u ramps; cache %zu points, %zu edges; totals %llu probes, %llu "
          "passes, %llu pushes",
          why, enabled() ? "ON" : "off", s.have ? "published" : "none", s.pix, s.piy, c.tris, c.flat, c.smooth, c.stairs,
          c.terraces, c.risers, c.skipped_fail, c.skipped_dz, c.ramps, s.cache.size(), s.edges.size(),
          static_cast<unsigned long long>(s.total.probes + s.sec.probes),
          static_cast<unsigned long long>(s.total.passes + s.sec.passes),
          static_cast<unsigned long long>(s.total.pushes + s.sec.pushes));
}

}  // namespace fine
