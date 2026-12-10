// vise-skate 2026-12-09 anim-review: secondary-motion experiments and the per-stage diag. See secmo.hpp.

#include "secmo.hpp"

#include "pose.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

namespace secmo {
namespace {

// Layouts: VISE native DB + the decompiled story scripts' calls (2026-12-09 anim-review note, section 3).
constexpr uint64_t SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET = 0xA3DF0FC3F6E71CA9ull;  // h, v3, f32 rad, b, b, f32 ->
constexpr uint64_t SET_ENTITY_HEADING = 0xBA3B9AE430D463F9ull;                       // h, f32 rad ->
constexpr uint64_t SET_ENTITY_VELOCITY = 0x91692E90E3664484ull;                      // h, v3 ->
constexpr uint64_t GET_ENTITY_VELOCITY = 0x27306B56B7FA2D4Eull;                      // h, i32 -1 -> v3
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;                        // h, b -> v3
constexpr uint64_t IS_ENTITY_FROZEN = 0xA848BFF0F7C2B682ull;                         // h -> b
constexpr uint64_t FORCE_PED_AI_AND_ANIMATION_UPDATE = 0xEDB7D5E5DDF7BC7Full;        // h, b, b -> (scripts: (ped, 0, 0))
constexpr uint64_t WAS_PED_SKELETON_UPDATED = 0x1F007AA6EE4B663Eull;                 // h -> b
constexpr uint64_t GET_ENTITY_BONE_INDEX_BY_NAME = 0x3893EDB145357016ull;            // h, i32 joaat -> i32
constexpr uint64_t GET_WORLD_POSITION_OF_ENTITY_BONE = 0xCB97E35A7D305AF1ull;        // h, i32 -> v3
constexpr uint64_t GET_LAST_DRAWN_POS_OF_BONE = 0x7F9A6E15A1DEBEEDull;               // h, i32 -> v3 (not world)

constexpr float kPi = 3.14159265358979f;
constexpr uint32_t kMaxDiag = 12;

struct Acc {
    double sum = 0;
    float mx = 0;
    uint32_t n = 0;
    void add(float v) {
        if (!std::isfinite(v)) return;
        sum += v, ++n, mx = std::max(mx, v);
    }
    float avg() const { return n ? static_cast<float>(sum / n) : NAN; }
};

struct State {
    const vise_host_api_v1* host = nullptr;
    // ini
    int mode = 0;
    bool place_b[2] = {false, true};  // the combined native's two bools (scripts: 0, 1)
    float snap_m = 0.35f, gain = 8.0f, heading_deg = 2.0f, vmax = 40.0f;
    uint32_t snap_ms = 0;
    int force = 0;
    bool force_b[2] = {false, false};
    bool diag = true;
    uint32_t diag_every = 2;  // sample every Nth skating tick
    std::vector<std::string> names;
    // mode 2 state
    bool have_last = false;
    vise::Vec3 last_target{};
    float last_heading = NAN;
    ULONGLONG last_snap = 0;
    // per-ride counters
    uint64_t places = 0, snaps = 0, vsets = 0, headings = 0, forces = 0, ticks = 0;
    double err_sum = 0;
    float err_max = 0;
    bool riding = false;
    // diag
    vise::NativeHandle ped{};
    uint32_t bones_total = 0;
    int nidx[kMaxDiag] = {};
    bool resolved = false, missing_logged = false;
    Acc t_s[kMaxDiag], ang[kMaxDiag], s_nat[kMaxDiag], d_s[kMaxDiag];
    Acc vphys, vmeas;
    uint32_t skel_upd = 0, skel_n = 0, frozen_n = 0, samples = 0;
    vise::Vec3 drawn_off{NAN, NAN, NAN};
    ULONGLONG next_log = 0, last_ms = 0;
    vise::Vec3 last_at{NAN, NAN, NAN};
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[2000];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] secmo: ") + buf);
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

bool same(const vise::NativeHandle& a, const vise::NativeHandle& b) { return a.lo == b.lo && a.hi == b.hi; }

float len3(float x, float y, float z) { return std::sqrt(x * x + y * y + z * z); }

vise::Vec3 v3_call(uint64_t hash, const vise::NativeHandle& ped, int32_t arg) {
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_i32(arg);
    if (!call(hash, c)) return {NAN, NAN, NAN};
    return c.return_vec3(0);
}

vise::Vec3 coords(const vise::NativeHandle& ped) {
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_bool(false);
    if (!call(GET_ENTITY_COORDS, c)) return {NAN, NAN, NAN};
    return c.return_vec3(0);
}

bool ent_bool(uint64_t hash, const vise::NativeHandle& ped) {
    vise::NativeCall c;
    c.push_handle(ped);
    return call(hash, c) && c.return_bool(0);
}

std::wstring ini_wstr(const std::wstring& ini, const wchar_t* key, const wchar_t* def) {
    wchar_t b[1024];
    GetPrivateProfileStringW(L"skate", key, def, b, 1024, ini.c_str());
    return b;
}

std::string narrow(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) s += static_cast<char>(c < 128 ? c : '?');
    return s;
}

std::vector<std::string> split(const std::string& v) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : v + ",") {
        if (c == ',') {
            size_t a = cur.find_first_not_of(" \t"), b = cur.find_last_not_of(" \t");
            if (a != std::string::npos) out.push_back(cur.substr(a, b - a + 1));
            cur.clear();
        } else {
            cur += c;
        }
    }
    return out;
}

