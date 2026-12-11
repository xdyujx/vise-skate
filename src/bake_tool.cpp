// vise-skate: versatile bake tooling. See bake_tool.hpp and code/brain/world/skate/PORT.md section 23.
//
// Natives (profiles/natives.1.0.2.1.json; layouts as world_walls.cpp / world_dynamic.cpp / plugin_entry view_tick):
//   START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE 0x5CE1AA79C886F927 (v3, v3, i32 flags, h ignore, i32 options)
//   GET_SHAPE_TEST_RESULT 0xAEF704E212175383 (i32, ptr i32 hit, ptr v3, ptr v3, ptr h entity, b) -> 2 = ready
//   GET_FINAL_RENDERED_CAM_COORD 0x13D4BE90ACAD1FDA / _ROT 0x7A22D9359FD97A42 (i32 2 -> radians)
//   DOES_ENTITY_EXIST 0xD1F0E9882BD42914, GET_ENTITY_TYPE 0x5B994B1F68096953 (1 ped, 2 vehicle, 3 object [GTA V,
//   guess]), GET_ENTITY_MODEL 0x6DEF2C9A2589560C (-> u64), GET_MODEL_DIMENSIONS 0x2FAB58182347222A (u64, ptr, ptr),
//   GET_ENTITY_COORDS 0x6C660BB25792A0F9 (h, b), GET_ENTITY_HEADING 0x91D0AAF83DCF226A (-> radians).
// Shape test flags: bake_flags (default 17 = map 1 + objects 16; the objects bit is the GTA V meaning [guess]).

#include "bake_tool.hpp"

#include "bake_clean.hpp"  // 0.8.5 (PORT.md section 27)

#include "bake_panel.hpp"
#include "world_bake.hpp"
#include "world_rails.hpp"  // 0.8.2: High ridges skip known rails (covers_ridge)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <unordered_map>

