// vise-skate: aim cursor + "mark as solid" (2026-12-09 dynobj). See aim_mark.hpp.
//
// Natives (hashes / layouts as object_rails.cpp, which runs the same capture [game: review.json entries 2026-12-09
// with entity type 3, model, pose and dims]):
//   GET_FINAL_RENDERED_CAM_COORD 0x13D4BE90ACAD1FDA, GET_FINAL_RENDERED_CAM_ROT 0x7A22D9359FD97A42 (i32 2 -> radians)
//   START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE 0x5CE1AA79C886F927 (v3, v3, i32 flags, h ignore, i32 options)
//   GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL 0xCB8BC0376085ADD5 / GET_SHAPE_TEST_RESULT 0xAEF704E212175383 (fallback)
//   DOES_ENTITY_EXIST, GET_ENTITY_TYPE 0x5B994B1F68096953 (1 ped, 2 vehicle, 3 object), GET_ENTITY_MODEL,
//   GET_MODEL_DIMENSIONS, GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS (axes with scale, as world_dynamic)

#include "aim_mark.hpp"
#include "bake_tool.hpp"  // 2026-12-10: map geometry marks go to the bake marks

#include "entity_bounds.hpp"
#include "world_dynamic.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace aimmark {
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
constexpr uint64_t GET_OFFSET_IN_WORLD = 0x4F1ED7B7E7660CD7ull;
}  // namespace nh

constexpr uint8_t kCol = 10;  // collision view colour: aim crosshair + hit
// 2026-12-09 dynobj2: the status terms (user: clear words; also in the log and the brain note)
constexpr const char* kTermExact = "solid (exact shape)";          // sent to Skate with the model's own collision shape
constexpr const char* kTermBox = "solid (box)";                    // sent as its bounding box (no shape file / over budget)
constexpr const char* kTermUnused = "shape available, not used";   // a shape file exists; the model is not a collision prop
constexpr const char* kTermNone = "no collision";                  // no shape file, not marked
constexpr const char* kTermMap = "map";                            // static map geometry (Skate's map collision)

struct alignas(16) Out16 {
    float v[4];
};
struct alignas(16) OutHandle {
    uint64_t q[2];
};

struct Cfg {
    bool on = true;            // dyn_aim
    int ms = 60;               // dyn_aim_ms
    float range = 60.0f;       // dyn_aim_range
    int32_t flags = 511;       // dyn_aim_flags: every collision type (19 = map + vehicles + objects missed bridge decks)
    int32_t options = 4;       // dyn_aim_options
    bool text = true;          // dyn_aim_text
    float text_size = 0.03f;   // dyn_aim_text_size (camera units: 1 = half the screen height)
};

struct Dims {
    bool ok = false;
    float lo[3] = {}, hi[3] = {};
};

struct Aim {
    int r = -1;           // 1 hit, 0 nothing, -1 failed / none yet
    vise::Vec3 at{}, n{};
    int type = 0;         // 0 no entity (map), 1 ped, 2 vehicle, 3 object
    uint32_t mat = 0;     // 2026-12-10: surface material hash (GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL)
    uint64_t model = 0;
    vise::NativeHandle ent{};
    bool box = false;     // the outline below is valid
    bool tmpl = false;    // outline from the template's bbox (else the model dims)
    float ax[3][3] = {};  // right, forward, up with scale
    vise::Vec3 o{};
    float lo[3] = {}, hi[3] = {};
    Dims dims;            // GET_MODEL_DIMENSIONS (marked.tsv gets these)
    char name[64] = {};
    char status[64] = {};
    char solid[64] = {};
};

struct Verify {
    uint64_t model = 0;
    vise::Vec3 at{};
    ULONGLONG until = 0, from = 0;
    std::string name;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    std::atomic<int> mark_req{-1};  // 2026-12-10: the verdict (aim_mark.hpp Verdict), -1 = none
    bool open = false;
    ULONGLONG next = 0, next_log = 0;
    Aim aim;
    uint64_t logged_model = ~0ull;
    int logged_type = -2;
    std::unordered_map<uint64_t, Dims> dims;
    Verify verify;
    uint32_t casts = 0, marks = 0;
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[700];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] aim: ") + buf);
}
#define ALOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define ALOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

