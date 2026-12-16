// vise-skate: grind rails for the host world. See world_rails.hpp and code/brain/world/skate/PORT.md sections 18, 22, 24.
//
// Natives (2026-12-08), same layouts as world_walls.cpp:
//   START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE 0x5CE1AA79C886F927 (v3, v3, i32 flags, h ignore, i32 options)
//   GET_SHAPE_TEST_RESULT 0xAEF704E212175383 (i32, ptr i32 hit, ptr v3, ptr v3, ptr h, b -> 2 = ready)
//   GET_ENTITY_COORDS 0x6C660BB25792A0F9 (h, b -> v3)
// 0.8.1 live props (ini rails_props_scan; layouts from the story scripts, Shared.cs func_246FCC / 0x73A92201.cs
// 5819: CREATE_ITEMSET(1) -> _GET_ENTITIES_NEAR_POINT(v3, radius, set, 3) -> GET_INDEXED_ITEM_IN_ITEMSET(i, set) ->
// _DOES_ITEM_HAVE_VALID_BASE -> _GET_ENTITY_FROM_ITEM -> DOES_ENTITY_EXIST / GET_ENTITY_MODEL (64-bit name64) ->
// DESTROY_ITEMSET; type 3 = the scripts' prop lookups) [static, NOT run in game]:
//   CREATE_ITEMSET 0xCCDFF9A55E50E9F7, IS_ITEMSET_VALID 0xAC10A3892CF89A2E, _GET_ENTITIES_NEAR_POINT 0xF9ACE1E1A64A83B4,
//   GET_INDEXED_ITEM_IN_ITEMSET 0xF05489EDD8A5D1D3, _DOES_ITEM_HAVE_VALID_BASE 0x36387E8742391C9B,
//   _GET_ENTITY_FROM_ITEM 0x2B1050F111FB3F50, DOES_ENTITY_EXIST 0xD1F0E9882BD42914, GET_ENTITY_MODEL 0x6DEF2C9A2589560C,
//   GET_ENTITY_QUATERNION 0x2EDAE1E0ED4ED0A7, DESTROY_ITEMSET 0xEFAB646D8ED43960.
// Runtime: sv_set_verbose_log (skatev_runtime.h, optional export).
// 0.8.2 (2026-12-08, PORT.md section 24): rails are polylines (table rails = 2 points); clearance volumes; budgeted
// runtime check on push snapshots; custom rails (custom.json + editor; the editor's aim comes from bake_tool).

#include "world_rails.hpp"

#include "bake_tool.hpp"
#include "mini_json.hpp"
#include "skate_data.hpp"  // 2026-12-09 runtime-data: park rails / templates / statics from park_rails.bin
#include "rail_clearance.hpp"  // 2026-12-09 clearfast: the clearance pass (pure part, worker threads)
#include "world_cache.hpp"  // 2026-12-09 dynobj2: map rails approach check (walkable surface below)
#include "stats.hpp"        // 2026-12-11 live stats

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <condition_variable>  // 2026-12-09 map rails: cell loader worker
#include <memory>    // 2026-12-09 clearfast
#include <mutex>     // 2026-12-09 map rails
#include <thread>    // 2026-12-09 map rails
#include <unordered_map>
#include <unordered_set>  // 2026-12-09 map rails

namespace rails {
namespace {

namespace nh {
constexpr uint64_t LOS_PROBE_SYNC = 0x5CE1AA79C886F927ull;
constexpr uint64_t GET_SHAPE_TEST_RESULT = 0xAEF704E212175383ull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;
constexpr uint64_t CREATE_ITEMSET = 0xCCDFF9A55E50E9F7ull;
constexpr uint64_t IS_ITEMSET_VALID = 0xAC10A3892CF89A2Eull;
constexpr uint64_t GET_ENTITIES_NEAR_POINT = 0xF9ACE1E1A64A83B4ull;
constexpr uint64_t GET_INDEXED_ITEM_IN_ITEMSET = 0xF05489EDD8A5D1D3ull;
constexpr uint64_t DOES_ITEM_HAVE_VALID_BASE = 0x36387E8742391C9Bull;
constexpr uint64_t GET_ENTITY_FROM_ITEM = 0x2B1050F111FB3F50ull;
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;
constexpr uint64_t GET_ENTITY_QUATERNION = 0x2EDAE1E0ED4ED0A7ull;
constexpr uint64_t DESTROY_ITEMSET = 0xEFAB646D8ED43960ull;
}  // namespace nh

// The runtime's lip rules (SK8V rust/skatev-runtime/src/rails.rs, inches -> metres).
constexpr float kInch = 0.0254f;
constexpr float kProbeOut = 2.0f * kInch;      // PROBE_OUT
constexpr float kMinDrop = 3.0f * kInch;       // MIN_DROP
constexpr float kWallUp = 3.0f * kInch;        // WALL_PROBE_UP
constexpr float kClearance = 18.0f * kInch;    // BURIED_CLEARANCE
constexpr float kBuriedSide = 4.0f * kInch;    // BURIED_SIDE
constexpr float kMinRail = 24.0f * kInch;      // MIN_RAIL
constexpr float kChainDeg = 35.0f;             // the runtime chains rail pieces at turns below this
constexpr float kPi = 3.14159265358979f;

constexpr uint8_t kKindCustom = 4;   // Rail::kind
constexpr uint8_t kPushRails = 4;    // push kinds
constexpr uint8_t kPushCustom = 11;
// 2026-12-09 map rails (PORT.md section 36): pre-baked map rails push as 16 + source (17 geometry, 18 named prop,
// 19 both) so the collision view can colour them; the runtime never sees kinds.
constexpr uint8_t kPushMapGeom = 17, kPushMapName = 18, kPushMapBoth = 19;
// 2026-12-09 automesh: second-pass edge rails (world_edges) are Rail kind 5, push kind 20.
constexpr uint8_t kKindEdge = 5, kPushEdge = 20;
bool is_rail_kind(uint8_t k) {
    return k == kPushRails || k == kPushCustom || (k >= kPushMapGeom && k <= kPushMapBoth) || k == kPushEdge;
}

struct alignas(16) Out16 {
    float v[4];
};
struct alignas(16) OutHandle {
    uint64_t q[2];
};

using P3 = clr::P3;  // 2026-12-09 clearfast: the clearance geometry lives in rail_clearance.hpp

struct Cfg {
    bool on = true;
    float range = 60.0f;
    float box_width = 0.05f;
    float box_depth = 0.15f;
    uint32_t material = 55;
    bool verify = true;
    bool require_open = true;
    int push_ms = 1000;
    int verify_per_tick = 6;
    int32_t flags = 1;
    int32_t options = 4;
    bool runtime_verbose = true;
    float wall_margin = 0.15f;
    float post_depth = 1.20f;
    float align_tol = 0.05f;
    bool audit = true;
    bool props_scan = false;
    float props_radius = 40.0f;
    int props_ms = 2000;
    int props_max = 96;
    bool props_static_skip = true;
    // 0.8.2 clearance
    bool clearance = true;
    float clear_side = 0.11f;    // beyond the strip edge (burial rays reach 4 in = 10.2 cm out)
    float clear_below = 0.086f;  // under the top (lip drop 3 in = 7.6 cm)
    float clear_above = 0.48f;   // over the top (burial 18 in + 0.5 in = 47 cm)
    float clear_end = 0.05f;     // past each end of a segment
    bool clear_lips_below = false;
    float lip_depth = 0.03f;  // 0.8.7: lip-pair strip sides (they stuck 15 cm out of curved copings)  // 0.8.7: carve under lip-pair rails too (off: it notched bowl / ledge tops)
    int audit_budget_us = 300;
    bool audit_before = true;
    // 2026-12-09 clearfast: the clearance pass off the script thread (rail_clearance.hpp)
    int clear_threads = 8;      // rails_clear_threads: pool workers (0 = the old serial pass, on the script thread)
    bool clear_async = true;    // rails_clear_async: the pass runs on a job thread, the push finishes on a later tick
    int clear_chunk = 2048;     // rails_clear_chunk: triangles per work item
    // 0.8.2 custom rails
    bool custom = true;
    int custom_poll_ms = 2000;
    bool custom_catmull = true;
    float custom_step = 0.10f;
    float custom_width = 0.05f;
    float custom_drop = 0.15f;
    uint8_t custom_profile = 0;
    bool snap = true;
    float snap_radius = 0.08f;
    int32_t snap_flags = 17;
    // 0.8.2 High-bake ridge dedupe
    bool bake_dedupe = true;
    float dedupe_m = 0.05f;
    float dedupe_deg = 10.0f;
    // 2026-12-09 map rails (PORT.md section 36)
    bool prebake = true;
    float prebake_radius = 120.0f;
    int prebake_max = 250;
    bool prebake_tubes = true, prebake_props = true;
    // 2026-12-09 dynobj2: map rails need a walkable surface at most map_max_h below them (world cache tiles)
    bool map_approach = true;
    float map_max_h = 1.8f, map_margin = 0.10f;
    std::wstring prebake_dir;
};

struct Rail {
    std::vector<P3> pts;          // top line, >= 2 points (table rails: 2)
    float ax = 0, ay = 0, az = 0, bx = 0, by = 0, bz = 0;  // first / last point (logs)
    float len = 0;                // plan length
    float len3 = 0;               // 3D length
    float width = 0.05f;          // table width (verify side offset)
    float strip_w = 0.05f;        // emitted top strip width
    float depth = 0.15f;          // emitted sides
    uint8_t profile = 0;          // 0 tube, 1 ledge edge, 2 coping
    int8_t side_cfg = 0;          // custom: 0 auto, 1 left open, 2 right open, 3 both
    uint8_t open_side = 3;        // bit 0 left open, bit 1 right open (clearance lip zones)
    std::string src;
    uint8_t kind = 0;             // 0 lip pair, 1 tube (v1), 2 static prop, 3 live prop, 4 custom (0.8.2), 5 edge
    uint32_t material = 0;        // 2026-12-09 automesh: strip material override (0: rails_material)
    uint64_t key = 0;
    ULONGLONG seen = 0;
    bool in_range = false;
    bool open_ok = false;
    bool active = true;           // custom rails: the editor's on/off toggle
    bool hidden = false;          // 0.8.6: a park / prop rail the user hid (rails\\hidden.json)
    int64_t map_cell = INT64_MIN; // 2026-12-09 map rails: the prebake cell it came from (INT64_MIN = not a map rail)
    uint8_t map_src = 0;          // 2026-12-09 map rails: 1 geometry, 2 named prop, 3 both
    int8_t approach = -1;         // 2026-12-09 dynobj2: -1 not known yet, 0 reachable, 1 no approach (facade / high sill)
    float approach_h = NAN;       // 2026-12-09 dynobj2: height over the highest walkable surface found below (m)
    uint8_t verify_state = 0;
    int verify_next = 0;
    int vhits = 0, vsamples = 0, vleft = 0, vright = 0;
    float vdz_sum = 0;
    int8_t audit = -1;
    uint8_t lip_l = 0, lip_r = 0;
    float unburied = 0;
    uint32_t bury_kinds = 0, side_kinds = 0;
    int8_t audit_before = -1;
    uint32_t clear_n = 0, clear_kinds = 0;  // triangles clipped out of this rail's volume at the last push
    bool emitted() const { return in_range && open_ok && active && !hidden; }
};

// clearance geometry (2026-12-09 clearfast: moved to rail_clearance.hpp, unchanged; Vol::rail = index in s.rails)
using clr::Plane;
using clr::Poly;
using clr::SegNear;
using clr::Vol;
using clr::poly_area;

// 2026-12-09 clearfast: one rail set's volumes for the clearance pass, shared with the job thread (immutable once
// handed over; the grid / box tree is built by whoever runs the pass first)
struct VolSet {
    uint32_t version = 0;
    std::vector<SegNear> segs;
    std::vector<Vol> vols;
    float near_lo[2] = {0, 0}, near_hi[2] = {0, 0};
    clr::Index idx;
    bool idx_built = false;
    clr::Volumes view() const {
        clr::Volumes v;
        v.segs = segs.data(), v.nsegs = segs.size(), v.vols = vols.data(), v.idx = &idx;
        v.near_lo[0] = near_lo[0], v.near_lo[1] = near_lo[1], v.near_hi[0] = near_hi[0], v.near_hi[1] = near_hi[1];
        return v;
    }
};

// 2026-12-09 clearfast: the async pass. The script thread moves the composed set in and raises `go`; the job thread
// runs the pass on the pool and raises `done`; the script thread takes the result back on a later tick. One job at a
// time. Heap-allocated and never freed (as the map worker): the thread may still be parked when the DLL's statics go
// away at exit. The job thread touches only the job's own vectors and its VolSet (no natives, no game memory, no State).
struct ClearJob {
    std::mutex m;
    std::condition_variable cv;
    bool go = false;
    std::atomic<bool> done{false};
    bool busy = false;  // script thread: handed over and not taken back yet
    std::vector<SvHostTri> tris;
    std::vector<uint8_t> kinds;
    std::shared_ptr<VolSet> vs;  // perf: null = no pass (no rails to clear): only the hooks run
    ClearHook pre, post;         // perf: on the job thread, before the pass (input) / after it (output)
    clr::Opts o;
    clr::Pool* pool = nullptr;
    uint32_t chunk = 2048;
    clr::Result r;
    double wall_us = 0, idx_us = 0;
    double submit_us = 0;  // script thread, the hand-over
};

// audit snapshot
struct RailGeo {
    std::vector<P3> pts;
    float hw = 0.025f;
    uint32_t rail = 0;
    std::string src;
    uint8_t kind = 0;
    float len3 = 0;
};
struct Snap {
    bool before = false;
    uint32_t version = 0;
    uint64_t hash = 0;
    std::vector<SvHostTri> tris;
    std::vector<uint8_t> kinds;
    std::vector<int32_t> owner;  // emitted rail index, -1 = not a rail
    std::vector<RailGeo> rails;
    uint32_t removed = 0, clipped = 0, pieces = 0, clear_kinds = 0;
};

struct AuditGrid {
    float cell = 0.5f;
    std::unordered_map<uint64_t, std::vector<uint32_t>> m;
    static uint64_t key(int x, int y) {
        return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(y);
    }
};

struct AuditJob {
    bool active = false;
    Snap snap;
    AuditGrid grid;
    int phase = 0;  // 0 grid, 1 rails
    size_t build_i = 0, rail_i = 0;
    uint32_t acc = 0, rej = 0, changed = 0, bury_all = 0, side_all = 0, buried_n = 0, closed_n = 0, short_n = 0;
    uint32_t logged_lines = 0;
    double us = 0;
    int ticks = 0;
    uint32_t number = 0;
};

struct CustomDef {
    std::string name;
    bool enabled = true;
    bool catmull = true;
    float step = 0.10f;
    float width = 0.05f, drop = 0.15f;
    uint8_t profile = 0;
    int8_t side = 0;
    bool framed = false;
    uint64_t model = 0;
    float fx = 0, fy = 0, fz = 0, heading_deg = 0;
    bool use_q = false;
    float q[4] = {0, 0, 0, 1};
    std::vector<P3> pts;  // as in the file (frame-relative when framed)
};

struct Stats {
    uint64_t probes = 0, probe_failed = 0, wall_skips = 0, reprobes = 0, reprobes_lower = 0, ticks = 0;
    double us_sum = 0, us_max = 0;
};

enum EdRow : int {
    kEdNew = 0,
    kEdAdd,
    kEdUndo,
    kEdFinish,
    kEdCancel,
    kEdDelete,
    kEdHide,        // 0.8.6: hide the aimed park rail
    kEdHideChain,   // 0.8.6: ... and the pieces joined to it
    kEdUnhide,      // 0.8.6: unhide the hidden rail nearest the aim / you
    kEdUnhideAll,   // 0.8.6
    kEdList,
    kEdReload,
    kEdToggle,
    kEdCount
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    std::wstring skate_dir, custom_path;
    std::atomic<bool> toggle{true};
    std::atomic<bool> req_nearest{false}, req_dump{false}, props_toggle{false};
    bool was_enabled = true;
    std::vector<Rail> rails;
    std::vector<SvHostTri> tris;
    std::vector<uint8_t> tri_kind;
    std::vector<int32_t> tri_owner;    // emitted index per triangle
    std::vector<uint32_t> emit_order;  // rail index per emitted index
    std::vector<Vol> vols;
    std::vector<SegNear> segs;
    float near_lo[2] = {0, 0}, near_hi[2] = {0, 0};
    uint32_t version = 0;
    // rail layer: the runtime takes the rails as their own set (sv_set_host_rails): no clearance, strips or
    // rail signature in the host world push
    bool layer = false;
    size_t append_base = 0;
    uint32_t in_range = 0, emitted = 0;
    bool set_dirty = true, push_pending = false;
    ULONGLONG next_range = 0, next_log = 0, next_push = 0, next_props = 0, next_custom_poll = 0;
    void* verbose_rt = nullptr;
    Stats sec, total;
    uint32_t verified = 0, verified_seen = 0, aligned = 0;
    LARGE_INTEGER freq{};
    float px = NAN, py = NAN, pz = NAN;
    uint32_t props_scans = 0, props_failed = 0;
    int quat_same = 0, quat_conj = 0;
    std::vector<uint8_t> static_logged;
    bool props_first_logged = false;
    uint32_t audits = 0, dumps = 0;
    // clearance (the last push) and the snapshots it hands to audit_push
    std::vector<SvHostTri> pre_t, post_t;
    std::vector<uint8_t> pre_k, post_k;
    uint32_t c_removed = 0, c_clipped = 0, c_pieces = 0, c_kinds = 0, c_intruded = 0;
    double c_us = 0;
    uint32_t c_runs = 0;
    double c_us_sum = 0, c_us_max = 0;
    bool snap_ready = false;  // pre/post filled by clear_volumes for the next audit_push
    // 2026-12-09 clearfast: volumes per rail version, the pool, the async job, per-second numbers
    std::shared_ptr<VolSet> vs;
    clr::Pool* pool = nullptr;
    ClearJob* cj = nullptr;
    double c_worker_sum = 0, c_worker_max = 0, c_busy_sum = 0;  // job wall time / summed thread busy time (us)
    uint32_t c_tris = 0, c_rails_n = 0, c_stale = 0, c_async_runs = 0, c_threads = 1;
    uint64_t c_total_runs = 0, c_total_stale = 0;
    // audit
    AuditJob job;
    std::vector<Snap> pending;
    uint64_t last_hash = 0;
    uint32_t last_version = 0xFFFFFFFFu;
    uint32_t audits_skipped = 0;
    // custom rails
    std::vector<CustomDef> defs;
    FILETIME custom_mtime{};
    uint64_t custom_size = 0;
    bool custom_seen = false;
    std::atomic<bool> custom_on{true};
    bool custom_on_applied = true;
    // 0.8.6 hidden park / prop rails (rails\\hidden.json): matched by end points, either direction
    struct HiddenDef {
        std::string src;
        P3 a{}, b{};
    };
    std::vector<HiddenDef> hidden_defs;
    std::wstring hidden_path;
    uint32_t hidden_n = 0;
    // editor
    std::atomic<uint32_t> ed_req{0};
    bool draft = false;
    std::string draft_name;
    std::vector<P3> draft_pts;
    bool have_snap = false;
    P3 snap_from{}, snap_to{};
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
    vise::Host(s.host).log(lvl, std::string("[skate] rails: ") + buf);
}
#define RLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define RLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)
bool g_log_verbose = false;  // 2026-12-10 review S10: ini log_verbose; per-event rail lines only when on
#define RLOGV(...) (g_log_verbose ? logf(VISE_LOG_INFO, __VA_ARGS__) : void())

std::wstring wide(const char* s) {
    std::wstring w;
    for (; *s; ++s) w.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*s)));
    return w;
}
std::string narrow(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) s.push_back(c < 128 ? static_cast<char>(c) : '?');
    return s;
}
double ini_num(const std::wstring& path, const char* key, double def) {
    wchar_t buf[128] = {};
    GetPrivateProfileStringW(L"skate", wide(key).c_str(), L"", buf, 128, path.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double d = std::wcstod(buf, &end);
    return end == buf ? def : d;
}
std::string ini_str(const std::wstring& path, const char* key, const char* def) {
    wchar_t buf[260] = {};
    GetPrivateProfileStringW(L"skate", wide(key).c_str(), wide(def).c_str(), buf, 260, path.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out.push_back(*p < 128 ? static_cast<char>(*p) : '?');
    return out;
}

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            RLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        }
        return false;
    }
    return true;
}

// One synchronous LOS ray (as world_walls cast). 1 hit, 0 clear, -1 failed.
int cast(const vise::Vec3& a, const vise::Vec3& b, const vise::NativeHandle& ignore, vise::Vec3& at, vise::Vec3& n,
         int32_t flags) {
    const Cfg& cfg = S().cfg;
    vise::NativeCall c;
    c.push_vec3(a);
    c.push_vec3(b);
    c.push_i32(flags);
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
    return std::isfinite(at.x + at.y + at.z) ? 1 : -1;
}
int cast(const vise::Vec3& a, const vise::Vec3& b, const vise::NativeHandle& ignore, vise::Vec3& at, vise::Vec3& n) {
    return cast(a, b, ignore, at, n, S().cfg.flags);
}

// ---- polyline geometry -----------------------------------------------------------------------------------------

using clr::Seg;
Seg seg_of(const Rail& r, size_t i) {
    Seg s{r.pts[i], r.pts[i + 1], 0, 0, 0};
    s.L = std::hypot(s.b.x - s.a.x, s.b.y - s.a.y);
    if (s.L > 1e-5f) s.ux = (s.b.x - s.a.x) / s.L, s.uy = (s.b.y - s.a.y) / s.L;
    return s;
}
size_t nseg(const Rail& r) { return r.pts.size() < 2 ? 0 : r.pts.size() - 1; }

