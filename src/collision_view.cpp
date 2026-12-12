// vise-skate: collision view selection + projection. See collision_view.hpp and PORT.md section 27.

#include "collision_view.hpp"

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
#include <cstdio>
#include <memory>
#include <mutex>
#include <utility>

namespace cview {
namespace {

struct Snap {
    std::vector<SvHostTri> t;
    std::vector<uint8_t> k;
    uint64_t hash = 0;
};

struct Cfg {
    float radius = 20.0f, rail_radius = 40.0f;
    int max_baked = 4000, max_auto = 2500, max_rails = 20000;
    int max_static = 4000;  // 2026-12-09 debuglegend
    int hz = 15;
    bool legend = true;     // 2026-12-09 debuglegend: debug_view_legend_colours
};

// 2026-12-09 debuglegend: triangle layers -> selection slot (baked, auto, rails, static objects)
constexpr int kTriSlots = 4;
int slot_of(int layer) { return layer == kStatic ? 3 : layer; }

struct Shared {
    std::mutex mx;
    std::shared_ptr<const Snap> snap;
    FrameIn f;
    std::vector<Line> lines;
    std::vector<hud_overlay::ViewSeg> screen;
    uint64_t gen = 0;
    ULONGLONG ms = 0;
};

struct StatsBox {
    std::mutex mx;
    Stats s;
};

struct State {
    Cfg cfg;
    std::atomic<bool> on[kLayerCount] = {true, true, true, true, true, true, true, true, false, false};
    std::atomic<bool> active{false};
    // tick side
    uint64_t snap_hash = 0;  // hash of the view's copy (0 = none)
    bool have_snap = false, compose_asked = false;
    double qpc_us = 0;
} g;

Shared& SH() {
    static Shared s;
    return s;
}
StatsBox& ST() {
    static StatsBox s;
    return s;
}

double qpc_us() {
    if (g.qpc_us == 0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g.qpc_us = 1e6 / static_cast<double>(f.QuadPart);
    }
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<double>(t.QuadPart) * g.qpc_us;
}

int layer_of_kind(uint8_t k) {
    switch (k) {
        case 4:
        case 11:
        case 17:
        case 18:
        case 19:
        case 20: return 2;  // rails: table / prop, custom, 2026-12-09 map rails (geometry / named prop / both), 2026-12-09 automesh: edges
        case 5:
        case 8:
        case 13:
        case 14:
        case 15:
        case 21: return 0;  // baked: base, High, Low, Medium, prebake; 2026-12-09 worldcache: world cache tiles
        case 9:
        case 10:
        case 22: return kStatic;  // 2026-12-09 debuglegend: object collision prims, placed ramps (were auto); 2026-12-11 still movers
        default: return 1;  // auto: heightfield, fine, walls, top strips, marker
    }
}

double ini_num(const std::wstring& path, const wchar_t* key, double def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", key, L"", buf, 64, path.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double d = std::wcstod(buf, &end);
    return end == buf ? def : d;
}

// ---- overlay thread state (one thread) ----
struct ThreadState {
    uint64_t built_gen = 0;
    std::shared_ptr<const Snap> snap;
    std::vector<uint32_t> sel;  // selected triangle indices (all layers)
    uint32_t sel_n[kTriSlots] = {}, in_range[kTriSlots] = {};
    float sel_px = 1e30f, sel_py = 1e30f;
    uint32_t sel_bits = ~0u;
    ULONGLONG sel_ms = 0;
    std::vector<Line> lines;
    std::vector<hud_overlay::ViewSeg> screen;
    std::vector<std::pair<float, uint32_t>> cand[kTriSlots];
} T;

void select(float px, float py, uint32_t bits) {
    const Snap* s = T.snap.get();
    for (auto& c : T.cand) c.clear();
    T.sel.clear();
    if (!s) return;
    const float rr = g.cfg.radius * g.cfg.radius;
    const float r2[kTriSlots] = {rr, rr, g.cfg.rail_radius * g.cfg.rail_radius, rr};
    const size_t n = s->t.size();
    for (size_t i = 0; i < n; ++i) {
        const int LL = layer_of_kind(i < s->k.size() ? s->k[i] : 0);
        if (!(bits & (1u << LL))) continue;
        const int L = slot_of(LL);  // 2026-12-09 debuglegend
        const SvHostTri& t = s->t[i];
        // plan distance from the player to the triangle's bounds (a 40 m merged rectangle under the player is at 0)
        const float lx = std::min({t.a.x, t.b.x, t.c.x}), hx = std::max({t.a.x, t.b.x, t.c.x});
        const float ly = std::min({t.a.y, t.b.y, t.c.y}), hy = std::max({t.a.y, t.b.y, t.c.y});
        const float dx = px < lx ? lx - px : (px > hx ? px - hx : 0.0f);
        const float dy = py < ly ? ly - py : (py > hy ? py - hy : 0.0f);
        const float d2 = dx * dx + dy * dy;
        if (!(d2 <= r2[L])) continue;
        T.cand[L].push_back({d2, static_cast<uint32_t>(i)});
    }
    const int cap[kTriSlots] = {g.cfg.max_baked, g.cfg.max_auto, g.cfg.max_rails, g.cfg.max_static};
    for (int L : {0, 1, 3, 2}) {  // 2026-12-09 debuglegend: static objects before the rails (rails stay on top)
        auto& c = T.cand[L];
        T.in_range[L] = static_cast<uint32_t>(c.size());
        if (c.size() > static_cast<size_t>(cap[L])) {
            std::nth_element(c.begin(), c.begin() + cap[L], c.end());  // nearest first
            c.resize(static_cast<size_t>(cap[L]));
        }
        T.sel_n[L] = static_cast<uint32_t>(c.size());
        for (const auto& p : c) T.sel.push_back(p.second);
    }
    // rails last: drawn on top of the ground lines
    T.sel_px = px, T.sel_py = py, T.sel_bits = bits;
}

// Liang-Barsky clip of a 2D segment to the guard rectangle; false when nothing is left.
bool clip2(float& x0, float& y0, float& x1, float& y1) {
    constexpr float kX = 4.0f, kY = 2.0f;  // screen: |x| <= aspect (~1.78), |y| <= 1 (half-heights)
    float t0 = 0.0f, t1 = 1.0f;
    const float dx = x1 - x0, dy = y1 - y0;
    const float p[4] = {-dx, dx, -dy, dy}, q[4] = {x0 + kX, kX - x0, y0 + kY, kY - y0};
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0.0f) {
            if (q[i] < 0.0f) return false;
            continue;
        }
        const float r = q[i] / p[i];
        if (p[i] < 0.0f) {
            if (r > t1) return false;
            t0 = std::max(t0, r);
        } else {
            if (r < t0) return false;
            t1 = std::min(t1, r);
        }
    }
    const float ax = x0 + t0 * dx, ay = y0 + t0 * dy, bx = x0 + t1 * dx, by = y0 + t1 * dy;
    x0 = ax, y0 = ay, x1 = bx, y1 = by;
    return true;
}

}  // namespace