double ini_num(const std::wstring& path, const wchar_t* key, double def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", key, L"", buf, 64, path.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double v = std::wcstod(buf, &end);
    return end == buf || !std::isfinite(v) ? def : v;
}

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            ALOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        }
        return false;
    }
    return true;
}

bool finite3(const vise::Vec3& v) { return std::isfinite(v.x + v.y + v.z); }

// ---- the ray (as object_rails::cast) -------------------------------------------------------------------------------
int32_t probe(const vise::Vec3& a, const vise::Vec3& b, const vise::NativeHandle& ignore) {
    vise::NativeCall c;
    c.push_vec3(a);
    c.push_vec3(b);
    c.push_i32(S().cfg.flags);
    c.push_handle(ignore);
    c.push_i32(S().cfg.options);
    if (!nat(nh::LOS_PROBE_SYNC, c, "START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE")) return 0;
    return c.return_i32(0);
}

void cast(const vise::NativeHandle& ped, Aim& h) {
    h = Aim{};
    vise::NativeCall cc, cr;
    if (!nat(nh::CAM_COORD, cc, "GET_FINAL_RENDERED_CAM_COORD")) return;
    cr.push_i32(2);
    if (!nat(nh::CAM_ROT, cr, "GET_FINAL_RENDERED_CAM_ROT")) return;
    const vise::Vec3 cam = cc.return_vec3(0), rot = cr.return_vec3(0);
    if (!finite3(cam) || !finite3(rot)) return;
    const float cpi = std::cos(rot.x), sp = std::sin(rot.x), cy = std::cos(rot.z), sy = std::sin(rot.z);
    const float fw[3] = {-sy * cpi, cy * cpi, sp};
    const float R = S().cfg.range;
    const vise::Vec3 a{cam.x + fw[0] * 0.3f, cam.y + fw[1] * 0.3f, cam.z + fw[2] * 0.3f};
    const vise::Vec3 b{cam.x + fw[0] * R, cam.y + fw[1] * R, cam.z + fw[2] * R};
    ++S().casts;
    Out16 hit{}, co{}, no{}, mat{};
    OutHandle eh{};
    bool got = false;
    if (const int32_t p = probe(a, b, ped)) {
        vise::NativeCall r;
        r.push_i32(p);
        r.push_u64(reinterpret_cast<uint64_t>(&hit));
        r.push_u64(reinterpret_cast<uint64_t>(&co));
        r.push_u64(reinterpret_cast<uint64_t>(&no));
        r.push_u64(reinterpret_cast<uint64_t>(&mat));
        r.push_u64(reinterpret_cast<uint64_t>(&eh));
        got = nat(nh::RESULT_MATERIAL, r, "GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL") && r.return_i32(0) == 2;
    }
    if (!got) {
        hit = {}, co = {}, no = {}, eh = {};
        const int32_t p = probe(a, b, ped);
        if (!p) return;
        vise::NativeCall r;
        r.push_i32(p);
        r.push_u64(reinterpret_cast<uint64_t>(&hit));
        r.push_u64(reinterpret_cast<uint64_t>(&co));
        r.push_u64(reinterpret_cast<uint64_t>(&no));
        r.push_u64(reinterpret_cast<uint64_t>(&eh));
        r.push_bool(false);
        if (!nat(nh::RESULT, r, "GET_SHAPE_TEST_RESULT") || r.return_i32(0) != 2) return;
    }
    int32_t hv = 0;
    std::memcpy(&hv, hit.v, 4);
    if (hv == 0) {
        h.r = 0;
        return;
    }
    h.at = {co.v[0], co.v[1], co.v[2]};
    h.n = {no.v[0], no.v[1], no.v[2]};
    h.ent = vise::NativeHandle{eh.q[0], eh.q[1]};
    std::memcpy(&h.mat, mat.v, 4);
    h.r = finite3(h.at) ? 1 : -1;
}

