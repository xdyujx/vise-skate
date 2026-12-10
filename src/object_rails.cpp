// vise-skate: user-authored rails / collision per world object (2026-12-09 rail-editor). See object_rails.hpp.
//
// Natives (hashes from profiles/natives.1.0.2.1.json; layouts as used elsewhere in this plugin or by story scripts):
//   GET_FINAL_RENDERED_CAM_COORD 0x13D4BE90ACAD1FDA / _ROT 0x7A22D9359FD97A42 (i32 2 -> radians)   [bake_tool aim]
//   START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE 0x5CE1AA79C886F927 (v3, v3, i32 flags, h ignore, i32 options)
//   GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL 0xCB8BC0376085ADD5 (i32 probe, ptr i32 hit, ptr v3 coords, ptr v3
//     normal, ptr u32 material, ptr h entity) -> 2 ready [static: gasfillup.cs / 0x9EDAAB12.cs pass
//     (probe, &hit, &coords, &normal, &material, &entity); not run in game before this module]. Fallback when the
//     call fails: a second probe read with GET_SHAPE_TEST_RESULT 0xAEF704E212175383 (as bake_tool).
//   DOES_ENTITY_EXIST 0xD1F0E9882BD42914, GET_ENTITY_TYPE 0x5B994B1F68096953, GET_ENTITY_MODEL 0x6DEF2C9A2589560C,
//   GET_MODEL_DIMENSIONS 0x2FAB58182347222A, GET_ENTITY_COORDS 0x6C660BB25792A0F9,
//   GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS 0x4F1ED7B7E7660CD7 (h, v3 -> v3)                    [world_dynamic]
//   CREATE_ITEMSET / IS_ITEMSET_VALID / _GET_ENTITIES_NEAR_POINT(v3, r, set, type) / GET_INDEXED_ITEM_IN_ITEMSET /
//   _DOES_ITEM_HAVE_VALID_BASE / _GET_ENTITY_FROM_ITEM / DESTROY_ITEMSET                        [entity_bounds]
//   Itemset types: 1 peds, 2 vehicles, 3 objects [static: the story scripts' calls with type 1 test IS_ENTITY_A_PED /
//   IS_PED_*, type 2 IS_ENTITY_A_VEHICLE / IS_VEHICLE_*, type 3 OBJECT.* / pickups; not run in game for 2].
// Shape-test flags default 19 = map 1 + vehicles 2 + objects 16 (GTA V bit meanings [guess]; bake_tool uses 17).

#include "object_rails.hpp"

#include "object_rails_core.hpp"
#include "world_rails.hpp"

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
#include <cstring>
#include <ctime>
#include <iterator>
#include <map>
#include <unordered_map>

