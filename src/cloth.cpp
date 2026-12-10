// vise-skate 0.8.8: clothes / hat diagnostics and the prop-hide fallback. See cloth.hpp and PORT.md section 29.

#include "cloth.hpp"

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
#include <iterator>

namespace cloth {
namespace {

// Layouts: VISE docs (natives-verified-1.0.2.1.md, re-deep passes) and the decompiled story scripts' calls.
constexpr uint64_t GET_ENTITY_BONE_INDEX_BY_NAME = 0x3893EDB145357016ull;  // h, i32 joaat(name) -> i32 (verified 0.2.0)
constexpr uint64_t GET_WORLD_POSITION_OF_ENTITY_BONE = 0xCB97E35A7D305AF1ull;  // h, i32 index -> v3 (S's records)
constexpr uint64_t GET_LAST_DRAWN_POS_OF_BONE = 0x7F9A6E15A1DEBEEDull;       // h, i32 index -> v3 (drawn skeleton)
constexpr uint64_t GET_ENTITY_VELOCITY = 0x27306B56B7FA2D4Eull;              // h, i32 -1 -> v3
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;                // h, b -> v3
constexpr uint64_t REQUEST_PED_ALL_PROPS_VISIBILITY = 0x4C1B2FDA9FA72AB4ull; // h, b -> (scripts: (player, 0) = hide)
constexpr uint64_t RESET_ALL_PED_PROPS_VISIBILITY = 0xCAFC7CEBDD4BECF4ull;   // h -> (restores up to 6 attached props)
constexpr uint64_t GET_ENTITY_ATTACHED_AT_SLOT = 0x198C46E39DEC3567ull;      // h, u32 slot -> h
// attach slots the story scripts query on the player (names uncracked; carriables use C9843C43 / E4B1CF68)
constexpr uint32_t kSlots[] = {0x831E3BE5u, 0xE7D84DD3u, 0xE4B1CF68u, 0xC9843C43u};

struct PairDef {
    const char* label;
    const char* parent;
    const char* child[2];  // first that exists
};
// parent = the Skate-posed bone the garment / hat bone hangs from (Lucia / Jason dumps, PORT.md section 29)
constexpr PairDef kPairs[] = {
    {"hat", "SKEL_Head", {"PH_Hat", nullptr}},
    {"hat_loc", "SKEL_Head", {"PH_Hat_loc", nullptr}},
    {"hem", "SKEL_Pelvis", {"GM_U01_L_Thigh01_CF", nullptr}},
    {"knee", "SKEL_L_Calf", {"GM_L01_L_Knee_CF", "GM_L01_L_Calf02_CF"}},
    {"delt", "SKEL_L_Clavicle", {"GM_U01_L_Delt_O", nullptr}},
    {"collar", "SKEL_Neck1", {"GM_U01_C_Neck1_CF", nullptr}},
    {"sleeve", "SKEL_L_UpperArm", {"GM_U01_L_UpperArm01_O", nullptr}},
};
constexpr int kNP = static_cast<int>(std::size(kPairs));

struct Acc {
    double sum = 0;
    float mn = 1e9f, mx = -1e9f;
    uint32_t n = 0;
    void add(float v) {
        if (!std::isfinite(v)) return;
        sum += v, ++n, mn = std::min(mn, v), mx = std::max(mx, v);
    }
    float avg() const { return n ? static_cast<float>(sum / n) : NAN; }
};

struct State {
    const vise_host_api_v1* host = nullptr;
    bool diag = true;
    std::atomic<int> toggle{-1};
    bool hide = false, hidden = false;
    vise::NativeHandle hid_ped{};
    ULONGLONG hide_next = 0;
    // bone indices per ped
    vise::NativeHandle ped{};
    ULONGLONG resolve_at = 0;
    int par[kNP] = {}, chi[kNP] = {};
    const char* chi_name[kNP] = {};
    // accumulators
    Acc s[kNP], d[kNP], vel_phys, vel_meas;
    float base_s[kNP], base_d[kNP];
    bool have_base = false, last_skating = false, drawn_bad = false;
    ULONGLONG next_log = 0, last_ms = 0;
    vise::Vec3 last_at{NAN, NAN, NAN};
    uint32_t tick_n = 0, lines = 0;
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[1400];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] cloth: ") + buf);
}

bool call(uint64_t hash, vise::NativeCall& c) { return vise::Host(S().host).invoke_native(hash, c) == VISE_OK; }

uint32_t joaat(const char* str) {
    uint32_t h = 0;
    for (const char* p = str; *p; ++p) {
        h += static_cast<uint8_t>(std::tolower(static_cast<unsigned char>(*p)));
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

int bone_index(const vise::NativeHandle& ped, const char* name) {
    if (!name) return -1;
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_i32(static_cast<int32_t>(joaat(name)));
    return call(GET_ENTITY_BONE_INDEX_BY_NAME, c) ? c.return_i32(0) : -1;
}

vise::Vec3 v3_bone(uint64_t hash, const vise::NativeHandle& ped, int idx) {
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_i32(idx);
    if (!call(hash, c)) return {NAN, NAN, NAN};
    return c.return_vec3(0);
}

float dist(const vise::Vec3& a, const vise::Vec3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}

bool same(const vise::NativeHandle& a, const vise::NativeHandle& b) { return a.lo == b.lo && a.hi == b.hi; }

void resolve(const vise::NativeHandle& ped) {
    State& s = S();
    std::string line;
    for (int i = 0; i < kNP; ++i) {
        s.par[i] = bone_index(ped, kPairs[i].parent);
        s.chi[i] = -1, s.chi_name[i] = nullptr;
        for (const char* c : kPairs[i].child) {
            const int k = bone_index(ped, c);
            if (k >= 0) {
                s.chi[i] = k, s.chi_name[i] = c;
                break;
            }
        }
        char b[96];
        std::snprintf(b, sizeof(b), "%s%s %s(%d)->%s(%d)", line.empty() ? "" : ", ", kPairs[i].label, kPairs[i].parent,
                      s.par[i], s.chi_name[i] ? s.chi_name[i] : "none", s.chi[i]);
        line += b;
    }
    logf(VISE_LOG_INFO, "diag bones: %s", line.c_str());
}

void reset_acc() {
    State& s = S();
    for (int i = 0; i < kNP; ++i) s.s[i] = Acc{}, s.d[i] = Acc{};
    s.vel_phys = Acc{}, s.vel_meas = Acc{};
}

void hide_tick(const vise::NativeHandle& ped, bool skating) {
    State& s = S();
    const int t = s.toggle.exchange(-1);
    if (t >= 0) {
        s.hide = t != 0;
        logf(VISE_LOG_INFO, "menu: hide hat / props while skating %s", s.hide ? "ON" : "OFF");
    }
    const ULONGLONG now = GetTickCount64();
    if (skating && s.hide) {
        if (!s.hidden || now >= s.hide_next) {
            vise::NativeCall c;
            c.push_handle(ped);
            c.push_bool(false);
            const bool ok = call(REQUEST_PED_ALL_PROPS_VISIBILITY, c);
            if (!s.hidden) {
                std::string slots;
                for (uint32_t sl : kSlots) {
                    vise::NativeCall q;
                    q.push_handle(ped);
                    q.push_i32(static_cast<int32_t>(sl));
                    const bool got = call(GET_ENTITY_ATTACHED_AT_SLOT, q);
                    const vise::NativeHandle h = got ? q.return_handle(0) : vise::NativeHandle{};
                    char b[64];
                    std::snprintf(b, sizeof(b), "%s0x%08X %s", slots.empty() ? "" : ", ", sl,
                                  !got ? "call failed" : h.valid() ? "entity" : "empty");
                    slots += b;
                }
                logf(VISE_LOG_INFO,
                     "props hidden: _REQUEST_PED_ALL_PROPS_VISIBILITY(player, 0) %s (re-asserted every 2 s; restored at "
                     "the stop). Attach slots now: %s. Check the screenshot: the hat should be gone while skating",
                     ok ? "called" : "FAILED", slots.c_str());
            }
            s.hidden = ok || s.hidden;
            s.hid_ped = ped;
            s.hide_next = now + 2000;
        }
    } else if (s.hidden && (!s.hide || !skating)) {
        on_stop(s.hid_ped.valid() ? s.hid_ped : ped);
    }
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    s.diag = GetPrivateProfileIntW(L"skate", L"cloth_diag", 0, ini.c_str()) != 0;
    s.hide = GetPrivateProfileIntW(L"skate", L"cloth_hide_props", 0, ini.c_str()) != 0;
    logf(VISE_LOG_INFO,
         "init: cloth_diag %d (garment / hat bone distances, S vs drawn skeleton, physics vs measured velocity: 1 line/s "
         "skating, 1 per 10 s standing), cloth_hide_props %d (menu: Hide hat / props while skating)",
         s.diag ? 1 : 0, s.hide ? 1 : 0);
}

void VISE_CALL menu_toggle(void*, int32_t enabled) { S().toggle.store(enabled != 0 ? 1 : 0); }
bool hide_enabled() {
    const State& s = S();
    const int t = s.toggle.load();
    return t >= 0 ? t != 0 : s.hide;
}

void on_stop(const vise::NativeHandle& ped) {
    State& s = S();
    if (!s.hidden) return;
    vise::NativeCall c;
    c.push_handle(ped);
    const bool ok = call(RESET_ALL_PED_PROPS_VISIBILITY, c);
    s.hidden = false;
    logf(VISE_LOG_INFO, "props restored: _RESET_ALL_PED_PROPS_VISIBILITY(player) %s", ok ? "called" : "FAILED");
}

void tick(const vise::NativeHandle& ped, bool skating) {
    State& s = S();
    if (!s.host || !ped.valid()) return;
    hide_tick(ped, skating);
    if (!s.diag) return;
    const ULONGLONG now = GetTickCount64();
    if (!same(ped, s.ped) || now >= s.resolve_at) {
        if (!same(ped, s.ped)) s.have_base = false;
        s.ped = ped;
        s.resolve_at = now + 30000;  // a player switch changes the handle; the model can change under it: re-resolve
        resolve(ped);
        reset_acc();
    }
    if (skating != s.last_skating) {
        s.last_skating = skating;
        reset_acc();
        s.next_log = now + (skating ? 1000 : 3000);
    }
    ++s.tick_n;
    // standing: a quarter of the ticks (the baseline); skating: every tick
    if (skating || (s.tick_n & 3) == 0) {
        for (int i = 0; i < kNP; ++i) {
            if (s.par[i] < 0 || s.chi[i] < 0) continue;
            const vise::Vec3 a = v3_bone(GET_WORLD_POSITION_OF_ENTITY_BONE, ped, s.par[i]);
            const vise::Vec3 b = v3_bone(GET_WORLD_POSITION_OF_ENTITY_BONE, ped, s.chi[i]);
            const vise::Vec3 da = v3_bone(GET_LAST_DRAWN_POS_OF_BONE, ped, s.par[i]);
            const vise::Vec3 db = v3_bone(GET_LAST_DRAWN_POS_OF_BONE, ped, s.chi[i]);
            s.s[i].add(dist(a, b));
            s.d[i].add(dist(da, db));
        }
    }
    {  // velocity: what the physics reports vs the measured motion of the origin
        vise::NativeCall c;
        c.push_handle(ped);
        c.push_i32(-1);
        if (call(GET_ENTITY_VELOCITY, c)) {
            const vise::Vec3 v = c.return_vec3(0);
            s.vel_phys.add(std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z));
        }
        vise::NativeCall e;
        e.push_handle(ped);
        e.push_bool(false);
        if (call(GET_ENTITY_COORDS, e)) {
            const vise::Vec3 at = e.return_vec3(0);
            if (s.last_ms && now > s.last_ms && std::isfinite(s.last_at.x))
                s.vel_meas.add(dist(at, s.last_at) / (static_cast<float>(now - s.last_ms) * 0.001f));
            s.last_at = at;
            s.last_ms = now;
        }
    }
    if (now < s.next_log) return;
    s.next_log = now + (skating ? 1000 : 10000);
    std::string line;
    for (int i = 0; i < kNP; ++i) {
        if (s.par[i] < 0 || s.chi[i] < 0 || !s.s[i].n) continue;
        char b[200];
        if (skating && s.have_base)
            std::snprintf(b, sizeof(b), "%s%s S %.3f (%.3f-%.3f, standing %.3f, %+.3f) drawn %.3f (%.3f-%.3f, standing %.3f, "
                          "%+.3f)",
                          line.empty() ? "" : " | ", kPairs[i].label, s.s[i].avg(), s.s[i].mn, s.s[i].mx, s.base_s[i],
                          s.s[i].avg() - s.base_s[i], s.d[i].avg(), s.d[i].mn, s.d[i].mx, s.base_d[i],
                          s.d[i].avg() - s.base_d[i]);
        else
            std::snprintf(b, sizeof(b), "%s%s S %.3f (%.3f-%.3f) drawn %.3f (%.3f-%.3f)", line.empty() ? "" : " | ",
                          kPairs[i].label, s.s[i].avg(), s.s[i].mn, s.s[i].mx, s.d[i].avg(), s.d[i].mn, s.d[i].mx);
        line += b;
    }
    logf(VISE_LOG_INFO, "1 s %s: speed measured %.2f m/s, physics (GET_ENTITY_VELOCITY) %.2f m/s | bone distances m "
                        "(posed parent -> garment/hat bone; S = skeleton records, drawn = last drawn skeleton): %s",
         skating ? "SKATING" : "standing", s.vel_meas.avg(), s.vel_phys.avg(), line.empty() ? "no bones" : line.c_str());
    if (!skating) {  // the standing baseline for the skating lines
        bool any = false;
        for (int i = 0; i < kNP; ++i) {
            if (!s.s[i].n) continue;
            s.base_s[i] = s.s[i].avg(), s.base_d[i] = s.d[i].avg();
            any = true;
        }
        s.have_base = s.have_base || any;
    }
    reset_acc();
}

}  // namespace cloth