const Dims& model_dims(uint64_t model) {
    auto [it, fresh] = S().dims.try_emplace(model);
    if (fresh) {
        Out16 lo{}, hi{};
        vise::NativeCall c;
        c.push_u64(model);
        c.push_u64(reinterpret_cast<uint64_t>(&lo));
        c.push_u64(reinterpret_cast<uint64_t>(&hi));
        Dims& d = it->second;
        if (nat(nh::GET_MODEL_DIMENSIONS, c, "GET_MODEL_DIMENSIONS")) {
            for (int k = 0; k < 3; ++k) d.lo[k] = lo.v[k], d.hi[k] = hi.v[k];
            d.ok = std::isfinite(d.lo[0] + d.lo[1] + d.lo[2] + d.hi[0] + d.hi[1] + d.hi[2]) && d.hi[0] > d.lo[0] &&
                   d.hi[1] > d.lo[1] && d.hi[2] > d.lo[2];
        }
    }
    return it->second;
}

vise::Vec3 offset(const vise::NativeHandle& h, vise::Vec3 o) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_vec3(o);
    return nat(nh::GET_OFFSET_IN_WORLD, c, "GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS") ? c.return_vec3(0)
                                                                                    : vise::Vec3{NAN, NAN, NAN};
}

// Entity, model, outline, name and status of the hit.
void resolve(Aim& h) {
    if (h.r != 1) {
        std::snprintf(h.status, sizeof(h.status), "%s", h.r == 0 ? "nothing within range" : "no ray");
        return;
    }
    bool exists = false;
    if (h.ent.valid()) {
        vise::NativeCall ex;
        ex.push_handle(h.ent);
        exists = nat(nh::DOES_ENTITY_EXIST, ex, "DOES_ENTITY_EXIST") && ex.return_bool(0);
    }
    if (!exists) {
        h.type = 0;
        std::snprintf(h.name, sizeof(h.name), "map geometry");
        std::snprintf(h.status, sizeof(h.status), "%s (material %08X)", kTermMap, h.mat);  // 2026-12-09 dynobj2 terms
        return;
    }
    vise::NativeCall ct, cm;
    ct.push_handle(h.ent);
    h.type = nat(nh::GET_ENTITY_TYPE, ct, "GET_ENTITY_TYPE") ? ct.return_i32(0) : -1;
    cm.push_handle(h.ent);
    h.model = nat(nh::GET_ENTITY_MODEL, cm, "GET_ENTITY_MODEL") ? cm.return_u64(0) : 0;
    const char* nm = h.model ? ebounds::name_of(h.model) : "";
    if (nm[0]) std::snprintf(h.name, sizeof(h.name), "%s", nm);
    else std::snprintf(h.name, sizeof(h.name), "%016llX", static_cast<unsigned long long>(h.model));
    if (h.model) {
        h.dims = model_dims(h.model);
        const vise::Vec3 ox = offset(h.ent, {1, 0, 0}), oy = offset(h.ent, {0, 1, 0}), oz = offset(h.ent, {0, 0, 1}),
                         o0 = offset(h.ent, {0, 0, 0});
        if (finite3(ox) && finite3(oy) && finite3(oz) && finite3(o0)) {
            h.o = o0;
            const vise::Vec3 v[3] = {ox, oy, oz};
            for (int k = 0; k < 3; ++k) h.ax[k][0] = v[k].x - o0.x, h.ax[k][1] = v[k].y - o0.y, h.ax[k][2] = v[k].z - o0.z;
            h.tmpl = ebounds::index_bbox(h.model, h.lo, h.hi);
            if (!h.tmpl && h.dims.ok)
                for (int k = 0; k < 3; ++k) h.lo[k] = h.dims.lo[k], h.hi[k] = h.dims.hi[k];
            h.box = h.tmpl || h.dims.ok;
        }
    }
    // 2026-12-09 dynobj2: one set of terms everywhere (cursor label, Review card, log, brain note section 8):
    //   solid (exact shape) | solid (box) | solid when skating (...) | shape available, not used | no collision |
    //   knocked over (no collision) | fallen (no collision) | car / NPC | map
    const bool listed = h.model && ebounds::listed(h.model);
    switch (h.type) {
        case 1: std::snprintf(h.status, sizeof(h.status), "car / NPC: solid (body parts)"); break;
        case 2: std::snprintf(h.status, sizeof(h.status), "car / NPC: %s", listed ? kTermExact : kTermBox); break;
        case 3: {
            dynamic::ObjInfo oi;
            const vise::Vec3 p = h.box ? h.o : h.at;
            const bool body = ebounds::body_model(h.model);
            if (dynamic::object_state(h.model, p, oi)) {
                std::snprintf(h.status, sizeof(h.status), "%s",
                              oi.fallen  ? "fallen (no collision)"
                              : oi.ghost ? "knocked over (no collision)"
                              : oi.present ? (oi.exact ? kTermExact : kTermBox)
                                           : "solid (not sent this tick)");
                std::snprintf(h.solid, sizeof(h.solid), "prop #%u%s%s", oi.id, ebounds::marked(h.model) ? ", marked" : "",
                              oi.drops ? ", dropped out before" : "");
            } else if (body) {
                std::snprintf(h.status, sizeof(h.status), "solid when skating %s",
                              listed ? "(exact shape)" : "(box)");
                if (ebounds::marked(h.model)) std::snprintf(h.solid, sizeof(h.solid), "marked%s", listed ? "" : " (regen: exact shape)");
            } else if (listed) {
                std::snprintf(h.status, sizeof(h.status), "%s", kTermUnused);
                std::snprintf(h.solid, sizeof(h.solid), "A: mark as solid");
            } else {
                std::snprintf(h.status, sizeof(h.status), "%s", kTermNone);
                std::snprintf(h.solid, sizeof(h.solid), "A: mark as solid (box)");
            }
            break;
        }
        default: std::snprintf(h.status, sizeof(h.status), "entity type %d", h.type); break;
    }
}

