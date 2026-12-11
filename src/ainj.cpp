// vise-skate 2026-12-09 anim-inject: placement vs the game's anim batch. See ainj.hpp.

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

struct Acc {
    double sum = 0;
    float mx = -1e30f, mn = 1e30f;
    uint32_t n = 0;
    void add(float v) {
        if (!std::isfinite(v)) return;
        sum += v, ++n, mx = std::max(mx, v), mn = std::min(mn, v);
    }
    float avg() const { return n ? static_cast<float>(sum / n) : NAN; }
    float max() const { return n ? mx : NAN; }
};

constexpr uint32_t kAimRefuseTicks = 5;  // ~150 ms at ~34 ticks/s
constexpr int kPhaseBins = 5;  // [0,.25) [.25,.5) [.5,.75) [.75,1) [1,inf) of a tick period

struct Sec {  // one log second
    uint32_t ticks = 0, anim = 0, t0 = 0, t1 = 0, t2 = 0, moving = 0;
    uint32_t phase[kPhaseBins] = {};
    Acc period_ms, speed, lag_now, lag_prev, lag_now_game, lag_prev_game;
    uint32_t mtx_writes = 0, mtx_natives = 0, mtx_refused = 0, mtx_moved = 0;  // moved: readback differs
    Acc mtx_moved_cm;
    uint64_t hp_writes0 = 0, hp_skips0 = 0, hp_idle0 = 0;
    double hp_move0 = 0;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    // ini
    bool diag = true;
    float hook_lead = 1.0f, hook_lead_max_ms = 60.0f, hook_max_m = 1.5f, hook_phase = 0.5f;
    uint32_t native_ms = 500;
    float mtx_max_m = 3.0f, min_speed = 1.0f;
    std::atomic<int> hook_on{0}, mtx_on{0}, aim_hold{0};  // aim_hold: 2026-12-10 gun aim, matrix placement with no timed resync
    // ride state
    bool riding = false, have_prev = false;
    vise::Vec3 prev{};
    uint64_t prev_qpc = 0;
    double period_s = 1.0 / 30.0;
    uint64_t last_calls = 0;
    bool stamp_seen = false;
    // matrix placement
    bool mtx_dead = false, mtx_verified = false, verify_pending = false, mtx_wrote_last = false;
    float mtx_last[3] = {};
    float mtx_last_h = 0.0f;       // 2026-12-10: heading of our last matrix write (aim flicker readback)
    uint64_t aim_t0 = 0;           // GetTickCount64 at aim start
    int aim_moves_logged = 0;
    float verify_hdg = 0;
    uint32_t aim_refusals = 0;  // consecutive matrix refusals while aiming (review H3)
    uint64_t last_native_ms = 0;
    std::string mtx_why;
    // per second + ride totals
    Sec s;
    uint64_t next_log = 0;
    uint64_t r_ticks = 0, r_anim = 0, r_t0 = 0, r_mtx = 0, r_nat = 0, r_ref = 0;
    Acc r_lag_now, r_lag_prev;
    bool cov_logged = false;
    uint64_t ride_ms = 0;
    double qpf = 0;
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

uint64_t qpc() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<uint64_t>(t.QuadPart);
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
    if (!skel::read_entity_at(ent, e)) return;  // try again at the next resync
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

void log_coverage(const char* when) {
    skel::DofCoverage c;
    if (!skel::dof_coverage(c)) return;
    logf(VISE_LOG_INFO,
         "DOF coverage of the player's index table (%s, all %u bones): rotation private %u, bit 15 (no track) %u, "
         "shared %u, other %u | translation private %u, bit 15 %u, shared %u, other %u",
         when, c.bones, c.rot[skel::kInjOk], c.rot[skel::kInjBit15], c.rot[skel::kInjShared] + c.rot[skel::kInjSharedBit15],
         c.rot[skel::kInjMisaligned] + c.rot[skel::kInjOverlap], c.trans[skel::kInjOk], c.trans[skel::kInjBit15],
         c.trans[skel::kInjShared] + c.trans[skel::kInjSharedBit15], c.trans[skel::kInjMisaligned] + c.trans[skel::kInjOverlap]);
}

void log_second() {
    State& s = S();
    Sec& c = s.s;
    skel::AnimStamp st;
    const bool have = skel::anim_stamp(st);
    const uint64_t hw = have ? st.hp_writes - c.hp_writes0 : 0, hs = have ? st.hp_skips - c.hp_skips0 : 0;
    const uint64_t hi = have ? st.hp_idle - c.hp_idle0 : 0;
    const double hm = have ? st.hp_move_sum - c.hp_move0 : 0;
    logf(VISE_LOG_INFO,
         "1 s SKATING: ticks %u (period avg %.1f ms), player anim batches %u (ticks with 0 / 1 / 2+ batches since the "
         "previous tick: %u / %u / %u), batch time after our placement in tick periods [0-.25 / .25-.5 / .5-.75 / .75-1 / "
         ">1]: %u / %u / %u / %u / %u | speed %.2f m/s (moving ticks %u) | lag along travel of the ped at the last batch "
         "vs the body, cm avg/max (moving ticks; + = behind): vs this tick's placement %.1f/%.1f, vs the previous "
         "placement %.1f/%.1f; without hook placement %.1f/%.1f and %.1f/%.1f | hook placement %s: %llu writes (avg "
         "move %.1f cm), %llu refused, %llu not needed (batch right after the tick) | matrix placement %s: %u writes, %u native resyncs, %u refused, %u moved by someone else before the next tick (avg %.1f cm)%s%s",
         c.ticks, c.period_ms.avg(), c.anim, c.t0, c.t1, c.t2, c.phase[0], c.phase[1], c.phase[2], c.phase[3], c.phase[4],
         c.speed.avg(), c.moving, c.lag_now.avg(), c.lag_now.max(), c.lag_prev.avg(), c.lag_prev.max(),
         c.lag_now_game.avg(), c.lag_now_game.max(), c.lag_prev_game.avg(), c.lag_prev_game.max(),
         s.hook_on.load() ? "ON" : "off", static_cast<unsigned long long>(hw), hw ? 100.0 * hm / double(hw) : 0.0,
         static_cast<unsigned long long>(hs), static_cast<unsigned long long>(hi), s.mtx_dead ? "DEAD" : (s.mtx_on.load() ? "ON" : "off"), c.mtx_writes,
         c.mtx_natives, c.mtx_refused, c.mtx_moved, c.mtx_moved_cm.avg(), s.mtx_why.empty() ? "" : " (last refusal: ", s.mtx_why.empty() ? "" : (s.mtx_why + ")").c_str());
    s.mtx_why.clear();
    c = Sec{};
    if (have) {
        c.hp_writes0 = st.hp_writes;
        c.hp_skips0 = st.hp_skips;
        c.hp_idle0 = st.hp_idle;
        c.hp_move0 = st.hp_move_sum;
    }
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    s.qpf = static_cast<double>(f.QuadPart);
    s.diag = GetPrivateProfileIntW(L"skate", L"ainj_diag", 0, ini.c_str()) != 0;
    s.hook_on.store(GetPrivateProfileIntW(L"skate", L"ainj_hook_place", 0, ini.c_str()) != 0 ? 1 : 0);
    s.hook_lead = ini_float(ini, L"ainj_hook_lead", 1.0f, 0.0f, 3.0f);
    s.hook_lead_max_ms = ini_float(ini, L"ainj_hook_lead_max_ms", 60.0f, 0.0f, 200.0f);
    s.hook_max_m = ini_float(ini, L"ainj_hook_max_m", 1.5f, 0.05f, 5.0f);
    s.hook_phase = ini_float(ini, L"ainj_hook_phase", 0.5f, 0.0f, 1.0f);
    s.mtx_on.store(GetPrivateProfileIntW(L"skate", L"ainj_matrix_place", 0, ini.c_str()) != 0 ? 1 : 0);
    s.native_ms = std::clamp(GetPrivateProfileIntW(L"skate", L"ainj_native_ms", 500, ini.c_str()), 0u, 10000u);
    s.mtx_max_m = ini_float(ini, L"ainj_matrix_max_m", 3.0f, 0.1f, 20.0f);
    s.min_speed = ini_float(ini, L"ainj_diag_min_speed", 1.0f, 0.0f, 20.0f);
    logf(VISE_LOG_INFO,
         "init: ainj_diag %d (1 line/s skating: anim batches per tick, batch phase, lag of the anim-time ped vs the body "
         "along travel, moving above %.1f m/s); ainj_hook_place %d (lead %.2f ticks, max %.0f ms, max move %.2f m, only for batches >= %.2f tick after the placement); "
         "ainj_matrix_place %d (native resync every %u ms, max move %.1f m); menu Skate: debug > A/B rows",
         s.diag ? 1 : 0, s.min_speed, s.hook_on.load(), s.hook_lead, s.hook_lead_max_ms, s.hook_max_m, s.hook_phase, s.mtx_on.load(),
         s.native_ms, s.mtx_max_m);
}

bool place(const vise::NativeHandle& ped, const vise::Vec3& target, float heading_rad, bool secmo_owns) {
    State& s = S();
    (void)ped;
    const uint64_t now = qpc();
    const uint64_t now_ms = GetTickCount64();
    if (!s.riding) {
        s.riding = true;
        s.have_prev = false;
        s.stamp_seen = false;
        s.ride_ms = now_ms;
        s.r_ticks = s.r_anim = s.r_t0 = s.r_mtx = s.r_nat = s.r_ref = 0;
        s.r_lag_now = s.r_lag_prev = Acc{};
        s.cov_logged = false;
        s.s = Sec{};
        s.next_log = now_ms + 1000;
        s.last_native_ms = 0;
    }
    if (!std::isfinite(target.x + target.y + target.z)) return false;
    float dt = 0;
    if (s.have_prev && s.prev_qpc) {
        dt = static_cast<float>(static_cast<double>(now - s.prev_qpc) / s.qpf);
        if (dt > 0.0f && dt < 0.25f) s.period_s = 0.9 * s.period_s + 0.1 * dt;
    }
    float vel[3] = {0, 0, 0}, speed = 0, dir[3] = {0, 0, 0};
    if (s.have_prev && dt > 0.001f && dt < 0.25f) {
        vel[0] = (target.x - s.prev.x) / dt, vel[1] = (target.y - s.prev.y) / dt, vel[2] = (target.z - s.prev.z) / dt;
        speed = std::sqrt(vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2]);
        if (speed > 40.0f) {  // a teleport / marker jump: no velocity for the prediction
            for (float& v : vel) v = 0;
            speed = 0;
        } else if (speed > 1e-3f) {
            for (int k = 0; k < 3; ++k) dir[k] = vel[k] / speed;
        }
    }