void init(const vise_host_api_v1*, const std::wstring& ini_path) {
    Cfg& c = g.cfg;
    c.radius = static_cast<float>(std::clamp(ini_num(ini_path, L"debug_view_radius", 20.0), 2.0, 100.0));
    c.rail_radius = static_cast<float>(std::clamp(ini_num(ini_path, L"debug_view_rail_radius", 40.0), 5.0, 200.0));
    // 0.8.4's debug_view_max_tris (one budget for everything) is read as the auto-generated budget when the new key is
    // absent.
    const double old_max = ini_num(ini_path, L"debug_view_max_tris", 2500.0);
    c.max_auto = static_cast<int>(std::clamp(ini_num(ini_path, L"debug_view_max_auto", old_max), 100.0, 50000.0));
    c.max_baked = static_cast<int>(std::clamp(ini_num(ini_path, L"debug_view_max_baked", 4000.0), 100.0, 50000.0));
    c.max_rails = static_cast<int>(std::clamp(ini_num(ini_path, L"debug_view_max_rails", 20000.0), 100.0, 100000.0));
    c.hz = static_cast<int>(std::clamp(ini_num(ini_path, L"debug_view_hz", 15.0), 2.0, 60.0));
    const wchar_t* keys[kLayerCount] = {L"debug_view_baked",  L"debug_view_auto", L"debug_view_rails",
                                        L"debug_view_clearance", L"debug_view_dynamic", nullptr,
                                        L"debug_view_static", L"debug_view_dynamic_objects",  // 2026-12-09 debuglegend
                                        nullptr, nullptr, nullptr};  // skater / board / GTA ped: Debug rows only
    for (int i = 0; i < kLayerCount; ++i)
        if (keys[i]) g.on[i].store(ini_num(ini_path, keys[i], 0.0) != 0.0);  // 2026-12-10 (user): all off at start
    // 2026-12-09 debuglegend
    c.max_static = static_cast<int>(std::clamp(ini_num(ini_path, L"debug_view_max_static", 4000.0), 100.0, 50000.0));
    c.legend = ini_num(ini_path, L"debug_view_legend_colours", 1.0) != 0.0;
}