// ---- tiny stroke font for the label (screen segments; 4 x 6 grid, y up; "x0y0x1y1" per segment) ---------------------
const char* glyph(char ch) {
    switch (std::toupper(static_cast<unsigned char>(ch))) {
        case 'A': return "0004 0426 2644 4440 0343";
        case 'B': return "0006 0636 3645 4544 4433 0333 3342 4241 4130 3000";
        case 'C': return "4616 1605 0501 0110 1040";
        case 'D': return "0006 0636 3645 4541 4130 3000";
        case 'E': return "4000 0006 0646 0333";
        case 'F': return "0006 0646 0333";
        case 'G': return "4616 1605 0501 0110 1040 4043 4323";
        case 'H': return "0006 4046 0343";
        case 'I': return "1030 2026 1636";
        case 'J': return "4641 4130 3010 1001";
        case 'K': return "0006 0346 0340";
        case 'L': return "0006 0040";
        case 'M': return "0006 0623 2346 4640";
        case 'N': return "0006 0640 4046";
        case 'O': return "1636 3645 4541 4130 3010 1001 0105 0516";
        case 'P': return "0006 0636 3645 4544 4433 3303";
        case 'Q': return "1636 3645 4541 4130 3010 1001 0105 0516 2240";
        case 'R': return "0006 0636 3645 4544 4433 3303 2340";
        case 'S': return "4616 1605 0504 0413 1333 3342 4241 4130 3000";
        case 'T': return "0646 2620";
        case 'U': return "0601 0110 1030 3041 4146";
        case 'V': return "0620 2046";
        case 'W': return "0610 1023 2330 3046";
        case 'X': return "0046 0640";
        case 'Y': return "0623 2346 2320";
        case 'Z': return "0646 4600 0040";
        case '0': return "1636 3645 4541 4130 3010 1001 0105 0516 0145";
        case '1': return "1526 2620 1030";
        case '2': return "0516 1636 3645 4544 4400 0040";
        case '3': return "0646 4623 2333 3342 4241 4130 3000";
        case '4': return "3036 3602 0242";
        case '5': return "4606 0603 0333 3342 4241 4130 3000";
        case '6': return "3616 1605 0501 0110 1030 3041 4142 4233 3303";
        case '7': return "0646 4620";
        case '8': return "1636 3645 4544 4433 3313 1304 0405 0516 1302 0201 0110 1030 3041 4142 4233";
        case '9': return "4313 1304 0405 0516 1636 3645 4541 4130 3010";
        case '.': return "1020 2021 2111 1110";
        case ',': return "2110";
        case ':': return "2122 2425";
        case '-': return "1333";
        case '_': return "0040";
        case '(': return "3625 2521 2130";
        case ')': return "1625 2521 2110";
        case '/': return "0046";
        case '#': return "1115 3135 0242 0444";
        case '+': return "2125 0343";
        case '=': return "0242 0444";
        case '>': return "0543 4301";
        case '<': return "4503 0341";
        default: return "";
    }
}