namespace orails {
namespace {

namespace nh {
constexpr uint64_t CAM_COORD = 0x13D4BE90ACAD1FDAull;
constexpr uint64_t CAM_ROT = 0x7A22D9359FD97A42ull;
constexpr uint64_t LOS_PROBE_SYNC = 0x5CE1AA79C886F927ull;
constexpr uint64_t RESULT_MATERIAL = 0xCB8BC0376085ADD5ull;
constexpr uint64_t RESULT = 0xAEF704E212175383ull;
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;
constexpr uint64_t GET_ENTITY_TYPE = 0x5B994B1F68096953ull;
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;
constexpr uint64_t GET_MODEL_DIMENSIONS = 0x2FAB58182347222Aull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;
constexpr uint64_t GET_OFFSET_IN_WORLD = 0x4F1ED7B7E7660CD7ull;
constexpr uint64_t CREATE_ITEMSET = 0xCCDFF9A55E50E9F7ull;
constexpr uint64_t IS_ITEMSET_VALID = 0xAC10A3892CF89A2Eull;
constexpr uint64_t GET_ENTITIES_NEAR_POINT = 0xF9ACE1E1A64A83B4ull;
constexpr uint64_t GET_INDEXED_ITEM_IN_ITEMSET = 0xF05489EDD8A5D1D3ull;
constexpr uint64_t DOES_ITEM_HAVE_VALID_BASE = 0x36387E8742391C9Bull;
constexpr uint64_t GET_ENTITY_FROM_ITEM = 0x2B1050F111FB3F50ull;
constexpr uint64_t DESTROY_ITEMSET = 0xEFAB646D8ED43960ull;
}  // namespace nh

constexpr uint8_t kPushObjectPrims = 9;  // host-world push kind (unused before; collision view colour 9)

struct alignas(16) Out16 {
    float v[4];
};
struct alignas(16) OutHandle {
    uint64_t q[2];
};

struct Cfg {
    bool on = true;               // orails
    bool mark = true;             // orails_mark
    float mark_range = 60.0f;     // orails_mark_range
    int32_t mark_flags = 19;      // orails_mark_flags
    int32_t mark_options = 4;     // orails_mark_options
    bool scan = true;             // orails_scan
    bool scan_vehicles = true;    // orails_scan_vehicles
    float radius = 40.0f;         // orails_radius
    int scan_ms = 1000;           // orails_scan_ms
    int scan_max = 48;            // orails_scan_max
    float still_m = 0.03f;        // orails_still_m
    float static_radius = 150.0f; // orails_static_radius
    int max_rails = 400;          // orails_max_rails
    bool prims = true;            // orails_collision
    uint32_t material = 1;        // orails_material
    int poll_ms = 2000;           // orails_poll_ms
    std::wstring rails_path, review_path;
};

// One rail / triangle set already in world space (statics: once per load; entities: per scan).
struct WRail {
    std::vector<V3> pts;
    float width = 0.05f;
    uint8_t profile = 0, open = 3;
    uint64_t key = 0;
    std::string src;
    float lo[2] = {0, 0}, hi[2] = {0, 0};
};
struct WTris {
    std::vector<float> t;  // 9 floats a triangle
    float lo[2] = {0, 0}, hi[2] = {0, 0};
};

struct Ent {
    vise::NativeHandle h;
    uint64_t model = 0;
    Pose pose;
    bool have = false;
    uint32_t still = 0;  // scans in a row with the same pose
    ULONGLONG seen = 0;
    uint32_t id = 0;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    Doc doc;
    bool loaded = false;
    FILETIME mtime{};
    uint64_t fsize = 0;
    bool seen_file = false;
    std::vector<WRail> s_rails;  // statics
    std::vector<WTris> s_tris;
    std::unordered_map<uint64_t, std::vector<V3>> placed_at;  // model -> placement origins
    std::map<std::pair<uint64_t, uint64_t>, Ent> ents;
    uint32_t next_ent_id = 1;
    std::atomic<bool> mark_req{false};
    ULONGLONG next_poll = 0, next_scan = 0, next_emit = 0, next_log = 0;
    bool was_active = false;
    uint64_t rails_hash = 0, tris_hash = 0;
    std::vector<SvHostTri> tris;  // current extra collision (world)
    size_t review_count = 0;
    uint32_t marks = 0, scans = 0, scan_failed = 0, ent_matched = 0, ent_skipped_placed = 0, emits = 0;
    size_t last_rails = 0;
    float px = NAN, py = NAN, pz = NAN;
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[1200];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] objrails: ") + buf);
}
#define OLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define OLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    w.resize(wcslen(w.c_str()));
    return w;
}
std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    s.resize(strlen(s.c_str()));
    return s;
}
std::string ini_str(const std::wstring& path, const char* key, const char* def) {
    std::vector<wchar_t> buf(2048, 0);
    GetPrivateProfileStringW(L"skate", widen(key).c_str(), widen(def).c_str(), buf.data(),
                             static_cast<DWORD>(buf.size()), path.c_str());
    return narrow(buf.data());
}
double ini_num(const std::wstring& path, const char* key, double def) {
    const std::string v = ini_str(path, key, "");
    if (v.empty()) return def;
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    return end == v.c_str() ? def : d;
}
std::wstring resolve(const std::wstring& dir, const std::string& p) {
    const std::wstring w = widen(p);
    const bool absolute = (w.size() > 1 && w[1] == L':') || (w.size() > 1 && w[0] == L'\\' && w[1] == L'\\');
    return absolute ? w : dir + L"\\" + w;
}
bool read_file(const std::wstring& p, std::string& out) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, p.c_str(), L"rb") != 0 || !f) return false;
    char buf[8192];
    size_t n;
    out.clear();
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}
void make_dirs(const std::wstring& file) {
    for (size_t i = 3; i < file.size(); ++i)
        if (file[i] == L'\\' || file[i] == L'/') CreateDirectoryW(file.substr(0, i).c_str(), nullptr);
}
bool write_file_atomic(const std::wstring& p, const std::string& text) {
    make_dirs(p);
    const std::wstring tmp = p + L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) return false;
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    std::fclose(f);
    return ok && MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING);
}

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            OLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        }
        return false;
    }
    return true;
}
bool finite(const vise::Vec3& v) { return std::isfinite(v.x + v.y + v.z); }

vise::Vec3 offset(const vise::NativeHandle& h, vise::Vec3 o) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_vec3(o);
    return nat(nh::GET_OFFSET_IN_WORLD, c, "GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS") ? c.return_vec3(0)
                                                                                    : vise::Vec3{NAN, NAN, NAN};
}

// Entity pose: origin + model axes (scale included), as world_dynamic. False when any read failed.
bool read_pose(const vise::NativeHandle& h, Pose& p) {
    const vise::Vec3 o0 = offset(h, {0, 0, 0}), ox = offset(h, {1, 0, 0}), oy = offset(h, {0, 1, 0}),
                     oz = offset(h, {0, 0, 1});
    if (!finite(o0) || !finite(ox) || !finite(oy) || !finite(oz)) return false;
    p.o[0] = o0.x, p.o[1] = o0.y, p.o[2] = o0.z;
    const vise::Vec3 a[3] = {ox, oy, oz};
    for (int k = 0; k < 3; ++k) p.ax[k][0] = a[k].x - o0.x, p.ax[k][1] = a[k].y - o0.y, p.ax[k][2] = a[k].z - o0.z;
    for (int k = 0; k < 3; ++k) {
        const float L = std::sqrt(p.ax[k][0] * p.ax[k][0] + p.ax[k][1] * p.ax[k][1] + p.ax[k][2] * p.ax[k][2]);
        if (!(L > 1e-3f && L < 100.0f)) return false;
    }
    return true;
}