// Plan distance from (x, y) to the polyline; ztop = top height there, ux/uy = that segment's direction.
float closest(const Rail& r, float x, float y, float& ztop, float* ux = nullptr, float* uy = nullptr) {
    float best = INFINITY;
    ztop = NAN;
    for (size_t i = 0; i < nseg(r); ++i) {
        const Seg s = seg_of(r, i);
        float t = 0;
        if (s.L > 1e-5f) t = std::clamp(((x - s.a.x) * s.ux + (y - s.a.y) * s.uy) / s.L, 0.0f, 1.0f);
        const float cx = s.a.x + (s.b.x - s.a.x) * t, cy = s.a.y + (s.b.y - s.a.y) * t;
        const float d = std::hypot(x - cx, y - cy);
        if (d < best) {
            best = d;
            ztop = s.a.z + (s.b.z - s.a.z) * t;
            if (ux) *ux = s.ux;
            if (uy) *uy = s.uy;
        }
    }
    return best;
}

// Point at fraction f of the plan length (+ that segment's direction).
P3 point_at(const Rail& r, float f, float& ux, float& uy) {
    float want = std::clamp(f, 0.0f, 1.0f) * r.len;
    for (size_t i = 0; i < nseg(r); ++i) {
        const Seg s = seg_of(r, i);
        if (want <= s.L || i + 1 == nseg(r)) {
            const float t = s.L > 1e-5f ? std::clamp(want / s.L, 0.0f, 1.0f) : 0.0f;
            ux = s.ux, uy = s.uy;
            return {s.a.x + (s.b.x - s.a.x) * t, s.a.y + (s.b.y - s.a.y) * t, s.a.z + (s.b.z - s.a.z) * t};
        }
        want -= s.L;
    }
    ux = 1, uy = 0;
    return r.pts.empty() ? P3{0, 0, 0} : r.pts.front();
}

bool finish_rail(Rail& r) {
    std::vector<P3> clean;
    for (const P3& p : r.pts) {
        if (!std::isfinite(p.x + p.y + p.z)) return false;
        if (!clean.empty() && std::hypot(std::hypot(p.x - clean.back().x, p.y - clean.back().y), p.z - clean.back().z) < 0.005f)
            continue;
        clean.push_back(p);
    }
    r.pts.swap(clean);
    if (r.pts.size() < 2) return false;
    r.len = r.len3 = 0;
    for (size_t i = 0; i < nseg(r); ++i) {
        const Seg s = seg_of(r, i);
        r.len += s.L;
        r.len3 += std::hypot(s.L, s.b.z - s.a.z);
    }
    if (!(r.len > 0.3f)) return false;
    r.ax = r.pts.front().x, r.ay = r.pts.front().y, r.az = r.pts.front().z;
    r.bx = r.pts.back().x, r.by = r.pts.back().y, r.bz = r.pts.back().z;
    r.open_ok = r.kind == kKindCustom || !(S().cfg.verify && S().cfg.require_open);
    return true;
}

void push_tri(std::vector<SvHostTri>& out, const SvVec3& a, const SvVec3& b, const SvVec3& c, float wx, float wy,
              float wz, uint32_t material) {
    const float e1x = b.x - a.x, e1y = b.y - a.y, e1z = b.z - a.z;
    const float e2x = c.x - a.x, e2y = c.y - a.y, e2z = c.z - a.z;
    const float nx = e1y * e2z - e1z * e2y, ny = e1z * e2x - e1x * e2z, nz = e1x * e2y - e1y * e2x;
    if (nx * wx + ny * wy + nz * wz >= 0) out.push_back({a, b, c, material});
    else out.push_back({a, c, b, material});
}

// A rail as a mitred strip: flat top (the lip), two vertical sides `depth` deep, end caps, open below. A 2-point rail
// gives the 0.8.1 box (10 triangles); n points: 6 per segment + 4.
void strip(std::vector<SvHostTri>& out, const Rail& r) {
    const Cfg& cfg = S().cfg;
    const size_t n = r.pts.size();
    if (n < 2) return;
    const float hw = r.strip_w * 0.5f, d = r.kind == 0 ? std::min(r.depth, cfg.lip_depth) : r.depth;
    std::vector<float> ox(n), oy(n);  // left offset per vertex
    for (size_t i = 0; i < n; ++i) {
        float sx = 0, sy = 0;
        if (i > 0) {
            const Seg s = seg_of(r, i - 1);
            sx += -s.uy, sy += s.ux;
        }
        if (i + 1 < n) {
            const Seg s = seg_of(r, i);
            sx += -s.uy, sy += s.ux;
        }
        const float l = std::hypot(sx, sy);
        if (l < 1e-5f) {
            ox[i] = oy[i] = 0;
            continue;
        }
        sx /= l, sy /= l;
        float cosh = 1.0f;  // miter: 1 / cos(half the turn)
        if (i > 0 && i + 1 < n) {
            const Seg s = seg_of(r, i);
            cosh = std::max(0.5f, sx * -s.uy + sy * s.ux);
        }
        ox[i] = sx * hw / cosh, oy[i] = sy * hw / cosh;
    }
    const uint32_t m = r.material ? r.material : cfg.material;  // 2026-12-09 automesh: per-rail override
    auto L = [&](size_t i, float dz) { return SvVec3{r.pts[i].x + ox[i], r.pts[i].y + oy[i], r.pts[i].z + dz}; };
    auto R = [&](size_t i, float dz) { return SvVec3{r.pts[i].x - ox[i], r.pts[i].y - oy[i], r.pts[i].z + dz}; };
    for (size_t i = 0; i + 1 < n; ++i) {
        const Seg s = seg_of(r, i);
        if (s.L < 1e-5f) continue;
        push_tri(out, R(i, 0), R(i + 1, 0), L(i + 1, 0), 0, 0, 1, m);
        push_tri(out, R(i, 0), L(i + 1, 0), L(i, 0), 0, 0, 1, m);
        push_tri(out, L(i, 0), L(i + 1, 0), L(i + 1, -d), -s.uy, s.ux, 0, m);
        push_tri(out, L(i, 0), L(i + 1, -d), L(i, -d), -s.uy, s.ux, 0, m);
        push_tri(out, R(i, 0), R(i + 1, -d), R(i + 1, 0), s.uy, -s.ux, 0, m);
        push_tri(out, R(i, 0), R(i, -d), R(i + 1, -d), s.uy, -s.ux, 0, m);
    }
    const Seg s0 = seg_of(r, 0), s1 = seg_of(r, n - 2);
    push_tri(out, L(0, 0), L(0, -d), R(0, -d), -s0.ux, -s0.uy, 0, m);
    push_tri(out, L(0, 0), R(0, -d), R(0, 0), -s0.ux, -s0.uy, 0, m);
    push_tri(out, L(n - 1, 0), R(n - 1, -d), L(n - 1, -d), s1.ux, s1.uy, 0, m);
    push_tri(out, L(n - 1, 0), R(n - 1, 0), R(n - 1, -d), s1.ux, s1.uy, 0, m);
}

using clr::make_vol;  // 2026-12-09 clearfast: rail_clearance.cpp

void rebuild() {
    State& s = S();
    const Cfg& c = s.cfg;
    s.tris.clear();
    s.tri_kind.clear();
    s.tri_owner.clear();
    s.emit_order.clear();
    s.vols.clear();
    s.segs.clear();
    s.emitted = 0;
    s.near_lo[0] = s.near_lo[1] = INFINITY;
    s.near_hi[0] = s.near_hi[1] = -INFINITY;
    ++s.version;
    for (size_t i = 0; i < s.rails.size(); ++i) {
        const Rail& r = s.rails[i];
        if (!r.emitted()) continue;
        const size_t t0 = s.tris.size();
        strip(s.tris, r);
        const int32_t e = static_cast<int32_t>(s.emit_order.size());
        s.tri_kind.resize(s.tris.size(), r.kind == kKindCustom ? kPushCustom
                                         : r.kind == kKindEdge ? kPushEdge  // 2026-12-09 automesh
                                         : r.map_src ? static_cast<uint8_t>(16 + std::min<uint8_t>(r.map_src, 3))
                                                     : kPushRails);
        s.tri_owner.resize(s.tris.size(), e);
        (void)t0;
        s.emit_order.push_back(static_cast<uint32_t>(i));
        ++s.emitted;
        const float hw = r.strip_w * 0.5f, side = hw + c.clear_side;
        const bool left_open = (r.open_side & 1) != 0, right_open = (r.open_side & 2) != 0;
        for (size_t k = 0; k < nseg(r); ++k) {
            const Seg sg = seg_of(r, k);
            if (sg.L < 1e-5f) continue;
            SegNear sn{};
            sn.vol0 = static_cast<uint32_t>(s.vols.size());
            if (r.kind == 0 && !c.clear_lips_below) {
                // 0.8.7: lip pairs (ledge / coping tops) sit on real geometry: clear only above the top (burial). Carving
                // under them cut the top of bowl transitions, so the wheels met the strip's vertical side (a wall
                // hit) riding up to the coping.
                s.vols.push_back(make_vol(sg, side, side, 0.008f, c.clear_above, c.clear_end, static_cast<uint32_t>(i)));
            } else if (left_open && right_open) {
                s.vols.push_back(make_vol(sg, side, side, -c.clear_below, c.clear_above, c.clear_end, static_cast<uint32_t>(i)));
            } else {
                // one-sided: the flush surface on the closed side is kept (lip only on the open side)
                s.vols.push_back(make_vol(sg, side, side, 0.008f, c.clear_above, c.clear_end, static_cast<uint32_t>(i)));
                s.vols.push_back(make_vol(sg, left_open ? side : hw, right_open ? side : hw, -c.clear_below, 0.008f,
                                          c.clear_end, static_cast<uint32_t>(i)));
            }
            sn.nvol = static_cast<uint32_t>(s.vols.size()) - sn.vol0;
            sn.lo[0] = std::min(sg.a.x, sg.b.x) - 0.25f, sn.hi[0] = std::max(sg.a.x, sg.b.x) + 0.25f;
            sn.lo[1] = std::min(sg.a.y, sg.b.y) - 0.25f, sn.hi[1] = std::max(sg.a.y, sg.b.y) + 0.25f;
            sn.lo[2] = std::min(sg.a.z, sg.b.z) - 0.30f, sn.hi[2] = std::max(sg.a.z, sg.b.z) + 0.60f;
            for (uint32_t v = sn.vol0; v < sn.vol0 + sn.nvol; ++v)
                for (int a = 0; a < 3; ++a)
                    sn.lo[a] = std::min(sn.lo[a], s.vols[v].lo[a]), sn.hi[a] = std::max(sn.hi[a], s.vols[v].hi[a]);
            for (int a = 0; a < 2; ++a) s.near_lo[a] = std::min(s.near_lo[a], sn.lo[a]), s.near_hi[a] = std::max(s.near_hi[a], sn.hi[a]);
            s.segs.push_back(sn);
        }
    }
}

uint32_t call_verbose(SvSetVerboseLogFn fn, void* rt) {
    __try {
        return fn(rt, 1u);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0xFFFFFFFFu;
    }
}

const char* kind_name(uint8_t k) {
    static const char* const n[] = {"lip", "tube", "prop", "live prop", "custom", "edge"};  // 2026-12-09 automesh: edge
    return k < 6 ? n[k] : "?";
}
const char* profile_name(uint8_t p) { return p == 1 ? "ledge-edge" : p == 2 ? "coping" : "tube"; }
const char* open_name(uint8_t o) { return o == 3 ? "both" : o == 1 ? "left" : o == 2 ? "right" : "none"; }

// One verify probe of rail r (9 per rail): at 1/4, 1/2, 3/4 of its plan length, a vertical LOS probe across its top
// on the centre line and one either side, (width / 2 + 0.12) m out.
void verify_step(Rail& r, const vise::NativeHandle& ped) {
    State& s = S();
    static const float kFrac[3] = {0.25f, 0.5f, 0.75f};
    const int k = r.verify_next++;
    const int kind = k % 3;
    float ux = 1, uy = 0;
    const P3 c = point_at(r, kFrac[k / 3], ux, uy);
    const float w = r.kind == kKindCustom ? r.strip_w : r.width;
    const float off = kind == 0 ? 0.0f : (w * 0.5f + 0.12f) * (kind == 1 ? 1.0f : -1.0f);
    const float x = c.x - uy * off, y = c.y + ux * off, z = c.z;
    vise::Vec3 at{}, n{};
    ++s.sec.probes;
    const int hit = cast({x, y, z + 0.6f}, {x, y, z - 0.6f}, ped, at, n);
    if (hit < 0) {
        ++s.sec.probe_failed;
    } else if (kind == 0) {
        ++r.vsamples;
        if (hit == 1 && std::fabs(at.z - z) <= s.cfg.align_tol) {
            ++r.vhits;
            r.vdz_sum += at.z - z;
        }
    } else if (hit == 0 || at.z < z - 0.10f) {
        ++(kind == 1 ? r.vleft : r.vright);
    }
    if (r.verify_next >= 9) {
        r.verify_state = 2;
        if (r.kind == kKindCustom) {
            r.open_ok = true;  // user-defined: never gated
            if (r.profile != 0 && r.side_cfg == 0) {  // auto side for ledge edge / coping
                const uint8_t o = static_cast<uint8_t>((r.vleft >= 2 ? 1 : 0) | (r.vright >= 2 ? 2 : 0));
                r.open_side = o == 1 || o == 2 ? o : 3;
            }
        } else {
            r.open_ok = !s.cfg.require_open || (r.vleft >= 2 && r.vright >= 2);
        }
        ++s.verified;
        if (r.vhits > 0) ++s.verified_seen;
        if (r.vhits >= 2) ++s.aligned;
        if (r.open_ok) {
            s.set_dirty = true;
            s.push_pending = true;
        }
        RLOGV("verify %s [%s] (%.2f, %.2f, %.2f)->(%.2f, %.2f, %.2f) %.2f m w %.2f: GTA collision on the top line at "
              "%d/%d centre samples within %.0f cm -> %s (mean dz %+.3f m); open (drop > 0.10 m) left %d/3, right %d/3 "
              "-> %s%s%s",
              r.src.c_str(), kind_name(r.kind), r.ax, r.ay, r.az, r.bx, r.by, r.bz, r.len, w, r.vhits, r.vsamples,
              s.cfg.align_tol * 100.0f,
              r.vhits >= 2 ? "ALIGNED" : r.vhits == 1 ? "partly aligned" : "NOT aligned (visual only, offset, or other flags)",
              r.vhits ? r.vdz_sum / static_cast<float>(r.vhits) : 0.0f, r.vleft, r.vright,
              r.open_ok ? "EMITTED" : "not emitted (a side is not open: ledge / coping / edge)",
              r.kind == kKindCustom ? "; custom, open side for the clearance: " : "",
              r.kind == kKindCustom ? open_name(r.open_side) : "");
    }
}

double qpc_us(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
    return static_cast<double>(b.QuadPart - a.QuadPart) * 1e6 / static_cast<double>(S().freq.QuadPart);
}
double qpc_since(const LARGE_INTEGER& a) {
    LARGE_INTEGER b;
    QueryPerformanceCounter(&b);
    return qpc_us(a, b);
}

// ---- 0.8.1 live props ----------------------------------------------------------------------------------------

void qrot(const float q[4], const float v[3], float o[3]) {  // q * v * q^-1, q = (x, y, z, w)
    const float qx = q[0], qy = q[1], qz = q[2], qw = q[3];
    const float tx = 2 * (qy * v[2] - qz * v[1]), ty = 2 * (qz * v[0] - qx * v[2]), tz = 2 * (qx * v[1] - qy * v[0]);
    o[0] = v[0] + qw * tx + (qy * tz - qz * ty);
    o[1] = v[1] + qw * ty + (qz * tx - qx * tz);
    o[2] = v[2] + qw * tz + (qx * ty - qy * tx);
}

const rails_data::RailTemplate* find_template(uint64_t model) {
    for (const rails_data::RailTemplate& t : rails_data::table().templates) {
        if (t.count && (t.model == model || (model >> 32 == 0 && static_cast<uint32_t>(model) == t.joaat))) return &t;
    }
    return nullptr;
}

int find_static(uint64_t model, float x, float y, float z) {
    const std::vector<rails_data::StaticProp>& statics = rails_data::table().statics;
    for (size_t i = 0; i < statics.size(); ++i) {
        const rails_data::StaticProp& p = statics[i];
        if (p.model == model && std::fabs(p.x - x) < 0.5f && std::fabs(p.y - y) < 0.5f && std::fabs(p.z - z) < 0.5f)
            return static_cast<int>(i);
    }
    return -1;
}

Rail table_rail(float ax, float ay, float az, float bx, float by, float bz, float width, uint8_t kind) {
    Rail r;
    r.pts = {{ax, ay, az}, {bx, by, bz}};
    r.width = width;
    r.kind = kind;
    r.strip_w = S().cfg.box_width;
    r.depth = S().cfg.box_depth;
    return r;
}

void props_scan() {
    State& s = S();
    if (!std::isfinite(s.px + s.py + s.pz)) return;
    ++s.props_scans;
    vise::NativeCall c;
    c.push_i32(1);
    if (!nat(nh::CREATE_ITEMSET, c, "CREATE_ITEMSET")) return void(++s.props_failed);
    const uint64_t set = c.return_u64(0);
    vise::NativeCall v;
    v.push_u64(set);
    if (!nat(nh::IS_ITEMSET_VALID, v, "IS_ITEMSET_VALID") || !v.return_bool(0)) {
        ++s.props_failed;
        RLOGW("props scan: CREATE_ITEMSET gave an invalid set (0x%llX)", static_cast<unsigned long long>(set));
        return;
    }
    vise::NativeCall q;
    q.push_vec3({s.px, s.py, s.pz});
    q.push_f32(s.cfg.props_radius);
    q.push_u64(set);
    q.push_i32(3);
    const int count = nat(nh::GET_ENTITIES_NEAR_POINT, q, "_GET_ENTITIES_NEAR_POINT") ? q.return_i32(0) : -1;
    int read = 0, valid = 0, matched = 0, at_static = 0, added = 0, refreshed = 0, no_quat = 0;
    std::unordered_map<uint64_t, int> hist;
    const ULONGLONG now = GetTickCount64();
    for (int i = 0; i < std::min(count, s.cfg.props_max); ++i) {
        vise::NativeCall it;
        it.push_i32(i);
        it.push_u64(set);
        if (!nat(nh::GET_INDEXED_ITEM_IN_ITEMSET, it, "GET_INDEXED_ITEM_IN_ITEMSET")) break;
        const uint64_t item = it.return_u64(0);
        ++read;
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
        ++valid;
        ++hist[model];
        const rails_data::RailTemplate* t = find_template(model);
        if (!t) continue;
        ++matched;
        vise::NativeCall co;
        co.push_handle(h);
        co.push_bool(false);
        if (!nat(nh::GET_ENTITY_COORDS, co, "GET_ENTITY_COORDS")) continue;
        const vise::Vec3 p = co.return_vec3(0);
        alignas(16) uint64_t qc[4] = {};
        vise::NativeCall gq;
        gq.push_handle(h);
        for (int k = 0; k < 4; ++k) gq.push_u64(reinterpret_cast<uint64_t>(&qc[k]));
        float qe[4] = {0, 0, 0, 1};
        if (nat(nh::GET_ENTITY_QUATERNION, gq, "GET_ENTITY_QUATERNION"))
            for (int k = 0; k < 4; ++k) std::memcpy(&qe[k], &qc[k], 4);
        const float qn = qe[0] * qe[0] + qe[1] * qe[1] + qe[2] * qe[2] + qe[3] * qe[3];
        if (!(std::fabs(qn - 1.0f) < 0.02f)) {
            ++no_quat;
            continue;
        }
        const int st = find_static(model, p.x, p.y, p.z);
        if (st >= 0) {
            ++at_static;
            const rails_data::StaticProp& sp = rails_data::table().statics[static_cast<size_t>(st)];
            const float dot = qe[0] * sp.qx + qe[1] * sp.qy + qe[2] * sp.qz + qe[3] * sp.qw;
            const float dotc = -qe[0] * sp.qx - qe[1] * sp.qy - qe[2] * sp.qz + qe[3] * sp.qw;
            if (std::fabs(dot) > 0.995f) ++s.quat_same;
            else if (std::fabs(dotc) > 0.995f) ++s.quat_conj;
            if (s.static_logged.size() < rails_data::table().statics.size()) s.static_logged.resize(rails_data::table().statics.size());
            if (!s.static_logged[st]) {
                s.static_logged[st] = 1;
                RLOGI("props: %s at (%.2f, %.2f, %.2f) is static placement #%d (table (%.2f, %.2f, %.2f)); engine "
                      "quaternion (%.4f, %.4f, %.4f, %.4f) vs table (conjugated ymap) (%.4f, %.4f, %.4f, %.4f): |dot| "
                      "%.4f, with the engine one conjugated %.4f -> %s",
                      t->name, p.x, p.y, p.z, st, sp.x, sp.y, sp.z, qe[0], qe[1], qe[2], qe[3], sp.qx, sp.qy, sp.qz,
                      sp.qw, std::fabs(dot), std::fabs(dotc),
                      std::fabs(dot) > 0.995f ? "SAME (table transform confirmed)"
                      : std::fabs(dotc) > 0.995f ? "CONJUGATE (engine reports the inverse)" : "DIFFERENT");
            }
            if (s.cfg.props_static_skip) continue;
        }
        float qw4[4] = {qe[0], qe[1], qe[2], qe[3]};
        if (s.quat_conj > s.quat_same) qw4[0] = -qw4[0], qw4[1] = -qw4[1], qw4[2] = -qw4[2];
        const uint64_t pk = (static_cast<uint64_t>(static_cast<int64_t>(std::lround(p.x * 10.0f)) & 0xFFFFF) << 40) ^
                            (static_cast<uint64_t>(static_cast<int64_t>(std::lround(p.y * 10.0f)) & 0xFFFFF) << 20) ^
                            (static_cast<uint64_t>(static_cast<int64_t>(std::lround(p.z * 10.0f)) & 0xFFFFF));
        const uint64_t key = model * 0x9E3779B97F4A7C15ull ^ pk;
        bool known = false;
        for (Rail& r : s.rails)
            if (r.kind == 3 && (r.key & ~0xFFull) == (key & ~0xFFull)) {
                r.seen = now;
                known = true;
            }
        if (known) {
            ++refreshed;
            continue;
        }
        for (unsigned k = 0; k < t->count; ++k) {
            const rails_data::TemplateRail& tr = rails_data::table().template_rails[static_cast<size_t>(t->first) + k];
            const float la[3] = {tr.ax, tr.ay, tr.az}, lb[3] = {tr.bx, tr.by, tr.bz};
            float wa[3], wb[3];
            qrot(qw4, la, wa);
            qrot(qw4, lb, wb);
            Rail r = table_rail(wa[0] + p.x, wa[1] + p.y, wa[2] + p.z, wb[0] + p.x, wb[1] + p.y, wb[2] + p.z, tr.width, 3);
            r.key = (key & ~0xFFull) | k;
            r.seen = now;
            char b[96];
            std::snprintf(b, sizeof(b), "%s@(%.1f,%.1f)#%u", t->name, p.x, p.y, k);
            r.src = b;
            if (finish_rail(r)) {
                s.rails.push_back(std::move(r));
                ++added;
            }
        }
    }
    vise::NativeCall d;
    d.push_u64(set);
    nat(nh::DESTROY_ITEMSET, d, "DESTROY_ITEMSET");
    size_t dropped = 0;
    const ULONGLONG stale = static_cast<ULONGLONG>(s.cfg.props_ms) * 3 + 500;
    for (size_t i = s.rails.size(); i-- > 0;)
        if (s.rails[i].kind == 3 && now - s.rails[i].seen > stale) {
            if (s.rails[i].emitted()) s.push_pending = true;
            s.rails.erase(s.rails.begin() + static_cast<std::ptrdiff_t>(i));
            ++dropped;
        }
    if (added || dropped) s.set_dirty = true;
    if (!s.props_first_logged || added || dropped) {
        RLOGI("props scan %u at (%.1f, %.1f) r %.0f m: %d entities (read %d, valid %d), %d with a rail template (%d at "
              "a static placement, %d refreshed, %d without a quaternion) -> %d live rails added, %zu dropped; "
              "quaternion votes same %d / conjugate %d",
              s.props_scans, s.px, s.py, s.cfg.props_radius, count, read, valid, matched, at_static, refreshed, no_quat,
              added, dropped, s.quat_same, s.quat_conj);
    }
    if (!s.props_first_logged) {
        s.props_first_logged = true;
        std::vector<std::pair<int, uint64_t>> top;
        for (const auto& kv : hist) top.push_back({kv.second, kv.first});
        std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::string line;
        for (size_t i = 0; i < top.size() && i < 12; ++i) {
            char b[48];
            std::snprintf(b, sizeof(b), "%s0x%016llX x%d", i ? ", " : "", static_cast<unsigned long long>(top[i].second),
                          top[i].first);
            line += b;
        }
        RLOGI("props scan: first scan models (name64, vicerpf whatis): %s", line.empty() ? "none" : line.c_str());
    }
}