float ini_float(const std::wstring& ini, const wchar_t* key, float def, float lo, float hi) {
    const std::string v = narrow(ini_wstr(ini, key, L""));
    if (v.empty()) return def;
    const float f = std::strtof(v.c_str(), nullptr);
    return std::isfinite(f) ? std::clamp(f, lo, hi) : def;
}

void place_combined(const vise::NativeHandle& ped, const vise::Vec3& p, float heading) {
    State& s = S();
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_vec3(p);
    c.push_f32(heading);
    c.push_bool(s.place_b[0]);
    c.push_bool(s.place_b[1]);
    c.push_f32(-1.0f);  // the scripts pass -1.0
    call(SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET, c);
    ++s.places;
}

void set_heading(const vise::NativeHandle& ped, float rad) {
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_f32(rad);
    call(SET_ENTITY_HEADING, c);
    ++S().headings;
}

float wrap_pi(float r) {
    if (!std::isfinite(r)) return 0.0f;
    r = std::fmod(r + kPi, 2.0f * kPi);
    if (r < 0) r += 2.0f * kPi;
    return r - kPi;
}

void reset_diag_acc() {
    State& s = S();
    for (uint32_t i = 0; i < kMaxDiag; ++i) s.t_s[i] = s.ang[i] = s.s_nat[i] = s.d_s[i] = Acc{};
    s.vphys = s.vmeas = Acc{};
    s.skel_upd = s.skel_n = s.frozen_n = s.samples = 0;
}

void resolve_indices(const vise::NativeHandle& ped) {
    State& s = S();
    s.ped = ped;
    s.resolved = true;
    for (uint32_t i = 0; i < kMaxDiag; ++i) s.nidx[i] = -1;
    for (size_t i = 0; i < s.names.size() && i < kMaxDiag; ++i) {
        vise::NativeCall c;
        c.push_handle(ped);
        c.push_i32(static_cast<int32_t>(joaat(s.names[i].c_str())));
        s.nidx[i] = call(GET_ENTITY_BONE_INDEX_BY_NAME, c) ? c.return_i32(0) : -1;
    }
}