float pose_delta(const Pose& a, const Pose& b) {
    float d = 0;
    for (int k = 0; k < 3; ++k) d = std::max(d, std::fabs(a.o[k] - b.o[k]));
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) d = std::max(d, std::fabs(a.ax[i][k] - b.ax[i][k]) * 2.0f);  // ~2 m lever
    return d;
}

uint64_t fnv(uint64_t h, uint64_t v) { return (h ^ v) * 0x100000001B3ull; }
uint64_t fbits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

void bounds2(const std::vector<V3>& pts, float lo[2], float hi[2]) {
    lo[0] = lo[1] = INFINITY;
    hi[0] = hi[1] = -INFINITY;
    for (const V3& p : pts) {
        lo[0] = std::min(lo[0], p[0]), lo[1] = std::min(lo[1], p[1]);
        hi[0] = std::max(hi[0], p[0]), hi[1] = std::max(hi[1], p[1]);
    }
}

// Model rails / prims at a pose -> world (appended).
void place_model(const ModelDef& m, const Pose& pose, uint64_t key_base, const std::string& src,
                 std::vector<WRail>* rails, std::vector<WTris>* tris) {
    if (rails)
        for (size_t i = 0; i < m.rails.size() && i < 255; ++i) {
            const RailDef& r = m.rails[i];
            WRail w;
            for (const V3& p : r.pts) w.pts.push_back(to_world(pose, p));
            w.width = r.width;
            w.profile = r.profile;
            w.open = r.open_side;
            w.key = key_base | i;
            w.src = src + "/" + (r.name.empty() ? std::to_string(i) : r.name);
            bounds2(w.pts, w.lo, w.hi);
            rails->push_back(std::move(w));
        }
    if (tris && !m.prims.empty()) {
        WTris wt;
        std::vector<float> loc;
        for (const PrimDef& p : m.prims) prim_tris(p, loc);
        for (size_t i = 0; i + 2 < loc.size(); i += 3) {
            const V3 w = to_world(pose, {loc[i], loc[i + 1], loc[i + 2]});
            wt.t.insert(wt.t.end(), {w[0], w[1], w[2]});
        }
        std::vector<V3> pts;
        for (size_t i = 0; i + 2 < wt.t.size(); i += 3) pts.push_back({wt.t[i], wt.t[i + 1], wt.t[i + 2]});
        bounds2(pts, wt.lo, wt.hi);
        tris->push_back(std::move(wt));
    }
}

// object_rails.json -> doc + statics (no natives).
void load(const char* why) {
    State& s = S();
    std::string text;
    if (!read_file(s.cfg.rails_path, text)) {
        if (s.loaded || !s.s_rails.empty()) OLOGI("%s: no %s (no user rails)", why, narrow(s.cfg.rails_path).c_str());
        s.doc = Doc{};
        s.s_rails.clear();
        s.s_tris.clear();
        s.placed_at.clear();
        s.loaded = false;
        s.rails_hash = s.tris_hash = 1;  // force a re-emit
        return;
    }
    Doc d;
    std::string err;
    if (!parse_doc(text, d, err)) {
        OLOGW("%s: %s: JSON error %s - previous set kept (%zu models)", why, narrow(s.cfg.rails_path).c_str(),
              err.c_str(), s.doc.models.size());
        return;
    }
    s.doc = std::move(d);
    s.s_rails.clear();
    s.s_tris.clear();
    s.placed_at.clear();
    // world-space map rails / prims
    for (size_t i = 0; i < s.doc.world.size(); ++i) {
        const RailDef& r = s.doc.world[i];
        WRail w;
        w.pts = r.pts;
        w.width = r.width;
        w.profile = r.profile;
        w.open = r.open_side;
        w.key = (0x0Cull << 56) | i;
        w.src = "map/" + (r.name.empty() ? std::to_string(i) : r.name);
        bounds2(w.pts, w.lo, w.hi);
        s.s_rails.push_back(std::move(w));
    }
    if (!s.doc.world_prims.empty()) {
        WTris wt;
        for (const PrimDef& p : s.doc.world_prims) prim_tris(p, wt.t);
        std::vector<V3> pts;
        for (size_t i = 0; i + 2 < wt.t.size(); i += 3) pts.push_back({wt.t[i], wt.t[i + 1], wt.t[i + 2]});
        bounds2(pts, wt.lo, wt.hi);
        s.s_tris.push_back(std::move(wt));
    }
    // static placements of authored models
    size_t pi = 0, placed_rails = 0;
    for (const Placement& pl : s.doc.placed) {
        auto it = s.doc.models.find(pl.model);
        ++pi;
        if (it == s.doc.models.end()) continue;
        const Pose pose = pose_of(pl);
        char src[96];
        std::snprintf(src, sizeof(src), "%s@(%.1f,%.1f)", it->second.name.empty() ? hex64(pl.model).c_str()
                                                                                  : it->second.name.c_str(),
                      pl.pos[0], pl.pos[1]);
        const size_t before = s.s_rails.size();
        place_model(it->second, pose, (0x0Dull << 56) | ((pi & 0xFFFFFFull) << 8), src, &s.s_rails, &s.s_tris);
        placed_rails += s.s_rails.size() - before;
        s.placed_at[pl.model].push_back({pl.pos[0], pl.pos[1], pl.pos[2]});
    }
    s.loaded = true;
    s.rails_hash = s.tris_hash = 1;
    size_t mr = 0, mp = 0, rep = 0;
    for (const auto& kv : s.doc.models) {
        mr += kv.second.rails.size();
        mp += kv.second.prims.size();
        rep += kv.second.replace_auto ? 1 : 0;
    }
    OLOGI("%s: %s: %zu models (%zu rails, %zu collision prims, %zu replace auto lips), %zu map rails, %zu map prims, "
          "%zu static placements -> %zu static rails (%zu from placements), %zu static prim sets; skipped: %u rails, "
          "%u prims, %u placements",
          why, narrow(s.cfg.rails_path).c_str(), s.doc.models.size(), mr, mp, rep, s.doc.world.size(),
          s.doc.world_prims.size(), s.doc.placed.size(), s.s_rails.size(), placed_rails, s.s_tris.size(),
          s.doc.bad_rails, s.doc.bad_prims, s.doc.bad_placed);
}