// ---- 0.8.2 clearance ------------------------------------------------------------------------------------------

// Poly, clip, poly_area, box_overlap, subtract: rail_clearance.cpp (2026-12-09 clearfast, unchanged)

uint64_t hash_tris(const std::vector<SvHostTri>& v, uint64_t h) {
    h ^= v.size() * 0x9E3779B97F4A7C15ull;
    const uint64_t* w = reinterpret_cast<const uint64_t*>(v.data());
    const size_t n = v.size() * sizeof(SvHostTri) / 8;
    for (size_t i = 0; i < n; ++i) h = (h ^ w[i]) * 1099511628211ull;
    return h;
}

std::string kinds_text(uint32_t bits) {
    static const char* const n[16] = {"heightfield", "fine", "walls", "top strips", "rails", "baked", "world cache",
                                      "marker", "baked(high)", "kind9", "kind10", "custom rails", "kind12",
                                      "baked(low)", "baked(medium)", "baked(prebake)"};  // 0.8.5: 13-15 (section 27)
    std::string out;
    for (int k = 0; k < 16; ++k)
        if (bits & (1u << k)) {
            if (!out.empty()) out += "+";
            out += n[k];
        }
    return out.empty() ? "-" : out;
}

// ---- runtime check (audit) ------------------------------------------------------------------------------------

struct V3 {
    float x, y, z;
};

bool ray_tri(const V3& o, const V3& d, float len, const SvHostTri& t) {
    const V3 e1{t.b.x - t.a.x, t.b.y - t.a.y, t.b.z - t.a.z}, e2{t.c.x - t.a.x, t.c.y - t.a.y, t.c.z - t.a.z};
    const V3 p{d.y * e2.z - d.z * e2.y, d.z * e2.x - d.x * e2.z, d.x * e2.y - d.y * e2.x};
    const float det = e1.x * p.x + e1.y * p.y + e1.z * p.z;
    if (std::fabs(det) < 1e-9f) return false;
    const float inv = 1.0f / det;
    const V3 s{o.x - t.a.x, o.y - t.a.y, o.z - t.a.z};
    const float u = (s.x * p.x + s.y * p.y + s.z * p.z) * inv;
    if (u < 0 || u > 1) return false;
    const V3 qv{s.y * e1.z - s.z * e1.y, s.z * e1.x - s.x * e1.z, s.x * e1.y - s.y * e1.x};
    const float vv = (d.x * qv.x + d.y * qv.y + d.z * qv.z) * inv;
    if (vv < 0 || u + vv > 1) return false;
    const float tt = (e2.x * qv.x + e2.y * qv.y + e2.z * qv.z) * inv;
    return tt > 0 && tt <= len;
}

uint32_t ray_kind(const AuditGrid& g, const Snap& sn, int32_t own, const V3& o, const V3& d, float len) {
    const float ex = o.x + d.x * len, ey = o.y + d.y * len;
    const int x0 = static_cast<int>(std::floor(std::min(o.x, ex) / g.cell)), x1 = static_cast<int>(std::floor(std::max(o.x, ex) / g.cell));
    const int y0 = static_cast<int>(std::floor(std::min(o.y, ey) / g.cell)), y1 = static_cast<int>(std::floor(std::max(o.y, ey) / g.cell));
    for (int x = x0; x <= x1; ++x)
        for (int y = y0; y <= y1; ++y) {
            auto it = g.m.find(AuditGrid::key(x, y));
            if (it == g.m.end()) continue;
            for (uint32_t i : it->second) {
                if (sn.owner[i] == own) continue;
                if (ray_tri(o, d, len, sn.tris[i])) {
                    // 2026-12-09 map rails count as rails; 2026-12-09 worldcache: world cache tiles (push kind 21) as bit 6
                    const uint8_t k = sn.kinds[i];
                    return 1u << (k == 21 ? 6u : k >= kPushMapGeom ? 4u : std::min<uint32_t>(k, 15u));
                }
            }
        }
    return 0;
}

struct RailResult {
    uint8_t lip[2] = {0, 0}, lip_n[2] = {0, 0};
    float unburied = 0;
    uint32_t bury = 0, side = 0;
    bool ok = false;
};

// The runtime's lip / burial rules on one rail (polyline: lip samples at 1/4, 1/2, 3/4 of every segment, burial run
// chained over segments and reset at turns >= 35 deg).
RailResult audit_rail(const AuditGrid& g, const Snap& sn, int32_t e) {
    const RailGeo& rg = sn.rails[static_cast<size_t>(e)];
    RailResult res;
    const float hw = rg.hw;
    for (int side = 0; side < 2; ++side) {
        const float sg = side == 0 ? 1.0f : -1.0f;
        float run = 0, best = 0;
        float pux = 0, puy = 0, puz = 0;
        for (size_t k = 0; k + 1 < rg.pts.size(); ++k) {
            const P3 a = rg.pts[k], b = rg.pts[k + 1];
            const float dx = b.x - a.x, dy = b.y - a.y, dz = b.z - a.z;
            const float L = std::hypot(dx, dy), L3 = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (L < 1e-5f) continue;
            const float ux = dx / L, uy = dy / L, sx = -uy, sy = ux;
            if (k > 0 && L3 > 1e-5f) {
                const float c = (pux * dx + puy * dy + puz * dz) / L3;
                if (c < std::cos(kChainDeg * kPi / 180.0f)) run = 0;  // the runtime splits here
            }
            if (L3 > 1e-5f) pux = dx / L3, puy = dy / L3, puz = dz / L3;
            const V3 out{sx * sg, sy * sg, 0};
            static const float kS[3] = {0.25f, 0.5f, 0.75f};
            for (float f : kS) {
                const V3 p{a.x + dx * f + out.x * hw, a.y + dy * f + out.y * hw, a.z + dz * f};
                const V3 down{p.x + out.x * kProbeOut, p.y + out.y * kProbeOut, p.z + kInch};
                uint32_t kk = ray_kind(g, sn, e, down, {0, 0, -1}, kInch + kMinDrop);
                if (!kk) {
                    const V3 across{p.x - out.x * kInch, p.y - out.y * kInch, p.z + kWallUp};
                    kk = ray_kind(g, sn, e, across, out, 2.0f * kInch + kProbeOut);
                }
                ++res.lip_n[side];
                if (kk) res.side |= kk;
                else ++res.lip[side];
            }
            const int steps = std::clamp(static_cast<int>(L3 / 0.05f), 1, 400);
            const float step_len = L3 / static_cast<float>(steps);
            for (int i = 0; i <= steps; ++i) {
                if (k > 0 && i == 0) continue;  // the joint was the previous segment's last sample
                const float f = static_cast<float>(i) / static_cast<float>(steps);
                const V3 p{a.x + dx * f + out.x * hw, a.y + dy * f + out.y * hw, a.z + dz * f + 0.5f * kInch};
                uint32_t kk = 0;
                for (int o = -1; o <= 1 && !kk; ++o)
                    kk = ray_kind(g, sn, e, {p.x + sx * kBuriedSide * static_cast<float>(o),
                                             p.y + sy * kBuriedSide * static_cast<float>(o), p.z},
                                  {0, 0, 1}, kClearance);
                if (kk) {
                    res.bury |= kk;
                    run = 0;
                } else {
                    run += (i || k) ? step_len : 0.0f;
                    best = std::max(best, run);
                }
            }
        }
        res.unburied = std::max(res.unburied, best);
    }
    auto pass = [&](int sd) { return res.lip_n[sd] > 0 && res.lip[sd] * 3 >= res.lip_n[sd] * 2; };
    res.ok = (pass(0) || pass(1)) && res.unburied >= kMinRail;
    return res;
}

void audit_start(Snap&& sn) {
    State& s = S();
    AuditJob& j = s.job;
    j = AuditJob{};
    j.active = true;
    j.snap = std::move(sn);
    j.number = ++s.audits;
}

void audit_finish() {
    State& s = S();
    AuditJob& j = s.job;
    const Snap& sn = j.snap;
    RLOGI("runtime check %u (%s clearance): %zu emitted rails vs %zu triangles near them: %u ACCEPTED, %u rejected "
          "(%u no lip: side closed by %s; %u buried by %s; %u too short)%s | %.0f us over %d ticks (budget %d us a tick)",
          j.number, sn.before ? "BEFORE" : "after", sn.rails.size(), sn.tris.size(), j.acc, j.rej, j.closed_n,
          kinds_text(j.side_all).c_str(), j.buried_n, kinds_text(j.bury_all).c_str(), j.short_n,
          sn.before ? ""
                    : (std::string(" | clearance: ") + std::to_string(sn.removed) + " triangles removed, " +
                       std::to_string(sn.clipped) + " clipped into " + std::to_string(sn.pieces) + " pieces (" +
                       kinds_text(sn.clear_kinds) + ")")
                          .c_str(),
          j.us, j.ticks, s.cfg.audit_budget_us);
    j.active = false;
}

// Budgeted slice of the running check (tick).
void audit_step() {
    State& s = S();
    if (!s.job.active) {
        if (s.pending.empty()) return;
        Snap sn = std::move(s.pending.front());
        s.pending.erase(s.pending.begin());
        audit_start(std::move(sn));
    }
    AuditJob& j = s.job;
    LARGE_INTEGER t0;
    QueryPerformanceCounter(&t0);
    const double budget = static_cast<double>(s.cfg.audit_budget_us);
    ++j.ticks;
    while (j.active) {
        if (j.phase == 0) {
            const size_t end = std::min(j.snap.tris.size(), j.build_i + 1500);
            for (; j.build_i < end; ++j.build_i) {
                const SvHostTri& t = j.snap.tris[j.build_i];
                const float lx = std::min({t.a.x, t.b.x, t.c.x}), hx = std::max({t.a.x, t.b.x, t.c.x});
                const float ly = std::min({t.a.y, t.b.y, t.c.y}), hy = std::max({t.a.y, t.b.y, t.c.y});
                if (!std::isfinite(lx + hx + ly + hy)) continue;
                const int x0 = static_cast<int>(std::floor(lx / j.grid.cell)), x1 = static_cast<int>(std::floor(hx / j.grid.cell));
                const int y0 = static_cast<int>(std::floor(ly / j.grid.cell)), y1 = static_cast<int>(std::floor(hy / j.grid.cell));
                if ((x1 - x0 + 1) * (y1 - y0 + 1) > 1600) continue;
                for (int x = x0; x <= x1; ++x)
                    for (int y = y0; y <= y1; ++y) j.grid.m[AuditGrid::key(x, y)].push_back(static_cast<uint32_t>(j.build_i));
            }
            if (j.build_i >= j.snap.tris.size()) j.phase = 1;
        } else if (j.rail_i < j.snap.rails.size()) {
            const int32_t e = static_cast<int32_t>(j.rail_i++);
            const RailGeo& rg = j.snap.rails[static_cast<size_t>(e)];
            const RailResult res = audit_rail(j.grid, j.snap, e);
            const bool lip_ok = res.lip[0] * 3 >= res.lip_n[0] * 2 || res.lip[1] * 3 >= res.lip_n[1] * 2;
            if (res.ok) ++j.acc;
            else {
                ++j.rej;
                if (!lip_ok) ++j.closed_n;
                else if (res.bury) ++j.buried_n;
                else ++j.short_n;
            }
            j.bury_all |= res.bury;
            j.side_all |= res.side;
            const bool valid = j.snap.version == s.version && rg.rail < s.rails.size();
            Rail* r = valid ? &s.rails[rg.rail] : nullptr;
            if (j.snap.before) {
                if (r) r->audit_before = static_cast<int8_t>(res.ok ? 1 : 0);
                if (!res.ok && j.logged_lines < 20) {
                    ++j.logged_lines;
                    RLOGI("runtime check (BEFORE clearance) %s [%s] %.2f m: REJECTED | lip left %u/%u, right %u/%u (side "
                          "closed by %s) | longest unburied %.2f m (buried by %s)",
                          rg.src.c_str(), kind_name(rg.kind), rg.len3, res.lip[0], res.lip_n[0], res.lip[1],
                          res.lip_n[1], kinds_text(res.side).c_str(), res.unburied, kinds_text(res.bury).c_str());
                }
            } else if (r) {
                const int8_t st = static_cast<int8_t>(res.ok ? 1 : 0);
                if (st != r->audit || res.bury != r->bury_kinds || res.side != r->side_kinds) {
                    ++j.changed;
                    if (j.logged_lines < 40) {
                        ++j.logged_lines;
                        RLOGI("runtime check %s [%s] (%.2f, %.2f, %.2f)->(%.2f, %.2f, %.2f) %.2f m: %s | lip left %u/%u, "
                              "right %u/%u (side closed by %s) | longest unburied %.2f of %.2f m (buried by %s) | "
                              "clearance clipped %u triangles here (%s)%s",
                              r->src.c_str(), kind_name(r->kind), r->ax, r->ay, r->az, r->bx, r->by, r->bz, r->len3,
                              res.ok ? "ACCEPTED (the runtime will find it)" : "REJECTED", res.lip[0], res.lip_n[0],
                              res.lip[1], res.lip_n[1], kinds_text(res.side).c_str(), res.unburied, r->len3,
                              kinds_text(res.bury).c_str(), r->clear_n, kinds_text(r->clear_kinds).c_str(),
                              r->audit_before == 0 && res.ok ? " (rejected before the clearance)" : "");
                    }
                }
                r->audit = st;
                r->lip_l = res.lip[0], r->lip_r = res.lip[1];
                r->unburied = res.unburied;
                r->bury_kinds = res.bury, r->side_kinds = res.side;
            }
        } else {
            j.us += qpc_since(t0);
            audit_finish();
            return;
        }
        if (qpc_since(t0) >= budget) break;
    }
    j.us += qpc_since(t0);
}

void write_dump(const std::vector<SvHostTri>& all, const std::vector<uint8_t>& kinds) {
    State& s = S();
    ++s.dumps;
    wchar_t name[64];
    std::swprintf(name, 64, L"\\hostworld_%u.bin", s.dumps);
    const std::wstring p = s.skate_dir + name, pk = s.skate_dir + std::wstring(name) + L".kinds";
    FILE* f = nullptr;
    bool ok = _wfopen_s(&f, p.c_str(), L"wb") == 0 && f;
    if (ok) {
        ok = std::fwrite(all.data(), sizeof(SvHostTri), all.size(), f) == all.size();
        std::fclose(f);
    }
    FILE* fk = nullptr;
    if (ok && _wfopen_s(&fk, pk.c_str(), L"wb") == 0 && fk) {
        std::fwrite(kinds.data(), 1, kinds.size(), fk);
        std::fclose(fk);
    }
    RLOGI("dump: host world %s: %zu triangles -> plugins\\skate\\hostworld_%u.bin (+ .kinds); replay offline with "
          "code/tools/re/skate_rail_census <file> (the runtime's rail finder)",
          ok ? "written" : "FAILED", all.size(), s.dumps);
}

// ---- 0.8.2 custom rails ----------------------------------------------------------------------------------------

P3 catmull(const P3& p0, const P3& p1, const P3& p2, const P3& p3, float t) {
    const float t2 = t * t, t3 = t2 * t;
    auto f = [&](float a, float b, float c, float d) {
        return 0.5f * ((2 * b) + (-a + c) * t + (2 * a - 5 * b + 4 * c - d) * t2 + (-a + 3 * b - 3 * c + d) * t3);
    };
    return {f(p0.x, p1.x, p2.x, p3.x), f(p0.y, p1.y, p2.y, p3.y), f(p0.z, p1.z, p2.z, p3.z)};
}

std::vector<P3> sample_points(const std::vector<P3>& w, bool cat, float step) {
    std::vector<P3> out;
    if (w.size() < 2) return w;
    step = std::max(0.02f, step);
    out.push_back(w[0]);
    for (size_t i = 0; i + 1 < w.size(); ++i) {
        const P3 a = w[i], b = w[i + 1];
        const float chord = std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y) + (b.z - a.z) * (b.z - a.z));
        if (!cat || w.size() == 2) {
            const int n = std::max(1, static_cast<int>(std::ceil(chord / step)));
            for (int k = 1; k <= n; ++k) {
                const float t = static_cast<float>(k) / static_cast<float>(n);
                out.push_back({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t});
            }
        } else {
            const P3 p0 = i > 0 ? w[i - 1] : P3{2 * a.x - b.x, 2 * a.y - b.y, 2 * a.z - b.z};
            const P3 p3 = i + 2 < w.size() ? w[i + 2] : P3{2 * b.x - a.x, 2 * b.y - a.y, 2 * b.z - a.z};
            const int n = std::max(2, static_cast<int>(std::ceil(chord / step)));
            for (int k = 1; k <= n; ++k) out.push_back(catmull(p0, a, b, p3, static_cast<float>(k) / static_cast<float>(n)));
        }
    }
    return out;
}

std::vector<P3> world_points(const CustomDef& d) {
    if (!d.framed) return d.pts;
    std::vector<P3> w;
    const float h = d.heading_deg * kPi / 180.0f, c = std::cos(h), sn = std::sin(h);
    for (const P3& p : d.pts) {
        if (d.use_q) {
            const float v[3] = {p.x, p.y, p.z};
            float o[3];
            qrot(d.q, v, o);
            w.push_back({d.fx + o[0], d.fy + o[1], d.fz + o[2]});
        } else {
            w.push_back({d.fx + p.x * c - p.y * sn, d.fy + p.x * sn + p.y * c, d.fz + p.z});
        }
    }
    return w;
}

struct Validation {
    float len3 = 0, max_bend = 0, max_slope = 0, min_seg = INFINITY;
    int bends_split = 0;
};
Validation validate(const std::vector<P3>& pts) {
    Validation v;
    float pdx = 0, pdy = 0, pdz = 0;
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        const float dx = pts[i + 1].x - pts[i].x, dy = pts[i + 1].y - pts[i].y, dz = pts[i + 1].z - pts[i].z;
        const float L3 = std::sqrt(dx * dx + dy * dy + dz * dz), L = std::hypot(dx, dy);
        if (L3 < 1e-6f) continue;
        v.len3 += L3;
        v.min_seg = std::min(v.min_seg, L3);
        v.max_slope = std::max(v.max_slope, std::atan2(std::fabs(dz), L) * 180.0f / kPi);
        if (i > 0) {
            const float c = std::clamp((pdx * dx + pdy * dy + pdz * dz) / L3, -1.0f, 1.0f);
            const float a = std::acos(c) * 180.0f / kPi;
            v.max_bend = std::max(v.max_bend, a);
            if (a >= kChainDeg) ++v.bends_split;
        }
        pdx = dx / L3, pdy = dy / L3, pdz = dz / L3;
    }
    return v;
}