    // ---- 1. diag: the anim batch(es) since the previous tick ----
    Sec& c = s.s;
    ++c.ticks;
    ++s.r_ticks;
    if (dt > 0) c.period_ms.add(dt * 1000.0f);
    skel::AnimStamp st;
    if (s.diag && skel::anim_stamp(st)) {
        const uint64_t n = s.stamp_seen ? st.calls - s.last_calls : 0;
        s.last_calls = st.calls;
        if (s.stamp_seen && s.have_prev) {
            c.anim += static_cast<uint32_t>(n);
            s.r_anim += n;
            if (n == 0) ++c.t0, ++s.r_t0;
            else if (n == 1) ++c.t1;
            else ++c.t2;
            if (n > 0 && st.qpc > s.prev_qpc && s.period_s > 0) {
                const double ph = static_cast<double>(st.qpc - s.prev_qpc) / s.qpf / s.period_s;
                ++c.phase[std::min(kPhaseBins - 1, static_cast<int>(ph * 4.0))];
            }
            c.speed.add(speed);
            if (speed >= s.min_speed) {
                ++c.moving;
                auto along = [&](const vise::Vec3& body, const float* at) {
                    return 100.0f * ((body.x - at[0]) * dir[0] + (body.y - at[1]) * dir[1] + (body.z - at[2]) * dir[2]);
                };
                const float ln = along(target, st.after), lp = along(s.prev, st.after);
                c.lag_now.add(ln), c.lag_prev.add(lp);
                s.r_lag_now.add(ln), s.r_lag_prev.add(lp);
                c.lag_now_game.add(along(target, st.before)), c.lag_prev_game.add(along(s.prev, st.before));
            }
        }
        s.stamp_seen = true;
    }
    if (!s.cov_logged && now_ms - s.ride_ms > 2000) {
        s.cov_logged = true;
        log_coverage("2 s into the ride");
    }