void poll(const char* why) {
    State& s = S();
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(s.cfg.rails_path.c_str(), GetFileExInfoStandard, &a)) {
        if (s.seen_file) {
            s.seen_file = false;
            load("file removed");
        }
        return;
    }
    const uint64_t sz = (static_cast<uint64_t>(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
    if (s.seen_file && CompareFileTime(&a.ftLastWriteTime, &s.mtime) == 0 && sz == s.fsize) return;
    s.seen_file = true;
    s.mtime = a.ftLastWriteTime;
    s.fsize = sz;
    load(why);
}

// ---- capture ------------------------------------------------------------------------------------------------------

struct Hit {
    int r = -1;  // 1 hit, 0 clear, -1 failed
    vise::Vec3 at{}, n{};
    vise::NativeHandle ent{};
    uint32_t material = 0;
    bool have_material = false;
};

int32_t probe(const vise::Vec3& a, const vise::Vec3& b, const vise::NativeHandle& ignore) {
    vise::NativeCall c;
    c.push_vec3(a);
    c.push_vec3(b);
    c.push_i32(S().cfg.mark_flags);
    c.push_handle(ignore);
    c.push_i32(S().cfg.mark_options);
    if (!nat(nh::LOS_PROBE_SYNC, c, "START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE")) return 0;
    return c.return_i32(0);
}

Hit cast(const vise::Vec3& a, const vise::Vec3& b, const vise::NativeHandle& ignore) {
    Hit h;
    Out16 hit{}, co{}, no{}, mat{};
    OutHandle eh{};
    bool got = false;
    if (const int32_t p = probe(a, b, ignore)) {
        vise::NativeCall r;
        r.push_i32(p);
        r.push_u64(reinterpret_cast<uint64_t>(&hit));
        r.push_u64(reinterpret_cast<uint64_t>(&co));
        r.push_u64(reinterpret_cast<uint64_t>(&no));
        r.push_u64(reinterpret_cast<uint64_t>(&mat));
        r.push_u64(reinterpret_cast<uint64_t>(&eh));
        if (nat(nh::RESULT_MATERIAL, r, "GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL") && r.return_i32(0) == 2) {
            got = true;
            h.have_material = true;
            std::memcpy(&h.material, mat.v, 4);
        }
    }
    if (!got) {  // fallback: the plain result on a new probe
        hit = {}, co = {}, no = {}, eh = {};
        const int32_t p = probe(a, b, ignore);
        if (!p) return h;
        vise::NativeCall r;
        r.push_i32(p);
        r.push_u64(reinterpret_cast<uint64_t>(&hit));
        r.push_u64(reinterpret_cast<uint64_t>(&co));
        r.push_u64(reinterpret_cast<uint64_t>(&no));
        r.push_u64(reinterpret_cast<uint64_t>(&eh));
        r.push_bool(false);
        if (!nat(nh::RESULT, r, "GET_SHAPE_TEST_RESULT") || r.return_i32(0) != 2) return h;
    }
    int32_t hv = 0;
    std::memcpy(&hv, hit.v, 4);
    if (hv == 0) {
        h.r = 0;
        return h;
    }
    h.at = {co.v[0], co.v[1], co.v[2]};
    h.n = {no.v[0], no.v[1], no.v[2]};
    h.ent = vise::NativeHandle{eh.q[0], eh.q[1]};
    h.r = finite(h.at) && finite(h.n) ? 1 : -1;
    return h;
}

void capture(const vise::NativeHandle& ped) {
    State& s = S();
    const Cfg& c = s.cfg;
    vise::NativeCall cc, cr, cp;
    vise::Vec3 cam{NAN, NAN, NAN}, rot{NAN, NAN, NAN};
    if (nat(nh::CAM_COORD, cc, "GET_FINAL_RENDERED_CAM_COORD")) cam = cc.return_vec3(0);
    cr.push_i32(2);
    if (nat(nh::CAM_ROT, cr, "GET_FINAL_RENDERED_CAM_ROT")) rot = cr.return_vec3(0);
    cp.push_handle(ped);
    cp.push_bool(false);
    const vise::Vec3 me = nat(nh::GET_ENTITY_COORDS, cp, "GET_ENTITY_COORDS") ? cp.return_vec3(0)
                                                                               : vise::Vec3{NAN, NAN, NAN};
    mini_json::Value e = jobj();
    char id[48], when[32];
    const std::time_t t = std::time(nullptr);
    std::tm tmv{};
    localtime_s(&tmv, &t);
    std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tmv);
    std::snprintf(id, sizeof(id), "m%04d%02d%02d_%02d%02d%02d_%zu", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                  tmv.tm_hour, tmv.tm_min, tmv.tm_sec, s.review_count + 1);
    jset(e, "id", jstr(id));
    jset(e, "time", jstr(when));
    jset(e, "status", jstr("new"));
    const float mef[3] = {me.x, me.y, me.z};
    if (finite(me)) jset(e, "player", jvec(mef, 3));
    std::string what = "nothing";
    Hit h;
    if (finite(cam) && finite(rot)) {
        const float cpi = std::cos(rot.x), sp = std::sin(rot.x), cy = std::cos(rot.z), sy = std::sin(rot.z);
        const float fw[3] = {-sy * cpi, cy * cpi, sp};
        const float cf[3] = {cam.x, cam.y, cam.z};
        jset(e, "cam", jvec(cf, 3));
        jset(e, "cam_fw", jvec(fw, 3));
        const vise::Vec3 a{cam.x + fw[0] * 0.3f, cam.y + fw[1] * 0.3f, cam.z + fw[2] * 0.3f};
        const vise::Vec3 b{cam.x + fw[0] * c.mark_range, cam.y + fw[1] * c.mark_range, cam.z + fw[2] * c.mark_range};
        h = cast(a, b, ped);
    }
    if (h.r == 1) {
        const float hf[3] = {h.at.x, h.at.y, h.at.z}, nf[3] = {h.n.x, h.n.y, h.n.z};
        jset(e, "hit", jvec(hf, 3));
        jset(e, "normal", jvec(nf, 3));
        if (h.have_material) {
            char m[16];
            std::snprintf(m, sizeof(m), "0x%08X", h.material);
            jset(e, "material", jstr(m));
        }
        what = "map / static collision (no entity)";
        if (h.ent.valid()) {
            vise::NativeCall ex;
            ex.push_handle(h.ent);
            if (nat(nh::DOES_ENTITY_EXIST, ex, "DOES_ENTITY_EXIST") && ex.return_bool(0)) {
                mini_json::Value en = jobj();
                vise::NativeCall ct, cm;
                ct.push_handle(h.ent);
                const int type = nat(nh::GET_ENTITY_TYPE, ct, "GET_ENTITY_TYPE") ? ct.return_i32(0) : -1;
                cm.push_handle(h.ent);
                const uint64_t model = nat(nh::GET_ENTITY_MODEL, cm, "GET_ENTITY_MODEL") ? cm.return_u64(0) : 0;
                jset(en, "type", jnum(type));
                jset(en, "model", jstr(hex64(model)));
                Pose p;
                if (read_pose(h.ent, p)) {
                    jset(en, "pos", jvec(p.o, 3));
                    mini_json::Value ax;
                    ax.kind = mini_json::Value::Array;
                    for (int k = 0; k < 3; ++k) ax.arr.push_back(jvec(p.ax[k], 3));
                    jset(en, "axes", std::move(ax));
                }
                if (model) {
                    Out16 lo{}, hi{};
                    vise::NativeCall cd;
                    cd.push_u64(model);
                    cd.push_u64(reinterpret_cast<uint64_t>(&lo));
                    cd.push_u64(reinterpret_cast<uint64_t>(&hi));
                    if (nat(nh::GET_MODEL_DIMENSIONS, cd, "GET_MODEL_DIMENSIONS") &&
                        std::isfinite(lo.v[0] + lo.v[1] + lo.v[2] + hi.v[0] + hi.v[1] + hi.v[2])) {
                        jset(en, "dims_lo", jvec(lo.v, 3));
                        jset(en, "dims_hi", jvec(hi.v, 3));
                    }
                }
                jset(e, "entity", std::move(en));
                char w[96];
                std::snprintf(w, sizeof(w), "entity type %d model %s%s", type, hex64(model).c_str(),
                              s.doc.models.count(model) ? " (already has user rails)" : "");
                what = w;
            }
        }
    } else {
        what = h.r == 0 ? "the ray hit nothing within orails_mark_range (player position kept)"
                        : "the ray failed (player position kept)";
    }
    jset(e, "what", jstr(what));
    std::string old;
    read_file(c.review_path, old);
    bool reset = false;
    size_t count = 0;
    const std::string text = review_append(old, e, reset, count);
    if (reset) {
        const std::wstring bad = c.review_path + L".bad";
        CopyFileW(c.review_path.c_str(), bad.c_str(), FALSE);
        OLOGW("review: %s did not parse: kept as review.json.bad, a new list started", narrow(c.review_path).c_str());
    }
    const bool ok = write_file_atomic(c.review_path, text);
    if (ok) s.review_count = count;
    ++s.marks;
    OLOGI("marked for rail review: %s %s: %s; hit (%.2f, %.2f, %.2f) normal (%.2f, %.2f, %.2f)%s, player (%.2f, %.2f, "
          "%.2f); %zu entries in %s",
          id, ok ? "saved" : "NOT SAVED", what.c_str(), h.at.x, h.at.y, h.at.z, h.n.x, h.n.y, h.n.z,
          h.have_material ? "" : " (no material: plain result)", me.x, me.y, me.z, count,
          narrow(c.review_path).c_str());
}