uint8_t parse_profile(const std::string& t) {
    if (t == "ledge-edge" || t == "ledge" || t == "ledge_edge") return 1;
    if (t == "coping") return 2;
    return 0;
}
int8_t parse_side(const std::string& t) {
    if (t == "left") return 1;
    if (t == "right") return 2;
    if (t == "both") return 3;
    return 0;
}
const char* side_text(int8_t s) { return s == 1 ? "left" : s == 2 ? "right" : s == 3 ? "both" : "auto"; }

// Rebuilds the custom rails (kind 4) of s.rails from s.defs; logs the validation per rail.
void apply_defs(const char* why) {
    State& s = S();
    const Cfg& c = s.cfg;
    s.rails.erase(std::remove_if(s.rails.begin(), s.rails.end(), [](const Rail& r) { return r.kind == kKindCustom; }),
                  s.rails.end());
    int ok = 0, bad = 0, off = 0;
    for (const CustomDef& d : s.defs) {
        const std::vector<P3> w = world_points(d);
        Rail r;
        r.kind = kKindCustom;
        r.pts = sample_points(w, d.catmull, d.step);
        r.width = r.strip_w = std::clamp(d.width, 0.02f, 0.30f);
        r.depth = std::max(0.10f, d.drop);
        r.profile = d.profile;
        r.side_cfg = d.side;
        r.open_side = d.profile == 0 ? 3 : d.side == 1 ? 1 : d.side == 2 ? 2 : 3;
        r.src = "custom:" + d.name;
        r.active = d.enabled && s.custom_on.load() && c.custom;
        const bool good = finish_rail(r);
        if (!good) {
            ++bad;
            RLOGW("custom rail '%s': INVALID (%zu points after sampling; needs >= 2 finite points and > 0.3 m in plan) - "
                  "skipped",
                  d.name.c_str(), r.pts.size());
            continue;
        }
        const Validation v = validate(r.pts);
        RLOGI("custom rail '%s'%s: %zu control points%s -> %zu samples (%s, step %.2f m), length %.2f m (plan %.2f m), "
              "max bend %.1f deg between samples (%d >= %.0f deg: %s), max slope %.1f deg, shortest piece %.3f m, profile "
              "%s w %.3f m drop %.2f m, open side %s%s",
              d.name.c_str(), d.enabled ? "" : " (disabled)", d.pts.size(),
              d.framed ? " (frame-relative)" : "", r.pts.size(), d.catmull ? "catmull" : "linear", d.step, v.len3, r.len,
              v.max_bend, v.bends_split, kChainDeg,
              v.bends_split ? "the runtime splits the rail there" : "one chained rail", v.max_slope, v.min_seg,
              profile_name(d.profile), r.strip_w, r.depth, side_text(d.side),
              v.max_slope > 35.0f ? "; WARNING: steeper than 35 deg" : "");
        if (!d.enabled) ++off;
        ++ok;
        s.rails.push_back(std::move(r));
    }
    s.set_dirty = true;
    s.push_pending = true;
    RLOGI("custom rails (%s): %d loaded (%d disabled), %d invalid, from %s; custom rails %s", why, ok, off, bad,
          narrow(s.custom_path).c_str(), s.custom_on.load() && c.custom ? "ON" : "OFF");
}

bool parse_pts(const mini_json::Value* a, std::vector<P3>& out) {
    if (!a || a->kind != mini_json::Value::Array) return false;
    for (const mini_json::Value& p : a->arr) {
        if (p.kind != mini_json::Value::Array || p.arr.size() < 3) return false;
        for (int k = 0; k < 3; ++k)
            if (p.arr[static_cast<size_t>(k)].kind != mini_json::Value::Number) return false;
        out.push_back({static_cast<float>(p.arr[0].num), static_cast<float>(p.arr[1].num), static_cast<float>(p.arr[2].num)});
    }
    return true;
}

bool load_custom(const char* why) {
    State& s = S();
    FILE* f = nullptr;
    if (_wfopen_s(&f, s.custom_path.c_str(), L"rb") != 0 || !f) {
        if (!s.defs.empty()) {
            s.defs.clear();
            apply_defs("file removed");
        } else {
            RLOGI("custom rails: no %s (none defined; the editor creates it)", narrow(s.custom_path).c_str());
        }
        return false;
    }
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
    std::fclose(f);
    mini_json::Value root;
    std::string err;
    if (!mini_json::Parser(text).parse(root, err)) {
        RLOGW("custom rails: %s: JSON error %s - previous set kept (%zu rails)", narrow(s.custom_path).c_str(),
              err.c_str(), s.defs.size());
        return false;
    }
    const mini_json::Value* list = root.kind == mini_json::Value::Array ? &root : root.get("rails");
    if (!list || list->kind != mini_json::Value::Array) {
        RLOGW("custom rails: %s has no \"rails\" list - previous set kept", narrow(s.custom_path).c_str());
        return false;
    }
    std::vector<CustomDef> defs;
    int idx = 0;
    for (const mini_json::Value& o : list->arr) {
        ++idx;
        if (o.kind != mini_json::Value::Object) {
            RLOGW("custom rails: entry %d is not an object - skipped", idx);
            continue;
        }
        CustomDef d;
        d.name = o.str_or("name", "");
        if (d.name.empty()) d.name = "rail_" + std::to_string(idx);
        d.enabled = o.bool_or("enabled", true);
        const std::string interp = o.str_or("interp", o.str_or("interpolation", s.cfg.custom_catmull ? "catmull" : "linear").c_str());
        d.catmull = interp == "catmull" || interp == "catmull-rom";
        d.step = static_cast<float>(std::clamp(o.num_or("step", s.cfg.custom_step), 0.02, 2.0));
        d.width = s.cfg.custom_width, d.drop = s.cfg.custom_drop, d.profile = s.cfg.custom_profile;
        if (const mini_json::Value* p = o.get("profile")) {
            if (p->kind == mini_json::Value::Object) {
                d.width = static_cast<float>(p->num_or("width", d.width));
                d.drop = static_cast<float>(p->num_or("drop", d.drop));
                d.profile = parse_profile(p->str_or("type", profile_name(d.profile)));
                d.side = parse_side(p->str_or("side", "auto"));
            } else if (p->kind == mini_json::Value::String) {
                d.profile = parse_profile(p->str);
            }
        }
        d.drop = std::max(0.10f, d.drop);
        if (const mini_json::Value* fr = o.get("frame"); fr && fr->kind == mini_json::Value::Object) {
            std::vector<P3> pos;
            const mini_json::Value* pv = fr->get("pos");
            if (pv && pv->kind == mini_json::Value::Array && pv->arr.size() >= 3) {
                d.framed = true;
                d.fx = static_cast<float>(pv->arr[0].num), d.fy = static_cast<float>(pv->arr[1].num),
                d.fz = static_cast<float>(pv->arr[2].num);
                d.heading_deg = static_cast<float>(fr->num_or("heading_deg", 0));
                d.model = std::strtoull(fr->str_or("model", "0").c_str(), nullptr, 0);
                if (const mini_json::Value* qv = fr->get("quat"); qv && qv->kind == mini_json::Value::Array && qv->arr.size() >= 4) {
                    d.use_q = true;
                    for (int k = 0; k < 4; ++k) d.q[k] = static_cast<float>(qv->arr[static_cast<size_t>(k)].num);
                }
            }
        }
        if (!parse_pts(o.get("points"), d.pts)) {
            RLOGW("custom rails: '%s': \"points\" must be a list of [x, y, z] - skipped", d.name.c_str());
            continue;
        }
        defs.push_back(std::move(d));
    }
    s.defs.swap(defs);
    apply_defs(why);
    return true;
}

