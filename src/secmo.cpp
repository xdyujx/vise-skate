// vise-skate 2026-12-09 anim-review: the per-stage secondary-motion diag (read-only). See secmo.hpp.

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
constexpr uint64_t GET_ENTITY_VELOCITY = 0x27306B56B7FA2D4Eull;                      // h, i32 -1 -> v3
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;                        // h, b -> v3
constexpr uint64_t IS_ENTITY_FROZEN = 0xA848BFF0F7C2B682ull;                         // h -> b
constexpr uint64_t WAS_PED_SKELETON_UPDATED = 0x1F007AA6EE4B663Eull;                 // h -> b
constexpr uint64_t GET_ENTITY_BONE_INDEX_BY_NAME = 0x3893EDB145357016ull;            // h, i32 joaat -> i32
constexpr uint64_t GET_WORLD_POSITION_OF_ENTITY_BONE = 0xCB97E35A7D305AF1ull;        // h, i32 -> v3
constexpr uint64_t GET_LAST_DRAWN_POS_OF_BONE = 0x7F9A6E15A1DEBEEDull;               // h, i32 -> v3 (not world)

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
    bool diag = false;
    uint32_t diag_every = 2;  // sample every Nth skating tick
    std::vector<std::string> names;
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
         "1 s SKATING (%u samples): skeleton updated %u/%u, frozen %u/%u, velocity "
         "physics %.2f vs measured %.2f m/s, drawn-space offset (%.1f, %.1f, %.1f) | per bone (avg/max; tgt-S = our "
         "target vs S's object record rel. %s, S-nat = S record via the entity matrix vs "
         "GET_WORLD_POSITION_OF_ENTITY_BONE, drawn-nat = last drawn vs engine rel. %s): %s",
         s.samples, s.skel_upd, s.skel_n, s.frozen_n, s.samples, s.vphys.avg(), s.vmeas.avg(),
         s.drawn_off.x, s.drawn_off.y, s.drawn_off.z, s.names.empty() ? "?" : s.names[0].c_str(),
         s.names.empty() ? "?" : s.names[0].c_str(), l.empty() ? "no bones" : l.c_str());
    reset_diag_acc();
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    s.diag = GetPrivateProfileIntW(L"skate", L"secmo_diag", 0, ini.c_str()) != 0;
    s.diag_every = std::clamp(GetPrivateProfileIntW(L"skate", L"secmo_diag_every", 2, ini.c_str()), 1u, 60u);
    s.names = split(narrow(ini_wstr(ini, L"secmo_diag_bones",
                                    L"SKEL_Pelvis,SKEL_Head,SKEL_L_Hand,SKEL_L_Calf,GM_U01_L_Delt_O,GM_L01_L_Knee_CF,PH_Hat")));
    if (s.names.size() > kMaxDiag) s.names.resize(kMaxDiag);
    logf(VISE_LOG_INFO, "init: secmo_diag %d every %u ticks, %zu bones", s.diag ? 1 : 0, s.diag_every,
         s.names.size());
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
    s.next_log = 0;
    s.last_ms = 0;
    s.last_at = {NAN, NAN, NAN};
    reset_diag_acc();
}

}  // namespace secmo