// ---- dynamic scan -------------------------------------------------------------------------------------------------

bool scan_type(const vise::Vec3& at, int type, std::vector<std::pair<vise::NativeHandle, uint64_t>>& out) {
    const Cfg& c = S().cfg;
    vise::NativeCall cs;
    cs.push_i32(1);
    if (!nat(nh::CREATE_ITEMSET, cs, "CREATE_ITEMSET")) return false;
    const uint64_t set = cs.return_u64(0);
    vise::NativeCall v;
    v.push_u64(set);
    if (!nat(nh::IS_ITEMSET_VALID, v, "IS_ITEMSET_VALID") || !v.return_bool(0)) return false;
    vise::NativeCall q;
    q.push_vec3(at);
    q.push_f32(c.radius);
    q.push_u64(set);
    q.push_i32(type);
    const int count = nat(nh::GET_ENTITIES_NEAR_POINT, q, "_GET_ENTITIES_NEAR_POINT") ? q.return_i32(0) : -1;
    bool ok = count >= 0;
    for (int i = 0; i < std::min(count, 256) && static_cast<int>(out.size()) < c.scan_max; ++i) {
        vise::NativeCall it;
        it.push_i32(i);
        it.push_u64(set);
        if (!nat(nh::GET_INDEXED_ITEM_IN_ITEMSET, it, "GET_INDEXED_ITEM_IN_ITEMSET")) {
            ok = false;
            break;
        }
        const uint64_t item = it.return_u64(0);
        vise::NativeCall vb;
        vb.push_u64(item);
        if (!nat(nh::DOES_ITEM_HAVE_VALID_BASE, vb, "_DOES_ITEM_HAVE_VALID_BASE") || !vb.return_bool(0)) continue;
        vise::NativeCall ef;
        ef.push_u64(item);
        if (!nat(nh::GET_ENTITY_FROM_ITEM, ef, "_GET_ENTITY_FROM_ITEM")) continue;
        const vise::NativeHandle h = ef.return_handle(0);
        if (!h.valid()) continue;
        vise::NativeCall ex;
        ex.push_handle(h);
        if (!nat(nh::DOES_ENTITY_EXIST, ex, "DOES_ENTITY_EXIST") || !ex.return_bool(0)) continue;
        vise::NativeCall md;
        md.push_handle(h);
        if (!nat(nh::GET_ENTITY_MODEL, md, "GET_ENTITY_MODEL")) continue;
        const uint64_t model = md.return_u64(0);
        auto mit = S().doc.models.find(model);
        if (mit == S().doc.models.end() || (mit->second.rails.empty() && mit->second.prims.empty())) continue;
        out.push_back({h, model});
    }
    vise::NativeCall d;
    d.push_u64(set);
    nat(nh::DESTROY_ITEMSET, d, "DESTROY_ITEMSET");
    return ok;
}