void diag_sample(const vise::NativeHandle& ped) {
    State& s = S();
    const uint32_t n = static_cast<uint32_t>(std::min<size_t>(s.names.size(), kMaxDiag));
    if (!n) return;
    const char* nm[kMaxDiag] = {};
    for (uint32_t i = 0; i < n; ++i) nm[i] = s.names[i].c_str();
    pose::StageBone sb[kMaxDiag];
    uint32_t total = 0;
    const bool have_stage = pose::stage_bones(nm, n, sb, total);
    if (!s.resolved || !same(ped, s.ped) || total != s.bones_total) {
        s.bones_total = total;
        resolve_indices(ped);
        std::string l;
        for (uint32_t i = 0; i < n; ++i) {
            char b[160];
            std::snprintf(b, sizeof(b), "%s%s ours %d slot %d native %d", i ? ", " : "", nm[i], sb[i].index, sb[i].slot,
                          s.nidx[i]);
            l += b;
        }
        logf(VISE_LOG_INFO, "diag bones (skeleton %u bones; 'ours' = the global bone index, 'native' = "
                            "GET_ENTITY_BONE_INDEX_BY_NAME): %s",
             total, l.c_str());
    }
    // the reference (first name, SKEL_Pelvis by default) in every stage
    const vise::Vec3 nat0 = s.nidx[0] >= 0 ? v3_call(GET_WORLD_POSITION_OF_ENTITY_BONE, ped, s.nidx[0]) : vise::Vec3{NAN, NAN, NAN};
    const vise::Vec3 drw0 = s.nidx[0] >= 0 ? v3_call(GET_LAST_DRAWN_POS_OF_BONE, ped, s.nidx[0]) : vise::Vec3{NAN, NAN, NAN};
    s.drawn_off = {drw0.x - nat0.x, drw0.y - nat0.y, drw0.z - nat0.z};
    for (uint32_t i = 1; i < n; ++i) {
        if (s.nidx[i] < 0) continue;
        const vise::Vec3 nat = v3_call(GET_WORLD_POSITION_OF_ENTITY_BONE, ped, s.nidx[i]);
        const vise::Vec3 drw = v3_call(GET_LAST_DRAWN_POS_OF_BONE, ped, s.nidx[i]);
        // drawn vs engine (both relative to the reference bone of their own stage)
        s.d_s[i].add(len3((drw.x - drw0.x) - (nat.x - nat0.x), (drw.y - drw0.y) - (nat.y - nat0.y),
                          (drw.z - drw0.z) - (nat.z - nat0.z)));
        if (!have_stage) continue;
        if (sb[i].obj_ok)  // S's object record (our read) vs the engine's world bone position: same stage?
            s.s_nat[i].add(len3(sb[i].obj_world[0] - nat.x, sb[i].obj_world[1] - nat.y, sb[i].obj_world[2] - nat.z));
        if (sb[i].target_ok && sb[i].obj_ok && sb[0].target_ok && sb[0].obj_ok) {  // our target vs S, rel. reference
            float e[3];
            for (int k = 0; k < 3; ++k)
                e[k] = (sb[i].target_world[k] - sb[0].target_world[k]) - (sb[i].obj_world[k] - sb[0].obj_world[k]);
            s.t_s[i].add(len3(e[0], e[1], e[2]));
            s.ang[i].add(sb[i].ang_deg);
        }
    }
    {
        vise::NativeCall c;
        c.push_handle(ped);
        if (call(WAS_PED_SKELETON_UPDATED, c)) {
            ++s.skel_n;
            if (c.return_bool(0)) ++s.skel_upd;
        }
    }
    if (ent_bool(IS_ENTITY_FROZEN, ped)) ++s.frozen_n;
    const vise::Vec3 v = v3_call(GET_ENTITY_VELOCITY, ped, -1);
    s.vphys.add(len3(v.x, v.y, v.z));
    const ULONGLONG now = GetTickCount64();
    const vise::Vec3 at = coords(ped);
    if (s.last_ms && now > s.last_ms && std::isfinite(s.last_at.x))
        s.vmeas.add(len3(at.x - s.last_at.x, at.y - s.last_at.y, at.z - s.last_at.z) /
                    (static_cast<float>(now - s.last_ms) * 0.001f));
    s.last_at = at;
    s.last_ms = now;
    ++s.samples;
}