uint8_t legend_colour(int layer) {
    switch (layer) {
        case kBaked: return kColWorld;
        case kAuto: return kColAuto;  // 2026-12-09 (user): auto-generated apart from the pre-generated world
        case kRails: return kColRails;
        case kStatic: return kColStatic;
        case kDynObj: return kColDynObj;
        case kDyn: return kColDyn;
        case kSkater: return kColSkater;  // 2026-12-09 (user)
        case kBoard: return kColBoard;
        case kGtaPed: return 12;  // 2026-12-10 (user): azure, apart from the skater's white
        case kClear: return 16;  // dim purple (no Debug row)
        default: return 0xFF;
    }
}
bool legend_colours() { return g.cfg.legend; }

void VISE_CALL menu_layer_toggle(void* user, int32_t on) {
    const int i = static_cast<int>(reinterpret_cast<uintptr_t>(user));
    if (i >= 0 && i < kLayerCount) g.on[i].store(on != 0);
}
bool layer_on(int layer) { return layer >= 0 && layer < kLayerCount && g.on[layer].load(); }

const char* layer_label(int layer) {
    switch (layer) {
        case kBaked: return "View: baked";
        case kAuto: return "View: auto-generated";
        case kRails: return "View: rails";
        case kClear: return "View: rail clearance volumes";
        case kDyn: return "View: cars/peds";
        case kStatic: return "View: static objects";     // 2026-12-09 debuglegend
        case kDynObj: return "View: dynamic objects";    // 2026-12-09 debuglegend
        case kSkater: return "View: skater collision";   // 2026-12-09 (user)
        case kBoard: return "View: board collision";
        case kGtaPed: return "View: GTA ped collision";
        default: return "View: tools";
    }
}
const char* layer_desc(int layer) {
    switch (layer) {
        case kBaked:
            return "Collision view: baked cells (base cyan, Low teal, Medium sky blue, High violet, prebake olive).";
        case kAuto:
            return "Collision view: live sampled geometry (heightfield blue, fine green, walls orange, top strips yellow, "
                   "marker white).";
        case kRails:
            return "Collision view: table / prop rails (magenta), custom rails (chartreuse), map rails (geometry cyan, named prop "
                   "yellow, both white), always drawn within "
                   "debug_view_rail_radius.";
        case kClear: return "Collision view: each emitted rail's clearance volume (dim purple boxes).";
        case kDyn: return "Collision view: cars / peds bodies (red boxes).";
        case kStatic:
            return "Collision view: static object collision (object prims, placed ramps; amber with legend colours).";
        case kDynObj:
            return "Collision view: props sent as dynamic bodies (benches, bins, cones; green with legend colours).";
        case kSkater:
            return "Collision view: the skater's body parts the runtime collides with the world (spheres / capsules / "
                   "boxes; white).";
        case kBoard:
            return "Collision view: the board's collision (deck shapes, truck capsules, wheel spheres; yellow).";
        default: return "";
    }
}