namespace bake_tool {
namespace {

namespace nh {
constexpr uint64_t LOS_PROBE_SYNC = 0x5CE1AA79C886F927ull;
constexpr uint64_t GET_SHAPE_TEST_RESULT = 0xAEF704E212175383ull;
constexpr uint64_t CAM_COORD = 0x13D4BE90ACAD1FDAull;
constexpr uint64_t CAM_ROT = 0x7A22D9359FD97A42ull;
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;
constexpr uint64_t GET_ENTITY_TYPE = 0x5B994B1F68096953ull;
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;
constexpr uint64_t GET_MODEL_DIMENSIONS = 0x2FAB58182347222Aull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;
constexpr uint64_t GET_ENTITY_HEADING = 0x91D0AAF83DCF226Aull;
}  // namespace nh

struct alignas(16) Out16 {
    float v[4];
};
struct alignas(16) OutHandle {
    uint64_t q[2];
};

constexpr float kSizes[] = {1.0f, 2.0f, 5.0f, 10.0f, 20.0f};    // 0.8.2: + 1 m
constexpr float kRadii[] = {10.0f, 20.0f, 40.0f, 60.0f, 100.0f};  // 0.8.2: + 10 m
constexpr int kNSizes = 5, kNRadii = 5;
constexpr float kSteps[] = {1.0f, 0.5f, 0.125f};  // Low, Medium, High grid step (m)
constexpr int kBisect[] = {0, 3, 6};              // edge bisection probes per crossing (High: 0.125 / 64 = 2 mm)
constexpr float kMargin = 1.0f;                   // sampled beyond the covered region (layer triangles overlap live)
constexpr float kCovStep = 1.0f;

enum Row : int {
    kRowDetail = 0,
    kRowSize,
    kRowRadius,
    kRowAim,
    kRowBakeAimed,
    kRowBakeArea,
    kRowCancel,
    kRowMark,
    kRowBakeMarks,
    kRowListMarks,
    kRowClearMarks,
    kRowClearCells,
    kRowCount
};

struct Sample {
    float z = NAN;
    float nx = 0, ny = 0, nz = 1;
    bool ok = false;
};

struct Edge {
    uint8_t state = 0;  // 0 not needed / not done, 1 crossing at t, 2 slope (no step), 3 queued
    float t = 0.5f;     // from the edge's first corner (lower index) to the second
};

struct WallHit {
    float x, y, z, nx, ny, zb, zt;
};

struct Mark {
    int id = 0;
    char what[96] = {};
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0, z0 = 0, z1 = 0, thin_z = NAN;
    int detail = bake::kMedium;
    uint64_t model = 0;
    char time[32] = {};
};

enum class Ph { idle, top, edges, walls, thin, steep, build, save };

struct Job {
    char what[112] = {};
    int detail = bake::kMedium;
    uint64_t model = 0;
    float rx0 = 0, ry0 = 0, rx1 = 0, ry1 = 0;  // covered region (multiples of kCovStep)
    float z0 = 0, z1 = 0, zcap = INFINITY, thin_z = NAN;
    float step = 0.5f;
    int nx = 0, ny = 0;
    float gx0 = 0, gy0 = 0;
    std::vector<Sample> s;
    std::vector<Edge> ex, ey;  // ex: (i,j)-(i+1,j), index j*(nx-1)+i; ey: (i,j)-(i,j+1), index j*nx+i
    std::vector<uint32_t> todo;  // edge ids (ex: id, ey: id | 0x80000000)
    std::vector<WallHit> walls;
    std::unordered_map<uint64_t, uint8_t> wall_keys;
    std::vector<vise::Vec3> crest;
    std::unordered_map<uint32_t, vise::Vec3> centre;  // steep cells: centre vertex probed along the normal
    std::vector<uint32_t> steep_cells;
    std::vector<uint8_t> consumed;
    std::vector<SvHostTri> tris;
    std::vector<uint8_t> kinds;
    Ph ph = Ph::idle;
    size_t idx = 0;
    int sub = 0;  // walls: direction; thin: line set
    ULONGLONG t0 = 0;
    uint64_t rays = 0, est_total = 0;
    uint64_t n_top_fail = 0, n_edges = 0, n_slope = 0, n_wall = 0, n_thin_hits = 0, n_steep = 0;
    double ray_us = 0;
    int mark_no = 0, mark_count = 0;
    ULONGLONG next_log = 0, next_panel = 0;
};

struct Aim {
    bool have = false;
    vise::Vec3 hit{}, n{};
    vise::NativeHandle ent{};
    int type = 0;
    uint64_t model = 0;
    bool dims_ok = false;
    float lo[3]{}, hi[3]{};
    vise::Vec3 epos{};
    float heading = 0;
    float fw[3]{};  // 0.8.2: camera forward of the last update
    // planned region
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0, z0 = 0, z1 = 0, thin_z = NAN;
    float obb[8][3]{};  // object box corners (when an object is selected)
    bool obb_ok = false;
    char what[96] = {};
};

struct State {
    const vise_host_api_v1* host = nullptr;
    std::wstring dir, marks_path;
    // settings
    int flags = 17, options = 4;
    float aim_range = 80.0f;
    double tick_ms = 4.0;
    uint64_t max_samples = 300000;
    // menu state (atomics; the tick acts)
    std::atomic<int> detail{bake::kMedium}, size_i{2}, radius_i{3};
    // 0.8.2 radio pages: toggle handles, what each shows, presses (for the log)
    uint64_t radio_items[16] = {};
    int8_t radio_shown[16] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    SetToggleFn set_toggle = nullptr;
    std::atomic<uint32_t> radio_resync{0}, radio_presses{0};
    std::atomic<int> last_radio{-1};
    std::atomic<bool> aim_on{false};
    std::atomic<uint32_t> req{0};
    int shown_detail = -1, shown_size = -1, shown_radius = -1;
    int logged_detail = -1, logged_size = -1, logged_radius = -1;
    uint64_t items[kRowCount] = {};
    SetItemTextFn set_text = nullptr;
    // aim
    Aim aim;
    ULONGLONG next_aim = 0, next_aim_log = 0;
    bool aim_logged_on = false;
    uint64_t last_logged_model = ~0ull;
    vise::Vec3 last_logged_hit{1e9f, 1e9f, 1e9f};
    // job
    Job job;
    std::deque<Mark> queue;
    int queue_total = 0;
    // marks
    std::vector<Mark> marks;
    int next_id = 1;
    // preview of the last bake (collision view)
    std::vector<SvHostTri> preview;
    std::vector<uint8_t> preview_kind;
    ULONGLONG preview_until = 0;
    bool area_was_baking = false;
    LARGE_INTEGER qf{};
} g;

void logf(int lvl, const char* fmt, ...) {
    if (!g.host) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(g.host).log(static_cast<vise_log_level_t>(lvl), std::string("[skate] bake: ") + buf);
}
#define TLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define TLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

double ini_num(const std::wstring& path, const char* key, double def) {
    wchar_t k[64] = {}, buf[64] = {};
    for (int i = 0; key[i] && i < 63; ++i) k[i] = static_cast<wchar_t>(key[i]);
    GetPrivateProfileStringW(L"skate", k, L"", buf, 64, path.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double d = std::wcstod(buf, &end);
    return end == buf ? def : d;
}
std::string ini_str(const std::wstring& path, const char* key, const char* def) {
    wchar_t k[64] = {}, d[64] = {}, buf[64] = {};
    for (int i = 0; key[i] && i < 63; ++i) k[i] = static_cast<wchar_t>(key[i]);
    for (int i = 0; def[i] && i < 63; ++i) d[i] = static_cast<wchar_t>(def[i]);
    GetPrivateProfileStringW(L"skate", k, d, buf, 64, path.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out.push_back(*p < 128 ? static_cast<char>(std::tolower(static_cast<int>(*p))) : '?');
    return out;
}

int64_t qpc() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
double us_since(int64_t t0) { return static_cast<double>(qpc() - t0) * 1e6 / static_cast<double>(g.qf.QuadPart); }

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(g.host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            TLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        }
        return false;
    }
    return true;
}

// One synchronous LOS ray. 1 hit, 0 clear, -1 failed.
int cast(const vise::Vec3& a, const vise::Vec3& b, const vise::NativeHandle& ignore, vise::Vec3& at, vise::Vec3& n,
         vise::NativeHandle* ent = nullptr) {
    vise::NativeCall c;
    c.push_vec3(a);
    c.push_vec3(b);
    c.push_i32(g.flags);
    c.push_handle(ignore);
    c.push_i32(g.options);
    if (!nat(nh::LOS_PROBE_SYNC, c, "START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE")) return -1;
    const int32_t probe = c.return_i32(0);
    if (probe == 0) return -1;
    Out16 hit{}, co{}, no{};
    OutHandle eh{};
    vise::NativeCall r;
    r.push_i32(probe);
    r.push_u64(reinterpret_cast<uint64_t>(&hit));
    r.push_u64(reinterpret_cast<uint64_t>(&co));
    r.push_u64(reinterpret_cast<uint64_t>(&no));
    r.push_u64(reinterpret_cast<uint64_t>(&eh));
    r.push_bool(false);
    if (!nat(nh::GET_SHAPE_TEST_RESULT, r, "GET_SHAPE_TEST_RESULT")) return -1;
    if (r.return_i32(0) != 2) return -1;
    int32_t h = 0;
    std::memcpy(&h, hit.v, 4);
    if (h == 0) return 0;
    at = {co.v[0], co.v[1], co.v[2]};
    n = {no.v[0], no.v[1], no.v[2]};
    if (ent) *ent = vise::NativeHandle{eh.q[0], eh.q[1]};
    return std::isfinite(at.x + at.y + at.z + n.x + n.y + n.z) ? 1 : -1;
}

const char* detail_name(int d) { return bake::detail_name(d); }

// ------------------------------------------------------------------------------------------------------------------
// marks.json (our own format; one object per line, read back with a tolerant key scan)
// ------------------------------------------------------------------------------------------------------------------

double key_num(const std::string& obj, const char* key, double def) {
    const std::string k = std::string("\"") + key + "\":";
    const size_t p = obj.find(k);
    if (p == std::string::npos) return def;
    const char* s = obj.c_str() + p + k.size();
    while (*s == ' ') ++s;
    if (*s == '"') ++s;
    char* end = nullptr;
    const double d = std::strtod(s, &end);
    return end == s ? def : d;
}
std::string key_str(const std::string& obj, const char* key) {
    const std::string k = std::string("\"") + key + "\": \"";
    const size_t p = obj.find(k);
    if (p == std::string::npos) return {};
    const size_t e = obj.find('"', p + k.size());
    return e == std::string::npos ? std::string() : obj.substr(p + k.size(), e - p - k.size());
}

void marks_save() {
    CreateDirectoryW(g.dir.c_str(), nullptr);
    const std::wstring tmp = g.marks_path + L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) return TLOGW("marks: could not write marks.json");
    std::fprintf(f, "{\"format\": 1, \"marks\": [\n");
    for (size_t i = 0; i < g.marks.size(); ++i) {
        const Mark& m = g.marks[i];
        char tz[32];
        if (std::isfinite(m.thin_z)) std::snprintf(tz, sizeof(tz), "%.3f", m.thin_z);
        else std::snprintf(tz, sizeof(tz), "null");
        std::string what = m.what;
        for (char& ch : what)
            if (ch == '"' || ch == '\\') ch = '\'';
        std::fprintf(f,
                     "  {\"id\": %d, \"what\": \"%s\", \"x0\": %.3f, \"y0\": %.3f, \"x1\": %.3f, \"y1\": %.3f, "
                     "\"z0\": %.3f, \"z1\": %.3f, \"thin_z\": %s, \"detail\": \"%s\", \"model\": \"0x%016llX\", "
                     "\"time\": \"%s\"}%s\n",
                     m.id, what.c_str(), m.x0, m.y0, m.x1, m.y1, m.z0, m.z1, tz, detail_name(m.detail),
                     static_cast<unsigned long long>(m.model), m.time, i + 1 < g.marks.size() ? "," : "");
    }
    std::fprintf(f, "]}\n");
    std::fclose(f);
    MoveFileExW(tmp.c_str(), g.marks_path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

void marks_load() {
    g.marks.clear();
    FILE* f = nullptr;
    if (_wfopen_s(&f, g.marks_path.c_str(), L"rb") != 0 || !f) return;
    std::string all;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) all.append(buf, n);
    std::fclose(f);
    size_t p = 0;
    while ((p = all.find("{\"id\":", p)) != std::string::npos) {
        const size_t e = all.find('}', p);
        if (e == std::string::npos) break;
        const std::string o = all.substr(p, e - p + 1);
        p = e;
        Mark m;
        m.id = static_cast<int>(key_num(o, "id", 0));
        std::snprintf(m.what, sizeof(m.what), "%s", key_str(o, "what").c_str());
        m.x0 = static_cast<float>(key_num(o, "x0", NAN));
        m.y0 = static_cast<float>(key_num(o, "y0", NAN));
        m.x1 = static_cast<float>(key_num(o, "x1", NAN));
        m.y1 = static_cast<float>(key_num(o, "y1", NAN));
        m.z0 = static_cast<float>(key_num(o, "z0", NAN));
        m.z1 = static_cast<float>(key_num(o, "z1", NAN));
        m.thin_z = o.find("\"thin_z\": null") != std::string::npos ? NAN : static_cast<float>(key_num(o, "thin_z", NAN));
        const std::string d = key_str(o, "detail");
        m.detail = d == "High" ? bake::kHigh : d == "Low" ? bake::kLow : bake::kMedium;
        m.model = std::strtoull(key_str(o, "model").c_str(), nullptr, 16);
        std::snprintf(m.time, sizeof(m.time), "%s", key_str(o, "time").c_str());
        if (!std::isfinite(m.x0 + m.y0 + m.x1 + m.y1 + m.z0 + m.z1) || m.x1 <= m.x0 || m.y1 <= m.y0) continue;
        g.marks.push_back(m);
        g.next_id = std::max(g.next_id, m.id + 1);
    }
}

// ------------------------------------------------------------------------------------------------------------------
// aim
// ------------------------------------------------------------------------------------------------------------------

void region_from_aim(Aim& a, float size) {
    a.obb_ok = false;
    a.thin_z = NAN;
    if (a.type == 3 && a.dims_ok) {  // object: rotated model box (heading only) + 0.5 m
        const float c = std::cos(a.heading), s = std::sin(a.heading);
        float mnx = 1e9f, mny = 1e9f, mxx = -1e9f, mxy = -1e9f;
        for (int k = 0; k < 8; ++k) {
            const float lx = (k & 1) ? a.hi[0] : a.lo[0], ly = (k & 2) ? a.hi[1] : a.lo[1], lz = (k & 4) ? a.hi[2] : a.lo[2];
            const float wx = a.epos.x + lx * c - ly * s, wy = a.epos.y + lx * s + ly * c;
            a.obb[k][0] = wx, a.obb[k][1] = wy, a.obb[k][2] = a.epos.z + lz;
            mnx = std::min(mnx, wx), mny = std::min(mny, wy), mxx = std::max(mxx, wx), mxy = std::max(mxy, wy);
        }
        a.obb_ok = true;
        a.x0 = mnx - 0.5f, a.y0 = mny - 0.5f, a.x1 = mxx + 0.5f, a.y1 = mxy + 0.5f;
        a.z0 = a.epos.z + a.lo[2] - 1.0f;
        a.z1 = a.epos.z + a.hi[2] + 0.5f;
        if (a.n.z > 0.6f) a.thin_z = a.hit.z;
        std::snprintf(a.what, sizeof(a.what), "aimed object %016llX (%.1f x %.1f x %.1f m)",
                      static_cast<unsigned long long>(a.model), a.hi[0] - a.lo[0], a.hi[1] - a.lo[1], a.hi[2] - a.lo[2]);
    } else {
        const float h = size * 0.5f, dz = std::max(2.0f, h);
        a.x0 = a.hit.x - h, a.y0 = a.hit.y - h, a.x1 = a.hit.x + h, a.y1 = a.hit.y + h;
        a.z0 = a.hit.z - dz, a.z1 = a.hit.z + dz;
        if (a.n.z > 0.6f && size <= 10.0f) a.thin_z = a.hit.z;
        std::snprintf(a.what, sizeof(a.what), "aimed %s %.0f m box", a.type ? "entity area" : "map area", size);
    }
}

bool aim_update(const vise::NativeHandle& ped) {
    vise::NativeCall cc, cr;
    if (!nat(nh::CAM_COORD, cc, "GET_FINAL_RENDERED_CAM_COORD")) return false;
    cr.push_i32(2);
    if (!nat(nh::CAM_ROT, cr, "GET_FINAL_RENDERED_CAM_ROT")) return false;
    const vise::Vec3 cp = cc.return_vec3(0), rot = cr.return_vec3(0);
    if (!std::isfinite(cp.x + cp.y + cp.z + rot.x + rot.z)) return false;
    const float cpi = std::cos(rot.x), sp = std::sin(rot.x), cy = std::cos(rot.z), sy = std::sin(rot.z);
    const float fw[3] = {-sy * cpi, cy * cpi, sp};
    const vise::Vec3 a{cp.x + fw[0] * 0.3f, cp.y + fw[1] * 0.3f, cp.z + fw[2] * 0.3f};
    const vise::Vec3 b{cp.x + fw[0] * g.aim_range, cp.y + fw[1] * g.aim_range, cp.z + fw[2] * g.aim_range};
    vise::Vec3 at{}, n{};
    vise::NativeHandle ent{};
    const int r = cast(a, b, ped, at, n, &ent);
    Aim& A = g.aim;
    if (r != 1) {
        A.have = false;
        return false;
    }
    const bool new_ent = ent.lo != A.ent.lo || ent.hi != A.ent.hi;
    A.have = true;
    A.fw[0] = fw[0], A.fw[1] = fw[1], A.fw[2] = fw[2];
    A.hit = at;
    A.n = n;
    A.ent = ent;
    if (new_ent) {
        A.type = 0;
        A.model = 0;
        A.dims_ok = false;
        if (ent.valid()) {
            vise::NativeCall ce;
            ce.push_handle(ent);
            if (nat(nh::DOES_ENTITY_EXIST, ce, "DOES_ENTITY_EXIST") && ce.return_bool(0)) {
                vise::NativeCall ct, cm;
                ct.push_handle(ent);
                A.type = nat(nh::GET_ENTITY_TYPE, ct, "GET_ENTITY_TYPE") ? ct.return_i32(0) : 0;
                cm.push_handle(ent);
                A.model = nat(nh::GET_ENTITY_MODEL, cm, "GET_ENTITY_MODEL") ? cm.return_u64(0) : 0;
                if (A.model) {
                    Out16 lo{}, hi{};
                    vise::NativeCall cd;
                    cd.push_u64(A.model);
                    cd.push_u64(reinterpret_cast<uint64_t>(&lo));
                    cd.push_u64(reinterpret_cast<uint64_t>(&hi));
                    if (nat(nh::GET_MODEL_DIMENSIONS, cd, "GET_MODEL_DIMENSIONS")) {
                        for (int k = 0; k < 3; ++k) A.lo[k] = lo.v[k], A.hi[k] = hi.v[k];
                        A.dims_ok = std::isfinite(A.lo[0] + A.lo[1] + A.lo[2] + A.hi[0] + A.hi[1] + A.hi[2]) &&
                                    A.hi[0] > A.lo[0] && A.hi[1] > A.lo[1] && A.hi[2] > A.lo[2] &&
                                    A.hi[0] - A.lo[0] < 60.0f && A.hi[1] - A.lo[1] < 60.0f;
                    }
                }
            }
        }
    }
    if (A.type == 3 && A.dims_ok) {  // object: its placement each update (cheap)
        vise::NativeCall cp2, ch;
        cp2.push_handle(ent);
        cp2.push_bool(false);
        if (nat(nh::GET_ENTITY_COORDS, cp2, "GET_ENTITY_COORDS")) A.epos = cp2.return_vec3(0);
        ch.push_handle(ent);
        if (nat(nh::GET_ENTITY_HEADING, ch, "GET_ENTITY_HEADING")) A.heading = ch.return_f32(0);
        if (!std::isfinite(A.epos.x + A.epos.y + A.epos.z + A.heading)) A.dims_ok = false;
    }
    region_from_aim(A, kSizes[std::clamp(g.size_i.load(), 0, kNSizes - 1)]);
    return true;
}

void aim_log(bool force) {
    const Aim& A = g.aim;
    const ULONGLONG now = GetTickCount64();
    if (!A.have) return;
    const bool moved = std::hypot(A.hit.x - g.last_logged_hit.x, A.hit.y - g.last_logged_hit.y) > 1.0f ||
                       std::fabs(A.hit.z - g.last_logged_hit.z) > 1.0f || A.model != g.last_logged_model;
    if (!force && (!moved || now < g.next_aim_log)) return;
    g.next_aim_log = now + 1000;
    g.last_logged_hit = A.hit;
    g.last_logged_model = A.model;
    TLOGI("aim: hit (%.2f, %.2f, %.2f) normal (%.2f, %.2f, %.2f), entity %s type %d model %016llX dims %s -> region "
          "(%.1f..%.1f, %.1f..%.1f, z %.1f..%.1f)%s: %s",
          A.hit.x, A.hit.y, A.hit.z, A.n.x, A.n.y, A.n.z, A.ent.valid() ? "yes" : "none (map)", A.type,
          static_cast<unsigned long long>(A.model), A.dims_ok ? "ok" : "n/a", A.x0, A.x1, A.y0, A.y1, A.z0, A.z1,
          std::isfinite(A.thin_z) ? ", thin-feature pass at the aimed top" : "", A.what);
}

// ------------------------------------------------------------------------------------------------------------------
// layer bake job
// ------------------------------------------------------------------------------------------------------------------

Sample& S_(int i, int j) { return g.job.s[size_t(j) * g.job.nx + i]; }
float GX(int i) { return g.job.gx0 + i * g.job.step; }
float GY(int j) { return g.job.gy0 + j * g.job.step; }

const char* phase_name(Ph p) {
    switch (p) {
        case Ph::top: return "ground grid";
        case Ph::edges: return "edge refinement";
        case Ph::walls: return "walls";
        case Ph::thin: return "thin features (rails)";
        case Ph::steep: return "steep faces (normal probes)";
        case Ph::build: return "building mesh";
        case Ph::save: return "saving";
        default: return "idle";
    }
}

bool job_start(const char* what, int detail, uint64_t model, float x0, float y0, float x1, float y1, float z0, float z1,
               float zcap, float thin_z) {
    Job& J = g.job;
    if (J.ph != Ph::idle) return false;
    J = Job{};
    std::snprintf(J.what, sizeof(J.what), "%s", what);
    J.detail = std::clamp(detail, 0, 2);
    J.model = model;
    J.rx0 = std::floor(x0 / kCovStep) * kCovStep, J.ry0 = std::floor(y0 / kCovStep) * kCovStep;
    J.rx1 = std::ceil(x1 / kCovStep) * kCovStep, J.ry1 = std::ceil(y1 / kCovStep) * kCovStep;
    J.z0 = z0, J.z1 = z1, J.zcap = zcap, J.thin_z = J.detail == bake::kLow ? NAN : thin_z;
    J.step = kSteps[J.detail];
    J.gx0 = J.rx0 - kMargin, J.gy0 = J.ry0 - kMargin;
    J.nx = static_cast<int>(std::lround((J.rx1 - J.rx0 + 2 * kMargin) / J.step)) + 1;
    J.ny = static_cast<int>(std::lround((J.ry1 - J.ry0 + 2 * kMargin) / J.step)) + 1;
    const uint64_t n = uint64_t(J.nx) * uint64_t(J.ny);
    if (n > g.max_samples) {
        char why[160];
        std::snprintf(why, sizeof(why), "Failed: %llu samples > bake_max_samples %llu (use a lower detail or size)",
                      static_cast<unsigned long long>(n), static_cast<unsigned long long>(g.max_samples));
        TLOGW("bake REFUSED (%s, %s): %s", what, detail_name(J.detail), why);
        bake_panel::result(3, why, what, detail_name(J.detail));
        J = Job{};
        return false;
    }
    J.s.assign(size_t(n), Sample{});
    J.ex.assign(size_t(J.nx - 1) * size_t(J.ny), Edge{});
    J.ey.assign(size_t(J.nx) * size_t(J.ny - 1), Edge{});
    J.t0 = GetTickCount64();
    J.est_total = n;
    J.ph = Ph::top;
    J.idx = 0;
    TLOGI("bake STARTED: %s, %s (grid %.3f m, %d x %d = %llu samples, %d bisection probes per edge), region "
          "(%.1f..%.1f, %.1f..%.1f) + %.0f m margin, rays from z %.1f down to %.1f%s%s",
          J.what, detail_name(J.detail), J.step, J.nx, J.ny, static_cast<unsigned long long>(n), kBisect[J.detail],
          J.rx0, J.rx1, J.ry0, J.ry1, kMargin, J.z1, J.z0, std::isfinite(J.zcap) ? " (surfaces above the cap skipped)" : "",
          std::isfinite(J.thin_z) ? ", thin-feature pass at the aimed height" : "");
    return true;
}

void job_end(int kind, const char* text) {
    Job& J = g.job;
    TLOGI("bake %s: %s after %.1f s, %llu rays (%.1f us avg)", kind == 1 ? "DONE" : kind == 2 ? "CANCELLED" : "FAILED", text,
          (GetTickCount64() - J.t0) / 1000.0, static_cast<unsigned long long>(J.rays),
          J.rays ? J.ray_us / static_cast<double>(J.rays) : 0.0);
    bake_panel::result(kind, text);
    J = Job{};
    if (kind != 1) g.queue.clear();
}

// top-down sample at (x, y): first surface below z1 that is not above zcap
bool top_probe(float x, float y, const vise::NativeHandle& ped, float& z, vise::Vec3& n, float from = NAN, float to = NAN) {
    Job& J = g.job;
    float zs = std::isfinite(from) ? from : J.z1;
    const float ze = std::isfinite(to) ? to : J.z0;
    for (int k = 0; k < 4; ++k) {
        vise::Vec3 at{}, nn{};
        const int64_t t0 = qpc();
        const int r = cast({x, y, zs}, {x, y, ze}, ped, at, nn);
        J.ray_us += us_since(t0);
        ++J.rays;
        if (r != 1) return false;
        if (at.z > J.zcap) {
            zs = at.z - 0.03f;
            if (zs <= ze) return false;
            continue;
        }
        z = at.z;
        n = nn;
        return true;
    }
    return false;
}

float pred_z(const Sample& c, float cx, float cy, float x, float y) {
    if (c.nz < 0.2f) return c.z;
    return c.z - (c.nx * (x - cx) + c.ny * (y - cy)) / c.nz;
}

bool continuous(const Sample& a, float ax, float ay, const Sample& b, float bx, float by, float step) {
    const float dz = b.z - a.z;
    if (std::fabs(dz) <= 0.02f + 0.04f * step) return true;
    const float pa = pred_z(a, ax, ay, bx, by) - a.z, pb = b.z - pred_z(b, bx, by, ax, ay);
    const float pred = 0.5f * (pa + pb);
    const float dot = a.nx * b.nx + a.ny * b.ny + a.nz * b.nz;
    return dot > 0.85f && std::fabs(dz - pred) < 0.25f * std::fabs(dz) + 0.02f;
}

// Edge (i,j)->(i+1,j) [hor] or (i,j)->(i,j+1): needs refinement?
void corners(int ci, int cj, int idx[4][2]) {
    idx[0][0] = ci, idx[0][1] = cj;
    idx[1][0] = ci + 1, idx[1][1] = cj;
    idx[2][0] = ci + 1, idx[2][1] = cj + 1;
    idx[3][0] = ci, idx[3][1] = cj + 1;
}

// Splits the 4 corners into high (1) / low (0) by the largest z gap; false when all continuous.
bool classify(int ci, int cj, uint8_t hi[4], float& thr) {
    Job& J = g.job;
    int c[4][2];
    corners(ci, cj, c);
    bool disc = false;
    for (int k = 0; k < 4; ++k) {
        const int k2 = (k + 1) & 3;
        const Sample& a = S_(c[k][0], c[k][1]);
        const Sample& b = S_(c[k2][0], c[k2][1]);
        if (!continuous(a, GX(c[k][0]), GY(c[k][1]), b, GX(c[k2][0]), GY(c[k2][1]), J.step)) disc = true;
    }
    if (!disc) return false;
    float z[4];
    for (int k = 0; k < 4; ++k) z[k] = S_(c[k][0], c[k][1]).z;
    float sz[4] = {z[0], z[1], z[2], z[3]};
    std::sort(sz, sz + 4);
    float gap = -1;
    for (int k = 0; k < 3; ++k)
        if (sz[k + 1] - sz[k] > gap) gap = sz[k + 1] - sz[k], thr = 0.5f * (sz[k + 1] + sz[k]);
    if (gap < 0.04f) return false;
    for (int k = 0; k < 4; ++k) hi[k] = z[k] > thr ? 1 : 0;
    return true;
}

void queue_edges_of(int ci, int cj) {
    Job& J = g.job;
    uint8_t hi[4];
    float thr = 0;
    if (!classify(ci, cj, hi, thr)) return;
    // edges: 0 bottom (ex at ci,cj), 1 right (ey at ci+1,cj), 2 top (ex at ci,cj+1), 3 left (ey at ci,cj)
    const uint32_t ids[4] = {uint32_t(cj * (J.nx - 1) + ci), uint32_t(cj * J.nx + ci + 1) | 0x80000000u,
                             uint32_t((cj + 1) * (J.nx - 1) + ci), uint32_t(cj * J.nx + ci) | 0x80000000u};
    for (int k = 0; k < 4; ++k) {
        if (hi[k] == hi[(k + 1) & 3]) continue;
        Edge& e = (ids[k] & 0x80000000u) ? J.ey[ids[k] & 0x7FFFFFFFu] : J.ex[ids[k]];
        if (e.state == 0) e.state = 3, J.todo.push_back(ids[k]);
    }
}

// Bisection along an edge between two samples on different surfaces. One call = all probes of that edge.
void refine_edge(uint32_t id, const vise::NativeHandle& ped) {
    Job& J = g.job;
    const bool vert = (id & 0x80000000u) != 0;
    const uint32_t k = id & 0x7FFFFFFFu;
    int ia, ja, ib, jb;
    if (!vert) ja = jb = static_cast<int>(k / uint32_t(J.nx - 1)), ia = static_cast<int>(k % uint32_t(J.nx - 1)), ib = ia + 1;
    else ja = static_cast<int>(k / uint32_t(J.nx)), ia = ib = static_cast<int>(k % uint32_t(J.nx)), jb = ja + 1;
    Edge& e = vert ? J.ey[k] : J.ex[k];
    const Sample& A = S_(ia, ja);
    const Sample& B = S_(ib, jb);
    const float ax = GX(ia), ay = GY(ja), bx = GX(ib), by = GY(jb);
    float lo = 0.0f, hi = 1.0f;  // the switch from A's surface to B's lies in (lo, hi)
    e.state = 1;
    for (int it = 0; it < kBisect[J.detail]; ++it) {
        const float t = 0.5f * (lo + hi);
        const float x = ax + (bx - ax) * t, y = ay + (by - ay) * t;
        float z = NAN;
        vise::Vec3 n{};
        // from above the higher surface
        if (!top_probe(x, y, ped, z, n, std::max(A.z, B.z) + 0.6f, std::min(A.z, B.z) - 0.6f)) break;
        const float da = std::fabs(z - pred_z(A, ax, ay, x, y)), db = std::fabs(z - pred_z(B, bx, by, x, y));
        const float tol = 0.03f + 0.1f * J.step;
        if (std::min(da, db) > tol) {  // between the two surfaces: a slope / transition, not a step
            e.state = 2;
            ++J.n_slope;
            break;
        }
        if (da <= db) lo = t;
        else hi = t;
    }
    e.t = 0.5f * (lo + hi);
    ++J.n_edges;
}

void add_wall(float x, float y, float z, float nx, float ny, float zb, float zt) {
    Job& J = g.job;
    const float l = std::hypot(nx, ny);
    if (l < 1e-3f) return;
    nx /= l, ny /= l;
    float ang = std::atan2(ny, nx);
    if (ang < 0) ang += 6.2831853f;
    const uint64_t key = (uint64_t(uint32_t(int32_t(std::floor(x / 0.25f))) & 0xFFFFFFu) << 40) |
                         (uint64_t(uint32_t(int32_t(std::floor(y / 0.25f))) & 0xFFFFFFu) << 16) |
                         (uint32_t(ang / 6.2831853f * 8.0f + 0.5f) & 7u);
    if (J.wall_keys.count(key)) return;
    J.wall_keys[key] = 1;
    J.walls.push_back({x, y, z, nx, ny, zb, zt});
}

// Horizontal ray between lattice neighbours A -> B at A's ground + 0.5 m (B not higher: a step is the heightfield's).
void wall_ray(int ia, int ja, int ib, int jb, const vise::NativeHandle& ped) {
    Job& J = g.job;
    const Sample& A = S_(ia, ja);
    const Sample& B = S_(ib, jb);
    if (!A.ok || !B.ok || B.z > A.z + 0.25f || A.nz < 0.6f) return;
    const float h = A.z + 0.5f;
    vise::Vec3 at{}, n{};
    const int64_t t0 = qpc();
    const int r = cast({GX(ia), GY(ja), h}, {GX(ib), GY(jb), h}, ped, at, n);
    J.ray_us += us_since(t0);
    ++J.rays;
    if (r != 1 || std::fabs(n.z) > 0.5f) return;
    const float l = std::hypot(n.x, n.y);
    if (l < 0.2f) return;
    // top just behind the face: none (ray started inside a building) -> tall
    float zt = A.z + 3.0f, z = NAN;
    vise::Vec3 tn{};
    if (top_probe(at.x - n.x / l * 0.08f, at.y - n.y / l * 0.08f, ped, z, tn, A.z + 3.5f, A.z + 0.05f) && z > A.z + 0.1f)
        zt = z;
    add_wall(at.x, at.y, at.z, n.x, n.y, A.z - 0.3f, zt);
    ++J.n_wall;
}

void crest_probe(const vise::Vec3& p, float nx, float ny, float h, const vise::NativeHandle& ped) {
    Job& J = g.job;
    const float l = std::hypot(nx, ny);
    if (l < 0.2f) return;
    nx /= l, ny /= l;
    float best = -1e9f, bx = 0, by = 0;
    for (int k = 0; k <= 12; ++k) {
        const float x = p.x - nx * 0.01f * k, y = p.y - ny * 0.01f * k;
        float z = NAN;
        vise::Vec3 n{};
        if (top_probe(x, y, ped, z, n, h + 0.6f, h - 0.4f) && z > best) best = z, bx = x, by = y;
    }
    if (best < h - 0.2f) return;
    for (const vise::Vec3& c : J.crest)
        if (std::hypot(c.x - bx, c.y - by) < 0.03f) return;
    J.crest.push_back({bx, by, best});
}

// One horizontal sweep line (thin pass): hits continue past the object (up to 6).
void thin_line(int line, const vise::NativeHandle& ped) {
    Job& J = g.job;
    const int nlines_x = static_cast<int>((J.ry1 - J.ry0 + 2 * kMargin) / J.step) + 1;
    const int per_h = nlines_x + static_cast<int>((J.rx1 - J.rx0 + 2 * kMargin) / J.step) + 1;
    const int hi_idx = line / per_h, l = line % per_h;
    const float h = J.thin_z - (hi_idx == 0 ? 0.015f : 0.04f);
    vise::Vec3 a, b;
    if (l < nlines_x) {
        const float y = J.ry0 - kMargin + l * J.step;
        a = {J.rx0 - kMargin, y, h}, b = {J.rx1 + kMargin, y, h};
    } else {
        const float x = J.rx0 - kMargin + (l - nlines_x) * J.step;
        a = {x, J.ry0 - kMargin, h}, b = {x, J.ry1 + kMargin, h};
    }
    const float dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
    for (int k = 0; k < 6; ++k) {
        vise::Vec3 at{}, n{};
        const int64_t t0 = qpc();
        const int r = cast(a, b, ped, at, n);
        J.ray_us += us_since(t0);
        ++J.rays;
        if (r != 1) break;
        if (std::fabs(n.z) < 0.7f) {
            // grid ground near the hit clearly below the hit: a thin feature the top-down grid can miss
            const int i = std::clamp(static_cast<int>(std::lround((at.x - J.gx0) / J.step)), 0, J.nx - 1);
            const int j = std::clamp(static_cast<int>(std::lround((at.y - J.gy0) / J.step)), 0, J.ny - 1);
            const Sample& sm = S_(i, j);
            if (!sm.ok || sm.z < h - 0.05f) {
                ++J.n_thin_hits;
                crest_probe(at, n.x, n.y, h, ped);
            }
        }
        const float adv = 0.03f;
        a = {at.x + dx / len * adv, at.y + dy / len * adv, h};
        if ((a.x - b.x) * dx + (a.y - b.y) * dy >= 0) break;
    }
}

void steep_probe(uint32_t cell, const vise::NativeHandle& ped) {
    Job& J = g.job;
    const int ci = static_cast<int>(cell % uint32_t(J.nx - 1)), cj = static_cast<int>(cell / uint32_t(J.nx - 1));
    int c[4][2];
    corners(ci, cj, c);
    float x = 0, y = 0, z = 0, nx = 0, ny = 0, nz = 0;
    for (int k = 0; k < 4; ++k) {
        const Sample& s = S_(c[k][0], c[k][1]);
        x += GX(c[k][0]), y += GY(c[k][1]), z += s.z, nx += s.nx, ny += s.ny, nz += s.nz;
    }
    x *= 0.25f, y *= 0.25f, z *= 0.25f;
    const float l = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (l < 1e-3f) return;
    nx /= l, ny /= l, nz /= l;
    vise::Vec3 at{}, n{};
    const int64_t t0 = qpc();
    const int r = cast({x + nx * 0.4f, y + ny * 0.4f, z + nz * 0.4f}, {x - nx * 0.4f, y - ny * 0.4f, z - nz * 0.4f}, ped, at, n);
    J.ray_us += us_since(t0);
    ++J.rays;
    if (r == 1) J.centre[cell] = at, ++J.n_steep;
}

// ---- mesh ----

void tri(const float a[3], const float b[3], const float c[3], uint8_t kind, bool up) {
    Job& J = g.job;
    SvHostTri t{{a[0], a[1], a[2]}, {b[0], b[1], b[2]}, {c[0], c[1], c[2]}, 0};
    const float ux = b[0] - a[0], uy = b[1] - a[1], vx = c[0] - a[0], vy = c[1] - a[1];
    if (up && ux * vy - uy * vx < 0) std::swap(t.b, t.c);  // CCW from above: up-facing
    J.tris.push_back(t);
    J.kinds.push_back(kind);
}

// Vertical quad p -> q from zb to zt, facing (fx, fy).
void riser(const float p[2], const float q[2], float zbp, float ztp, float zbq, float ztq, float fx, float fy, uint8_t kind) {
    Job& J = g.job;
    if (ztp - zbp < 0.005f && ztq - zbq < 0.005f) return;
    SvVec3 a{p[0], p[1], zbp}, b{q[0], q[1], zbq}, c{q[0], q[1], ztq}, d{p[0], p[1], ztp};
    // normal of (a, b, c) = (b - a) x (c - a); flip the winding when it faces away from (fx, fy)
    const float ex = b.x - a.x, ey = b.y - a.y, ez = b.z - a.z, gx = c.x - a.x, gy = c.y - a.y, gz = c.z - a.z;
    const float nx = ey * gz - ez * gy, ny = ez * gx - ex * gz;
    if (nx * fx + ny * fy < 0) {
        J.tris.push_back({a, c, b, 0});
        J.tris.push_back({a, d, c, 0});
    } else {
        J.tris.push_back({a, b, c, 0});
        J.tris.push_back({a, c, d, 0});
    }
    J.kinds.push_back(kind);
    J.kinds.push_back(kind);
}

void fan(const std::vector<std::array<float, 3>>& poly, uint8_t kind) {
    for (size_t k = 1; k + 1 < poly.size(); ++k) tri(poly[0].data(), poly[k].data(), poly[k + 1].data(), kind, true);
}

void smooth_cell(int ci, int cj) {
    Job& J = g.job;
    int c[4][2];
    corners(ci, cj, c);
    float v[4][3];
    for (int k = 0; k < 4; ++k) v[k][0] = GX(c[k][0]), v[k][1] = GY(c[k][1]), v[k][2] = S_(c[k][0], c[k][1]).z;
    const uint32_t cell = uint32_t(cj * (J.nx - 1) + ci);
    auto it = J.centre.find(cell);
    if (it != J.centre.end()) {
        const float m[3] = {it->second.x, it->second.y, it->second.z};
        for (int k = 0; k < 4; ++k) tri(v[k], v[(k + 1) & 3], m, 0, true);
        return;
    }
    tri(v[0], v[1], v[2], 0, true);
    tri(v[0], v[2], v[3], 0, true);
}

void step_cell(int ci, int cj, const uint8_t hi[4]) {
    Job& J = g.job;
    int c[4][2];
    corners(ci, cj, c);
    const uint32_t ids[4] = {uint32_t(cj * (J.nx - 1) + ci), uint32_t(cj * J.nx + ci + 1) | 0x80000000u,
                             uint32_t((cj + 1) * (J.nx - 1) + ci), uint32_t(cj * J.nx + ci) | 0x80000000u};
    // crossing points (t from the edge's lower-index corner; edges 2 and 3 run against the CCW order)
    float xp[4][2];
    bool has[4] = {};
    for (int k = 0; k < 4; ++k) {
        if (hi[k] == hi[(k + 1) & 3]) continue;
        const Edge& e = (ids[k] & 0x80000000u) ? J.ey[ids[k] & 0x7FFFFFFFu] : J.ex[ids[k]];
        if (e.state == 2) return smooth_cell(ci, cj);  // a slope on that edge
        const float t = e.state == 1 ? e.t : 0.5f;
        const int* lo_c = (k < 2) ? c[k] : c[(k + 1) & 3];
        const int* hi_c = (k < 2) ? c[(k + 1) & 3] : c[k];
        xp[k][0] = GX(lo_c[0]) + (GX(hi_c[0]) - GX(lo_c[0])) * t;
        xp[k][1] = GY(lo_c[1]) + (GY(hi_c[1]) - GY(lo_c[1])) * t;
        has[k] = true;
    }
    // reference corner per class (for the plane z at the crossings)
    auto zat = [&](uint8_t cls, float x, float y) {
        float best = 1e9f, z = 0;
        for (int k = 0; k < 4; ++k) {
            if (hi[k] != cls) continue;
            const float d = std::hypot(GX(c[k][0]) - x, GY(c[k][1]) - y);
            if (d < best) best = d, z = pred_z(S_(c[k][0], c[k][1]), GX(c[k][0]), GY(c[k][1]), x, y);
        }
        return z;
    };
    const bool saddle = hi[0] == hi[2] && hi[1] == hi[3] && hi[0] != hi[1];
    for (uint8_t cls = 0; cls < 2; ++cls) {
        // saddle: the high class is connected (one hexagon), the low class = two corner triangles
        if (saddle && cls == 0) {
            for (int k = 0; k < 4; ++k) {
                if (hi[k] != 0) continue;
                const int kp = (k + 3) & 3;  // edge before k
                std::vector<std::array<float, 3>> poly;
                poly.push_back({xp[kp][0], xp[kp][1], zat(0, xp[kp][0], xp[kp][1])});
                poly.push_back({GX(c[k][0]), GY(c[k][1]), S_(c[k][0], c[k][1]).z});
                poly.push_back({xp[k][0], xp[k][1], zat(0, xp[k][0], xp[k][1])});
                fan(poly, 0);
            }
            continue;
        }
        std::vector<std::array<float, 3>> poly;
        for (int k = 0; k < 4; ++k) {
            if (hi[k] == cls) poly.push_back({GX(c[k][0]), GY(c[k][1]), S_(c[k][0], c[k][1]).z});
            if (has[k]) poly.push_back({xp[k][0], xp[k][1], zat(cls, xp[k][0], xp[k][1])});
        }
        if (poly.size() >= 3) fan(poly, 0);
    }
    // risers along the crossing segments, facing the low side (from the segment's middle toward the low corners)
    auto seg = [&](int ka, int kb, float lx, float ly) {
        const float zbp = zat(0, xp[ka][0], xp[ka][1]), ztp = zat(1, xp[ka][0], xp[ka][1]);
        const float zbq = zat(0, xp[kb][0], xp[kb][1]), ztq = zat(1, xp[kb][0], xp[kb][1]);
        const float fx = lx - 0.5f * (xp[ka][0] + xp[kb][0]), fy = ly - 0.5f * (xp[ka][1] + xp[kb][1]);
        riser(xp[ka], xp[kb], zbp, ztp, zbq, ztq, fx, fy, 2);
    };
    int ks[4], nk = 0;
    for (int k = 0; k < 4; ++k)
        if (has[k]) ks[nk++] = k;
    if (nk == 2) {
        float lx = 0, ly = 0;
        int nl = 0;
        for (int k = 0; k < 4; ++k)
            if (!hi[k]) lx += GX(c[k][0]), ly += GY(c[k][1]), ++nl;
        seg(ks[0], ks[1], lx / std::max(1, nl), ly / std::max(1, nl));
    } else if (nk == 4) {  // saddle (high connected): each low corner is cut off by the crossings of its two edges
        for (int k = 0; k < 4; ++k)
            if (!hi[k]) seg((k + 3) & 3, k, GX(c[k][0]), GY(c[k][1]));
    }
}

bool cell_ok(int ci, int cj) {
    return S_(ci, cj).ok && S_(ci + 1, cj).ok && S_(ci + 1, cj + 1).ok && S_(ci, cj + 1).ok;
}

// Greedy merge of coplanar smooth cells (no centre vertex) starting at (ci, cj); marks them consumed.
void build_from(int ci, int cj) {
    Job& J = g.job;
    const int cw = J.nx - 1;
    auto idx = [&](int i, int j) { return size_t(j) * size_t(cw) + size_t(i); };
    uint8_t hi[4];
    float thr = 0;
    if (classify(ci, cj, hi, thr)) {
        J.consumed[idx(ci, cj)] = 1;
        return step_cell(ci, cj, hi);
    }
    if (J.centre.count(uint32_t(idx(ci, cj)))) {
        J.consumed[idx(ci, cj)] = 1;
        return smooth_cell(ci, cj);
    }
    const float z0 = S_(ci, cj).z, bx = (S_(ci + 1, cj).z - z0) / J.step, by = (S_(ci, cj + 1).z - z0) / J.step;
    auto planar = [&](int i, int j) {
        if (i >= cw || j >= J.ny - 1 || J.consumed[idx(i, j)] || !cell_ok(i, j)) return false;
        if (J.centre.count(uint32_t(idx(i, j)))) return false;
        for (int dj = 0; dj < 2; ++dj)
            for (int di = 0; di < 2; ++di) {
                const float pz = z0 + bx * (i + di - ci) * J.step + by * (j + dj - cj) * J.step;
                if (std::fabs(S_(i + di, j + dj).z - pz) > 0.003f) return false;
            }
        uint8_t h2[4];
        float t2 = 0;
        return !classify(i, j, h2, t2);
    };
    if (!planar(ci, cj)) {
        J.consumed[idx(ci, cj)] = 1;
        return smooth_cell(ci, cj);
    }
    int w = 1;
    while (w < 128 && planar(ci + w, cj)) ++w;
    int h = 1;
    while (h < 128) {
        bool row = true;
        for (int d = 0; d < w && row; ++d) row = planar(ci + d, cj + h);
        if (!row) break;
        ++h;
    }
    for (int dj = 0; dj < h; ++dj)
        for (int di = 0; di < w; ++di) J.consumed[idx(ci + di, cj + dj)] = 1;
    const float x0 = GX(ci), y0 = GY(cj), x1 = GX(ci + w), y1 = GY(cj + h);
    const float a[3] = {x0, y0, z0}, b[3] = {x1, y0, z0 + bx * w * J.step}, c[3] = {x1, y1, z0 + bx * w * J.step + by * h * J.step},
                d[3] = {x0, y1, z0 + by * h * J.step};
    tri(a, b, c, 0, true);
    tri(a, c, d, 0, true);
}

void build_crest() {
    Job& J = g.job;
    if (J.crest.size() < 2) return;
    // principal axis of the crest points
    double mx = 0, my = 0;
    for (const auto& p : J.crest) mx += p.x, my += p.y;
    mx /= J.crest.size(), my /= J.crest.size();
    double sxx = 0, sxy = 0, syy = 0;
    for (const auto& p : J.crest) {
        const double dx = p.x - mx, dy = p.y - my;
        sxx += dx * dx, sxy += dx * dy, syy += dy * dy;
    }
    const double ang = 0.5 * std::atan2(2 * sxy, sxx - syy);
    const float ax = static_cast<float>(std::cos(ang)), ay = static_cast<float>(std::sin(ang));
    std::sort(J.crest.begin(), J.crest.end(), [&](const vise::Vec3& a, const vise::Vec3& b) {
        return a.x * ax + a.y * ay < b.x * ax + b.y * ay;
    });
    const float max_gap = std::max(3.0f * J.step, 0.4f);
    int segs = 0, skipped = 0;
    double dz_sum = 0, dp_sum = 0;
    std::string skipped_srcs;
    for (size_t k = 0; k + 1 < J.crest.size(); ++k) {
        const vise::Vec3 &p = J.crest[k], &q = J.crest[k + 1];
        const float d = std::hypot(q.x - p.x, q.y - p.y);
        if (d < 0.005f || d > max_gap || std::fabs(q.z - p.z) > 0.15f * d + 0.05f) continue;
        // 0.8.2 (PORT.md section 24): a table / prop / custom rail already covers this crest (within 5 cm / 10 deg):
        // keep the rail (LOS-verified, emitted with guaranteed clearance and runtime-checked), skip the ridge
        {
            const float pa[3] = {p.x, p.y, p.z}, pb[3] = {q.x, q.y, q.z};
            std::string src;
            float rdz = 0, rdp = 0;
            if (rails::covers_ridge(pa, pb, &src, &rdz, &rdp)) {
                ++skipped;
                dz_sum += rdz;
                dp_sum += rdp;
                if (skipped_srcs.find(src) == std::string::npos && skipped_srcs.size() < 200)
                    skipped_srcs += (skipped_srcs.empty() ? "" : ", ") + src;
                continue;
            }
        }
        const float px = -(q.y - p.y) / d, py = (q.x - p.x) / d;  // horizontal perpendicular
        for (int side = -1; side <= 1; side += 2) {
            const float o = 0.03f * side;
            const float pt[2] = {p.x, p.y}, qt[2] = {q.x, q.y};
            // sloped side: top edge at the crest, bottom 3 cm out and 10 cm down
            SvVec3 a{pt[0], pt[1], p.z}, b{qt[0], qt[1], q.z}, c{qt[0] + px * o, qt[1] + py * o, q.z - 0.10f},
                e{pt[0] + px * o, pt[1] + py * o, p.z - 0.10f};
            const float ex = b.x - a.x, ey = b.y - a.y, ez = b.z - a.z, gx = c.x - a.x, gy = c.y - a.y, gz = c.z - a.z;
            const float nx = ey * gz - ez * gy, ny = ez * gx - ex * gz, nz = ex * gy - ey * gx;
            const bool flip = nx * px * side + ny * py * side + nz * 0.5f < 0;
            if (flip) J.tris.push_back({a, c, b, 0}), J.tris.push_back({a, e, c, 0});
            else J.tris.push_back({a, b, c, 0}), J.tris.push_back({a, c, e, 0});
            J.kinds.push_back(6);
            J.kinds.push_back(6);
        }
        ++segs;
    }
    TLOGI("thin features: %zu crest points -> %d ridge segments (top edge at the crest, sides 10 cm down within 3 cm)",
          J.crest.size(), segs);
    if (skipped)
        TLOGI("thin features: %d ridge segments SKIPPED: a known rail covers them within 5 cm / 10 deg (%s); crest vs "
              "rail top mean dz %+.3f m, mean plan offset %.3f m%s",
              skipped, skipped_srcs.c_str(), dz_sum / skipped, dp_sum / skipped,
              std::fabs(dz_sum / skipped) > 0.02 ? " - the rail table is off here: a custom rail can replace it" : "");
}

void build_walls() {
    Job& J = g.job;
    for (const WallHit& w : J.walls) {
        const float tx = -w.ny, ty = w.nx, hw = 0.5f * std::max(J.step, 0.5f);
        const float p[2] = {w.x - tx * hw, w.y - ty * hw}, q[2] = {w.x + tx * hw, w.y + ty * hw};
        riser(p, q, w.zb, w.zt, w.zb, w.zt, w.nx, w.ny, 2);
    }
}

void finish_save() {
    Job& J = g.job;
    bake::LayerIn in;
    in.x0 = J.rx0, in.y0 = J.ry0, in.cov_step = kCovStep;
    in.cw = static_cast<int>(std::lround((J.rx1 - J.rx0) / kCovStep));
    in.ch = static_cast<int>(std::lround((J.ry1 - J.ry0) / kCovStep));
    in.cov.assign(size_t(in.cw) * size_t(in.ch), 0);
    size_t ncov = 0;
    for (int cy = 0; cy < in.ch; ++cy)
        for (int cx = 0; cx < in.cw; ++cx) {
            // covered: every sample within the square grown by one step produced ground
            const float x0 = J.rx0 + cx * kCovStep - J.step, x1 = x0 + kCovStep + 2 * J.step;
            const float y0 = J.ry0 + cy * kCovStep - J.step, y1 = y0 + kCovStep + 2 * J.step;
            const int i0 = std::max(0, static_cast<int>(std::floor((x0 - J.gx0) / J.step))),
                      i1 = std::min(J.nx - 1, static_cast<int>(std::ceil((x1 - J.gx0) / J.step)));
            const int j0 = std::max(0, static_cast<int>(std::floor((y0 - J.gy0) / J.step))),
                      j1 = std::min(J.ny - 1, static_cast<int>(std::ceil((y1 - J.gy0) / J.step)));
            bool all = true;
            for (int j = j0; j <= j1 && all; ++j)
                for (int i = i0; i <= i1 && all; ++i) all = S_(i, j).ok;
            in.cov[size_t(cy) * in.cw + cx] = all ? 1 : 0;
            ncov += all ? 1 : 0;
        }
    in.detail = static_cast<uint8_t>(J.detail);
    in.model = J.model;
    {  // 0.8.5 (PORT.md section 27): drop non-finite / sliver / zero-area / needle triangles before the layer is saved
        bake_clean::DropCounts dc;
        const size_t n0 = J.tris.size();
        const uint32_t nd = bake_clean::drop_bad(J.tris, &J.kinds, dc);
        TLOGI("bake clean (layer %s): %zu -> %zu triangles, %u dropped (%s)", J.what, n0, J.tris.size(), nd,
              bake_clean::counts_text(dc).c_str());
    }
    in.tris = J.tris;
    in.kinds = J.kinds;
    int cells = 0;
    size_t tris = 0;
    std::string why;
    const bool ok = ncov > 0 && bake::save_layer(in, cells, tris, why);
    TLOGI("bake result %s: %zu triangles (%llu samples, %llu failed; %llu edges refined, %llu slopes; %llu wall hits -> %zu "
          "columns; %llu thin hits -> %zu crest points; %llu steep centre probes); coverage %zu of %d squares (%.0f m); "
          "%d cell files",
          J.what, J.tris.size(), static_cast<unsigned long long>(J.s.size()), static_cast<unsigned long long>(J.n_top_fail),
          static_cast<unsigned long long>(J.n_edges), static_cast<unsigned long long>(J.n_slope),
          static_cast<unsigned long long>(J.n_wall), J.walls.size(), static_cast<unsigned long long>(J.n_thin_hits),
          J.crest.size(), static_cast<unsigned long long>(J.n_steep), ncov, in.cw * in.ch, kCovStep, cells);
    g.preview = J.tris;
    g.preview_kind = J.kinds;
    g.preview_until = GetTickCount64() + 60000;
    char res[160];
    const double secs = (GetTickCount64() - J.t0) / 1000.0;
    if (ok) {
        std::snprintf(res, sizeof(res), "Baked %d cell%s, %zu tris, %.0f s", cells, cells == 1 ? "" : "s", tris, secs);
        job_end(1, res);
    } else {
        std::snprintf(res, sizeof(res), "Failed: %s", ncov == 0 ? "no ground found in the region (nothing saved)" : why.c_str());
        job_end(3, res);
    }
}

void panel(ULONGLONG now) {
    Job& J = g.job;
    if (now < J.next_panel) return;
    J.next_panel = now + 100;
    const uint64_t total = std::max<uint64_t>(J.est_total, J.rays + 1);
    float p = static_cast<float>(static_cast<double>(J.rays) / static_cast<double>(total));
    if (J.ph == Ph::build) p = std::max(p, 0.97f);
    if (J.ph == Ph::save) p = 0.99f;
    const double el = (now - J.t0) / 1000.0;
    const double eta = J.rays > 200 && p > 0.01f ? el / p * (1.0 - p) : -1.0;
    char what[160];
    if (J.mark_count > 0) std::snprintf(what, sizeof(what), "mark %d of %d: %s", J.mark_no, J.mark_count, J.what);
    else std::snprintf(what, sizeof(what), "%s", J.what);
    bake_panel::running(what, detail_name(J.detail), phase_name(J.ph), std::min(p, 0.995f), J.rays, total, el, eta);
    if (now >= J.next_log) {
        J.next_log = now + 5000;
        TLOGI("bake progress: %s, %.0f %%, %llu of ~%llu probes, %.0f s elapsed, ETA %s", phase_name(J.ph), p * 100.0,
              static_cast<unsigned long long>(J.rays), static_cast<unsigned long long>(total), el,
              eta < 0 ? "?" : (std::to_string(static_cast<int>(eta)) + " s").c_str());
    }
}

// Advances the job by up to bake_tick_ms. Natives (rays) only here.
void job_step(const vise::NativeHandle& ped) {
    Job& J = g.job;
    const int64_t t0 = qpc();
    auto budget = [&] { return us_since(t0) < g.tick_ms * 1000.0; };
    while (budget()) {
        switch (J.ph) {
            case Ph::idle: return;
            case Ph::top: {
                if (J.idx >= J.s.size()) {
                    // cells with a step: queue their edges
                    for (int cj = 0; cj + 1 < J.ny; ++cj)
                        for (int ci = 0; ci + 1 < J.nx; ++ci)
                            if (cell_ok(ci, cj)) queue_edges_of(ci, cj);
                    const uint64_t wl = static_cast<uint64_t>(J.s.size()) / uint64_t(std::max(1, int(std::lround(std::max(J.step, 0.5f) / J.step))) *
                                                                                       std::max(1, int(std::lround(std::max(J.step, 0.5f) / J.step))));
                    J.est_total = J.rays + J.todo.size() * uint64_t(std::max(1, kBisect[J.detail])) + wl * 2 + wl / 10;
                    TLOGI("bake: ground grid done (%llu samples, %llu failed) in %.1f s; %zu step edges to refine",
                          static_cast<unsigned long long>(J.s.size()), static_cast<unsigned long long>(J.n_top_fail),
                          (GetTickCount64() - J.t0) / 1000.0, J.todo.size());
                    J.ph = Ph::edges;
                    J.idx = 0;
                    break;
                }
                const int i = static_cast<int>(J.idx % size_t(J.nx)), j = static_cast<int>(J.idx / size_t(J.nx));
                Sample& s = J.s[J.idx++];
                float z = NAN;
                vise::Vec3 n{};
                if (top_probe(GX(i), GY(j), ped, z, n)) {
                    const float l = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
                    s.z = z, s.ok = true;
                    if (l > 1e-3f) s.nx = n.x / l, s.ny = n.y / l, s.nz = n.z / l;
                } else {
                    ++J.n_top_fail;
                }
                break;
            }
            case Ph::edges:
                if (J.idx >= J.todo.size()) {
                    J.ph = Ph::walls;
                    J.idx = 0;
                    J.sub = 0;
                    break;
                }
                if (kBisect[J.detail] == 0) {  // Low: crossing at the midpoint, no probes
                    const uint32_t id = J.todo[J.idx++];
                    Edge& e = (id & 0x80000000u) ? J.ey[id & 0x7FFFFFFFu] : J.ex[id];
                    e.state = 1, e.t = 0.5f;
                    break;
                }
                refine_edge(J.todo[J.idx++], ped);
                break;
            case Ph::walls: {
                const int k = std::max(1, static_cast<int>(std::lround(std::max(J.step, 0.5f) / J.step)));
                const int lw = (J.nx - 1) / k + 1, lh = (J.ny - 1) / k + 1;
                const size_t n = size_t(lw) * size_t(lh);
                if (J.idx >= n) {
                    J.ph = std::isfinite(J.thin_z) ? Ph::thin : (J.detail == bake::kHigh ? Ph::steep : Ph::build);
                    J.idx = 0;
                    if (J.ph == Ph::thin) {
                        const int per_h = static_cast<int>((J.ry1 - J.ry0 + 2 * kMargin) / J.step) + 1 +
                                          static_cast<int>((J.rx1 - J.rx0 + 2 * kMargin) / J.step) + 1;
                        J.est_total = J.rays + uint64_t(per_h) * 2 * 2;
                    }
                    break;
                }
                const int li = static_cast<int>(J.idx % size_t(lw)) * k, lj = static_cast<int>(J.idx / size_t(lw)) * k;
                ++J.idx;
                if (li + k < J.nx) wall_ray(li, lj, li + k, lj, ped), wall_ray(li + k, lj, li, lj, ped);
                if (lj + k < J.ny) wall_ray(li, lj, li, lj + k, ped), wall_ray(li, lj + k, li, lj, ped);
                break;
            }
            case Ph::thin: {
                const int per_h = static_cast<int>((J.ry1 - J.ry0 + 2 * kMargin) / J.step) + 1 +
                                  static_cast<int>((J.rx1 - J.rx0 + 2 * kMargin) / J.step) + 1;
                if (J.idx >= size_t(per_h) * 2) {
                    J.ph = J.detail == bake::kHigh ? Ph::steep : Ph::build;
                    J.idx = 0;
                    break;
                }
                thin_line(static_cast<int>(J.idx++), ped);
                break;
            }
            case Ph::steep:
                if (J.idx == 0 && J.steep_cells.empty()) {
                    for (int cj = 0; cj + 1 < J.ny; ++cj)
                        for (int ci = 0; ci + 1 < J.nx; ++ci) {
                            if (!cell_ok(ci, cj)) continue;
                            uint8_t hi[4];
                            float thr = 0;
                            if (classify(ci, cj, hi, thr)) continue;
                            float nz = 0;
                            int c[4][2];
                            corners(ci, cj, c);
                            for (int q = 0; q < 4; ++q) nz += S_(c[q][0], c[q][1]).nz * 0.25f;
                            if (nz < 0.6f && nz > 0.02f) J.steep_cells.push_back(uint32_t(cj * (J.nx - 1) + ci));
                        }
                    J.est_total = J.rays + J.steep_cells.size() + 1;
                    J.idx = 0;
                    if (J.steep_cells.empty()) {
                        J.ph = Ph::build;
                        break;
                    }
                }
                if (J.idx >= J.steep_cells.size()) {
                    J.ph = Ph::build;
                    J.idx = 0;
                    break;
                }
                steep_probe(J.steep_cells[J.idx++], ped);
                break;
            case Ph::build: {
                if (J.consumed.empty()) J.consumed.assign(size_t(J.nx - 1) * size_t(J.ny - 1), 0), J.idx = 0;
                const int cw = J.nx - 1;
                // one row per loop iteration (CPU only)
                if (J.idx >= size_t(J.ny - 1)) {
                    build_walls();
                    build_crest();
                    J.ph = Ph::save;
                    break;
                }
                const int cj = static_cast<int>(J.idx++);
                for (int ci = 0; ci < cw; ++ci)
                    if (!J.consumed[size_t(cj) * cw + ci] && cell_ok(ci, cj)) build_from(ci, cj);
                break;
            }
            case Ph::save:
                finish_save();
                return;
        }
    }
}

// ------------------------------------------------------------------------------------------------------------------
// menu
// ------------------------------------------------------------------------------------------------------------------

// 0.8.2: logs setting changes (with the radio row that caused them) and keeps each radio group exclusive.
void relabel() {
    const int d = g.detail.load(), si = g.size_i.load(), ri = g.radius_i.load();
    const uint32_t presses = g.radio_presses.load();
    static uint32_t logged_presses = 0;
    if (presses != logged_presses) {
        logged_presses = presses;
        const int lr = g.last_radio.load();
        TLOGI("menu: radio row %d pressed (%u presses so far)", lr, presses);
    }
    if (g.logged_detail >= 0 && (d != g.logged_detail || si != g.logged_size || ri != g.logged_radius)) {
        TLOGI("settings: detail %s (grid %.3f m), size %.0f m, radius %.0f m (menu)", detail_name(d), kSteps[d], kSizes[si],
              kRadii[ri]);
        if (ri != g.logged_radius) TLOGI("settings: area bake / clear radius now %.0f m (world_bake radius %.0f m)", kRadii[ri],
                                         bake::radius());
    }
    g.logged_detail = d, g.logged_size = si, g.logged_radius = ri;
    if (!g.set_toggle) return;
    const uint32_t resync = g.radio_resync.exchange(0);
    for (int i = 0; i < radio_count(); ++i) {
        const RadioInfo r = radio(i);
        const int8_t want = r.on ? 1 : 0;
        if (!g.radio_items[i]) continue;
        if (want == g.radio_shown[i] && !(resync & (1u << r.group))) continue;
        if (g.set_toggle(g.radio_items[i], want) == VISE_OK) g.radio_shown[i] = want;
    }
}

void now_str(char* out, size_t n) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    std::snprintf(out, n, "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
}

void start_mark(const Mark& m) {
    char what[112];
    std::snprintf(what, sizeof(what), "#%d %s", m.id, m.what);
    if (job_start(what, m.detail, m.model, m.x0, m.y0, m.x1, m.y1, m.z0, m.z1, INFINITY, m.thin_z)) {
        g.job.mark_no = g.queue_total - static_cast<int>(g.queue.size());
        g.job.mark_count = g.queue_total;
    }
}

void handle_requests(const vise::NativeHandle& ped, float px, float py, float pz, bool skating) {
    const uint32_t r = g.req.exchange(0);
    if (!r) return;
    const bool area_busy = bake::baking();
    const bool busy_any = g.job.ph != Ph::idle || area_busy;
    if (r & (1u << kRowCancel)) {
        if (g.job.ph != Ph::idle) job_end(2, "Cancelled (nothing saved)");
        else if (area_busy) bake::request_cancel();
        else TLOGI("cancel: no bake running");
        g.queue.clear();
    }
    if (r & (1u << kRowListMarks)) {
        TLOGI("marks: %zu in plugins\\skate\\bake\\marks.json", g.marks.size());
        for (const Mark& m : g.marks)
            TLOGI("  mark #%d %s: (%.1f..%.1f, %.1f..%.1f, z %.1f..%.1f), %s, model %016llX, %s, %.0f m away", m.id, m.what,
                  m.x0, m.x1, m.y0, m.y1, m.z0, m.z1, detail_name(m.detail), static_cast<unsigned long long>(m.model),
                  m.time, std::hypot((m.x0 + m.x1) * 0.5f - px, (m.y0 + m.y1) * 0.5f - py));
    }
    if (r & (1u << kRowClearMarks)) {
        TLOGI("marks: %zu cleared (marks.json rewritten empty)", g.marks.size());
        g.marks.clear();
        marks_save();
    }
    if (r & (1u << kRowClearCells)) {
        if (busy_any) TLOGW("clear refused: a bake runs");
        else bake::request_clear();
    }
    const bool want_aim = (r & ((1u << kRowBakeAimed) | (1u << kRowMark))) != 0;
    if (want_aim) {
        if (!aim_update(ped)) TLOGW("aim: no hit through the screen centre (within %.0f m)", g.aim_range);
        else aim_log(true);
    }
    if (r & (1u << kRowMark)) {
        if (!g.aim.have) {
            bake_panel::result(3, "Failed: nothing aimed at (mark not added)", "mark", nullptr);
        } else {
            Mark m;
            m.id = g.next_id++;
            std::snprintf(m.what, sizeof(m.what), "%s", g.aim.what);
            m.x0 = g.aim.x0, m.y0 = g.aim.y0, m.x1 = g.aim.x1, m.y1 = g.aim.y1, m.z0 = g.aim.z0, m.z1 = g.aim.z1;
            m.thin_z = g.aim.thin_z;
            m.detail = g.detail.load();
            m.model = g.aim.type == 3 ? g.aim.model : 0;
            now_str(m.time, sizeof(m.time));
            g.marks.push_back(m);
            marks_save();
            TLOGI("mark #%d added: %s (%.1f..%.1f, %.1f..%.1f, z %.1f..%.1f), %s; %zu marks", m.id, m.what, m.x0, m.x1,
                  m.y0, m.y1, m.z0, m.z1, detail_name(m.detail), g.marks.size());
            char t[96];
            std::snprintf(t, sizeof(t), "Mark #%d added (%zu marks)", m.id, g.marks.size());
            bake_panel::result(1, t, m.what, detail_name(m.detail));
        }
    }
    const bool wants_bake = (r & ((1u << kRowBakeAimed) | (1u << kRowBakeArea) | (1u << kRowBakeMarks))) != 0;
    if (!wants_bake) return;
    if (skating) {
        TLOGW("bake refused: stop skating first (stand still on foot)");
        bake_panel::result(3, "Failed: stop skating first", "bake", nullptr);
        return;
    }
    if (busy_any) {
        TLOGW("bake refused: one is running (Cancel bake first)");
        return;
    }
    const int d = g.detail.load();
    if (r & (1u << kRowBakeAimed)) {
        if (!g.aim.have) {
            bake_panel::result(3, "Failed: nothing aimed at", "aimed bake", detail_name(d));
            return;
        }
        const Aim& A = g.aim;
        job_start(A.what, d, A.type == 3 ? A.model : 0, A.x0, A.y0, A.x1, A.y1, A.z0, A.z1, INFINITY, A.thin_z);
    } else if (r & (1u << kRowBakeArea)) {
        const float rad = kRadii[std::clamp(g.radius_i.load(), 0, kNRadii - 1)];
        if (d == bake::kMedium) {  // the 0.8.0 pipeline (walls sweep + fine passes)
            bake::set_radius(rad);
            bake::request_bake();
            TLOGI("area bake r %.0f m at Medium: the walls + fine pipeline (PORT.md section 21)", rad);
        } else {
            char what[64];
            std::snprintf(what, sizeof(what), "area r %.0f m", rad);
            job_start(what, d, 0, px - rad, py - rad, px + rad, py + rad, pz - 12.0f, pz + 6.0f, pz + 4.5f, NAN);
        }
    } else if (r & (1u << kRowBakeMarks)) {
        if (g.marks.empty()) {
            bake_panel::result(3, "Failed: no marks (Mark aimed region first)", "all marks", nullptr);
            return;
        }
        g.queue.assign(g.marks.begin(), g.marks.end());
        g.queue_total = static_cast<int>(g.queue.size());
        TLOGI("bake all marks: %d queued", g.queue_total);
        const Mark m = g.queue.front();
        g.queue.pop_front();
        start_mark(m);
    }
}

void box_lines(const Line3& line, float x0, float y0, float z0, float x1, float y1, float z1, uint8_t col) {
    const float c[8][3] = {{x0, y0, z0}, {x1, y0, z0}, {x0, y1, z0}, {x1, y1, z0},
                           {x0, y0, z1}, {x1, y0, z1}, {x0, y1, z1}, {x1, y1, z1}};
    static const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (const auto& ed : e) line(c[ed[0]], c[ed[1]], col);
}

}  // namespace

// ------------------------------------------------------------------------------------------------------------------
// public
// ------------------------------------------------------------------------------------------------------------------

void init(const vise_host_api_v1* host, const std::wstring& ini, const std::wstring& skate_dir) {
    g.host = host;
    QueryPerformanceFrequency(&g.qf);
    g.dir = skate_dir + L"\\bake";
    g.marks_path = g.dir + L"\\marks.json";
    g.flags = static_cast<int>(ini_num(ini, "bake_flags", 17));
    g.options = static_cast<int>(ini_num(ini, "bake_options", 4));
    g.aim_range = static_cast<float>(std::clamp(ini_num(ini, "bake_aim_range", 80.0), 5.0, 500.0));
    g.tick_ms = std::clamp(ini_num(ini, "bake_tick_ms", 4.0), 0.5, 50.0);
    g.max_samples = static_cast<uint64_t>(std::clamp(ini_num(ini, "bake_max_samples", 300000.0), 1000.0, 5000000.0));
    const std::string d = ini_str(ini, "bake_detail", "medium");
    g.detail.store(d == "high" ? bake::kHigh : d == "low" ? bake::kLow : bake::kMedium);
    const double sz = ini_num(ini, "bake_size", 5.0);
    int si = 0;
    for (int i = 0; i < kNSizes; ++i)
        if (std::fabs(kSizes[i] - sz) < std::fabs(kSizes[si] - sz)) si = i;
    g.size_i.store(si);
    const float rad = bake::radius();
    int ri = 0;
    for (int i = 0; i < kNRadii; ++i)
        if (std::fabs(kRadii[i] - rad) < std::fabs(kRadii[ri] - rad)) ri = i;
    g.radius_i.store(ri);
    bake_panel::init(host, ini);
    marks_load();
    TLOGI("tool: detail %s (grid Low 1.0 / Medium 0.5 / High 0.125 m), size %.0f m, radius %.0f m, shape test flags %d "
          "options %d, aim range %.0f m, %.1f ms of rays per tick, max %llu samples; %zu marks loaded",
          detail_name(g.detail.load()), kSizes[si], kRadii[ri], g.flags, g.options, g.aim_range, g.tick_ms,
          static_cast<unsigned long long>(g.max_samples), g.marks.size());
}

bool tick(const vise::NativeHandle& ped, float px, float py, float pz, bool skating) {
    bake_panel::drain_log();
    relabel();
    if (!std::isfinite(px + py + pz)) return false;
    const ULONGLONG now = GetTickCount64();
    const bool aim_on = g.aim_on.load();
    if (aim_on != g.aim_logged_on) {
        g.aim_logged_on = aim_on;
        TLOGI("aim select %s (camera centre; region drawn in the collision view)", aim_on ? "ON" : "off");
        if (!aim_on) g.aim.have = false;
    }
    if (aim_on && now >= g.next_aim && g.job.ph == Ph::idle) {
        g.next_aim = now + 100;
        if (aim_update(ped)) aim_log(false);
    }
    handle_requests(ped, px, py, pz, skating);
    bool changed = false;
    if (g.job.ph != Ph::idle) {
        if (skating) {
            job_end(2, "Cancelled: skating started");
        } else {
            job_step(ped);
            if (g.job.ph != Ph::idle) panel(now);
            else changed = true;  // finished this tick (saved or failed): cells reload
        }
    }
    if (g.job.ph == Ph::idle && !g.queue.empty() && !skating) {
        const Mark m = g.queue.front();
        g.queue.pop_front();
        start_mark(m);
    }
    return changed;
}

bool busy() { return g.job.ph != Ph::idle; }

bool wants_view() {
    return g.aim_on.load() || g.job.ph != Ph::idle || GetTickCount64() < g.preview_until;
}

void view_lines(const Line3& line, float px, float py) {
    const Aim& A = g.aim;
    if (g.aim_on.load() && A.have) {
        const float s = 0.15f;
        const float h[3] = {A.hit.x, A.hit.y, A.hit.z};
        const float xa[3] = {h[0] - s, h[1], h[2]}, xb[3] = {h[0] + s, h[1], h[2]};
        const float ya[3] = {h[0], h[1] - s, h[2]}, yb[3] = {h[0], h[1] + s, h[2]};
        const float nb[3] = {h[0] + A.n.x * 0.5f, h[1] + A.n.y * 0.5f, h[2] + A.n.z * 0.5f};
        line(xa, xb, 10);
        line(ya, yb, 10);
        line(h, nb, 10);
        box_lines(line, A.x0, A.y0, A.z0, A.x1, A.y1, A.z1, 9);
        if (A.obb_ok) {
            static const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
            for (const auto& ed : e) line(A.obb[ed[0]], A.obb[ed[1]], 10);
        }
    }
    const Job& J = g.job;
    if (J.ph != Ph::idle) box_lines(line, J.rx0, J.ry0, J.z0, J.rx1, J.ry1, J.z1, 9);
    for (const Mark& m : g.marks)
        if (std::hypot((m.x0 + m.x1) * 0.5f - px, (m.y0 + m.y1) * 0.5f - py) < 80.0f)
            box_lines(line, m.x0, m.y0, m.z0, m.x1, m.y1, m.z1, 9);
    static std::vector<bake::LayerRect> rects;
    rects.clear();
    bake::layer_rects(px - 40, py - 40, px + 40, py + 40, rects);
    for (const auto& r : rects) {
        const float a[3] = {r.x0, r.y0, r.z}, b[3] = {r.x1, r.y0, r.z}, c[3] = {r.x1, r.y1, r.z}, d[3] = {r.x0, r.y1, r.z};
        const uint8_t col = r.detail == bake::kHigh ? 8 : 5;
        line(a, b, col), line(b, c, col), line(c, d, col), line(d, a, col);
    }
    if (GetTickCount64() < g.preview_until) {  // the last bake's triangles (also on foot, without a push)
        int n = 0;
        for (size_t i = 0; i < g.preview.size() && n < 4000; ++i) {
            const SvHostTri& t = g.preview[i];
            if (std::hypot(t.a.x - px, t.a.y - py) > 25.0f) continue;
            const float a[3] = {t.a.x, t.a.y, t.a.z}, b[3] = {t.b.x, t.b.y, t.b.z}, c[3] = {t.c.x, t.c.y, t.c.z};
            const uint8_t col = g.preview_kind[i] == 6 ? 4 : 8;
            line(a, b, col), line(b, c, col), line(c, a, col);
            ++n;
        }
    }
}

void view_screen(std::vector<hud_overlay::ViewSeg>& segs) {
    if (!g.aim_on.load()) return;
    segs.push_back({-0.035f, 0.0f, -0.008f, 0.0f, 10, 0});
    segs.push_back({0.008f, 0.0f, 0.035f, 0.0f, 10, 0});
    segs.push_back({0.0f, -0.035f, 0.0f, -0.008f, 10, 0});
    segs.push_back({0.0f, 0.008f, 0.0f, 0.035f, 10, 0});
}

// 0.8.2: the debug page rows start at Aim select (detail / size / radius moved to the radio pages).
constexpr int kFirstRow = kRowAim;
int row_count() { return kRowCount - kFirstRow; }

RowInfo row(int idx) {
    switch (idx + kFirstRow) {
        case kRowAim:
            return {"Aim select", "Camera-centre ray every 100 ms: crosshair, hit and planned region in the collision view "
                                  "(borderless); logged when the target changes.", true, g.aim_on.load()};
        case kRowBakeAimed:
            return {"Bake aimed object/area", "On foot: bakes what the screen centre points at (object bounds or a 'Bake "
                                              "size' box) at 'Bake detail'. Progress top-right.", false, false};
        case kRowBakeArea:
            return {"Bake this area (radius)", "On foot, stand still: bakes 'Bake radius' around you (page 'Skate: bake "
                                               "radius'). Medium = walls + fine pipeline; Low / High = layer bake.", false, false};
        case kRowCancel: return {"Cancel bake", "Stops the running bake (nothing saved) and the marks queue.", false, false};
        case kRowMark:
            return {"Mark aimed region", "Adds the aimed region (with the current detail) to plugins\\skate\\bake\\marks.json.",
                    false, false};
        case kRowBakeMarks: return {"Bake all marks", "Bakes every mark, one after the other (progress top-right).", false, false};
        case kRowListMarks: return {"List marks (logged)", "Logs every mark with its region, detail and distance.", false, false};
        case kRowClearMarks: return {"Clear marks", "Empties marks.json (baked cells stay).", false, false};
        case kRowClearCells:
            return {"Clear baked cells here", "Moves the baked cell files within 'Bake radius' to bake\\_cleared\\ and "
                                              "unloads them (layers included).", false, false};
        default: return {"?", "", false, false};
    }
}

void VISE_CALL menu_action(void* user) {  // menu callback: atomics only
    const int i = static_cast<int>(reinterpret_cast<uintptr_t>(user)) + kFirstRow;
    if (i >= kFirstRow && i < kRowCount) g.req.fetch_or(1u << i);
}

void VISE_CALL menu_toggle(void* user, int32_t on) {
    if (static_cast<int>(reinterpret_cast<uintptr_t>(user)) + kFirstRow == kRowAim) g.aim_on.store(on != 0);
}

void set_row_item(int i, uint64_t item, SetItemTextFn fn) {
    if (i < 0 || i + kFirstRow >= kRowCount) return;
    g.items[i + kFirstRow] = item;
    g.set_text = fn;
}

// ---- 0.8.2 radio pages ----
namespace {
constexpr int kNDetail = 3;
const char* const kPageIds[kRadioGroups] = {"vise_skate_bake_detail", "vise_skate_bake_size", "vise_skate_bake_radius"};
const char* const kPageTitles[kRadioGroups] = {"Skate: bake detail", "Skate: bake size", "Skate: bake radius"};
const char* const kPageDescs[kRadioGroups] = {
    "Grid of aimed / area / mark bakes: Low 1.0 m, Medium 0.5 m, High 0.125 m (edges refined to ~2 mm). The ON row is "
    "the current value.",
    "Box baked around an aimed map hit (objects use their own bounds). The ON row is the current value.",
    "Radius of 'Bake this area (radius)' and 'Clear baked cells here'. The ON row is the current value."};
}  // namespace

const char* radio_page_id(int grp) { return grp >= 0 && grp < kRadioGroups ? kPageIds[grp] : ""; }
const char* radio_page_title(int grp) { return grp >= 0 && grp < kRadioGroups ? kPageTitles[grp] : ""; }
const char* radio_page_desc(int grp) { return grp >= 0 && grp < kRadioGroups ? kPageDescs[grp] : ""; }
int radio_count() { return kNDetail + kNSizes + kNRadii; }

RadioInfo radio(int i) {
    static char lab[16][32];
    if (i < 0 || i >= radio_count()) return {0, "?", "", false};
    if (i < kNDetail) {  // Low, Medium, High (bake::Detail order)
        static const char* const names[kNDetail] = {"Low (1.0 m grid)", "Medium (0.5 m grid)", "High (0.125 m grid)"};
        return {0, names[i], "Bake detail (radio: exactly one is on).", g.detail.load() == i};
    }
    if (i < kNDetail + kNSizes) {
        const int k = i - kNDetail;
        std::snprintf(lab[i], sizeof(lab[i]), "%.0f m box", kSizes[k]);
        return {1, lab[i], "Bake size (radio: exactly one is on).", g.size_i.load() == k};
    }
    const int k = i - kNDetail - kNSizes;
    std::snprintf(lab[i], sizeof(lab[i]), "%.0f m radius", kRadii[k]);
    return {2, lab[i], "Bake radius (radio: exactly one is on).", g.radius_i.load() == k};
}

void VISE_CALL menu_radio(void* user, int32_t on) {  // menu callback: atomics only; the tick re-syncs the group
    const int i = static_cast<int>(reinterpret_cast<uintptr_t>(user));
    if (i < 0 || i >= radio_count()) return;
    g.radio_presses.fetch_add(1);
    g.last_radio.store(i);
    int grp = 0;
    if (on) {
        if (i < kNDetail) g.detail.store(i), grp = 0;
        else if (i < kNDetail + kNSizes) g.size_i.store(i - kNDetail), grp = 1;
        else {
            const int k = i - kNDetail - kNSizes;
            g.radius_i.store(k);
            bake::set_radius(kRadii[k]);  // atomic store
            grp = 2;
        }
    } else {
        grp = i < kNDetail ? 0 : i < kNDetail + kNSizes ? 1 : 2;  // the on row switched off: put it back
    }
    g.radio_resync.fetch_or(1u << grp);
}

void set_radio_item(int i, uint64_t item, SetToggleFn fn) {
    if (i < 0 || i >= radio_count() || i >= 16) return;
    g.radio_items[i] = item;
    g.radio_shown[i] = radio(i).on ? 1 : 0;
    g.set_toggle = fn;
}

bool aim_point(const vise::NativeHandle& ped, float hit[3], float normal[3], float fw[3]) {
    if (!aim_update(ped)) return false;
    const Aim& A = g.aim;
    hit[0] = A.hit.x, hit[1] = A.hit.y, hit[2] = A.hit.z;
    normal[0] = A.n.x, normal[1] = A.n.y, normal[2] = A.n.z;
    fw[0] = A.fw[0], fw[1] = A.fw[1], fw[2] = A.fw[2];
    aim_log(true);
    return true;
}

int add_map_mark(const float hit[3], const float normal[3], const char* note) {
    if (!g.host || !std::isfinite(hit[0] + hit[1] + hit[2])) return 0;
    Aim a;
    a.have = true;
    a.type = 0;
    a.hit = {hit[0], hit[1], hit[2]};
    a.n = {normal[0], normal[1], normal[2]};
    region_from_aim(a, kSizes[std::clamp(g.size_i.load(), 0, kNSizes - 1)]);
    Mark m;
    m.id = g.next_id++;
    std::snprintf(m.what, sizeof(m.what), "%s (%s)", a.what, note ? note : "Mark aimed object");
    m.x0 = a.x0, m.y0 = a.y0, m.x1 = a.x1, m.y1 = a.y1, m.z0 = a.z0, m.z1 = a.z1;
    m.thin_z = a.thin_z;
    m.detail = g.detail.load();
    now_str(m.time, sizeof(m.time));
    g.marks.push_back(m);
    marks_save();
    TLOGI("mark #%d added: %s (%.1f..%.1f, %.1f..%.1f, z %.1f..%.1f), %s; %zu marks", m.id, m.what, m.x0, m.x1, m.y0,
          m.y1, m.z0, m.z1, detail_name(m.detail), g.marks.size());
    return m.id;
}

}  // namespace bake_tool