void diag_log() {
    State& s = S();
    const uint32_t n = static_cast<uint32_t>(std::min<size_t>(s.names.size(), kMaxDiag));
    std::string l;
    for (uint32_t i = 1; i < n; ++i) {
        if (s.nidx[i] < 0) continue;
        char b[260];
        std::snprintf(b, sizeof(b), "%s%s tgt-S %.1f/%.1f cm %.1f deg | S-nat %.1f cm | drawn-nat %.1f/%.1f cm",
                      l.empty() ? "" : " || ", s.names[i].c_str(), s.t_s[i].avg() * 100.0f, s.t_s[i].mx * 100.0f,
                      s.ang[i].avg(), s.s_nat[i].avg() * 100.0f, s.d_s[i].avg() * 100.0f, s.d_s[i].mx * 100.0f);
        l += b;
    }
    logf(VISE_LOG_INFO,
         "1 s SKATING (%u samples, place_mode %d, force_update %d): skeleton updated %u/%u, frozen %u/%u, velocity "
         "physics %.2f vs measured %.2f m/s, drawn-space offset (%.1f, %.1f, %.1f) | per bone (avg/max; tgt-S = our "
         "target vs S's object record rel. %s, S-nat = S record via the entity matrix vs "
         "GET_WORLD_POSITION_OF_ENTITY_BONE, drawn-nat = last drawn vs engine rel. %s): %s",
         s.samples, s.mode, s.force, s.skel_upd, s.skel_n, s.frozen_n, s.samples, s.vphys.avg(), s.vmeas.avg(),
         s.drawn_off.x, s.drawn_off.y, s.drawn_off.z, s.names.empty() ? "?" : s.names[0].c_str(),
         s.names.empty() ? "?" : s.names[0].c_str(), l.empty() ? "no bones" : l.c_str());
    reset_diag_acc();
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    s.mode = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"skate", L"secmo_place_mode", 0, ini.c_str())), 0, 2);
    {
        const auto v = split(narrow(ini_wstr(ini, L"secmo_place_bools", L"0,1")));
        for (size_t i = 0; i < 2 && i < v.size(); ++i) s.place_b[i] = std::strtol(v[i].c_str(), nullptr, 0) != 0;
    }
    s.snap_m = ini_float(ini, L"secmo_snap_m", 0.35f, 0.02f, 5.0f);
    s.snap_ms = std::min(GetPrivateProfileIntW(L"skate", L"secmo_snap_ms", 0, ini.c_str()), 10000u);
    s.gain = ini_float(ini, L"secmo_gain", 8.0f, 0.0f, 60.0f);
    s.heading_deg = ini_float(ini, L"secmo_heading_deg", 2.0f, 0.0f, 45.0f);
    s.vmax = ini_float(ini, L"secmo_vmax", 40.0f, 1.0f, 100.0f);
    s.force = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"skate", L"secmo_force_update", 0, ini.c_str())), 0, 1);
    {
        const auto v = split(narrow(ini_wstr(ini, L"secmo_force_args", L"0,0")));
        for (size_t i = 0; i < 2 && i < v.size(); ++i) s.force_b[i] = std::strtol(v[i].c_str(), nullptr, 0) != 0;
    }
    s.diag = GetPrivateProfileIntW(L"skate", L"secmo_diag", 0, ini.c_str()) != 0;
    s.diag_every = std::clamp(GetPrivateProfileIntW(L"skate", L"secmo_diag_every", 2, ini.c_str()), 1u, 60u);
    s.names = split(narrow(ini_wstr(ini, L"secmo_diag_bones",
                                    L"SKEL_Pelvis,SKEL_Head,SKEL_L_Hand,SKEL_L_Calf,GM_U01_L_Delt_O,GM_L01_L_Knee_CF,PH_Hat")));
    if (s.names.size() > kMaxDiag) s.names.resize(kMaxDiag);
    logf(VISE_LOG_INFO,
         "init: secmo_place_mode %d (0 = coords + heading natives as 0.9.1, 1 = one coords-and-heading call, 2 = not "
         "frozen + velocity, snap > %.2f m%s), place bools %d,%d, gain %.1f/s, heading step %.1f deg; "
         "secmo_force_update %d (args %d,%d); secmo_diag %d every %u ticks, %zu bones",
         s.mode, s.snap_m, s.snap_ms ? " or on a timer" : "", s.place_b[0] ? 1 : 0, s.place_b[1] ? 1 : 0, s.gain,
         s.heading_deg, s.force, s.force_b[0] ? 1 : 0, s.force_b[1] ? 1 : 0, s.diag ? 1 : 0, s.diag_every,
         s.names.size());
}

int place_mode() { return S().mode; }

bool hold_freezes(bool for_skate) { return !(for_skate && S().mode == 2); }