bool file_stamp(FILETIME& t, uint64_t& size) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(S().custom_path.c_str(), GetFileExInfoStandard, &a)) return false;
    t = a.ftLastWriteTime;
    size = (static_cast<uint64_t>(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
    return true;
}

void poll_custom() {
    State& s = S();
    FILETIME t{};
    uint64_t sz = 0;
    const bool exists = file_stamp(t, sz);
    if (!exists) {
        if (s.custom_seen) {
            s.custom_seen = false;
            load_custom("file removed");
        }
        return;
    }
    if (s.custom_seen && CompareFileTime(&t, &s.custom_mtime) == 0 && sz == s.custom_size) return;
    s.custom_seen = true;
    s.custom_mtime = t;
    s.custom_size = sz;
    load_custom("hot reload (file changed)");
}

std::string json_escape(const std::string& in) {
    std::string o;
    for (char c : in) {
        if (c == '"' || c == '\\') o.push_back('\\'), o.push_back(c);
        else if (static_cast<unsigned char>(c) >= 0x20) o.push_back(c);
    }
    return o;
}

bool save_custom() {
    State& s = S();
    const size_t slash = s.custom_path.find_last_of(L"\\/");
    CreateDirectoryW(s.skate_dir.c_str(), nullptr);
    if (slash != std::wstring::npos) CreateDirectoryW(s.custom_path.substr(0, slash).c_str(), nullptr);
    if (GetFileAttributesW(s.custom_path.c_str()) != INVALID_FILE_ATTRIBUTES)
        CopyFileW(s.custom_path.c_str(), (s.custom_path + L".bak").c_str(), FALSE);
    const std::wstring tmp = s.custom_path + L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) {
        RLOGW("custom rails: could not write %s", narrow(tmp).c_str());
        return false;
    }
    std::fprintf(f, "{\n  \"format\": 1,\n  \"rails\": [\n");
    for (size_t i = 0; i < s.defs.size(); ++i) {
        const CustomDef& d = s.defs[i];
        std::fprintf(f,
                     "    {\n      \"name\": \"%s\",\n      \"enabled\": %s,\n      \"interp\": \"%s\",\n      \"step\": %.3f,\n"
                     "      \"profile\": {\"type\": \"%s\", \"width\": %.3f, \"drop\": %.3f, \"side\": \"%s\"},\n",
                     json_escape(d.name).c_str(), d.enabled ? "true" : "false", d.catmull ? "catmull" : "linear", d.step,
                     profile_name(d.profile), d.width, d.drop, side_text(d.side));
        if (d.framed) {
            std::fprintf(f, "      \"frame\": {\"model\": \"0x%016llX\", \"pos\": [%.4f, %.4f, %.4f]",
                         static_cast<unsigned long long>(d.model), d.fx, d.fy, d.fz);
            if (d.use_q) std::fprintf(f, ", \"quat\": [%.6f, %.6f, %.6f, %.6f]}", d.q[0], d.q[1], d.q[2], d.q[3]);
            else std::fprintf(f, ", \"heading_deg\": %.3f}", d.heading_deg);
            std::fprintf(f, ",\n");
        }
        std::fprintf(f, "      \"points\": [");
        for (size_t k = 0; k < d.pts.size(); ++k)
            std::fprintf(f, "%s[%.4f, %.4f, %.4f]", k ? ", " : "", d.pts[k].x, d.pts[k].y, d.pts[k].z);
        std::fprintf(f, "]\n    }%s\n", i + 1 < s.defs.size() ? "," : "");
    }
    std::fprintf(f, "  ]\n}\n");
    std::fclose(f);
    if (!MoveFileExW(tmp.c_str(), s.custom_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        RLOGW("custom rails: could not replace %s", narrow(s.custom_path).c_str());
        return false;
    }
    file_stamp(s.custom_mtime, s.custom_size);  // our own write: no second reload by the poll
    s.custom_seen = true;
    return true;
}

// ---- 0.8.2 editor ---------------------------------------------------------------------------------------------

// Snaps an aimed point to the nearest edge / crest within snap_radius (top-down probe lines on a top surface, or a
// probe row behind a side face). Returns a description; `rays` = probes cast.
const char* snap_point(const vise::NativeHandle& ped, const P3& H, const P3& N, const float fw[3], P3& out, int& rays) {
    State& s = S();
    const Cfg& c = s.cfg;
    out = H;
    rays = 0;
    auto top = [&](float x, float y, float zfrom, float zto, float& z) {
        vise::Vec3 at{}, n{};
        ++rays;
        const int r = cast({x, y, zfrom}, {x, y, zto}, ped, at, n, c.snap_flags);
        if (r == 1) {
            z = at.z;
            return true;
        }
        return false;
    };
    if (N.z > 0.6f) {
        float dirs[2][2];
        int nd = 0;
        if (!s.draft_pts.empty()) {
            const P3& p = s.draft_pts.back();
            const float dx = H.x - p.x, dy = H.y - p.y, l = std::hypot(dx, dy);
            if (l > 0.05f) dirs[nd][0] = -dy / l, dirs[nd][1] = dx / l, ++nd;  // across the rail being drawn
        }
        if (nd == 0) {
            const float l = std::hypot(fw[0], fw[1]);
            const float fx = l > 1e-4f ? fw[0] / l : 1.0f, fy = l > 1e-4f ? fw[1] / l : 0.0f;
            dirs[0][0] = fy, dirs[0][1] = -fx;  // camera right
            dirs[1][0] = fx, dirs[1][1] = fy;   // camera forward
            nd = 2;
        }
        const float R = c.snap_radius, st = 0.01f;
        const int n = static_cast<int>(std::lround(R / st)) * 2 + 1;
        float best_d = INFINITY;
        const char* how = "no edge / crest within the snap radius: the aimed point";
        for (int k = 0; k < nd; ++k) {
            std::vector<float> z(static_cast<size_t>(n), NAN);
            for (int i = 0; i < n; ++i) {
                const float o = -R + st * static_cast<float>(i);
                float zz = NAN;
                if (top(H.x + dirs[k][0] * o, H.y + dirs[k][1] * o, H.z + 0.25f, H.z - 0.6f, zz)) z[static_cast<size_t>(i)] = zz;
            }
            auto low = [&](int i, int j) {  // j is lower than i by >= 5 cm (or nothing)
                if (j < 0 || j >= n) return false;
                return !std::isfinite(z[static_cast<size_t>(j)]) || z[static_cast<size_t>(i)] - z[static_cast<size_t>(j)] >= 0.05f;
            };
            int imax = -1;
            for (int i = 0; i < n; ++i)
                if (std::isfinite(z[static_cast<size_t>(i)]) && (imax < 0 || z[static_cast<size_t>(i)] > z[static_cast<size_t>(imax)])) imax = i;
            // crest: the top drops on both sides within the line
            if (imax >= 0) {
                bool lo_l = false, lo_r = false;
                for (int i = imax; i >= 0 && !lo_l; --i) lo_l = low(imax, i - 1) && (i - 1 >= 0);
                for (int i = imax; i < n && !lo_r; ++i) lo_r = low(imax, i + 1) && (i + 1 < n);
                if (lo_l && lo_r) {
                    const float o = -R + st * static_cast<float>(imax);
                    const float d = std::fabs(o);
                    if (d < best_d + 0.02f) {
                        best_d = d;
                        out = {H.x + dirs[k][0] * o, H.y + dirs[k][1] * o, z[static_cast<size_t>(imax)]};
                        how = "crest (top drops on both sides)";
                    }
                }
            }
            // edges: a high sample next to a >= 5 cm drop; refined by bisection
            for (int i = 0; i < n; ++i) {
                if (!std::isfinite(z[static_cast<size_t>(i)])) continue;
                for (int dir = -1; dir <= 1; dir += 2) {
                    const int j = i + dir;
                    if (j < 0 || j >= n || !low(i, j)) continue;
                    float hi = -R + st * static_cast<float>(i), lo = -R + st * static_cast<float>(j);
                    const float zi = z[static_cast<size_t>(i)];
                    for (int b = 0; b < 4; ++b) {
                        const float m = 0.5f * (hi + lo);
                        float zm = NAN;
                        if (top(H.x + dirs[k][0] * m, H.y + dirs[k][1] * m, H.z + 0.25f, H.z - 0.6f, zm) && std::fabs(zm - zi) < 0.02f) hi = m;
                        else lo = m;
                    }
                    const float d = std::fabs(hi);
                    if (d < best_d) {
                        best_d = d;
                        out = {H.x + dirs[k][0] * hi, H.y + dirs[k][1] * hi, zi};
                        how = "edge (>= 5 cm drop beside it)";
                    }
                }
            }
        }
        return how;
    }
    if (std::fabs(N.z) < 0.6f) {  // side face: the top behind it
        const float l = std::hypot(N.x, N.y);
        if (l < 1e-4f) return "no snap (normal)";
        const float nx = N.x / l, ny = N.y / l;
        float bz = -INFINITY;
        P3 bp = H;
        for (int k = 0; k <= 12; ++k) {
            const float d = 0.005f + 0.01f * static_cast<float>(k);
            float zz = NAN;
            const float x = H.x - nx * d, y = H.y - ny * d;
            if (top(x, y, H.z + 0.6f, H.z - 0.02f, zz) && zz > bz + 0.003f) bz = zz, bp = {x, y, zz};
        }
        if (std::isfinite(bz)) {
            out = bp;
            return "top behind the aimed face (highest of 13 probes 0.5-12.5 cm behind it)";
        }
        return "no top found behind the aimed face: the aimed point";
    }
    return "underside aimed: the aimed point";
}

// ---- 0.8.6 hidden park rails ----------------------------------------------------------------------------------
float d3(const P3& a, const P3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

bool hidden_match(const State::HiddenDef& h, const Rail& r) {
    if (r.pts.size() < 2) return false;
    const P3 a = r.pts.front(), b = r.pts.back();
    constexpr float tol = 0.15f;
    return (d3(h.a, a) < tol && d3(h.b, b) < tol) || (d3(h.a, b) < tol && d3(h.b, a) < tol);
}

// Marks the hidden flag on every non-custom rail; true when something changed.
bool apply_hidden() {
    State& s = S();
    bool changed = false;
    uint32_t n = 0;
    for (Rail& r : s.rails) {
        bool h = false;
        if (r.kind != kKindCustom)
            for (const State::HiddenDef& d : s.hidden_defs)
                if (hidden_match(d, r)) {
                    h = true;
                    break;
                }
        if (h != r.hidden) changed = true;
        r.hidden = h;
        n += h ? 1u : 0u;
    }
    s.hidden_n = n;
    if (changed) {
        s.set_dirty = true;
        s.push_pending = true;
    }
    return changed;
}

void load_hidden() {
    State& s = S();
    s.hidden_defs.clear();
    FILE* f = nullptr;
    if (_wfopen_s(&f, s.hidden_path.c_str(), L"rb") != 0 || !f) return;
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
    std::fclose(f);
    mini_json::Value root;
    std::string err;
    if (!mini_json::Parser(text).parse(root, err)) {
        RLOGW("hidden rails: %s: JSON error %s (no rails hidden)", narrow(s.hidden_path).c_str(), err.c_str());
        return;
    }
    const mini_json::Value* list = root.get("hidden");
    if (!list || list->kind != mini_json::Value::Array) return;
    auto pt = [](const mini_json::Value* v, P3& out) {
        if (!v || v->kind != mini_json::Value::Array || v->arr.size() < 3) return false;
        out = {static_cast<float>(v->arr[0].num), static_cast<float>(v->arr[1].num), static_cast<float>(v->arr[2].num)};
        return std::isfinite(out.x + out.y + out.z);
    };
    for (const mini_json::Value& o : list->arr) {
        State::HiddenDef d;
        d.src = o.str_or("src", "");
        if (pt(o.get("a"), d.a) && pt(o.get("b"), d.b)) s.hidden_defs.push_back(d);
    }
    apply_hidden();
    RLOGI("hidden rails: %zu entries in %s -> %u rails hidden", s.hidden_defs.size(), narrow(s.hidden_path).c_str(),
          s.hidden_n);
}

bool save_hidden() {
    State& s = S();
    const size_t slash = s.hidden_path.find_last_of(L"\\/");
    CreateDirectoryW(s.skate_dir.c_str(), nullptr);
    if (slash != std::wstring::npos) CreateDirectoryW(s.hidden_path.substr(0, slash).c_str(), nullptr);
    const std::wstring tmp = s.hidden_path + L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) return false;
    std::fprintf(f, "{\n  \"format\": 1,\n  \"note\": \"park / prop rails hidden from the Skate engine (vise-skate rails editor)\",\n"
                    "  \"hidden\": [\n");
    for (size_t i = 0; i < s.hidden_defs.size(); ++i) {
        const State::HiddenDef& d = s.hidden_defs[i];
        std::fprintf(f, "    {\"src\": \"%s\", \"a\": [%.3f, %.3f, %.3f], \"b\": [%.3f, %.3f, %.3f]}%s\n",
                     json_escape(d.src).c_str(), d.a.x, d.a.y, d.a.z, d.b.x, d.b.y, d.b.z,
                     i + 1 < s.hidden_defs.size() ? "," : "");
    }
    std::fprintf(f, "  ]\n}\n");
    std::fclose(f);
    return MoveFileExW(tmp.c_str(), s.hidden_path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// Point-to-rail distance in 3D (plan distance to the polyline, then the height there).
float rail_dist3(const Rail& r, const P3& q) {
    float zt = 0;
    const float dp = closest(r, q.x, q.y, zt);
    return std::sqrt(dp * dp + (zt - q.z) * (zt - q.z));
}

void editor_tick(const vise::NativeHandle& ped) {
    State& s = S();
    const uint32_t req = s.ed_req.exchange(0);
    if (!req) return;
    auto bit = [&](int row) { return (req & (1u << row)) != 0; };
    if (bit(kEdReload)) load_custom("menu reload");
    if (bit(kEdList)) {
        RLOGI("custom rails: %zu defined in %s (custom rails %s):", s.defs.size(), narrow(s.custom_path).c_str(),
              s.custom_on.load() ? "ON" : "OFF");
        for (const Rail& rl : s.rails) {
            if (rl.kind != kKindCustom) continue;
            const Validation v = validate(rl.pts);
            float dz = 0;
            const float d = std::isfinite(s.px) ? closest(rl, s.px, s.py, dz) : NAN;
            RLOGI("  %s: %zu samples, %.2f m, max bend %.1f deg, %s%s, profile %s open %s, %.1f m from you, %s, runtime "
                  "check %s (before clearance %s), clearance clipped %u triangles (%s)",
                  rl.src.c_str(), rl.pts.size(), v.len3, v.max_bend, rl.active ? "on" : "OFF",
                  rl.in_range ? " in range" : "", profile_name(rl.profile), open_name(rl.open_side), d,
                  rl.emitted() ? "EMITTED" : "not emitted", rl.audit < 0 ? "not run" : rl.audit ? "ACCEPTED" : "REJECTED",
                  rl.audit_before < 0 ? "n/a" : rl.audit_before ? "accepted" : "rejected", rl.clear_n,
                  kinds_text(rl.clear_kinds).c_str());
        }
        if (s.draft) RLOGI("  draft '%s': %zu points (not saved)", s.draft_name.c_str(), s.draft_pts.size());
    }
    if (bit(kEdNew)) {
        int n = static_cast<int>(s.defs.size()) + 1;
        auto taken = [&](const std::string& nm) {
            for (const CustomDef& d : s.defs)
                if (d.name == nm) return true;
            return false;
        };
        while (taken("rail_" + std::to_string(n))) ++n;
        s.draft = true;
        s.draft_name = "rail_" + std::to_string(n);
        s.draft_pts.clear();
        s.have_snap = false;
        RLOGI("editor: new draft '%s' (Add point at aim; Close / finish rail saves it)", s.draft_name.c_str());
    }
    if (bit(kEdCancel)) {
        RLOGI("editor: draft %s cancelled (%zu points dropped)", s.draft_name.c_str(), s.draft_pts.size());
        s.draft = false;
        s.draft_pts.clear();
        s.have_snap = false;
    }
    if (bit(kEdAdd)) {
        if (!s.draft) {
            s.draft = true;
            s.draft_name = "rail_" + std::to_string(s.defs.size() + 1);
            s.draft_pts.clear();
            RLOGI("editor: no draft: started '%s'", s.draft_name.c_str());
        }
        float hit[3], n[3], fw[3];
        if (!bake_tool::aim_point(ped, hit, n, fw)) {
            RLOGW("editor: no aim hit through the screen centre (point not added)");
        } else {
            const P3 H{hit[0], hit[1], hit[2]}, N{n[0], n[1], n[2]};
            P3 out = H;
            int rays = 0;
            const char* how = s.cfg.snap ? snap_point(ped, H, N, fw, out, rays) : "snap off (ini rails_custom_snap=0)";
            s.draft_pts.push_back(out);
            s.have_snap = true;
            s.snap_from = H, s.snap_to = out;
            const float moved = std::sqrt((out.x - H.x) * (out.x - H.x) + (out.y - H.y) * (out.y - H.y) + (out.z - H.z) * (out.z - H.z));
            RLOGI("editor: '%s' point %zu: aim (%.3f, %.3f, %.3f) normal (%.2f, %.2f, %.2f) -> %s (%.3f, %.3f, %.3f), moved "
                  "%.1f cm, %d probes",
                  s.draft_name.c_str(), s.draft_pts.size(), H.x, H.y, H.z, N.x, N.y, N.z, how, out.x, out.y, out.z,
                  moved * 100.0f, rays);
        }
    }
    if (bit(kEdUndo)) {
        if (!s.draft_pts.empty()) {
            s.draft_pts.pop_back();
            RLOGI("editor: '%s': last point removed (%zu left)", s.draft_name.c_str(), s.draft_pts.size());
        } else {
            RLOGI("editor: nothing to undo");
        }
    }
    if (bit(kEdFinish)) {
        if (!s.draft || s.draft_pts.size() < 2) {
            RLOGW("editor: finish refused: the draft needs >= 2 points (%zu)", s.draft_pts.size());
        } else {
            CustomDef d;
            d.name = s.draft_name;
            d.catmull = s.cfg.custom_catmull && s.draft_pts.size() >= 3;
            d.step = s.cfg.custom_step;
            d.width = s.cfg.custom_width;
            d.drop = s.cfg.custom_drop;
            d.profile = s.cfg.custom_profile;
            d.pts = s.draft_pts;
            s.defs.push_back(d);
            const bool ok = save_custom();
            RLOGI("editor: '%s' finished with %zu points -> %s %s", d.name.c_str(), d.pts.size(),
                  ok ? "saved to" : "NOT saved to", narrow(s.custom_path).c_str());
            s.draft = false;
            s.draft_pts.clear();
            s.have_snap = false;
            apply_defs("editor finish");
        }
    }
    if (bit(kEdHide) || bit(kEdHideChain) || bit(kEdUnhide) || bit(kEdUnhideAll)) {  // 0.8.6
        P3 q{s.px, s.py, s.pz};
        float maxd = 3.0f;
        const char* from = "you";
        float hit[3], n[3], fw[3];
        if (bake_tool::aim_point(ped, hit, n, fw)) q = {hit[0], hit[1], hit[2]}, maxd = 1.5f, from = "the aim point";
        if (bit(kEdUnhideAll)) {
            const size_t k = s.hidden_defs.size();
            s.hidden_defs.clear();
            const bool ok = save_hidden();
            apply_hidden();
            RLOGI("hidden rails: all %zu unhidden; %s", k, ok ? "hidden.json rewritten" : "hidden.json NOT rewritten");
        } else if (!std::isfinite(q.x + q.y + q.z)) {
            RLOGW("hidden rails: no aim point and no player position");
        } else if (bit(kEdUnhide)) {
            int best = -1;
            float bd = INFINITY;
            for (size_t i = 0; i < s.rails.size(); ++i) {
                if (!s.rails[i].hidden) continue;
                const float d = rail_dist3(s.rails[i], q);
                if (d < bd) bd = d, best = static_cast<int>(i);
            }
            if (best < 0 || bd > 10.0f) {
                RLOGW("hidden rails: no hidden rail within 10 m of %s", from);
            } else {
                const Rail& r = s.rails[static_cast<size_t>(best)];
                s.hidden_defs.erase(std::remove_if(s.hidden_defs.begin(), s.hidden_defs.end(),
                                                   [&](const State::HiddenDef& h) { return hidden_match(h, r); }),
                                    s.hidden_defs.end());
                const bool ok = save_hidden();
                apply_hidden();
                RLOGI("hidden rails: unhid '%s' (%.2f m from %s); %u still hidden; %s", r.src.c_str(), bd, from,
                      s.hidden_n, ok ? "saved" : "NOT saved");
            }
        } else {
            int best = -1;
            float bd = INFINITY;
            for (size_t i = 0; i < s.rails.size(); ++i) {
                const Rail& r = s.rails[i];
                if (r.kind == kKindCustom || r.hidden || r.pts.size() < 2) continue;
                const float d = rail_dist3(r, q);
                if (d < bd) bd = d, best = static_cast<int>(i);
            }
            if (best < 0 || bd > maxd) {
                RLOGW("hidden rails: no park / prop rail within %.1f m of %s (nearest %.2f m)", maxd, from, bd);
            } else {
                std::vector<size_t> pick{static_cast<size_t>(best)};
                if (bit(kEdHideChain)) {  // grow: rails whose end point touches a picked rail's end point (5 cm)
                    for (size_t g = 0; g < pick.size(); ++g) {
                        const Rail& a = s.rails[pick[g]];
                        for (size_t i = 0; i < s.rails.size(); ++i) {
                            const Rail& b = s.rails[i];
                            if (b.kind == kKindCustom || b.hidden || b.pts.size() < 2 ||
                                std::find(pick.begin(), pick.end(), i) != pick.end())
                                continue;
                            const P3 ends_a[2] = {a.pts.front(), a.pts.back()}, ends_b[2] = {b.pts.front(), b.pts.back()};
                            bool touch = false;
                            for (const P3& x : ends_a)
                                for (const P3& y : ends_b) touch = touch || d3(x, y) < 0.05f;
                            if (touch) pick.push_back(i);
                        }
                    }
                }
                for (size_t i : pick) {
                    const Rail& r = s.rails[i];
                    s.hidden_defs.push_back({r.src, r.pts.front(), r.pts.back()});
                    RLOGI("hidden rails: hid '%s' [%s] (%.2f, %.2f, %.2f) -> (%.2f, %.2f, %.2f), %.2f m", r.src.c_str(),
                          r.kind == 0 ? "lip" : r.kind == 1 ? "tube" : "prop", r.pts.front().x, r.pts.front().y,
                          r.pts.front().z, r.pts.back().x, r.pts.back().y, r.pts.back().z, r.len3);
                }
                const bool ok = save_hidden();
                apply_hidden();
                RLOGI("hidden rails: %zu hidden (%.2f m from %s%s); %u hidden in all; %s", pick.size(), bd, from,
                      bit(kEdHideChain) ? ", joined pieces included" : "", s.hidden_n,
                      ok ? "saved to rails\\hidden.json" : "NOT saved");
            }
        }
    }
    if (bit(kEdDelete)) {
        if (!std::isfinite(s.px + s.py) || s.defs.empty()) {
            RLOGW("editor: delete: no custom rail (or no player position)");
        } else {
            size_t best = 0;
            float bd = INFINITY;
            for (size_t i = 0; i < s.defs.size(); ++i) {
                Rail tmp;
                tmp.pts = world_points(s.defs[i]);
                if (tmp.pts.size() < 2) continue;
                float z = 0;
                const float d = closest(tmp, s.px, s.py, z);
                if (d < bd) bd = d, best = i;
            }
            const std::string nm = s.defs[best].name;
            s.defs.erase(s.defs.begin() + static_cast<std::ptrdiff_t>(best));
            const bool ok = save_custom();
            RLOGI("editor: deleted custom rail '%s' (%.1f m from you); %s (previous file kept as custom.json.bak)", nm.c_str(),
                  bd, ok ? "custom.json rewritten" : "custom.json NOT rewritten");
            apply_defs("editor delete");
        }
    }
}

void player_pos(const vise::NativeHandle& ped) {
    State& s = S();
    if (!ped.valid()) return;
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_bool(false);
    if (nat(nh::GET_ENTITY_COORDS, c, "GET_ENTITY_COORDS")) {
        const vise::Vec3 o = c.return_vec3(0);
        if (std::isfinite(o.x + o.y + o.z)) s.px = o.x, s.py = o.y, s.pz = o.z;
    }
}

// ---- 2026-12-09 map rails (PORT.md section 36) --------------------------------------------------------------------
// Pre-baked rail cells (code/tools/re/gen_skate_map_rails.py; game-derived, written into the install only):
// plugins\skate\rails\prebake\<cx>_<cy>.bin, 64 m cells (cx = floor(x / 64)), 'SKRL' v1:
//   char[4] magic, u32 version 1, i32 cx, i32 cy, u32 count, u32 0; count x { u8 kind (1 tube, 2 prop), u8 source
//   (1 geometry, 2 named prop, 3 both), u8 npts, u8 prim (0 capsule, 1 cylinder, 2 box, 3 convex), f32 half width,
//   u64 archetype name64, npts x 3 f32 top-line points }.
// A worker thread reads the files (no natives, no game memory); the tick only swaps finished cells in (rails added /
// removed in s.rails like props), so cell I/O never runs on the script thread. Map rails then follow the table rails'
// path: in range (rails_range) -> verify probes -> emitted (open both sides) -> clearance -> runtime check.
constexpr float kMapCell = 64.0f;

struct MapRec {
    uint8_t kind = 1, src = 1, prim = 0;
    float hw = 0.025f;
    uint64_t arch = 0;
    std::vector<P3> pts;
};
struct MapCellData {
    int cx = 0, cy = 0;
    bool present = false, bad = false;
    std::vector<MapRec> recs;
    double us = 0;
    size_t bytes = 0;
    char err[96] = {};
};

// Heap-allocated and never freed: the worker may still wait on it while the DLL's statics are destroyed at exit.
struct MapWorker {
    std::mutex mx;
    std::condition_variable cv;
    std::vector<std::pair<int, int>> want;  // cells to read, in order
    std::vector<MapCellData> done;
    std::wstring dir;
    LARGE_INTEGER freq{};
};

int64_t cell_key(int cx, int cy) {
    return static_cast<int64_t>((static_cast<uint64_t>(static_cast<uint32_t>(cx)) << 32) | static_cast<uint32_t>(cy));
}

void map_read_cell(const std::wstring& dir, MapCellData& c, const LARGE_INTEGER& freq) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    wchar_t name[48];
    swprintf_s(name, L"\\%d_%d.bin", c.cx, c.cy);
    FILE* f = nullptr;
    if (_wfopen_s(&f, (dir + name).c_str(), L"rb") != 0 || !f) {
        QueryPerformanceCounter(&t1);
        c.us = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(freq.QuadPart);
        return;  // no rails in this cell (normal: only cells with rails are written)
    }
    c.present = true;
    std::vector<uint8_t> b;
    uint8_t buf[16384];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0 && b.size() < (64u << 20)) b.insert(b.end(), buf, buf + n);
    std::fclose(f);
    c.bytes = b.size();
    auto bad = [&](const char* why) {
        c.bad = true;
        c.recs.clear();
        std::snprintf(c.err, sizeof(c.err), "%s", why);
    };
    uint32_t ver = 0, count = 0;
    int32_t fx = 0, fy = 0;
    if (b.size() < 24 || std::memcmp(b.data(), "SKRL", 4) != 0) {
        bad("not an SKRL file");
    } else {
        std::memcpy(&ver, b.data() + 4, 4);
        std::memcpy(&fx, b.data() + 8, 4);
        std::memcpy(&fy, b.data() + 12, 4);
        std::memcpy(&count, b.data() + 16, 4);
        if (ver != 1) bad("unknown version");
        else if (fx != c.cx || fy != c.cy) bad("cell header does not match the file name");
        else {
            size_t o = 24;
            c.recs.reserve(count);
            for (uint32_t i = 0; i < count; ++i) {
                if (o + 16 > b.size()) return bad("truncated record");
                MapRec r;
                r.kind = b[o], r.src = b[o + 1];
                const uint8_t np = b[o + 2];
                r.prim = b[o + 3];
                std::memcpy(&r.hw, b.data() + o + 4, 4);
                std::memcpy(&r.arch, b.data() + o + 8, 8);
                o += 16;
                if (np < 2 || o + 12u * np > b.size()) return bad("bad point count");
                r.pts.resize(np);
                for (uint8_t k = 0; k < np; ++k, o += 12) std::memcpy(&r.pts[k], b.data() + o, 12);
                c.recs.push_back(std::move(r));
            }
        }
    }
    QueryPerformanceCounter(&t1);
    c.us = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(freq.QuadPart);
}

void map_worker_main(MapWorker* w) {
    for (;;) {
        std::pair<int, int> job;
        {
            std::unique_lock<std::mutex> lk(w->mx);
            w->cv.wait(lk, [&] { return !w->want.empty(); });
            job = w->want.front();
            w->want.erase(w->want.begin());
        }
        MapCellData c;
        c.cx = job.first, c.cy = job.second;
        map_read_cell(w->dir, c, w->freq);
        std::lock_guard<std::mutex> lk(w->mx);
        w->done.push_back(std::move(c));
    }
}

struct MapState {
    MapWorker* w = nullptr;
    std::unordered_map<int64_t, uint8_t> cells;  // 0 requested, 1 loaded (rails in s.rails), 2 no file / bad
    uint32_t files = 0;
    uint32_t rails = 0;          // map rails now in s.rails
    uint32_t loads = 0, empty = 0, bad = 0, unloads = 0, skipped_kind = 0, capped = 0;
    uint32_t ap_kept = ~0u, ap_dropped = 0, ap_unknown = 0, ap_examples = 0;  // 2026-12-09 dynobj2 (in range, last change)
    uint64_t ap_evals = 0;
    double ap_us = 0;
    double read_us = 0, apply_us_max = 0;
};
MapState& M() {
    static MapState m;
    return m;
}

const char* map_src_name(uint8_t s) { return s == 1 ? "geom" : s == 2 ? "name" : s == 3 ? "both" : "?"; }
const char* map_prim_name(uint8_t p) {
    static const char* const n[] = {"capsule", "cylinder", "box", "convex"};
    return p < 4 ? n[p] : "?";
}

void map_init() {
    State& s = S();
    MapState& m = M();
    const Cfg& c = s.cfg;
    if (!c.prebake) {
        RLOGI("map rails: prebake OFF (ini rails_prebake=0)");
        return;
    }
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((c.prebake_dir + L"\\*.bin").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do ++m.files;
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (m.w) return;  // init ran before: the worker and its cells stay
    m.w = new MapWorker();
    m.w->dir = c.prebake_dir;
    QueryPerformanceFrequency(&m.w->freq);
    std::thread(map_worker_main, m.w).detach();
    RLOGI("map rails: prebake ON, %u cell files in %s (load radius %.0f m, at most %d map rails in range (nearest), "
          "tubes %s, props %s; generator code/tools/re/gen_skate_map_rails.py; cells read by a worker thread)",
          m.files, narrow(c.prebake_dir).c_str(), c.prebake_radius, c.prebake_max, c.prebake_tubes ? "on" : "off",
          c.prebake_props ? "on" : "off");
    if (!m.files)
        RLOGW("map rails: no cell files: run the generator with --out \"<bin>\\plugins\\skate\\rails\\prebake\" "
              "(PORT.md section 36)");
}

// Tick, every 500 ms with the player position: applies finished cells, requests new ones, drops far ones. Returns true
// when s.rails changed.
bool map_update(float px, float py) {
    State& s = S();
    MapState& m = M();
    if (!m.w) return false;
    LARGE_INTEGER t0;
    QueryPerformanceCounter(&t0);
    const Cfg& c = s.cfg;
    bool changed = false;
    // 1. cells the worker finished
    std::vector<MapCellData> done;
    {
        std::lock_guard<std::mutex> lk(m.w->mx);
        done.swap(m.w->done);
    }
    for (MapCellData& d : done) {
        const int64_t key = cell_key(d.cx, d.cy);
        auto it = m.cells.find(key);
        if (it == m.cells.end() || it->second != 0) continue;  // dropped meanwhile
        m.read_us += d.us;
        if (!d.present || d.bad) {
            it->second = 2;
            if (d.bad) {
                ++m.bad;
                RLOGW("map rails: cell %d_%d: %s (%zu bytes) - ignored", d.cx, d.cy, d.err, d.bytes);
            } else {
                ++m.empty;
            }
            continue;
        }
        it->second = 1;
        ++m.loads;
        unsigned n_kind[3] = {}, n_src[4] = {}, skipped = 0, added = 0, dup = 0;
        // a map rail lying on a park table / custom rail (both ends within 6 cm) is left out: the table one is checked
        auto on_known = [&](const MapRec& rec) {
            for (const Rail& k : s.rails) {
                if (k.map_cell != INT64_MIN || k.kind == 3 || k.kind == kKindEdge) continue;  // 2026-12-09 automesh: edge
                float za = 0, zb = 0;
                const P3& a = rec.pts.front();
                const P3& b = rec.pts.back();
                if (closest(k, a.x, a.y, za) <= 0.06f && std::fabs(za - a.z) <= 0.06f && closest(k, b.x, b.y, zb) <= 0.06f &&
                    std::fabs(zb - b.z) <= 0.06f)
                    return true;
            }
            return false;
        };
        float total = 0;
        for (size_t i = 0; i < d.recs.size(); ++i) {
            const MapRec& rec = d.recs[i];
            if ((rec.kind == 1 && !c.prebake_tubes) || (rec.kind == 2 && !c.prebake_props) || rec.kind < 1 || rec.kind > 2) {
                ++skipped;
                continue;
            }
            if (on_known(rec)) {
                ++dup;
                continue;
            }
            Rail r = table_rail(rec.pts.front().x, rec.pts.front().y, rec.pts.front().z, rec.pts.back().x,
                                rec.pts.back().y, rec.pts.back().z, std::clamp(rec.hw * 2.0f, 0.01f, 0.40f), rec.kind);
            r.pts = rec.pts;
            r.map_cell = key;
            r.map_src = std::min<uint8_t>(std::max<uint8_t>(rec.src, 1), 3);
            r.key = rec.arch;
            char src[96];
            std::snprintf(src, sizeof(src), "map:%s %s %d_%d#%zu", map_src_name(r.map_src), map_prim_name(rec.prim), d.cx,
                          d.cy, i);
            r.src = src;
            if (!finish_rail(r)) continue;
            total += r.len3;
            ++n_kind[rec.kind];
            ++n_src[r.map_src];
            ++added;
            s.rails.push_back(std::move(r));
        }
        m.rails += added;
        m.skipped_kind += skipped;
        changed = changed || added > 0;
        RLOGV("map rails: cell %d_%d loaded: %u rails, %.0f m (tubes %u, props %u; geom %u, name %u, both %u; %u off by "
              "ini, %u on a park / custom rail) read in %.0f us on the worker (%zu bytes); %u map rails now",
              d.cx, d.cy, added, total, n_kind[1], n_kind[2], n_src[1], n_src[2], n_src[3], skipped, dup, d.us, d.bytes,
              m.rails);
    }
    // 2. wanted cells: within the load radius of the player; drop beyond radius + one cell (hysteresis)
    const float R = c.prebake_radius;
    const int x0 = static_cast<int>(std::floor((px - R) / kMapCell)), x1 = static_cast<int>(std::floor((px + R) / kMapCell));
    const int y0 = static_cast<int>(std::floor((py - R) / kMapCell)), y1 = static_cast<int>(std::floor((py + R) / kMapCell));
    auto dist = [&](int cx, int cy) {  // plan distance from the player to the cell's square
        const float lx = cx * kMapCell, hx = lx + kMapCell, ly = cy * kMapCell, hy = ly + kMapCell;
        const float dx = px < lx ? lx - px : (px > hx ? px - hx : 0.0f), dy = py < ly ? ly - py : (py > hy ? py - hy : 0.0f);
        return std::hypot(dx, dy);
    };
    std::vector<std::pair<float, std::pair<int, int>>> req;
    for (int cx = x0; cx <= x1; ++cx)
        for (int cy = y0; cy <= y1; ++cy) {
            const float d = dist(cx, cy);
            if (d > R) continue;
            if (m.cells.emplace(cell_key(cx, cy), static_cast<uint8_t>(0)).second) req.push_back({d, {cx, cy}});
        }
    if (!req.empty()) {
        std::sort(req.begin(), req.end());  // nearest first
        std::lock_guard<std::mutex> lk(m.w->mx);
        for (const auto& q : req) m.w->want.push_back(q.second);
        m.w->cv.notify_one();
    }
    std::unordered_set<int64_t> drop;
    for (auto it = m.cells.begin(); it != m.cells.end();) {
        const int cx = static_cast<int>(static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(it->first) >> 32)));
        const int cyy = static_cast<int>(static_cast<int32_t>(static_cast<uint32_t>(static_cast<uint64_t>(it->first) & 0xFFFFFFFFull)));
        if (dist(cx, cyy) > R + kMapCell) {
            if (it->second == 1) drop.insert(it->first);
            it = m.cells.erase(it);  // a pending request comes back and is ignored (not in the map)
        } else {
            ++it;
        }
    }
    if (!drop.empty()) {
        size_t before = s.rails.size();
        for (const Rail& r : s.rails)
            if (r.map_cell != INT64_MIN && drop.count(r.map_cell) && r.emitted()) s.push_pending = true;
        s.rails.erase(std::remove_if(s.rails.begin(), s.rails.end(),
                                     [&](const Rail& r) { return r.map_cell != INT64_MIN && drop.count(r.map_cell); }),
                      s.rails.end());
        const size_t gone = before - s.rails.size();
        m.rails -= static_cast<uint32_t>(std::min<size_t>(gone, m.rails));
        m.unloads += static_cast<uint32_t>(drop.size());
        RLOGV("map rails: %zu cells unloaded (beyond %.0f m), %zu rails dropped; %u map rails now", drop.size(),
              R + kMapCell, gone, m.rails);
        changed = true;
    }
    const double us = qpc_since(t0);
    m.apply_us_max = std::max(m.apply_us_max, us);
    if (changed) s.set_dirty = true;
    return changed;
}