void text(std::vector<hud_overlay::ViewSeg>& out, float x, float y, float h, const char* s, uint8_t col = kCol) {
    const float u = h / 6.0f;
    for (; *s; ++s, x += 5.5f * u) {
        const char* g = glyph(*s);
        int d[4], n = 0;
        for (; *g; ++g) {
            if (*g < '0' || *g > '9') continue;
            d[n++] = *g - '0';
            if (n == 4) {
                out.push_back({x + d[0] * u, y + d[1] * u, x + d[2] * u, y + d[3] * u, col, 0});
                n = 0;
            }
        }
    }
}

const char* verdict_name(int v) {
    return v == kNotSolid ? "not solid" : v == kSolidBadShape ? "solid, WRONG SHAPE" : "solid, right shape";
}

void do_mark(const vise::NativeHandle& ped, int verdict) {
    State& s = S();
    Aim h;
    cast(ped, h);  // fresh: the request may come from the skate list menu with the review page closed
    resolve(h);
    s.aim = h;
    ++s.marks;
    if (h.r != 1) {
        ALOGW("mark as solid: %s (nothing marked)", h.status);
        return;
    }
    if (h.type == 0) {  // 2026-12-10 (user): static map geometry (bridge decks...) goes to the bake marks for diagnosis
        const float at[3] = {h.at.x, h.at.y, h.at.z}, n[3] = {h.n.x, h.n.y, h.n.z};
        const int id = bake_tool::add_map_mark(at, n, verdict_name(verdict));  // 2026-12-10: the verdict as the note
        ALOGI("mark map geometry: (%.2f, %.2f, %.2f) normal (%.2f, %.2f, %.2f) material %08X: %s", h.at.x, h.at.y,
              h.at.z, h.n.x, h.n.y, h.n.z, h.mat,
              id ? "added to plugins\\skate\\bake\\marks.json (Bake all marks bakes it)" : "bake mark NOT added");
        return;
    }
    if (h.type != 3 || !h.model) {
        ALOGI("mark as solid: %s at (%.2f, %.2f, %.2f) is %s: %s", h.name, h.at.x, h.at.y, h.at.z,
              h.type == 0 ? kTermMap : h.type == 1 || h.type == 2 ? "car / NPC" : "not an object",
              h.type == 0 ? "Skate's map collision (world cache / bakes) covers it; kept in the rail review only"
                          : "always solid; nothing marked");
        return;
    }
    {  // 2026-12-10 (user): the verdict note for every object, whatever it does to the model
        const float at[3] = {h.at.x, h.at.y, h.at.z};
        const bool ok = ebounds::note(h.model, h.name, verdict_name(verdict), at, h.status);
        ALOGI("review note: %s (%016llX) -> %s (shown as: %s)%s", h.name, static_cast<unsigned long long>(h.model),
              verdict_name(verdict), h.status, ok ? " (cache\\bounds\\review_notes.tsv)" : "; review_notes.tsv write FAILED");
    }
    if (verdict == kNotSolid) return;  // B: a note only; the model is not marked solid
    static const float z3[3] = {0, 0, 0};
    const int r = ebounds::mark(h.model, h.dims.ok ? h.dims.lo : z3, h.dims.ok ? h.dims.hi : z3, "Review page");
    const bool listed = ebounds::listed(h.model);
    dynamic::request_object_scan();
    s.verify = Verify{h.model, h.box ? h.o : h.at, GetTickCount64() + 3000, GetTickCount64(), h.name};
    ALOGI("mark as solid: %s (%016llX) at (%.2f, %.2f, %.2f): %s; every instance is %s from now on; dims "
          "(%.2f %.2f %.2f) (%.2f %.2f %.2f); %zu models marked (cache\\bounds\\marked.tsv)%s",
          h.name, static_cast<unsigned long long>(h.model), h.at.x, h.at.y, h.at.z,
          r > 0 ? "MARKED" : r == 0 ? "already marked" : "marked for this session, marked.tsv write FAILED",
          listed ? kTermExact : kTermBox, h.dims.lo[0], h.dims.lo[1], h.dims.lo[2], h.dims.hi[0],
          h.dims.hi[1], h.dims.hi[2], ebounds::marked_count(),
          listed ? "" : "; exact shape: run  python -I code/tools/re/gen_skate_entity_bounds.py --marked-only  and restart");
}

