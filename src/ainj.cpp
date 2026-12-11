// vise-skate 2026-12-09 anim-inject: placement by the ped's entity matrix. See ainj.hpp.

#include "ainj.hpp"

#include "pose.hpp"
#include "skeleton.hpp"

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

namespace ainj {
namespace {

constexpr uint32_t kAimRefuseTicks = 5;  // ~150 ms at ~34 ticks/s

struct State {
    const vise_host_api_v1* host = nullptr;
    // ini
    uint32_t native_ms = 500;
    float mtx_max_m = 3.0f;
    std::atomic<int> mtx_on{0}, aim_hold{0};  // aim_hold: 2026-12-10 gun aim, matrix placement with no timed resync
    bool riding = false;
    // matrix placement
    bool mtx_dead = false, mtx_verified = false, verify_pending = false;
    float verify_hdg = 0;
    uint32_t aim_refusals = 0;  // consecutive matrix refusals while aiming (review H3)
    uint64_t last_native_ms = 0;
    std::string mtx_why;
    uint64_t r_mtx = 0, r_nat = 0, r_ref = 0;  // totals (the per-aim summary takes differences)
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
    vise::Host(s.host).log(lvl, std::string("[skate] ainj: ") + buf);
}

float ini_float(const std::wstring& ini, const wchar_t* key, float def, float lo, float hi) {
    wchar_t b[64];
    GetPrivateProfileStringW(L"skate", key, L"", b, 64, ini.c_str());
    if (!b[0]) return def;
    const float f = std::wcstof(b, nullptr);
    return std::isfinite(f) ? std::clamp(f, lo, hi) : def;
}

// GTA ped matrix from a heading (radians): row 0 = right, row 1 = forward (-sin h, cos h, 0), row 2 = up. [guess:
// GTA V's convention; checked against the matrix SET_ENTITY_HEADING leaves before the first write, see verify()]
void rows_from_heading(float h, float r[3][3]) {
    const float c = std::cos(h), sn = std::sin(h);
    r[0][0] = c, r[0][1] = sn, r[0][2] = 0;
    r[1][0] = -sn, r[1][1] = c, r[1][2] = 0;
    r[2][0] = 0, r[2][1] = 0, r[2][2] = 1;
}

// after a native placement with heading h: does our formula give the engine's rows?
void verify(uintptr_t ent) {
    State& s = S();
    s.verify_pending = false;
    skel::Entity e{};
    if (!skel::read_entity_at(ent, e)) return;  // try again at the next native placement
    float r[3][3];
    rows_from_heading(s.verify_hdg, r);
    float worst = 0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) worst = std::max(worst, std::fabs(r[i][j] - e.r[i][j]));
    if (!(worst <= 0.02f)) {
        s.mtx_dead = true;
        logf(VISE_LOG_WARN,
             "matrix placement OFF for this session: the rows SET_ENTITY_HEADING(%.3f rad) left differ from ours by %.3f "
             "(engine rows (%.3f %.3f %.3f) (%.3f %.3f %.3f) (%.3f %.3f %.3f)); the teleport natives place the ped again",
             s.verify_hdg, worst, e.r[0][0], e.r[0][1], e.r[0][2], e.r[1][0], e.r[1][1], e.r[1][2], e.r[2][0], e.r[2][1],
             e.r[2][2]);
        return;
    }
    if (!s.mtx_verified)
        logf(VISE_LOG_INFO, "matrix placement: row formula matches the engine (worst lane %.4f) at heading %.3f rad",
             worst, s.verify_hdg);
    s.mtx_verified = true;
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    s.mtx_on.store(GetPrivateProfileIntW(L"skate", L"ainj_matrix_place", 0, ini.c_str()) != 0 ? 1 : 0);
    s.native_ms = std::clamp(GetPrivateProfileIntW(L"skate", L"ainj_native_ms", 500, ini.c_str()), 0u, 10000u);
    s.mtx_max_m = ini_float(ini, L"ainj_matrix_max_m", 3.0f, 0.1f, 20.0f);
    logf(VISE_LOG_INFO, "init: ainj_matrix_place %d (native resync every %u ms, max move %.1f m); menu Skate: debug > A/B row",
         s.mtx_on.load(), s.native_ms, s.mtx_max_m);
}

bool place(const vise::NativeHandle& ped, const vise::Vec3& target, float heading_rad, bool secmo_owns) {
    State& s = S();
    (void)ped;
    const uint64_t now_ms = GetTickCount64();
    if (!s.riding) {
        s.riding = true;
        s.last_native_ms = 0;
    }
    if (!std::isfinite(target.x + target.y + target.z)) return false;
    bool placed = false;
    uintptr_t skel_ptr = 0, ent = 0;
    const bool have_ent = pose::player_matrix(skel_ptr, ent);
    if (s.verify_pending && have_ent) verify(ent);
    const bool aim = s.aim_hold.load(std::memory_order_relaxed) != 0;
    const bool matrix = (aim || s.mtx_on.load(std::memory_order_relaxed)) && !s.mtx_dead && !secmo_owns && have_ent;
    if (matrix) {
        // 2026-12-10 review H2: while aiming no resync once the row formula is verified (on ordinary native ticks,
        // below): the teleport natives end GTA's gun task 0x152 (2026-12-10 log: the first aim of every ride did)
        const bool timed = s.native_ms && now_ms - s.last_native_ms >= s.native_ms;
        const bool resync = !s.mtx_verified || (!aim && (s.last_native_ms == 0 || timed));
        if (!resync) {
            float r[3][3];
            rows_from_heading(heading_rad, r);
            const float t[3] = {target.x, target.y, target.z};
            std::string why;
            if (skel::write_entity_at(ent, r, t, s.mtx_max_m, why)) {
                placed = true;
                s.aim_refusals = 0;
                ++s.r_mtx;
            } else {
                ++s.r_ref;
                s.mtx_why = why;
                // review H3: a refusal while aiming (move > ainj_matrix_max_m after a hitch, or past 96 m from the
                // sector) skips placement for this tick instead of the flushing natives; only a refusal that persists
                // kAimRefuseTicks ticks (the gap would only grow) runs the natives once, which also re-sectors the ped
                if (aim && ++s.aim_refusals < kAimRefuseTicks) placed = true;
                else if (aim)
                    logf(VISE_LOG_WARN, "gun aim: matrix write refused %u ticks in a row (%s): teleport natives once",
                         s.aim_refusals, why.c_str());
            }
        }
    }
    if (!placed && !secmo_owns) {  // the caller runs the natives now: check our row formula against their result next tick
        if (matrix) ++s.r_nat;
        s.aim_refusals = 0;
        s.last_native_ms = now_ms;
        if (matrix || !s.mtx_verified) {
            s.verify_pending = true;
            s.verify_hdg = heading_rad;
        }
    }
    return placed;
}

void tick(bool skating) {
    if (!skating && S().riding) on_stop();
}

void on_stop() {
    State& s = S();
    s.riding = false;
    s.verify_pending = false;
}

void VISE_CALL menu_matrix_place_toggle(void*, int32_t on) { S().mtx_on.store(on != 0 ? 1 : 0); }
bool matrix_place_on() { return S().mtx_on.load() != 0; }
void set_aim_hold(bool on) {
    State& s = S();
    static uint64_t m0 = 0, n0 = 0, r0 = 0;
    if (on && !s.aim_hold.load()) m0 = s.r_mtx, n0 = s.r_nat, r0 = s.r_ref, s.mtx_why.clear();
    if (!on && s.aim_hold.load())
        logf(VISE_LOG_INFO, "gun aim: matrix placement this aim: %llu matrix writes, %llu teleport-native ticks, %llu refused%s%s%s",
             static_cast<unsigned long long>(s.r_mtx - m0), static_cast<unsigned long long>(s.r_nat - n0),
             static_cast<unsigned long long>(s.r_ref - r0), s.mtx_dead ? " (matrix placement DEAD: row check failed)" : "",
             s.mtx_why.empty() ? "" : ", last refusal: ", s.mtx_why.c_str());
    s.aim_hold.store(on ? 1 : 0);
}

}  // namespace ainj