void set_active(bool on) {
    g.active.store(on);
    if (!on) {  // free the copy
        std::lock_guard<std::mutex> lk(SH().mx);
        SH().snap.reset();
        SH().lines.clear();
        SH().screen.clear();
        g.have_snap = false;
        g.snap_hash = 0;
    }
    g.compose_asked = false;
}
bool active() { return g.active.load(); }
bool want_tris(uint64_t hash) { return g.active.load() && (!g.have_snap || hash != g.snap_hash); }
bool want_compose() { return g.active.load() && !g.have_snap && !g.compose_asked; }
void compose_asked() { g.compose_asked = true; }
bool has_tris() { return g.have_snap; }
int refresh_ms() { return 1000 / std::max(1, g.cfg.hz); }

void publish_tris(const std::vector<SvHostTri>& tris, const std::vector<uint8_t>& kinds, uint64_t hash) {
    const double t0 = qpc_us();
    auto s = std::make_shared<Snap>();
    s->t = tris;
    s->k = kinds;
    s->k.resize(s->t.size(), 0);
    s->hash = hash;
    {
        std::lock_guard<std::mutex> lk(SH().mx);
        SH().snap = std::move(s);
    }
    g.snap_hash = hash;
    g.have_snap = true;
    const double us = qpc_us() - t0;
    std::lock_guard<std::mutex> lk(ST().mx);
    ST().s.publish_us += us;
    ++ST().s.publishes;
    ST().s.snap_tris = tris.size();
}

void publish_frame(const FrameIn& f, std::vector<Line>& lines, std::vector<hud_overlay::ViewSeg>& screen) {
    const double t0 = qpc_us();
    {
        Shared& sh = SH();
        std::lock_guard<std::mutex> lk(sh.mx);
        sh.f = f;
        sh.lines.swap(lines);
        sh.screen.swap(screen);
        ++sh.gen;
        sh.ms = GetTickCount64();
    }
    const double us = qpc_us() - t0;
    std::lock_guard<std::mutex> lk(ST().mx);
    ST().s.frame_us += us;
    ++ST().s.frames;
}