void scan(const vise::NativeHandle& ped, ULONGLONG now) {
    State& s = S();
    vise::NativeCall cp;
    cp.push_handle(ped);
    cp.push_bool(false);
    const vise::Vec3 me = nat(nh::GET_ENTITY_COORDS, cp, "GET_ENTITY_COORDS") ? cp.return_vec3(0)
                                                                               : vise::Vec3{NAN, NAN, NAN};
    if (!finite(me)) return;
    s.px = me.x, s.py = me.y, s.pz = me.z;
    if (!s.cfg.scan || s.doc.models.empty()) {
        s.ents.clear();
        return;
    }
    ++s.scans;
    std::vector<std::pair<vise::NativeHandle, uint64_t>> found;
    bool ok = scan_type(me, 3, found);
    if (s.cfg.scan_vehicles) ok = scan_type(me, 2, found) && ok;
    if (!ok) ++s.scan_failed;
    for (const auto& [h, model] : found) {
        auto [it, fresh] = s.ents.try_emplace({h.lo, h.hi});
        Ent& e = it->second;
        if (fresh) {
            e.h = h;
            e.model = model;
            e.id = s.next_ent_id++ & 0xFFFFFFu;
        }
        Pose p;
        if (!read_pose(h, p)) {
            e.have = false;
            e.still = 0;
            continue;
        }
        e.still = e.have && pose_delta(p, e.pose) <= s.cfg.still_m ? e.still + 1 : 0;
        e.pose = p;
        e.have = true;
        e.seen = now;
    }
    for (auto it = s.ents.begin(); it != s.ents.end();)
        it = now - it->second.seen > static_cast<ULONGLONG>(s.cfg.scan_ms) * 3 + 500 ? s.ents.erase(it) : std::next(it);
}

// ---- emit -----------------------------------------------------------------------------------------------------------

bool near2(const float lo[2], const float hi[2], float x, float y, float r) {
    const float dx = std::max({lo[0] - x, 0.0f, x - hi[0]}), dy = std::max({lo[1] - y, 0.0f, y - hi[1]});
    return dx * dx + dy * dy <= r * r;
}