// 2026-12-09 dynobj2: approach check for a map rail (rails_map_approach). The offline map rails include window sills,
// facade bands and roof edges no one can reach on a board [game 2026-12-09 15:39: user]. A rail is kept when the world
// cache has a walkable surface (normal z >= wcache_walk_nz) at most rails_map_max_height below it, in the 1 m squares
// under it or 0.35 / 0.7 m to either side, at 3-5 points along it; surfaces within rails_map_margin below the rail are
// its own top (a sill's top, a ledge's top) and do not count. Stair handrails (treads ~0.9 m below), ledges, benches and
// low walls pass; sills and facade bands over the street fail. Without a loaded tile the answer stays unknown (kept,
// asked again at the next range update). No natives; ~15 square lookups per rail, once per rail.
int8_t map_approach(Rail& r) {
    const State& s = S();
    if (r.pts.size() < 2) return 0;
    float best = INFINITY;
    bool unknown = false;
    // sample points: both ends (10 cm in) and the middle of each segment
    P3 sp[8];
    float dir[8][2];
    int ns = 0;
    auto add_pt = [&](const P3& a, const P3& b, float u) {
        if (ns >= 8) return;
        const float dx = b.x - a.x, dy = b.y - a.y, l = std::sqrt(dx * dx + dy * dy);
        sp[ns] = {a.x + dx * u, a.y + dy * u, a.z + (b.z - a.z) * u};
        dir[ns][0] = l > 1e-4f ? dx / l : 1.0f, dir[ns][1] = l > 1e-4f ? dy / l : 0.0f;
        ++ns;
    };
    for (size_t i = 0; i + 1 < r.pts.size() && ns < 6; ++i) add_pt(r.pts[i], r.pts[i + 1], 0.5f);
    {
        const P3& a = r.pts[0];
        const P3& b = r.pts[1];
        const float l = std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
        add_pt(a, b, l > 0.2f ? 0.1f / l : 0.0f);
        const P3& c = r.pts[r.pts.size() - 2];
        const P3& d = r.pts.back();
        const float l2 = std::sqrt((d.x - c.x) * (d.x - c.x) + (d.y - c.y) * (d.y - c.y));
        add_pt(c, d, l2 > 0.2f ? 1.0f - 0.1f / l2 : 1.0f);
    }
    static const float kOff[5] = {0.0f, 0.35f, -0.35f, 0.7f, -0.7f};
    for (int i = 0; i < ns; ++i) {
        const float nx = -dir[i][1], ny = dir[i][0];
        for (float o : kOff) {
            float z = 0;
            const int got = wcache::surface_below(sp[i].x + nx * o, sp[i].y + ny * o, sp[i].z - s.cfg.map_margin, z);
            if (got < 0) unknown = true;
            else if (got > 0) best = std::min(best, sp[i].z - z);
        }
    }
    r.approach_h = best;
    if (best <= s.cfg.map_max_h) return 0;
    return unknown ? -1 : 1;
}

// Map rails in range without an approach are left out (before map_cap: their slots go to reachable rails).
void map_approach_filter(std::vector<uint8_t>& in) {
    State& s = S();
    MapState& m = M();
    if (!s.cfg.map_approach) return;
    LARGE_INTEGER a, b, f;
    QueryPerformanceCounter(&a);
    uint32_t kept = 0, dropped = 0, unknown = 0, evals = 0;
    for (size_t i = 0; i < s.rails.size(); ++i) {
        Rail& r = s.rails[i];
        if (r.map_cell == INT64_MIN || !in[i]) continue;
        if (r.approach < 0 && evals < 2000) {  // at most 2000 rails per range update (500 ms)
            r.approach = map_approach(r);
            ++evals;
            if (r.approach == 1 && m.ap_examples < 12) {
                ++m.ap_examples;
                RLOGV("map rails approach: example dropped %s at (%.1f, %.1f, %.1f): %s", r.src.c_str(), r.ax, r.ay, r.az,
                      std::isfinite(r.approach_h) ? "lowest walkable surface found is too far below" : "no walkable surface below");
                if (std::isfinite(r.approach_h)) RLOGV("map rails approach:   (%.1f m below; rails_map_max_height %.1f)", r.approach_h, s.cfg.map_max_h);
            }
        }
        if (r.approach == 1) {
            in[i] = 0;
            ++dropped;
        } else if (r.approach < 0) {
            ++unknown;
        } else {
            ++kept;
        }
    }
    QueryPerformanceCounter(&b);
    QueryPerformanceFrequency(&f);
    m.ap_evals += evals;
    m.ap_us += static_cast<double>(b.QuadPart - a.QuadPart) * 1e6 / static_cast<double>(f.QuadPart);
    if (kept != m.ap_kept || dropped != m.ap_dropped || unknown != m.ap_unknown) {
        RLOGV("map rails approach (rails_map_approach=1): in range %u kept (a walkable surface <= %.1f m below), %u dropped "
              "(facade / high sill / roof edge: nothing walkable within %.1f m below), %u unknown (no world cache tile "
              "there yet: kept); %llu rails checked so far, %.0f us total",
              kept, s.cfg.map_max_h, dropped, s.cfg.map_max_h, unknown, static_cast<unsigned long long>(m.ap_evals), m.ap_us);
        m.ap_kept = kept, m.ap_dropped = dropped, m.ap_unknown = unknown;
    }
}

// Nearest rails_prebake_max map rails within rails_range stay in range; the rest are left out (logged once per change).
void map_cap(float px, float py, std::vector<uint8_t>& in) {
    State& s = S();
    const int cap = s.cfg.prebake_max;
    std::vector<std::pair<float, size_t>> d;
    for (size_t i = 0; i < s.rails.size(); ++i) {
        if (s.rails[i].map_cell == INT64_MIN || !in[i]) continue;
        float zt = 0;
        d.push_back({closest(s.rails[i], px, py, zt), i});
    }
    if (d.size() <= static_cast<size_t>(cap)) {
        M().capped = 0;
        return;
    }
    std::nth_element(d.begin(), d.begin() + cap, d.end());
    for (size_t k = static_cast<size_t>(cap); k < d.size(); ++k) in[d[k].second] = 0;
    const uint32_t capped = static_cast<uint32_t>(d.size()) - static_cast<uint32_t>(cap);
    if (capped != M().capped)
        RLOGV("map rails: %zu in range, the nearest %d kept (rails_prebake_max), %u left out", d.size(), cap, capped);
    M().capped = capped;
}
// ---- end 2026-12-09 map rails ----

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    QueryPerformanceFrequency(&s.freq);
    const size_t slash = ini.find_last_of(L"\\/");
    s.skate_dir = (slash == std::wstring::npos ? std::wstring(L".") : ini.substr(0, slash)) + L"\\skate";
    Cfg& c = s.cfg;
    c.on = ini_num(ini, "world_rails", 1) != 0;
    c.range = std::clamp(static_cast<float>(ini_num(ini, "rails_range", 60)), 5.0f, 500.0f);
    c.box_width = std::clamp(static_cast<float>(ini_num(ini, "rails_box_width", 0.05)), 0.05f, 0.30f);
    c.box_depth = std::clamp(static_cast<float>(ini_num(ini, "rails_box_depth", 0.15)), 0.10f, 1.0f);
    c.material = static_cast<uint32_t>(std::clamp(ini_num(ini, "rails_material", 55), 0.0, 255.0));
    c.verify = ini_num(ini, "rails_verify", 1) != 0;
    c.require_open = ini_num(ini, "rails_require_open", 1) != 0;
    c.push_ms = std::clamp(static_cast<int>(ini_num(ini, "rails_push_ms", 1000)), 100, 60000);
    c.verify_per_tick = std::clamp(static_cast<int>(ini_num(ini, "rails_verify_per_tick", 6)), 1, 64);
    c.flags = static_cast<int32_t>(ini_num(ini, "rails_flags", 1));
    c.options = static_cast<int32_t>(ini_num(ini, "rails_options", 4));
    c.runtime_verbose = ini_num(ini, "rails_runtime_verbose", 0) != 0;
    g_log_verbose = ini_num(ini, "log_verbose", 0) != 0;
    c.wall_margin = std::clamp(static_cast<float>(ini_num(ini, "rails_wall_margin", 0.15)), 0.0f, 1.0f);
    c.post_depth = std::clamp(static_cast<float>(ini_num(ini, "rails_post_depth", 1.2)), 0.0f, 5.0f);
    c.align_tol = std::clamp(static_cast<float>(ini_num(ini, "rails_align_tol", 0.05)), 0.01f, 0.30f);
    c.audit = ini_num(ini, "rails_audit", 1) != 0;
    c.props_scan = ini_num(ini, "rails_props_scan", 0) != 0;
    c.props_radius = std::clamp(static_cast<float>(ini_num(ini, "rails_props_radius", 40)), 5.0f, 150.0f);
    c.props_ms = std::clamp(static_cast<int>(ini_num(ini, "rails_props_ms", 2000)), 250, 60000);
    c.props_max = std::clamp(static_cast<int>(ini_num(ini, "rails_props_max", 96)), 1, 1024);
    c.props_static_skip = ini_num(ini, "rails_props_static_skip", 1) != 0;
    c.clearance = ini_num(ini, "rails_clearance", 1) != 0;
    c.clear_side = std::clamp(static_cast<float>(ini_num(ini, "rails_clear_side", 0.11)), 0.0f, 0.5f);
    c.clear_below = std::clamp(static_cast<float>(ini_num(ini, "rails_clear_below", 0.086)), 0.0f, 0.5f);
    c.clear_above = std::clamp(static_cast<float>(ini_num(ini, "rails_clear_above", 0.48)), 0.0f, 2.0f);
    c.clear_end = std::clamp(static_cast<float>(ini_num(ini, "rails_clear_end", 0.05)), 0.0f, 0.5f);
    c.clear_lips_below = ini_num(ini, "rails_clear_lips_below", 0) != 0;
    c.lip_depth = std::clamp(static_cast<float>(ini_num(ini, "rails_lip_depth", 0.03)), 0.01f, 1.0f);
    RLOGI("0.8.7: lip-pair rails: clearance above the top only (rails_clear_lips_below=%d), strip sides %.0f cm deep",
          c.clear_lips_below ? 1 : 0, c.lip_depth * 100.0f);
    c.audit_budget_us = std::clamp(static_cast<int>(ini_num(ini, "rails_audit_budget_us", 300)), 50, 5000);
    c.audit_before = ini_num(ini, "rails_audit_before", 1) != 0;
    c.clear_threads = std::clamp(static_cast<int>(ini_num(ini, "rails_clear_threads", 8)), 0, 31);  // 2026-12-09 clearfast
    c.clear_async = ini_num(ini, "rails_clear_async", 1) != 0 && c.clear_threads > 0;
    c.clear_chunk = std::clamp(static_cast<int>(ini_num(ini, "rails_clear_chunk", 2048)), 256, 65536);
    RLOGI("2026-12-09 clearfast: clearance pass on %d worker threads + %s (rails_clear_threads, 0 = serial on the script "
          "thread), %d triangles per work item (rails_clear_chunk); %s (rails_clear_async)",
          c.clear_threads, c.clear_async ? "a job thread" : "the script thread", c.clear_chunk,
          c.clear_async ? "the push finishes on the tick after the pass (the script thread only hands the set over and "
                          "takes it back)"
                        : "the script thread waits for the pass (fork-join)");
    c.custom = ini_num(ini, "rails_custom", 1) != 0;
    c.custom_poll_ms = std::clamp(static_cast<int>(ini_num(ini, "rails_custom_poll_ms", 2000)), 250, 60000);
    c.custom_catmull = ini_str(ini, "rails_custom_interp", "catmull") != "linear";
    c.custom_step = std::clamp(static_cast<float>(ini_num(ini, "rails_custom_step", 0.10)), 0.02f, 2.0f);
    c.custom_width = std::clamp(static_cast<float>(ini_num(ini, "rails_custom_width", 0.05)), 0.02f, 0.30f);
    c.custom_drop = std::clamp(static_cast<float>(ini_num(ini, "rails_custom_drop", 0.15)), 0.10f, 1.0f);
    c.custom_profile = parse_profile(ini_str(ini, "rails_custom_profile", "tube"));
    c.snap = ini_num(ini, "rails_custom_snap", 1) != 0;
    c.snap_radius = std::clamp(static_cast<float>(ini_num(ini, "rails_custom_snap_radius", 0.08)), 0.02f, 0.30f);
    c.snap_flags = static_cast<int32_t>(ini_num(ini, "rails_custom_snap_flags", 17));
    c.bake_dedupe = ini_num(ini, "rails_bake_dedupe", 1) != 0;
    c.dedupe_m = std::clamp(static_cast<float>(ini_num(ini, "rails_bake_dedupe_m", 0.05)), 0.01f, 0.5f);
    c.dedupe_deg = std::clamp(static_cast<float>(ini_num(ini, "rails_bake_dedupe_deg", 10)), 1.0f, 45.0f);
    std::string cf = ini_str(ini, "rails_custom_file", "rails\\custom.json");
    std::wstring wcf = wide(cf.c_str());
    s.custom_path = (wcf.size() > 1 && wcf[1] == L':') ? wcf : s.skate_dir + L"\\" + wcf;
    s.hidden_path = s.skate_dir + L"\\rails\\hidden.json";  // 0.8.6
    s.props_toggle = c.props_scan;
    s.custom_on = c.custom;
    s.custom_on_applied = c.custom;
    s.rails.clear();
    float total = 0;
    unsigned by_kind[3] = {};
    // 2026-12-09 runtime-data: park_rails.bin (empty without it: no park rails, templates or statics)
    const rails_data::Table& rd = rails_data::table();
    for (const rails_data::ParkRail& p : rd.park_rails) {
        Rail r = table_rail(p.ax, p.ay, p.az, p.bx, p.by, p.bz, p.width, p.kind);
        r.src = p.src;
        if (!finish_rail(r)) continue;
        total += r.len;
        ++by_kind[std::min<unsigned>(p.kind, 2u)];
        s.rails.push_back(std::move(r));
    }
    unsigned trails = 0;
    for (const rails_data::RailTemplate& t : rd.templates) trails += t.count;
    RLOGI("config: %s; %zu park rails (ss_24 table v2 from park_rails.bin, %.0f m total: %u lip pairs, %u tubes, %u static props; "
          "gen_skate_park_rails.py), %u prop templates (%u rails), %u static prop placements; emitted within %.0f m as "
          "%.2f m wide x %.2f m deep strips, material %u; verify %s (%d probes/tick, flags %d options %d, aligned = "
          "centre hit within %.0f cm; emit only when open on both sides: %s); runtime check %s; live props scan %s; "
          "wall columns within %.2f m of a rail and down to %.1f m under it skipped; runtime verbose log %s",
          c.on ? "on" : "off (ini world_rails=0)", s.rails.size(), total, by_kind[0], by_kind[1], by_kind[2],
          static_cast<unsigned>(rd.templates.size()), trails, static_cast<unsigned>(rd.statics.size()), c.range, c.box_width, c.box_depth,
          c.material, c.verify ? "on" : "off", c.verify_per_tick, c.flags, c.options, c.align_tol * 100.0f,
          c.verify && c.require_open ? "yes" : "no", c.audit ? "on" : "off (ini rails_audit=0)",
          c.props_scan ? "ON" : "off", c.wall_margin, c.post_depth, c.runtime_verbose ? "on" : "off");
    RLOGI("0.8.2: clearance %s (every non-rail triangle clipped out of each emitted rail's volume: %.3f m beyond each "
          "strip edge, %.3f m under to %.2f m over the top, %.2f m past the ends; one-sided profiles keep the closed "
          "side's flush surface); runtime check off the hot path: snapshots only when the rails or the triangles near "
          "them change, %d us a tick, before-clearance check %s; custom rails %s (%s, poll %d ms, default %s step %.2f m, "
          "w %.3f drop %.2f %s, snap %s r %.2f m flags %d); High-bake ridge dedupe %s (%.0f cm / %.0f deg)",
          c.clearance ? "ON" : "off (ini rails_clearance=0)", c.clear_side, c.clear_below, c.clear_above, c.clear_end,
          c.audit_budget_us, c.audit_before ? "on" : "off", c.custom ? "on" : "OFF", narrow(s.custom_path).c_str(),
          c.custom_poll_ms, c.custom_catmull ? "catmull" : "linear", c.custom_step, c.custom_width, c.custom_drop,
          profile_name(c.custom_profile), c.snap ? "on" : "off", c.snap_radius, c.snap_flags,
          c.bake_dedupe ? "on" : "off", c.dedupe_m * 100.0f, c.dedupe_deg);
    poll_custom();
    if (!s.custom_seen) {
        load_custom("init");
        load_hidden();  // 0.8.6
    }
    // 2026-12-09 map rails (PORT.md section 36)
    c.prebake = ini_num(ini, "rails_prebake", 1) != 0;
    c.prebake_radius = std::clamp(static_cast<float>(ini_num(ini, "rails_prebake_radius", 120)), 30.0f, 500.0f);
    c.prebake_max = std::clamp(static_cast<int>(ini_num(ini, "rails_prebake_max", 250)), 0, 5000);
    c.prebake_tubes = ini_num(ini, "rails_prebake_tubes", 1) != 0;
    c.prebake_props = ini_num(ini, "rails_prebake_props", 1) != 0;
    // 2026-12-09 dynobj2
    c.map_approach = ini_num(ini, "rails_map_approach", 1) != 0;
    c.map_max_h = std::clamp(static_cast<float>(ini_num(ini, "rails_map_max_height", 1.8)), 0.3f, 20.0f);
    c.map_margin = std::clamp(static_cast<float>(ini_num(ini, "rails_map_margin", 0.10)), 0.0f, 0.5f);
    RLOGI("map rails approach: %s (a map rail needs a walkable world-cache surface <= %.1f m below it, ignoring %.2f m "
          "under its top; no tile = kept)", c.map_approach ? "ON" : "off (ini rails_map_approach=0)", c.map_max_h,
          c.map_margin);
    {
        const std::wstring pd = wide(ini_str(ini, "rails_prebake_dir", "rails\\prebake").c_str());
        c.prebake_dir = (pd.size() > 1 && pd[1] == L':') ? pd : s.skate_dir + L"\\" + pd;
    }
    map_init();
}

void set_enabled(bool on) { S().toggle = on; }
bool enabled() { return S().cfg.on && S().toggle.load(); }

void VISE_CALL menu_log_nearest(void*) { S().req_nearest = true; }
void VISE_CALL menu_dump(void*) { S().req_dump = true; }
void VISE_CALL menu_props_toggle(void*, int32_t on) { S().props_toggle = on != 0; }
bool props_scan_enabled() { return S().props_toggle.load(); }