    // ---- 3. matrix placement (tick side) ----
    bool placed = false;
    uintptr_t skel_ptr = 0, ent = 0;
    const bool have_ent = pose::player_matrix(skel_ptr, ent);
    if (s.verify_pending && have_ent) verify(ent);
    if (s.mtx_wrote_last && have_ent) {  // readback: did anything move the ped since our last matrix write?
        skel::Entity e{};
        if (skel::read_entity_at(ent, e)) {
            const float dx = e.t_world[0] - s.mtx_last[0], dy = e.t_world[1] - s.mtx_last[1], dz = e.t_world[2] - s.mtx_last[2];
            const float d = 100.0f * std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d > 2.0f) ++c.mtx_moved, c.mtx_moved_cm.add(d);
            // 2026-12-10 (user: the body flickers about every 0.5 s while aiming): did something else move or turn the
            // ped between our writes? Logged per event while aiming (first 30 per aim), with ms since the aim began.
            if (s.aim_hold.load(std::memory_order_relaxed)) {
                float dh = std::atan2(e.r[0][1], e.r[0][0]) - s.mtx_last_h;
                while (dh > 3.14159265f) dh -= 6.2831853f;
                while (dh < -3.14159265f) dh += 6.2831853f;
                dh *= 57.2957795f;
                if ((d > 2.0f || std::fabs(dh) > 2.0f) && s.aim_moves_logged < 30) {
                    ++s.aim_moves_logged;
                    logf(VISE_LOG_INFO, "gun aim: ped moved by something else at +%llu ms: %.1f cm, heading %+.1f deg",
                         static_cast<unsigned long long>(GetTickCount64() - s.aim_t0), d, dh);
                }
            }
        }
    }
    s.mtx_wrote_last = false;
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
                ++c.mtx_writes, ++s.r_mtx;
                s.mtx_wrote_last = true;
                std::memcpy(s.mtx_last, t, sizeof(t));
                s.mtx_last_h = heading_rad;
            } else {
                ++c.mtx_refused, ++s.r_ref;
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
        if (matrix) ++c.mtx_natives, ++s.r_nat;
        s.aim_refusals = 0;
        s.last_native_ms = now_ms;
        if (matrix || !s.mtx_verified) {
            s.verify_pending = true;
            s.verify_hdg = heading_rad;
        }
    }

    // ---- 2. hook placement: where the next tick will put the ped ----
    skel::HookPlace hp;
    hp.on = s.hook_on.load(std::memory_order_relaxed) != 0 && have_ent;
    hp.ent = ent;
    hp.base[0] = target.x, hp.base[1] = target.y, hp.base[2] = target.z;
    std::memcpy(hp.vel, vel, sizeof(vel));
    hp.lead_s = static_cast<float>(std::min<double>(s.period_s * s.hook_lead, s.hook_lead_max_ms / 1000.0));
    hp.max_m = s.hook_max_m;
    hp.pub_qpc = qpc();
    hp.min_elapsed_qpc = static_cast<uint64_t>(s.hook_phase * s.period_s * s.qpf);
    skel::hook_place_set(hp);

    s.prev = target;
    s.prev_qpc = now;
    s.have_prev = true;
    return placed;
}