void thread_build(std::vector<hud_overlay::ViewSeg>& out, uint64_t& gen, unsigned long long& ms) {
    FrameIn f;
    {
        Shared& sh = SH();
        std::lock_guard<std::mutex> lk(sh.mx);
        gen = sh.gen;
        ms = sh.ms;
        if (sh.gen == T.built_gen || sh.gen == 0) return;
        T.built_gen = sh.gen;
        f = sh.f;
        T.lines = sh.lines;  // small sets (tools, rails centre lines, boxes, clearance volumes)
        T.screen = sh.screen;
        if (T.snap != sh.snap) T.snap = sh.snap, T.sel_bits = ~0u;  // new set: select again
    }
    const double t0 = qpc_us();
    uint32_t bits = 0;
    for (int i = 0; i < kLayerCount; ++i)
        if (g.on[i].load()) bits |= 1u << i;
    const ULONGLONG now = GetTickCount64();
    const float mdx = f.player[0] - T.sel_px, mdy = f.player[1] - T.sel_py;
    double sel_us = 0;
    if (bits != T.sel_bits || mdx * mdx + mdy * mdy > 1.0f || now - T.sel_ms > 2000) {
        select(f.player[0], f.player[1], bits);
        T.sel_ms = now;
        sel_us = qpc_us() - t0;
    }
    // camera basis (as 0.8.0 view_tick: rot radians, x pitch, z yaw; roll ignored)
    const float cp_ = std::cos(f.rot[0]), sp = std::sin(f.rot[0]), cy = std::cos(f.rot[2]), sy = std::sin(f.rot[2]);
    const float fw[3] = {-sy * cp_, cy * cp_, sp}, rt[3] = {cy, sy, 0.0f};
    const float up[3] = {rt[1] * fw[2] - rt[2] * fw[1], rt[2] * fw[0] - rt[0] * fw[2], rt[0] * fw[1] - rt[1] * fw[0]};
    const float ty = std::tan(f.fov * 0.5f);
    constexpr float kNear = 0.05f;
    uint32_t behind = 0, clipped = 0;
    out.clear();
    auto cam = [&](const float* p, float o[3]) {
        const float d[3] = {p[0] - f.cam[0], p[1] - f.cam[1], p[2] - f.cam[2]};
        o[0] = d[0] * rt[0] + d[1] * rt[1] + d[2] * rt[2];
        o[1] = d[0] * up[0] + d[1] * up[1] + d[2] * up[2];
        o[2] = d[0] * fw[0] + d[1] * fw[1] + d[2] * fw[2];
    };
    auto seg = [&](const float a0[3], const float b0[3], uint8_t col, uint8_t wide) {
        float a[3] = {a0[0], a0[1], a0[2]}, b[3] = {b0[0], b0[1], b0[2]};
        if (a[2] < kNear && b[2] < kNear) return void(++behind);
        if (a[2] < kNear || b[2] < kNear) {  // clip to the near plane (the part in front is kept)
            float* nn = a[2] < kNear ? a : b;
            const float* o = a[2] < kNear ? b : a;
            const float t = (kNear - o[2]) / (nn[2] - o[2]);
            for (int k = 0; k < 3; ++k) nn[k] = o[k] + (nn[k] - o[k]) * t;
        }
        hud_overlay::ViewSeg sg{a[0] / (a[2] * ty), a[1] / (a[2] * ty), b[0] / (b[2] * ty), b[1] / (b[2] * ty), col, wide};
        if (!std::isfinite(sg.x0 + sg.y0 + sg.x1 + sg.y1) || !clip2(sg.x0, sg.y0, sg.x1, sg.y1)) return void(++clipped);
        out.push_back(sg);
    };
    if (std::isfinite(ty) && ty > 0.0f) {
        if (const Snap* s = T.snap.get()) {
            for (uint32_t i : T.sel) {
                if (i >= s->t.size()) continue;
                const SvHostTri& t = s->t[i];
                const uint8_t k = s->k[i];
                float a[3], b[3], c[3];
                cam(&t.a.x, a);
                cam(&t.b.x, b);
                cam(&t.c.x, c);
                if (a[2] < kNear && b[2] < kNear && c[2] < kNear) {
                    behind += 3;
                    continue;
                }
                const uint8_t wide = (k == 4 || k == 11 || (k >= 17 && k <= 20)) ? 1 : 0;  // 2026-12-09 automesh: 20
                // 2026-12-09 map rails: own colours from the existing palette, thick (only rails are thick): geometry
                // cyan (5), named prop yellow (3), both white (7)
                // 2026-12-09 automesh: second-pass edges (kind 20) deep orange (colour 17)
                // 2026-12-09 worldcache: world cache tiles (kind 21) steel blue (colour 18)
                uint8_t col = k == 17 ? 5 : k == 18 ? 3 : k == 19 ? 7 : k == 20 ? 17 : k == 21 ? 18 : k == 22 ? 10 : k;  // 22: still movers as ramps (pink)
                if (g.cfg.legend) col = legend_colour(layer_of_kind(k));  // 2026-12-09 debuglegend: the row's colour
                seg(a, b, col, wide);
                seg(b, c, col, wide);
                seg(c, a, col, wide);
            }
        }
        for (const Line& ln : T.lines) {
            if (ln.layer < kLayerCount && !(bits & (1u << ln.layer))) continue;
            float a[3], b[3];
            cam(ln.a, a);
            cam(ln.b, b);
            // 2026-12-09 debuglegend: layer lines in the row's colour (tools and clearance keep theirs)
            const uint8_t lc = g.cfg.legend && ln.layer != kClear ? legend_colour(ln.layer) : 0xFF;
            seg(a, b, lc != 0xFF ? lc : ln.col, ln.wide);
        }
    }
    out.insert(out.end(), T.screen.begin(), T.screen.end());
    const double us = qpc_us() - t0;
    std::lock_guard<std::mutex> lk(ST().mx);
    Stats& st = ST().s;
    for (int L = 0; L < kTriSlots; ++L) st.sel[L] = T.sel_n[L], st.in_range[L] = T.in_range[L];
    st.total = T.snap ? static_cast<uint32_t>(T.snap->t.size()) : 0;
    st.lines = static_cast<uint32_t>(T.lines.size());
    st.segs = static_cast<uint32_t>(out.size());
    st.behind = behind;
    st.clipped = clipped;
    ++st.builds;
    st.build_us += us;
    st.build_us_max = std::max(st.build_us_max, us);
    if (sel_us > 0) ++st.selects, st.select_us += sel_us;
}