bool tick(const vise::NativeHandle& ped, bool active, HMODULE rt_mod, void* rt) {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    const bool en = enabled();
    if (en != s.was_enabled) {
        s.was_enabled = en;
        s.push_pending = true;
        RLOGI("%s", en ? "on" : "off: rails withdrawn at the next push");
    }
    if (s.cfg.runtime_verbose && rt && rt_mod && rt != s.verbose_rt) {
        s.verbose_rt = rt;
        auto fn = reinterpret_cast<SvSetVerboseLogFn>(GetProcAddress(rt_mod, "sv_set_verbose_log"));
        if (fn) {
            const uint32_t r = call_verbose(fn, rt);
            RLOGI("sv_set_verbose_log(rt, 1) -> %u%s", r,
                  r == 0xFFFFFFFFu ? " (FAULTED)" : " (runtime log: 'collision streamed around ...: N rails')");
        } else {
            RLOGW("runtime has no sv_set_verbose_log export");
        }
    }
    if (!rt) s.verbose_rt = nullptr;

    LARGE_INTEGER t0;
    QueryPerformanceCounter(&t0);
    // 0.8.2: custom.json hot reload, the custom on/off toggle, the editor
    if (s.cfg.custom && now >= s.next_custom_poll) {
        s.next_custom_poll = now + static_cast<ULONGLONG>(s.cfg.custom_poll_ms);
        poll_custom();
    }
    if (const bool con = s.custom_on.load(); con != s.custom_on_applied) {
        s.custom_on_applied = con;
        size_t n = 0;
        for (Rail& r : s.rails)
            if (r.kind == kKindCustom) {
                r.active = con;
                for (const CustomDef& d : s.defs)
                    if (r.src == "custom:" + d.name && !d.enabled) r.active = false;
                ++n;
            }
        s.set_dirty = true;
        RLOGI("custom rails %s (%zu rails)", con ? "ON" : "OFF", n);
    }
    if (s.ed_req.load()) {
        player_pos(ped);
        editor_tick(ped);
    }

    if (s.req_nearest.exchange(false)) {
        player_pos(ped);
        std::vector<std::pair<float, size_t>> d;
        for (size_t i = 0; i < s.rails.size(); ++i) {
            float zt = 0;
            const float pd = closest(s.rails[i], s.px, s.py, zt);
            d.push_back({std::hypot(pd, zt - s.pz), i});
        }
        std::sort(d.begin(), d.end());
        RLOGI("nearest 5 to the player at (%.2f, %.2f, %.2f) (%s; %zu rails known, %u emitted):", s.px, s.py, s.pz,
              en ? "rails on" : "rails OFF", s.rails.size(), s.emitted);
        for (size_t k = 0; k < d.size() && k < 5; ++k) {
            const Rail& r = s.rails[d[k].second];
            RLOGI("  %zu. %.2f m: %s [%s] (%.2f, %.2f, %.2f)->(%.2f, %.2f, %.2f) %.2f m w %.2f | %s | alignment %s "
                  "(%d/%d centre hits, mean dz %+.3f m) | open L %d/3 R %d/3 | runtime check %s (lip L %u R %u, "
                  "unburied %.2f m, buried by %s, side closed by %s; before clearance %s) | clearance clipped %u (%s)",
                  k + 1, d[k].first, r.src.c_str(), kind_name(r.kind), r.ax, r.ay, r.az, r.bx, r.by, r.bz, r.len3,
                  r.width, r.emitted() ? "EMITTED" : !r.in_range ? "out of range" : r.verify_state < 2 ? "verifying" : "not emitted",
                  r.verify_state < 2 ? "not checked" : r.vhits >= 2 ? "ALIGNED" : r.vhits == 1 ? "partial" : "NOT aligned",
                  r.vhits, r.vsamples, r.vhits ? r.vdz_sum / static_cast<float>(r.vhits) : 0.0f, r.vleft, r.vright,
                  r.audit < 0 ? "not run" : r.audit ? "ACCEPTED" : "REJECTED", r.lip_l, r.lip_r, r.unburied,
                  kinds_text(r.bury_kinds).c_str(), kinds_text(r.side_kinds).c_str(),
                  r.audit_before < 0 ? "n/a" : r.audit_before ? "accepted" : "REJECTED", r.clear_n,
                  kinds_text(r.clear_kinds).c_str());
        }
    }
    if (s.req_dump.load()) s.push_pending = true;

    if (en && active && ped.valid()) {
        if (now >= s.next_range) {
            s.next_range = now + 500;
            vise::NativeCall c;
            c.push_handle(ped);
            c.push_bool(false);
            const vise::Vec3 o = nat(nh::GET_ENTITY_COORDS, c, "GET_ENTITY_COORDS") ? c.return_vec3(0)
                                                                                    : vise::Vec3{NAN, NAN, NAN};
            if (std::isfinite(o.x + o.y + o.z)) {
                s.px = o.x, s.py = o.y, s.pz = o.z;
                uint32_t n = 0;
                bool changed = map_update(o.x, o.y);  // 2026-12-09 map rails: cells in / out (read by the worker)
                // 2026-12-09 map rails: range first, then the nearest rails_prebake_max map rails kept
                static std::vector<uint8_t> ins;
                ins.assign(s.rails.size(), 0);
                for (size_t i = 0; i < s.rails.size(); ++i) {
                    float zt = 0;
                    // a rail in range stays until 20 m further: the range edge swapped rails every few m of riding, and
                    // each swap rebuilt the runtime's area (2026-12-11 park, 120 asked rebuilds)
                    const float hyst = s.rails[i].in_range ? 20.0f : 0.0f;
                    ins[i] = closest(s.rails[i], o.x, o.y, zt) <= s.cfg.range + hyst && std::fabs(zt - o.z) < 40.0f + hyst;
                }
                map_approach_filter(ins);  // 2026-12-09 dynobj2: no approach -> out (before the cap)
                map_cap(o.x, o.y, ins);
                for (size_t i = 0; i < s.rails.size(); ++i) {
                    Rail& r = s.rails[i];
                    const bool in = ins[i] != 0;
                    if (in != r.in_range && (r.open_ok || !in)) changed = true;
                    r.in_range = in;
                    n += in ? 1u : 0u;
                }
                apply_hidden();  // 0.8.6: also covers rails added later (props, custom reloads)
                if (n != s.in_range) RLOGI("%u of %zu rails within %.0f m of (%.1f, %.1f, %.1f)", n,
                                           s.rails.size(), s.cfg.range, o.x, o.y, o.z);
                s.in_range = n;
                if (changed) {
                    s.set_dirty = true;
                    s.push_pending = true;
                }
            }
        }
        if (s.props_toggle.load() && now >= s.next_props) {
            s.next_props = now + static_cast<ULONGLONG>(s.cfg.props_ms);
            props_scan();
        }
        if (s.cfg.verify) {
            // nearest unchecked rails first, not storage order: a rail the skater is about to reach is checked before
            // farther ones (13 checks a second, 250 rails in range)
            int budget = s.cfg.verify_per_tick;
            static std::vector<std::pair<float, size_t>> todo;
            todo.clear();
            for (size_t i = 0; i < s.rails.size(); ++i) {
                const Rail& r = s.rails[i];
                if (!r.in_range || r.verify_state == 2) continue;
                float zt = 0;
                const float d = std::isfinite(s.px) ? closest(r, s.px, s.py, zt) : 0.0f;  // nearest point, not midpoint
                todo.emplace_back(r.verify_state == 1 ? -1.0f : std::isfinite(d) ? d : 0.0f, i);  // a started one first
            }
            const size_t k = std::min<size_t>(todo.size(), static_cast<size_t>(budget));
            std::partial_sort(todo.begin(), todo.begin() + static_cast<std::ptrdiff_t>(k), todo.end());
            for (size_t j = 0; j < k && budget > 0; ++j) {
                Rail& r = s.rails[todo[j].second];
                r.verify_state = 1;
                while (budget > 0 && r.verify_state != 2) {
                    verify_step(r, ped);
                    --budget;
                }
            }
        }
    }
    if (s.cfg.audit) audit_step();  // 0.8.2: budgeted slices of the runtime check
    {
        const double us = qpc_since(t0);
        s.sec.us_sum += us;
        s.sec.us_max = std::max(s.sec.us_max, us);
        ++s.sec.ticks;
    }
    if (s.set_dirty) {
        s.set_dirty = false;
        const uint32_t before = s.emitted;
        rebuild();
        if (s.emitted != before) RLOGV("emitted set: %u rails (%zu triangles, %zu clearance volumes)", s.emitted,
                                       s.tris.size(), s.vols.size());
        s.push_pending = true;
    }
    if (now >= s.next_log) {
        s.next_log = now + 1000;
        if (en && active && (s.sec.ticks || s.sec.wall_skips || s.sec.reprobes)) {
            {  // 2026-12-11 live stats
                stats::Rec& r = stats::cur();
                r.have_rails = true, r.r_in_range = s.in_range, r.r_total = static_cast<uint32_t>(s.rails.size());
                r.r_emitted = s.emitted, r.r_tris = static_cast<uint32_t>(s.tris.size());
            }
            RLOGI("1 s: %u of %zu rails in range (map rails %u, %u capped) -> %u emitted (%zu tris) | verify: %llu probes (%llu failed), "
                  "%u rails checked, %u with GTA collision on the line, %u aligned | helpers: %llu wall columns "
                  "skipped, %llu fine samples re-probed under a rail (%llu landed lower) | clearance %u runs %.0f us avg "
                  "%.0f max on the script thread (%u on the job thread, %u dropped stale; pass %.0f us avg %.0f max on "
                  "%u threads, %.0f us busy avg; last: %u triangles out, %zu volumes of %u rails, %u rails clipped) | "
                  "%.0f us per tick avg, %.0f max (incl. runtime check slices)",
                  s.in_range, s.rails.size(), M().rails, M().capped, s.emitted, s.tris.size(),
                  static_cast<unsigned long long>(s.sec.probes), static_cast<unsigned long long>(s.sec.probe_failed),
                  s.verified, s.verified_seen, s.aligned, static_cast<unsigned long long>(s.sec.wall_skips),
                  static_cast<unsigned long long>(s.sec.reprobes), static_cast<unsigned long long>(s.sec.reprobes_lower),
                  s.c_runs, s.c_runs ? s.c_us_sum / s.c_runs : 0.0, s.c_us_max, s.c_async_runs, s.c_stale,
                  s.c_runs ? s.c_worker_sum / s.c_runs : 0.0, s.c_worker_max, s.c_threads,
                  s.c_runs ? s.c_busy_sum / s.c_runs : 0.0, s.c_tris, s.vols.size(), s.emitted, s.c_rails_n,
                  s.sec.ticks ? s.sec.us_sum / static_cast<double>(s.sec.ticks) : 0.0, s.sec.us_max);
        }
        s.c_runs = 0;
        s.c_us_sum = s.c_us_max = 0;
        s.c_worker_sum = s.c_worker_max = s.c_busy_sum = 0;  // 2026-12-09 clearfast
        s.c_async_runs = s.c_stale = 0;
        s.total.probes += s.sec.probes;
        s.total.wall_skips += s.sec.wall_skips;
        s.total.reprobes += s.sec.reprobes;
        s.sec = Stats{};
    }
    if (!s.push_pending || now < s.next_push) return false;
    s.push_pending = false;
    s.next_push = now + static_cast<ULONGLONG>(s.cfg.push_ms);
    return true;
}

// ---- 2026-12-09 clearfast: the clearance pass (rail_clearance.cpp) ---------------------------------------------

namespace {

double now_us_qpc() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (!S().freq.QuadPart) QueryPerformanceFrequency(&S().freq);
    return static_cast<double>(t.QuadPart) * 1e6 / static_cast<double>(S().freq.QuadPart);
}

// The current rail version's volumes (copied once per version; the grid / box tree is built by the first pass).
std::shared_ptr<VolSet> cur_volset() {
    State& s = S();
    if (!s.vs || s.vs->version != s.version) {
        auto v = std::make_shared<VolSet>();
        v->version = s.version;
        v->segs = s.segs;
        v->vols = s.vols;
        v->near_lo[0] = s.near_lo[0], v->near_lo[1] = s.near_lo[1], v->near_hi[0] = s.near_hi[0], v->near_hi[1] = s.near_hi[1];
        s.vs = std::move(v);
    }
    return s.vs;
}

void build_index(VolSet& v) {
    if (v.idx_built) return;
    v.idx.build(v.segs, v.near_lo, v.near_hi);
    v.idx_built = true;
}

clr::Opts clear_opts() {
    const State& s = S();
    clr::Opts o;
    o.clearance = s.cfg.clearance;
    o.audit_before = s.cfg.audit_before;
    for (int k = 0; k < 256; ++k) o.rail_kind[k] = is_rail_kind(static_cast<uint8_t>(k));
    return o;
}

clr::Pool* pool() {
    State& s = S();
    if (!s.pool && s.cfg.clear_threads > 0) s.pool = new clr::Pool(s.cfg.clear_threads);  // never freed (see Pool)
    return s.pool;
}

void clear_job_main(ClearJob* j) {
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(j->m);
            j->cv.wait(lk, [&] { return j->go; });
            j->go = false;
        }
        LARGE_INTEGER f, t0, t1, t2;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);
        if (j->pre) j->pre(j->tris, j->kinds);
        if (j->vs) {
            build_index(*j->vs);
            QueryPerformanceCounter(&t1);
            clr::run_chunked(j->tris.data(), j->kinds.data(), j->tris.size(), j->vs->view(), j->o, j->r, j->pool, j->chunk);
        } else {  // perf: nothing to clear: the set passes through
            QueryPerformanceCounter(&t1);
            j->r = clr::Result{};
            j->r.out.swap(j->tris);
            j->r.out_k.swap(j->kinds);
        }
        if (j->post) j->post(j->r.out, j->r.out_k);
        j->pre = nullptr, j->post = nullptr;
        QueryPerformanceCounter(&t2);
        j->idx_us = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(f.QuadPart);
        j->wall_us = static_cast<double>(t2.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(f.QuadPart);
        j->done.store(true, std::memory_order_release);
    }
}

// A plugins\skate\clearance_<n>.skcl capture of the pass's input (Rails: dump host world), replayed offline by
// tools/clearance/clearance_harness.cpp (format there: CapHeader).
void write_capture(const std::vector<SvHostTri>& all, const std::vector<uint8_t>& kinds, const VolSet& v,
                   const clr::Opts& o) {
    State& s = S();
#pragma pack(push, 1)
    struct CapHeader {
        char magic[4];
        uint32_t version;
        uint32_t ntris, nsegs, nvols, nrails, flags;
        float near_lo[2], near_hi[2];
        uint32_t sz_tri, sz_seg, sz_vol;
        uint8_t rail_kind[256];
    } h{};
#pragma pack(pop)
    std::memcpy(h.magic, "SKCL", 4);
    h.version = 1;
    h.ntris = static_cast<uint32_t>(all.size()), h.nsegs = static_cast<uint32_t>(v.segs.size());
    h.nvols = static_cast<uint32_t>(v.vols.size()), h.nrails = static_cast<uint32_t>(s.rails.size());
    h.flags = (o.clearance ? 1u : 0u) | (o.audit_before ? 2u : 0u);
    h.near_lo[0] = v.near_lo[0], h.near_lo[1] = v.near_lo[1], h.near_hi[0] = v.near_hi[0], h.near_hi[1] = v.near_hi[1];
    h.sz_tri = sizeof(SvHostTri), h.sz_seg = sizeof(SegNear), h.sz_vol = sizeof(Vol);
    for (int k = 0; k < 256; ++k) h.rail_kind[k] = o.rail_kind[k] ? 1 : 0;
    wchar_t name[64];
    std::swprintf(name, 64, L"\\clearance_%u.skcl", s.dumps + 1);
    const std::wstring p = s.skate_dir + name;
    FILE* f = nullptr;
    bool ok = _wfopen_s(&f, p.c_str(), L"wb") == 0 && f;
    if (ok) {
        ok = std::fwrite(&h, sizeof(h), 1, f) == 1 && std::fwrite(all.data(), sizeof(SvHostTri), all.size(), f) == all.size() &&
             std::fwrite(kinds.data(), 1, kinds.size(), f) == kinds.size() &&
             std::fwrite(v.segs.data(), sizeof(SegNear), v.segs.size(), f) == v.segs.size() &&
             std::fwrite(v.vols.data(), sizeof(Vol), v.vols.size(), f) == v.vols.size();
        std::fclose(f);
    }
    RLOGI("dump: clearance input %s: %zu triangles, %zu segments, %zu volumes -> plugins\\skate%ls; replay offline with "
          "tools/clearance/clearance_harness replay <file> (old pass vs new, byte compare + timing)",
          ok ? "written" : "FAILED", all.size(), v.segs.size(), v.vols.size(), name);
}

// Start of a pass: clears the last result (rails' clip counts, snapshots, counters). Script thread.
void clear_reset() {
    State& s = S();
    s.snap_ready = false;
    s.pre_t.clear(), s.pre_k.clear(), s.post_t.clear(), s.post_k.clear();
    for (Rail& r : s.rails) r.clear_n = 0, r.clear_kinds = 0;
    s.c_removed = s.c_clipped = s.c_pieces = s.c_kinds = s.c_intruded = 0;
}

// End of a pass: the result into the composed set and State. Script thread.
void clear_take(clr::Result& r, std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds) {
    State& s = S();
    for (Rail& rl : s.rails) rl.clear_n = 0, rl.clear_kinds = 0;
    uint32_t rails_hit = 0;
    for (const clr::RailHit& h : r.hits) {
        if (h.rail >= s.rails.size()) continue;
        Rail& rl = s.rails[h.rail];
        rails_hit += rl.clear_n == 0 ? 1u : 0u;
        ++rl.clear_n;
        rl.clear_kinds |= h.kind_bit;
    }
    s.pre_t.swap(r.pre_t), s.pre_k.swap(r.pre_k), s.post_t.swap(r.post_t), s.post_k.swap(r.post_k);
    s.c_removed = r.removed, s.c_clipped = r.clipped, s.c_pieces = r.pieces, s.c_kinds = r.kinds;
    s.c_intruded = r.intruded;
    s.c_tris = static_cast<uint32_t>(r.out.size());
    s.c_rails_n = rails_hit;
    s.c_threads = r.threads;
    all.swap(r.out);
    kinds.swap(r.out_k);
    s.snap_ready = true;
}

void clear_note(double script_us, double worker_us, double busy_us) {
    State& s = S();
    s.c_us = script_us;
    ++s.c_runs;
    ++s.c_total_runs;
    s.c_us_sum += script_us;
    s.c_us_max = std::max(s.c_us_max, script_us);
    s.c_worker_sum += worker_us;
    s.c_worker_max = std::max(s.c_worker_max, worker_us);
    s.c_busy_sum += busy_us;
}

}  // namespace

uint32_t clear_volumes(std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds) {
    State& s = S();
    clear_reset();
    if (!enabled() || s.segs.empty()) return 0;
    const double t0 = now_us_qpc();
    kinds.resize(all.size(), 0);
    const std::shared_ptr<VolSet> v = cur_volset();
    build_index(*v);
    const clr::Opts o = clear_opts();
    if (s.req_dump.load()) write_capture(all, kinds, *v, o);
    static clr::Result r;
    const double tp = now_us_qpc();
    if (s.cfg.clear_threads <= 0) clr::run_serial(all.data(), kinds.data(), all.size(), v->view(), o, r);
    else clr::run_chunked(all.data(), kinds.data(), all.size(), v->view(), o, r, pool(), static_cast<uint32_t>(s.cfg.clear_chunk));
    const double pass_us = now_us_qpc() - tp;
    clear_take(r, all, kinds);
    clear_note(now_us_qpc() - t0, pass_us, r.worker_us);
    return s.c_intruded;
}

bool clear_async() {
    const State& s = S();
    return !s.layer && s.cfg.clear_async && enabled() && !s.segs.empty();
}

bool clear_busy() {
    const State& s = S();
    return s.cj && s.cj->busy;
}

bool clear_sync_wanted() {
    const State& s = S();
    return !s.layer && !s.cfg.clear_async && enabled() && !s.segs.empty();
}

void set_layer(bool on) { S().layer = on; }
bool layer_on() { return S().layer; }

uint32_t version() { return S().version; }

uint64_t layer(std::vector<SvHostTri>& strips, std::vector<SvRailVol>& vols) {
    const State& s = S();
    strips.clear();
    vols.clear();
    if (!enabled()) return 0;
    strips = s.tris;
    if (s.cfg.clearance) {
        vols.reserve(s.vols.size());
        for (const Vol& v : s.vols) {
            SvRailVol o{};
            for (int i = 0; i < 6; ++i) o.planes[i][0] = v.p[i].nx, o.planes[i][1] = v.p[i].ny, o.planes[i][2] = v.p[i].nz, o.planes[i][3] = v.p[i].d;
            for (int a = 0; a < 3; ++a) o.lo[a] = v.lo[a], o.hi[a] = v.hi[a];
            o.rail = v.rail;
            vols.push_back(o);
        }
    }
    uint64_t h = hash_tris(strips, 1469598103934665603ull);
    for (const SvRailVol& v : vols) {
        uint32_t b[24];
        std::memcpy(b, v.planes, sizeof b);
        for (uint32_t x : b) h = (h ^ x) * 1099511628211ull;
    }
    return h | 1;  // never 0 (0: nothing sent yet)
}

uint64_t tail_sig(size_t* count) {
    const State& s = S();
    if (s.layer) {  // rail layer: the rails are not in the host world
        if (count) *count = 0;
        return 0;
    }
    if (count) *count = enabled() ? s.tris.size() : 0;
    if (!enabled()) return 0;
    uint64_t h = hash_tris(s.tris, 1469598103934665603ull);
    for (uint8_t k : s.tri_kind) h = (h ^ k) * 1099511628211ull;
    return (h ^ static_cast<uint64_t>(s.version)) * 1099511628211ull;
}

void clear_submit(std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds, ClearHook pre, ClearHook post) {
    State& s = S();
    const double t0 = now_us_qpc();
    s.snap_ready = false;  // (the rails' clip counts and the snapshots stay until the result replaces them)
    if (!s.cj) {
        s.cj = new ClearJob();  // never freed (see ClearJob)
        s.cj->pool = pool();
        std::thread(clear_job_main, s.cj).detach();
    }
    ClearJob& j = *s.cj;
    kinds.resize(all.size(), 0);
    j.tris.swap(all);
    j.kinds.swap(kinds);
    all.clear();
    kinds.clear();
    j.vs = clear_async() ? cur_volset() : nullptr;  // perf: no rails to clear: the hooks only
    j.o = clear_opts();
    j.chunk = static_cast<uint32_t>(s.cfg.clear_chunk);
    if (s.req_dump.load() && j.vs) {
        if (pre) pre(j.tris, j.kinds), pre = nullptr;  // (the capture is the pass's whole input)
        build_index(*j.vs);  // (before the job thread can see it)
        write_capture(j.tris, j.kinds, *j.vs, j.o);
    }
    j.pre = std::move(pre);
    j.post = std::move(post);
    j.done.store(false, std::memory_order_relaxed);
    j.busy = true;
    {
        std::lock_guard<std::mutex> lk(j.m);
        j.go = true;
    }
    j.cv.notify_one();
    j.submit_us = now_us_qpc() - t0;
}