// Rebuilds the rail set and the collision triangles; returns true when the collision changed.
bool emit(bool active) {
    State& s = S();
    std::vector<WRail> dyn_r;
    std::vector<WTris> dyn_t;
    uint32_t matched = 0, skipped = 0;
    if (active) {
        for (const auto& kv : s.ents) {
            const Ent& e = kv.second;
            if (!e.have || e.still < 1) continue;
            auto mit = s.doc.models.find(e.model);
            if (mit == s.doc.models.end()) continue;
            bool on_static = false;  // the static copy covers a placed instance
            if (auto pit = s.placed_at.find(e.model); pit != s.placed_at.end())
                for (const V3& q : pit->second)
                    if (std::fabs(q[0] - e.pose.o[0]) < 0.3f && std::fabs(q[1] - e.pose.o[1]) < 0.3f &&
                        std::fabs(q[2] - e.pose.o[2]) < 0.3f)
                        on_static = true;
            if (on_static) {
                ++skipped;
                continue;
            }
            ++matched;
            uint64_t ph = 0xCBF29CE484222325ull;
            for (int k = 0; k < 3; ++k) ph = fnv(ph, static_cast<uint64_t>(std::llround(e.pose.o[k] * 20.0f)));
            for (int i = 0; i < 3; ++i)
                for (int k = 0; k < 3; ++k) ph = fnv(ph, static_cast<uint64_t>(std::llround(e.pose.ax[i][k] * 50.0f)));
            const uint64_t base = (0x0Bull << 56) | (static_cast<uint64_t>(e.id) << 32) | ((ph & 0xFFFFFFull) << 8);
            char src[96];
            std::snprintf(src, sizeof(src), "%s#%u", mit->second.name.empty() ? hex64(e.model).c_str()
                                                                              : mit->second.name.c_str(), e.id);
            place_model(mit->second, e.pose, base, src, &dyn_r, s.cfg.prims ? &dyn_t : nullptr);
        }
    }
    s.ent_matched = matched;
    s.ent_skipped_placed = skipped;
    // rails: statics near the player + entities, nearest first up to orails_max_rails
    std::vector<rails::ObjectRail> out;
    uint64_t rh = 0xCBF29CE484222325ull;
    if (active && std::isfinite(s.px + s.py)) {
        std::vector<std::pair<float, const WRail*>> pick;
        auto consider = [&](const WRail& w, float r) {
            if (!near2(w.lo, w.hi, s.px, s.py, r)) return;
            const float cx = (w.lo[0] + w.hi[0]) * 0.5f - s.px, cy = (w.lo[1] + w.hi[1]) * 0.5f - s.py;
            pick.push_back({cx * cx + cy * cy, &w});
        };
        for (const WRail& w : s.s_rails) consider(w, s.cfg.static_radius);
        for (const WRail& w : dyn_r) consider(w, s.cfg.radius + 10.0f);
        std::sort(pick.begin(), pick.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        if (pick.size() > static_cast<size_t>(s.cfg.max_rails)) pick.resize(static_cast<size_t>(s.cfg.max_rails));
        for (const auto& pr : pick) {
            const WRail* w = pr.second;
            rails::ObjectRail o;
            o.pts = w->pts;
            o.width = w->width;
            o.profile = w->profile;
            o.open_side = w->open;
            o.key = w->key;
            o.src = w->src;
            rh = fnv(rh, w->key);
            out.push_back(std::move(o));
        }
    }
    if (rh != s.rails_hash || out.size() != s.last_rails) {
        rails::set_object_rails(out);
        if (out.size() != s.last_rails)
            OLOGI("%zu object rails in play (%zu static in the file, %zu on %u entities; %u entities left to their placed "
                  "copy)",
                  out.size(), s.s_rails.size(), dyn_r.size(), matched, skipped);
        s.rails_hash = rh;
        s.last_rails = out.size();
        ++s.emits;
    }
    // collision
    std::vector<SvHostTri> tris;
    uint64_t th = 0xCBF29CE484222325ull;
    if (active && s.cfg.prims && std::isfinite(s.px + s.py)) {
        auto add = [&](const WTris& w, float r) {
            if (!near2(w.lo, w.hi, s.px, s.py, r)) return;
            for (size_t i = 0; i + 8 < w.t.size(); i += 9) {
                SvHostTri t{{w.t[i], w.t[i + 1], w.t[i + 2]}, {w.t[i + 3], w.t[i + 4], w.t[i + 5]},
                            {w.t[i + 6], w.t[i + 7], w.t[i + 8]}, s.cfg.material};
                for (int k = 0; k < 9; ++k) th = fnv(th, fbits(w.t[i + static_cast<size_t>(k)]));
                tris.push_back(t);
            }
        };
        for (const WTris& w : s.s_tris) add(w, s.cfg.static_radius);
        for (const WTris& w : dyn_t) add(w, s.cfg.radius + 10.0f);
    }
    if (th != s.tris_hash) {
        const bool log = tris.size() != s.tris.size();
        s.tris.swap(tris);
        s.tris_hash = th;
        if (log) OLOGI("extra collision: %zu triangles in play", s.tris.size());
        return true;
    }
    return false;
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini, const std::wstring& skate_dir) {
    State& s = S();
    s.host = host;
    Cfg& c = s.cfg;
    c.on = ini_num(ini, "orails", 1) != 0;
    c.mark = ini_num(ini, "orails_mark", 1) != 0;
    c.mark_range = std::clamp(static_cast<float>(ini_num(ini, "orails_mark_range", 60)), 2.0f, 500.0f);
    c.mark_flags = static_cast<int32_t>(ini_num(ini, "orails_mark_flags", 19));
    c.mark_options = static_cast<int32_t>(ini_num(ini, "orails_mark_options", 4));
    c.scan = ini_num(ini, "orails_scan", 1) != 0;
    c.scan_vehicles = ini_num(ini, "orails_scan_vehicles", 1) != 0;
    c.radius = std::clamp(static_cast<float>(ini_num(ini, "orails_radius", 40)), 5.0f, 150.0f);
    c.scan_ms = std::clamp(static_cast<int>(ini_num(ini, "orails_scan_ms", 1000)), 200, 10000);
    c.scan_max = std::clamp(static_cast<int>(ini_num(ini, "orails_scan_max", 48)), 1, 256);
    c.still_m = std::clamp(static_cast<float>(ini_num(ini, "orails_still_m", 0.03)), 0.005f, 1.0f);
    c.static_radius = std::clamp(static_cast<float>(ini_num(ini, "orails_static_radius", 150)), 10.0f, 1000.0f);
    c.max_rails = std::clamp(static_cast<int>(ini_num(ini, "orails_max_rails", 400)), 1, 4000);
    c.prims = ini_num(ini, "orails_collision", 1) != 0;
    c.material = static_cast<uint32_t>(std::clamp(ini_num(ini, "orails_material", 1), 0.0, 255.0));
    c.poll_ms = std::clamp(static_cast<int>(ini_num(ini, "orails_poll_ms", 2000)), 250, 60000);
    c.rails_path = resolve(skate_dir, ini_str(ini, "orails_file", "rails\\object_rails.json"));
    c.review_path = resolve(skate_dir, ini_str(ini, "orails_review_file", "rails\\review.json"));
    std::string old;
    if (read_file(c.review_path, old)) {
        mini_json::Value root;
        std::string err;
        if (mini_json::Parser(old).parse(root, err))
            if (const mini_json::Value* l = root.get("entries"); l && l->kind == mini_json::Value::Array)
                s.review_count = l->arr.size();
    }
    OLOGI("config: %s; mark %s (range %.0f m, flags %d, options %d) -> %s (%zu entries); scan %s (objects%s, r %.0f m, "
          "every %d ms, max %d, still %.0f cm); statics within %.0f m; max %d rails; collision %s (material %u); file %s "
          "(poll %d ms)",
          c.on ? "ON" : "OFF (ini orails=0)", c.mark ? "on" : "off", c.mark_range, c.mark_flags, c.mark_options,
          narrow(c.review_path).c_str(), s.review_count, c.scan ? "on" : "off", c.scan_vehicles ? " + vehicles" : "",
          c.radius, c.scan_ms, c.scan_max, c.still_m * 100.0f, c.static_radius, c.max_rails, c.prims ? "on" : "off",
          c.material, narrow(c.rails_path).c_str(), c.poll_ms);
    if (c.on) poll("init");
}

void request_mark() { S().mark_req.store(true); }

bool tick(const vise::NativeHandle& ped, bool active) {
    State& s = S();
    if (!s.host) return false;
    const ULONGLONG now = GetTickCount64();
    if (s.mark_req.exchange(false)) {
        if (!s.cfg.mark) OLOGW("mark for rail review: off (ini orails_mark=0)");
        else if (!ped.valid()) OLOGW("mark for rail review: no player ped");
        else capture(ped);
    }
    if (!s.cfg.on) return false;
    if (now >= s.next_poll) {
        s.next_poll = now + static_cast<ULONGLONG>(s.cfg.poll_ms);
        poll("hot reload (file changed)");
    }
    if (!active) {
        if (s.was_active) {
            s.was_active = false;
            s.ents.clear();
            return emit(false);
        }
        return false;
    }
    if (!s.was_active) s.next_scan = s.next_emit = 0;  // fresh start
    s.was_active = true;
    bool changed = false;
    if (now >= s.next_scan && ped.valid()) {
        s.next_scan = now + static_cast<ULONGLONG>(s.cfg.scan_ms);
        scan(ped, now);
        changed = emit(true);
        s.next_emit = now + 500;
    } else if (now >= s.next_emit) {
        s.next_emit = now + 500;
        changed = emit(true);
    }
    return changed;
}

void append_collision(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds) {
    const State& s = S();
    if (s.tris.empty()) return;
    out.insert(out.end(), s.tris.begin(), s.tris.end());
    if (kinds) kinds->resize(out.size(), kPushObjectPrims);
}

bool replaces_auto(uint64_t model) {
    const State& s = S();
    auto it = s.doc.models.find(model);
    return it != s.doc.models.end() && it->second.replace_auto;
}

void log_stats(const char* why) {
    const State& s = S();
    OLOGI("stats (%s): %zu models, %zu static rails, %zu static prim sets; %u marks (%zu review entries); %u scans (%u "
          "failed), %zu entities tracked, %u matched, %u on placed copies; %zu rails in play, %zu collision triangles; %u "
          "rail set updates",
          why, s.doc.models.size(), s.s_rails.size(), s.s_tris.size(), s.marks, s.review_count, s.scans, s.scan_failed,
          s.ents.size(), s.ent_matched, s.ent_skipped_placed, s.last_rails, s.tris.size(), s.emits);
}

}  // namespace orails