void verify_tick(ULONGLONG now) {
    State& s = S();
    Verify& v = s.verify;
    if (!v.model) return;
    dynamic::ObjInfo oi;
    const bool tracked = dynamic::object_state(v.model, v.at, oi);
    if (tracked && oi.present) {
        ALOGI("mark verified: %s is %s (prop #%u) %llu ms after the mark", v.name.c_str(), oi.exact ? kTermExact : kTermBox, oi.id,
               static_cast<unsigned long long>(now - v.from));
        v = Verify{};
    } else if (now >= v.until) {
        ALOGW("mark NOT verified after 3 s: %s %s (the dynamic world runs only while skating: start skating near it; the "
              "mark is saved either way)",
              v.name.c_str(), tracked ? "is tracked but not sent" : "is not tracked");
        v = Verify{};
    }
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    Cfg& c = s.cfg;
    c.on = ini_num(ini, L"dyn_aim", 1) != 0;
    c.ms = std::clamp(static_cast<int>(ini_num(ini, L"dyn_aim_ms", 60)), 16, 2000);
    c.range = std::clamp(static_cast<float>(ini_num(ini, L"dyn_aim_range", 60)), 2.0f, 500.0f);
    c.flags = static_cast<int32_t>(ini_num(ini, L"dyn_aim_flags", 511));
    c.options = static_cast<int32_t>(ini_num(ini, L"dyn_aim_options", 4));
    c.text = ini_num(ini, L"dyn_aim_text", 1) != 0;
    c.text_size = std::clamp(static_cast<float>(ini_num(ini, L"dyn_aim_text_size", 0.03)), 0.005f, 0.2f);
    ALOGI("config: aim cursor %s on the Review page (ray every %d ms, %.0f m, flags %d options %d; label %s, size %.3f); "
          "mark as solid writes cache\\bounds\\marked.tsv",
          c.on ? "ON" : "off (ini dyn_aim=0)", c.ms, c.range, c.flags, c.options, c.text ? "on" : "off", c.text_size);
}

void request_mark(int verdict) { S().mark_req.store(verdict); }

void tick(const vise::NativeHandle& ped, bool review_open) {
    State& s = S();
    if (!s.host) return;
    const ULONGLONG now = GetTickCount64();
    if (const int verdict = s.mark_req.exchange(-1); verdict >= 0) {
        if (ped.valid()) do_mark(ped, verdict);
        else ALOGW("mark as solid: no player ped");
        s.next = now + static_cast<ULONGLONG>(s.cfg.ms);
    }
    verify_tick(now);
    const bool open = review_open && s.cfg.on && ped.valid();
    if (open != s.open) {
        s.open = open;
        ALOGI("cursor %s", open ? "ON (Review page up)" : "off");
        if (!open) s.aim = Aim{}, s.logged_model = ~0ull, s.logged_type = -2;
    }
    if (!open || now < s.next) return;
    s.next = now + static_cast<ULONGLONG>(s.cfg.ms);
    cast(ped, s.aim);
    resolve(s.aim);
    const Aim& h = s.aim;
    if ((h.model != s.logged_model || h.type != s.logged_type) && now >= s.next_log) {
        s.next_log = now + 250;
        s.logged_model = h.model;
        s.logged_type = h.type;
        if (h.r == 1)
            ALOGI("cursor on %s (%016llX, type %d) at (%.2f, %.2f, %.2f): %s%s%s; outline %s", h.name,
                  static_cast<unsigned long long>(h.model), h.type, h.at.x, h.at.y, h.at.z, h.status, h.solid[0] ? "; " : "",
                  h.solid, h.box ? (h.tmpl ? "template bbox" : "model dims") : "none");
        else
            ALOGI("cursor: %s", h.status);
    }
}