int clear_poll(std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds, uint32_t& hits) {
    State& s = S();
    hits = 0;
    if (!s.cj || !s.cj->busy || !s.cj->done.load(std::memory_order_acquire)) return 0;
    ClearJob& j = *s.cj;
    const double t0 = now_us_qpc();
    j.busy = false;
    if (!j.vs) {  // perf: no pass ran (nothing to clear when it was handed over)
        clear_reset();
        all.swap(j.r.out);
        kinds.swap(j.r.out_k);
        return 1;
    }
    if (j.vs->version != s.version || !enabled()) {  // the rails changed while it ran: not the emitted set's volumes
        ++s.c_stale;
        ++s.c_total_stale;
        all.clear();
        kinds.clear();
        return -1;
    }
    clear_take(j.r, all, kinds);
    ++s.c_async_runs;
    clear_note(j.submit_us + (now_us_qpc() - t0), j.wall_us, j.r.worker_us);
    hits = s.c_intruded;
    return 1;
}

void append(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds) {
    State& s = S();
    if (kinds) kinds->resize(out.size(), 0);
    s.append_base = out.size();
    if (!enabled() || s.layer) return;  // rail layer: the runtime adds them
    out.insert(out.end(), s.tris.begin(), s.tris.end());
    if (kinds) kinds->insert(kinds->end(), s.tri_kind.begin(), s.tri_kind.end());
}

void audit_push(const std::vector<SvHostTri>& all, const std::vector<uint8_t>& kinds) {
    State& s = S();
    if (s.req_dump.exchange(false)) write_dump(all, kinds);
    if (s.layer || !s.cfg.audit || !enabled() || s.emit_order.empty() || !s.snap_ready) return;
    if (s.append_base + s.tris.size() > all.size()) return;
    s.snap_ready = false;
    auto make = [&](bool before) {
        Snap sn;
        sn.before = before;
        sn.version = s.version;
        sn.tris = before ? s.pre_t : s.post_t;
        sn.kinds = before ? s.pre_k : s.post_k;
        sn.owner.assign(sn.tris.size(), -1);
        sn.tris.insert(sn.tris.end(), s.tris.begin(), s.tris.end());
        sn.kinds.insert(sn.kinds.end(), s.tri_kind.begin(), s.tri_kind.end());
        sn.owner.insert(sn.owner.end(), s.tri_owner.begin(), s.tri_owner.end());
        for (uint32_t ri : s.emit_order) {
            const Rail& r = s.rails[ri];
            RailGeo g;
            g.pts = r.pts;
            g.hw = r.strip_w * 0.5f;
            g.rail = ri;
            g.src = r.src;
            g.kind = r.kind;
            g.len3 = r.len3;
            sn.rails.push_back(std::move(g));
        }
        sn.removed = s.c_removed, sn.clipped = s.c_clipped, sn.pieces = s.c_pieces, sn.clear_kinds = s.c_kinds;
        return sn;
    };
    const uint64_t h = hash_tris(s.post_t, 1469598103934665603ull) ^ (static_cast<uint64_t>(s.version) << 1);
    if (h == s.last_hash && s.version == s.last_version) {
        ++s.audits_skipped;
        return;
    }
    s.last_hash = h;
    s.last_version = s.version;
    s.pending.clear();  // only the newest world matters
    if (s.cfg.audit_before && s.c_intruded) s.pending.push_back(make(true));
    s.pending.push_back(make(false));
}

bool owns_wall_hit(float x, float y, float z) {
    State& s = S();
    if (!enabled()) return false;
    for (const uint32_t ri : s.emit_order) {  // 2026-12-09 map rails: emitted only (thousands of map rails loaded)
        if (ri >= s.rails.size()) continue;
        const Rail& r = s.rails[ri];
        if (!r.emitted() || r.kind == kKindEdge) continue;  // 2026-12-09 automesh: an edge's face is a real wall
        float top = 0;
        if (closest(r, x, y, top) > r.width * 0.5f + s.cfg.wall_margin) continue;
        if (z <= top + 0.10f && z >= top - s.cfg.post_depth) return true;
    }
    return false;
}

bool on_rail_top(float x, float y, float z, float& below) {
    State& s = S();
    if (!enabled()) return false;
    for (const uint32_t ri : s.emit_order) {  // 2026-12-09 map rails: emitted only (thousands of map rails loaded)
        if (ri >= s.rails.size()) continue;
        const Rail& r = s.rails[ri];
        if (!r.emitted() || r.kind == kKindEdge) continue;  // 2026-12-09 automesh: an edge's top is real ground
        float top = 0;
        if (closest(r, x, y, top) > r.width * 0.5f + 0.05f) continue;
        if (std::fabs(z - top) <= 0.10f) {
            below = top - std::max(r.width, 0.05f) - 0.04f;
            return true;
        }
    }
    return false;
}

bool covers_ridge(const float a[3], const float b[3], std::string* src, float* dz, float* dplan) {
    State& s = S();
    if (!s.cfg.bake_dedupe) return false;
    const float rdx = b[0] - a[0], rdy = b[1] - a[1], rl = std::hypot(rdx, rdy);
    if (rl < 1e-4f) return false;
    const float cos_tol = std::cos(s.cfg.dedupe_deg * kPi / 180.0f);
    for (const Rail& r : s.rails) {
        if (!r.active || r.kind == kKindEdge) continue;  // 2026-12-09 automesh: edges never suppress a bake ridge
        float za = 0, zb = 0, uxa = 0, uya = 0;
        const float da = closest(r, a[0], a[1], za, &uxa, &uya);
        if (!(da <= s.cfg.dedupe_m) || std::hypot(da, a[2] - za) > s.cfg.dedupe_m) continue;
        const float db = closest(r, b[0], b[1], zb);
        if (!(db <= s.cfg.dedupe_m) || std::hypot(db, b[2] - zb) > s.cfg.dedupe_m) continue;
        if (std::fabs((rdx * uxa + rdy * uya) / rl) < cos_tol) continue;
        if (src) *src = r.src;
        if (dz) *dz = 0.5f * ((a[2] - za) + (b[2] - zb));
        if (dplan) *dplan = 0.5f * (da + db);
        return true;
    }
    return false;
}

bool wants_view() { return S().draft; }

// 0.8.5 (PORT.md section 27): the emitted rails' clearance volumes as boxes (12 edges each) within `radius`.
void view_volumes(const Line3& line, float px, float py, float radius) {
    static const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (const Vol& v : S().vols) {
        const float dx = px < v.lo[0] ? v.lo[0] - px : (px > v.hi[0] ? px - v.hi[0] : 0.0f);
        const float dy = py < v.lo[1] ? v.lo[1] - py : (py > v.hi[1] ? py - v.hi[1] : 0.0f);
        if (dx * dx + dy * dy > radius * radius) continue;
        for (const auto& ed : e) line(v.cn[ed[0]], v.cn[ed[1]], 16);
    }
}

void view_lines(const Line3& line, float px, float py) {
    State& s = S();
    for (const Rail& r : s.rails) {
        if (r.kind != kKindCustom || r.pts.size() < 2) continue;
        float zt = 0;
        if (closest(r, px, py, zt) > 60.0f) continue;
        for (size_t i = 0; i + 1 < r.pts.size(); ++i) {
            const float p[3] = {r.pts[i].x, r.pts[i].y, r.pts[i].z}, q[3] = {r.pts[i + 1].x, r.pts[i + 1].y, r.pts[i + 1].z};
            line(p, q, r.active ? 11 : 9);
        }
    }
    if (!s.draft) return;
    for (const P3& p : s.draft_pts) {  // control points: 3D crosses
        const float h = 0.06f;
        const float xa[3] = {p.x - h, p.y, p.z}, xb[3] = {p.x + h, p.y, p.z};
        const float ya[3] = {p.x, p.y - h, p.z}, yb[3] = {p.x, p.y + h, p.z};
        const float za[3] = {p.x, p.y, p.z}, zb[3] = {p.x, p.y, p.z + 0.2f};
        line(xa, xb, 12), line(ya, yb, 12), line(za, zb, 12);
    }
    if (s.draft_pts.size() >= 2) {
        const std::vector<P3> sp = sample_points(s.draft_pts, s.cfg.custom_catmull && s.draft_pts.size() >= 3, s.cfg.custom_step);
        for (size_t i = 0; i + 1 < sp.size(); ++i) {
            const float p[3] = {sp[i].x, sp[i].y, sp[i].z}, q[3] = {sp[i + 1].x, sp[i + 1].y, sp[i + 1].z};
            line(p, q, 12);
        }
    }
    if (s.have_snap) {
        const float p[3] = {s.snap_from.x, s.snap_from.y, s.snap_from.z}, q[3] = {s.snap_to.x, s.snap_to.y, s.snap_to.z};
        line(p, q, 10);
    }
}

void note_wall_skip() { ++S().sec.wall_skips; }
void note_reprobe(bool landed_lower) {
    ++S().sec.reprobes;
    if (landed_lower) ++S().sec.reprobes_lower;
}

void log_stats(const char* why) {
    State& s = S();
    RLOGI("stats (%s): %s; %zu rails, %u in range, %u emitted (%zu triangles, %zu clearance volumes); %u verified (%u with "
          "GTA collision on the line, %u aligned); %u runtime checks (%u skipped: nothing changed); last clearance: %u "
          "triangles intruded (%u removed, %u clipped into %u pieces; %s) in %.0f us of the script thread (%llu passes "
          "since start, %llu dropped stale; %d workers, %s); props scans %u (%u failed); "
          "custom rails %zu (%s); totals: %llu probes, %llu wall columns skipped, %llu fine re-probes",
          why, enabled() ? "on" : "off", s.rails.size(), s.in_range, s.emitted, s.tris.size(), s.vols.size(), s.verified,
          s.verified_seen, s.aligned, s.audits, s.audits_skipped, s.c_intruded, s.c_removed, s.c_clipped, s.c_pieces,
          kinds_text(s.c_kinds).c_str(), s.c_us, static_cast<unsigned long long>(s.c_total_runs),
          static_cast<unsigned long long>(s.c_total_stale), s.cfg.clear_threads,
          s.cfg.clear_async ? "job thread" : "fork-join", s.props_scans, s.props_failed, s.defs.size(),
          s.custom_on.load() ? "on" : "off", static_cast<unsigned long long>(s.total.probes),
          static_cast<unsigned long long>(s.total.wall_skips), static_cast<unsigned long long>(s.total.reprobes));
    {  // 2026-12-09 map rails
        const MapState& m = M();
        RLOGI("map rails: %s; %u cell files, %zu cells tracked, %u loaded, %u without a file, %u bad, %u unloaded; %u map "
              "rails now (%u off by ini, %u left out by rails_prebake_max); cell reads %.0f us total (worker), apply %.0f "
              "us max (tick)",
              m.w ? "on" : "off", m.files, m.cells.size(), m.loads, m.empty, m.bad, m.unloads, m.rails, m.skipped_kind,
              m.capped, m.read_us, m.apply_us_max);
    }
    for (const Rail& r : s.rails)
        if (r.map_cell == INT64_MIN || r.in_range)  // 2026-12-09 map rails: only those in range (thousands otherwise)
        RLOGI("  %-24s [%s] (%.2f, %.2f, %.2f)->(%.2f, %.2f, %.2f) %.2f m w %.3f%s%s%s%s", r.src.c_str(),
              kind_name(r.kind), r.ax, r.ay, r.az, r.bx, r.by, r.bz, r.len3, r.width, r.in_range ? " [in range]" : "",
              r.verify_state == 2 ? (r.vhits >= 2 ? " [aligned]" : r.vhits ? " [partly aligned]" : " [NOT in GTA collision]") : "",
              r.emitted() ? " [EMITTED]" : "", r.audit < 0 ? "" : r.audit ? " [runtime: accepted]" : " [runtime: REJECTED]");
}

int editor_row_count() { return kEdCount; }

EditorRow editor_row(int i) {
    switch (i) {
        case kEdNew: return {"New rail", "Starts a draft custom rail (rail_N). Then aim at the rail with the camera centre and use Add point.", false, false};
        case kEdAdd:
            return {"Add point at aim", "Adds the camera-centre hit, snapped to the nearest edge / crest within 8 cm (logged). "
                                        "Points + spline preview show in the collision view (borderless).", false, false};
        case kEdUndo: return {"Undo point", "Removes the draft's last point.", false, false};
        case kEdFinish:
            return {"Close / finish rail (save)", "Saves the draft (>= 2 points) to plugins\\skate\\rails\\custom.json; the "
                                                  "rail is emitted like the park rails (validation logged).", false, false};
        case kEdCancel: return {"Cancel draft", "Drops the draft (nothing saved).", false, false};
        case kEdDelete:
            return {"Delete nearest custom rail", "Removes the custom rail nearest to you from custom.json (the old file is "
                                                  "kept as custom.json.bak).", false, false};
        case kEdHide:
            return {"Hide aimed park rail", "Removes the park / prop rail at the screen centre (1.5 m; else the one "
                                            "nearest you, 3 m) from the Skate world; saved in rails\\hidden.json.", false, false};
        case kEdHideChain:
            return {"Hide aimed park rail + joined pieces", "Like 'Hide aimed park rail', plus every rail piece joined to "
                                                            "it end to end (split / curved rails).", false, false};
        case kEdUnhide: return {"Unhide nearest hidden rail", "Brings back the hidden rail nearest the aim point / you.", false, false};
        case kEdUnhideAll: return {"Unhide all park rails", "Empties rails\\hidden.json.", false, false};
        case kEdList: return {"List custom rails (logged)", "Logs every custom rail: length, bends, profile, emitted, runtime check.", false, false};
        case kEdReload: return {"Reload custom.json now", "Re-reads the file (it is also polled every 2 s).", false, false};
        case kEdToggle: return {"Custom rails (on/off)", "Emit the custom rails or not (ini rails_custom).", true, S().custom_on.load()};
        default: return {"?", "", false, false};
    }
}

void VISE_CALL menu_editor_action(void* user) {
    const int i = static_cast<int>(reinterpret_cast<uintptr_t>(user));
    if (i >= 0 && i < kEdCount) S().ed_req.fetch_or(1u << i);
}

void VISE_CALL menu_editor_toggle(void* user, int32_t on) {
    if (static_cast<int>(reinterpret_cast<uintptr_t>(user)) == kEdToggle) S().custom_on.store(on != 0);
}

// 2026-12-09 entity bounds: rails from exact entity templates (see world_rails.hpp set_entity_rails).
void set_entity_rails(const std::vector<EntityRail>& in) {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    auto is_entity = [](const Rail& r) { return r.kind == 3 && r.src.rfind("entity:", 0) == 0; };
    size_t added = 0, dropped = 0;
    for (size_t i = s.rails.size(); i-- > 0;) {
        const Rail& r = s.rails[i];
        if (!is_entity(r)) continue;
        bool keep = false;
        for (const EntityRail& e : in)
            if (e.key == r.key) {
                keep = true;
                break;
            }
        if (keep) continue;
        if (r.emitted()) s.push_pending = true;
        s.rails.erase(s.rails.begin() + static_cast<std::ptrdiff_t>(i));
        ++dropped;
    }
    for (const EntityRail& e : in) {
        bool known = false;
        for (Rail& r : s.rails)
            if (is_entity(r) && r.key == e.key) {
                r.seen = now;
                known = true;
                break;
            }
        if (known) continue;
        Rail r = table_rail(e.a[0], e.a[1], e.a[2], e.b[0], e.b[1], e.b[2], e.width, 3);
        r.key = e.key;
        r.seen = now;
        r.src = "entity:" + e.src;
        if (!finish_rail(r)) continue;
        r.verify_state = 2;
        r.open_ok = true;
        r.in_range = true;
        s.rails.push_back(std::move(r));
        ++added;
    }
    if (added || dropped) {
        s.set_dirty = true;
        RLOGV("entity rails: %zu added, %zu dropped (%zu requested)", added, dropped, in.size());
    }
}
// end 2026-12-09 entity bounds

// 2026-12-09 rail-editor: user-authored object rails (see world_rails.hpp set_object_rails, object_rails.cpp).
void set_object_rails(const std::vector<ObjectRail>& in) {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    auto is_object = [](const Rail& r) { return r.kind == 3 && r.src.rfind("object:", 0) == 0; };
    std::unordered_set<uint64_t> want;
    want.reserve(in.size() * 2);
    for (const ObjectRail& e : in) want.insert(e.key);
    std::unordered_set<uint64_t> have;
    size_t added = 0, dropped = 0, bad = 0;
    for (size_t i = s.rails.size(); i-- > 0;) {
        Rail& r = s.rails[i];
        if (!is_object(r)) continue;
        if (want.count(r.key)) {
            r.seen = now;
            have.insert(r.key);
            continue;
        }
        if (r.emitted()) s.push_pending = true;
        s.rails.erase(s.rails.begin() + static_cast<std::ptrdiff_t>(i));
        ++dropped;
    }
    for (const ObjectRail& e : in) {
        if (have.count(e.key)) continue;
        Rail r;
        r.kind = 3;
        for (const auto& p : e.pts) r.pts.push_back({p[0], p[1], p[2]});
        r.width = r.strip_w = std::clamp(e.width, 0.02f, 0.30f);
        r.depth = s.cfg.box_depth;
        r.profile = e.profile;
        r.open_side = e.open_side ? e.open_side : 3;
        r.key = e.key;
        r.seen = now;
        r.src = "object:" + e.src;
        if (!finish_rail(r)) {
            ++bad;
            continue;
        }
        r.verify_state = 2;
        r.open_ok = true;
        r.in_range = true;
        have.insert(e.key);
        s.rails.push_back(std::move(r));
        ++added;
    }
    if (added || dropped) {
        s.set_dirty = true;
        RLOGI("object rails: %zu added, %zu dropped, %zu invalid (%zu requested)", added, dropped, bad, in.size());
    }
}
// end 2026-12-09 rail-editor

// 2026-12-09 automesh: second-pass edge rails (see world_rails.hpp set_edge_rails / coverage).
void set_edge_rails(const std::vector<EdgeRail>& in) {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    size_t added = 0, dropped = 0;
    for (size_t i = s.rails.size(); i-- > 0;) {
        const Rail& r = s.rails[i];
        if (r.kind != kKindEdge) continue;
        bool keep = false;
        for (const EdgeRail& e : in)
            if (e.key == r.key) {
                keep = true;
                break;
            }
        if (keep) continue;
        if (r.emitted()) s.push_pending = true;
        s.rails.erase(s.rails.begin() + static_cast<std::ptrdiff_t>(i));
        ++dropped;
    }
    for (const EdgeRail& e : in) {
        bool known = false;
        for (Rail& r : s.rails)
            if (r.kind == kKindEdge && r.key == e.key) {
                r.seen = now;
                known = true;
                break;
            }
        if (known || e.pts.size() < 2) continue;
        Rail r;
        r.pts.clear();
        for (const EdgeRail::Pt& q : e.pts) r.pts.push_back({q.x, q.y, q.z});
        r.kind = kKindEdge;
        r.width = r.strip_w = std::clamp(e.width, 0.02f, 0.60f);
        r.depth = std::max(0.02f, e.depth);
        r.profile = e.open == 3 ? 0 : 1;  // ridge: both long edges are lips; ledge: the drop side only
        r.open_side = e.open == 1 || e.open == 2 ? e.open : 3;
        r.material = e.material;
        r.key = e.key;
        r.seen = now;
        r.src = "edge:" + e.src;
        if (!finish_rail(r)) continue;
        r.verify_state = 2;  // measured by the edge refine (probes on GTA's collision): no verify pass
        r.open_ok = true;
        r.in_range = true;   // the range pass (tick) re-evaluates it
        s.rails.push_back(std::move(r));
        ++added;
    }
    if (added || dropped) {
        s.set_dirty = true;
        s.push_pending = true;
        RLOGI("edge rails: %zu added, %zu dropped (%zu requested)", added, dropped, in.size());
    }
}

float coverage(const std::vector<float>& xyz, float plan_m, float dz_m, std::string* src) {
    State& s = S();
    const size_t n = xyz.size() / 3;
    if (!n) return 0.0f;
    float lo[2] = {INFINITY, INFINITY}, hi[2] = {-INFINITY, -INFINITY};
    for (size_t k = 0; k < n; ++k)
        for (int a = 0; a < 2; ++a) lo[a] = std::min(lo[a], xyz[3 * k + a]), hi[a] = std::max(hi[a], xyz[3 * k + a]);
    std::vector<uint8_t> hit(n, 0);
    for (const Rail& r : s.rails) {
        if (r.kind == kKindEdge || !r.active || r.hidden || r.pts.size() < 2) continue;
        bool close_by = false;  // segment bounding-box reject (map rails: thousands loaded)
        for (size_t i = 0; i + 1 < r.pts.size() && !close_by; ++i) {
            const P3& u = r.pts[i];
            const P3& v = r.pts[i + 1];
            close_by = std::max(u.x, v.x) >= lo[0] - 1.0f && std::min(u.x, v.x) <= hi[0] + 1.0f &&
                       std::max(u.y, v.y) >= lo[1] - 1.0f && std::min(u.y, v.y) <= hi[1] + 1.0f;
        }
        if (!close_by) continue;
        bool any = false;
        for (size_t k = 0; k < n; ++k) {
            if (hit[k]) continue;
            float zt = 0;
            const float d = closest(r, xyz[3 * k], xyz[3 * k + 1], zt);
            if (d <= plan_m + r.strip_w * 0.5f && std::fabs(zt - xyz[3 * k + 2]) <= dz_m) hit[k] = 1, any = true;
        }
        if (any && src && src->empty()) *src = r.src;
    }
    size_t c = 0;
    for (uint8_t h : hit) c += h;
    return static_cast<float>(c) / static_cast<float>(n);
}
// end 2026-12-09 automesh

}  // namespace rails