bool place(const vise::NativeHandle& ped, const vise::Vec3& target, float heading_rad, float dt) {
    State& s = S();
    if (s.mode == 0) return false;
    if (!s.riding) {
        s.riding = true;
        s.places = s.snaps = s.vsets = s.headings = s.forces = s.ticks = 0;
        s.err_sum = 0, s.err_max = 0;
        s.have_last = false;
        s.last_heading = NAN;
    }
    ++s.ticks;
    if (s.mode == 1) {
        place_combined(ped, target, heading_rad);
        return true;
    }
    // mode 2: velocity, hard placement only on a large error (or the first tick / the timer)
    const ULONGLONG now = GetTickCount64();
    const vise::Vec3 at = coords(ped);
    const float ex = target.x - at.x, ey = target.y - at.y, ez = target.z - at.z;
    const float err = len3(ex, ey, ez);
    if (std::isfinite(err)) {
        s.err_sum += err;
        s.err_max = std::max(s.err_max, err);
    }
    const bool timer = s.snap_ms && now - s.last_snap >= s.snap_ms;
    if (!s.have_last || !std::isfinite(err) || err > s.snap_m || timer || !(dt > 0.0f)) {
        place_combined(ped, target, heading_rad);
        ++s.snaps;
        s.last_snap = now;
        s.last_heading = heading_rad;
    } else {
        float v[3] = {(target.x - s.last_target.x) / dt + ex * s.gain, (target.y - s.last_target.y) / dt + ey * s.gain,
                      (target.z - s.last_target.z) / dt + ez * s.gain};
        const float l = len3(v[0], v[1], v[2]);
        if (l > s.vmax)
            for (float& c : v) c *= s.vmax / l;
        vise::NativeCall c;
        c.push_handle(ped);
        c.push_vec3({v[0], v[1], v[2]});
        call(SET_ENTITY_VELOCITY, c);
        ++s.vsets;
        const float dh = std::isfinite(s.last_heading) ? std::fabs(wrap_pi(heading_rad - s.last_heading)) : 1e9f;
        if (dh * 180.0f / kPi > s.heading_deg) {
            set_heading(ped, heading_rad);
            s.last_heading = heading_rad;
        }
    }
    s.last_target = target;
    s.have_last = true;
    return true;
}

void after_place(const vise::NativeHandle& ped) {
    State& s = S();
    if (!s.force) return;
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_bool(s.force_b[0]);
    c.push_bool(s.force_b[1]);
    if (call(FORCE_PED_AI_AND_ANIMATION_UPDATE, c)) ++s.forces;
}

void tick(const vise::NativeHandle& ped, bool skating) {
    State& s = S();
    if (!s.diag || !skating || !ped.valid()) return;
    static uint32_t k = 0;
    if ((++k % s.diag_every) == 0) diag_sample(ped);
    const ULONGLONG now = GetTickCount64();
    if (now >= s.next_log) {
        if (s.next_log && s.samples) diag_log();
        else reset_diag_acc();
        s.next_log = now + 1000;
    }
}

void on_stop() {
    State& s = S();
    if (s.riding)
        logf(VISE_LOG_INFO,
             "ride summary: place_mode %d, %llu ticks, combined placements %llu (mode 2 snaps %llu), velocity sets %llu, "
             "heading sets %llu, forced updates %llu; mode 2 origin error avg %.3f max %.3f m",
             s.mode, static_cast<unsigned long long>(s.ticks), static_cast<unsigned long long>(s.places),
             static_cast<unsigned long long>(s.snaps), static_cast<unsigned long long>(s.vsets),
             static_cast<unsigned long long>(s.headings), static_cast<unsigned long long>(s.forces),
             s.ticks ? s.err_sum / static_cast<double>(s.ticks) : 0.0, s.err_max);
    else if (s.force && s.forces)
        logf(VISE_LOG_INFO, "ride summary: forced updates %llu", static_cast<unsigned long long>(s.forces));
    s.riding = false;
    s.forces = 0;
    s.next_log = 0;
    s.last_ms = 0;
    s.last_at = {NAN, NAN, NAN};
    reset_diag_acc();
}

}  // namespace secmo