void stats(Stats& o) {
    std::lock_guard<std::mutex> lk(ST().mx);
    o = ST().s;
    Stats& s = ST().s;
    s.builds = s.selects = s.publishes = s.frames = 0;
    s.build_us = s.build_us_max = s.select_us = s.publish_us = s.frame_us = 0;
}

std::string legend() {
    char b[1024];  // 2026-12-09 map rails: longer legend (2026-12-09 automesh: 1024)
    if (g.cfg.legend) {  // 2026-12-09 debuglegend: one colour per Debug row (the card's check boxes)
        std::snprintf(b, sizeof(b),
                      "legend colours (debug_view_legend_colours=1): world [%s]: light blue | auto-generated [%s]: deep orange | rails [%s]: "
                      "pink (thick) | static objects [%s]: amber | dynamic objects [%s]: green | cars/peds [%s]: red | "
                      "clearance volumes [%s]: dim purple | skater collision [%s]: white | board collision [%s]: yellow | "
                      "tools: region / marks mint, aim pink, editor draft azure",
                      g.on[kBaked].load() ? "on" : "off", g.on[kAuto].load() ? "on" : "off",
                      g.on[kRails].load() ? "on" : "off", g.on[kStatic].load() ? "on" : "off",
                      g.on[kDynObj].load() ? "on" : "off", g.on[kDyn].load() ? "on" : "off",
                      g.on[kClear].load() ? "on" : "off", g.on[kSkater].load() ? "on" : "off",
                      g.on[kBoard].load() ? "on" : "off");
        return b;
    }
    std::snprintf(b, sizeof(b),
                  "baked [%s]: base cyan, Low layer teal, Medium layer sky blue, High layer violet, prebake olive, world cache steel blue | "
                  "auto-generated [%s]: heightfield blue, fine green, walls orange, top strips yellow, marker white | "
                  "rails [%s]: table / prop magenta (thick), custom chartreuse (thick), map rails: geometry cyan (thick), "
                  "named prop yellow (thick), both white (thick), pass-2 edges deep orange (thick) | clearance volumes [%s]: dim "
                  "purple | cars/peds [%s]: red | tools: region / marks mint, aim pink, editor draft azure",
                  g.on[kBaked].load() ? "on" : "off", g.on[kAuto].load() ? "on" : "off", g.on[kRails].load() ? "on" : "off",
                  g.on[kClear].load() ? "on" : "off", g.on[kDyn].load() ? "on" : "off");
    return b;
}

}  // namespace cview