bool wants_view() { return S().open; }

// 2026-12-10 (user) gun mode: what the screen centre is on (the same camera ray as the cursor, ini dyn_aim_range).
bool centre_hit(const vise::NativeHandle& ped, vise::Vec3& at) {
    Aim h;
    cast(ped, h);
    if (h.r != 1) return false;
    at = h.at;
    return true;
}

void view_lines(const std::function<void(const float a[3], const float b[3], uint8_t col)>& add) {
    const State& s = S();
    if (!s.open || s.aim.r != 1) return;
    const Aim& h = s.aim;
    const float c = 0.12f;
    const float p[3] = {h.at.x, h.at.y, h.at.z};
    for (int k = 0; k < 3; ++k) {
        float a[3] = {p[0], p[1], p[2]}, b[3] = {p[0], p[1], p[2]};
        a[k] -= c, b[k] += c;
        add(a, b, kCol);
    }
    if (!h.box) return;
    float cn[8][3];
    const float org[3] = {h.o.x, h.o.y, h.o.z};
    for (int i = 0; i < 8; ++i) {
        const float m[3] = {i & 1 ? h.hi[0] : h.lo[0], i & 2 ? h.hi[1] : h.lo[1], i & 4 ? h.hi[2] : h.lo[2]};
        for (int k = 0; k < 3; ++k)
            cn[i][k] = org[k] + h.ax[0][k] * m[0] + h.ax[1][k] * m[1] + h.ax[2][k] * m[2];
    }
    static const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (const auto& ed : e) add(cn[ed[0]], cn[ed[1]], kCol);
}

void view_screen(std::vector<hud_overlay::ViewSeg>& segs) {
    const State& s = S();
    if (!s.open) return;
    const float r = 0.009f, r2 = 0.004f;  // the dot: two nested diamonds at the screen centre (the ray's origin)
    for (float q : {r, r2}) {
        segs.push_back({-q, 0, 0, q, kCol, 0});
        segs.push_back({0, q, q, 0, kCol, 0});
        segs.push_back({q, 0, 0, -q, kCol, 0});
        segs.push_back({0, -q, -q, 0, kCol, 0});
    }
    if (!s.cfg.text) return;
    const Aim& h = s.aim;
    const float th = s.cfg.text_size, x = 0.03f;
    float y = 0.01f;
    char line[96];
    if (h.r == 1) {
        std::snprintf(line, sizeof(line), "%s", h.name);
        text(segs, x, y, th, line);
        y -= th * 1.6f;
    }
    std::snprintf(line, sizeof(line), "%s", h.status[0] ? h.status : "aiming...");
    text(segs, x, y, th * 0.8f, line);
    if (h.solid[0]) {
        y -= th * 1.4f;
        text(segs, x, y, th * 0.8f, h.solid);
    }
}

int card_rows(char rows[][48], int max) {
    const State& s = S();
    if (max <= 0) return 0;
    const Aim& h = s.aim;
    int n = 0;
    if (h.r == 1) std::snprintf(rows[n++], 48, "Aim: %.42s", h.name);
    else std::snprintf(rows[n++], 48, "Aim: %.42s", h.status[0] ? h.status : "(aim the camera)");
    if (n < max && h.r == 1) std::snprintf(rows[n++], 48, "%.47s", h.status);
    if (n < max && h.solid[0]) std::snprintf(rows[n++], 48, "%.47s", h.solid);
    return n;
}

// 2026-12-10 (user): the stroke font for other screen text (Show directions legend)
void screen_text(std::vector<hud_overlay::ViewSeg>& segs, float x, float y, float h, const char* s, uint8_t col) {
    text(segs, x, y, h, s, col);
}
}  // namespace aimmark