void tick(bool skating) {
    State& s = S();
    if (!skating) {
        if (s.riding) on_stop();
        return;
    }
    const uint64_t now = GetTickCount64();
    if (s.riding && s.diag && now >= s.next_log) {
        s.next_log = now + 1000;
        log_second();
    }
}

void on_stop() {
    State& s = S();
    skel::hook_place_set(skel::HookPlace{});  // off
    if (!s.riding) return;
    s.riding = false;
    skel::AnimStamp st;
    const bool have = skel::anim_stamp(st);
    logf(VISE_LOG_INFO,
         "ride summary: %llu ticks, %llu player anim batches, %llu ticks without a batch; lag along travel (moving, cm) "
         "vs this tick's placement avg %.1f max %.1f, vs the previous placement avg %.1f max %.1f; hook placement "
         "writes %llu (refused %llu, max move %.1f cm); matrix placement writes %llu, native resyncs %llu, refused %llu%s",
         static_cast<unsigned long long>(s.r_ticks), static_cast<unsigned long long>(s.r_anim),
         static_cast<unsigned long long>(s.r_t0), s.r_lag_now.avg(), s.r_lag_now.max(), s.r_lag_prev.avg(),
         s.r_lag_prev.max(), static_cast<unsigned long long>(have ? st.hp_writes : 0),
         static_cast<unsigned long long>(have ? st.hp_skips : 0), have ? 100.0f * st.hp_move_max : 0.0f,
         static_cast<unsigned long long>(s.r_mtx), static_cast<unsigned long long>(s.r_nat),
         static_cast<unsigned long long>(s.r_ref), s.mtx_dead ? " (matrix placement switched off: row check failed)" : "");
    log_coverage("ride end");
    s.verify_pending = false;
    s.have_prev = false;
}

void VISE_CALL menu_hook_place_toggle(void*, int32_t on) { S().hook_on.store(on != 0 ? 1 : 0); }
void VISE_CALL menu_matrix_place_toggle(void*, int32_t on) { S().mtx_on.store(on != 0 ? 1 : 0); }
bool hook_place_on() { return S().hook_on.load() != 0; }
bool matrix_place_on() { return S().mtx_on.load() != 0; }
void set_aim_hold(bool on) {
    State& s = S();
    static uint64_t m0 = 0, n0 = 0, r0 = 0;
    if (on && !s.aim_hold.load()) m0 = s.r_mtx, n0 = s.r_nat, r0 = s.r_ref, s.aim_t0 = GetTickCount64(), s.aim_moves_logged = 0;
    if (!on && s.aim_hold.load())
        logf(VISE_LOG_INFO, "gun aim: matrix placement this aim: %llu matrix writes, %llu teleport-native ticks, %llu refused, %d moved by something else%s%s%s",
             static_cast<unsigned long long>(s.r_mtx - m0), static_cast<unsigned long long>(s.r_nat - n0),
             static_cast<unsigned long long>(s.r_ref - r0), s.aim_moves_logged, s.mtx_dead ? " (matrix placement DEAD: row check failed)" : "",
             s.mtx_why.empty() ? "" : ", last refusal: ", s.mtx_why.c_str());
    s.aim_hold.store(on ? 1 : 0);
}

}  // namespace ainj
