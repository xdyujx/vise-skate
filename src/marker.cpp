// vise-skate: Skate 3 session markers, host side. See marker.hpp and code/brain/world/skate/PORT.md section 14.

#include "marker.hpp"

#include "world_fine.hpp"  // 0.6.0: fine mesh joins the tile
#include "world_walls.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

namespace marker {
namespace {

constexpr uint16_t kXDpadUp = 0x0001, kXDpadDown = 0x0002, kXLShoulder = 0x0100;

struct State {
    const vise_host_api_v1* host = nullptr;
    bool tile_on = true;
    float jump_m = 5.0f;
    float margin = 16.0f;
    // pad / position tracking (ACTIVE only)
    uint16_t prev_buttons = 0;
    bool have_prev_pos = false;
    SvVec3 prev_pos{};
    ULONGLONG up_since = 0;  // LB + d-pad up held since (go-to hold, logged)
    // the marker (our best guess: the skater position at the place chord)
    bool has = false;
    uint32_t places = 0;
    bool last_doubtful = false;  // 0.7.0: the state at the last place chord looked airborne / bailing
    SvVec3 pos{};
    // its tile: a copy of the host world at the place chord
    std::vector<SvHostTri> tile_floor, tile_walls;
    float tile_cx = 0, tile_cy = 0, tile_half = 48.0f;
    uint32_t tile_gen = 0;
    int last_mode = -1;  // append: 0 deduped, 1 partial, 2 whole (logged on change)
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[1024];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] marker: ") + buf);
}

double ini_num(const std::wstring& ini, const wchar_t* key, double def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", key, L"", buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double v = std::wcstod(buf, &end);
    return end == buf || !std::isfinite(v) ? def : v;
}

bool inside(float x, float y, float cx, float cy, float half) {
    return std::fabs(x - cx) <= half && std::fabs(y - cy) <= half;
}

float dist2d(const SvVec3& a, const SvVec3& b) { return std::hypot(a.x - b.x, a.y - b.y); }

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    s.tile_on = ini_num(ini, L"marker_tile", 1) != 0;
    s.jump_m = static_cast<float>(std::clamp(ini_num(ini, L"marker_jump_m", 5.0), 1.0, 100.0));
    s.margin = static_cast<float>(std::clamp(ini_num(ini, L"marker_dedupe_margin", 16.0), 0.0, 48.0));
    logf(VISE_LOG_INFO, "settings: marker_tile=%d (collision kept at the marker), teleport = skater jump > %.1f m in one "
                        "tick, tile left out while the marker is %.0f m inside the current sample",
         s.tile_on ? 1 : 0, s.jump_m, s.margin);
}

Step on_active(const SvPad& pad, const SvOutput& o, const Current& cur, float probe_up) {
    State& s = S();
    Step st;
    const uint16_t b = pad.buttons, pb = s.prev_buttons;
    s.prev_buttons = b;
    const SvVec3 p = o.skater_position;
    const bool pos_ok = std::isfinite(p.x + p.y + p.z);
    const ULONGLONG now = GetTickCount64();

    // place chord: LB held + d-pad DOWN pressed (Skate 3 input.cfg "LB.held && DPadD.pressed")
    if ((b & kXLShoulder) && (b & kXDpadDown) && !(pb & kXDpadDown) && pos_ok) {
        st.placed = true;
        ++s.places;
        const bool had = s.has;
        const SvVec3 old = s.pos;
        s.has = true;
        s.pos = p;
        // Skate refuses airborne / bailing / < 2 wheels; the runtime exports nothing, so only the state is logged.
        const char* state = o.state_utf8[0] ? o.state_utf8 : "?";
        const bool doubtful = std::strstr(state, "Air") || std::strstr(state, "Wipeout") || std::strstr(state, "Bail");
        s.last_doubtful = doubtful;
        logf(VISE_LOG_INFO, "place chord #%u (LB + d-pad down) at skater (%.2f, %.2f, %.2f), state '%s'%s; acceptance "
                            "is not exported by the runtime: this position is our best guess of the marker%s",
             s.places, p.x, p.y, p.z, state, doubtful ? " (airborne / bailing: Skate probably REFUSED it)" : "",
             had ? "" : " (first marker)");
        if (had) logf(VISE_LOG_INFO, "previous guess was (%.2f, %.2f, %.2f), %.1f m away", old.x, old.y, old.z, dist2d(old, p));
        if (s.tile_on) {
            if (cur.have && cur.tris) {
                // 0.6.0: the coarse heightfield without the cells under the fine grid, plus the fine mesh
                s.tile_floor.clear();
                fine::filter_coarse(*cur.tris, s.tile_floor);
                fine::append(s.tile_floor);
                s.tile_walls.clear();
                walls::append(s.tile_walls);
                s.tile_cx = cur.cx;
                s.tile_cy = cur.cy;
                s.tile_half = cur.half;
                s.tile_gen = cur.generation;
                s.last_mode = -1;
                logf(VISE_LOG_INFO, "tile saved: heightfield g%u (%zu triangles, centre (%.1f, %.1f), +-%.0f m) + %zu wall "
                                    "triangles; marker %.1f m from the tile centre%s",
                     cur.generation, s.tile_floor.size(), cur.cx, cur.cy, cur.half, s.tile_walls.size(),
                     std::max(std::fabs(p.x - cur.cx), std::fabs(p.y - cur.cy)),
                     inside(p.x, p.y, cur.cx, cur.cy, cur.half) ? "" : " (OUTSIDE the tile: no collision kept there)");
            } else {
                logf(VISE_LOG_WARN, "no finished host-world sample yet: no tile saved (a return here may fall)");
            }
        }
    }
    // go-to hold (LB + d-pad UP held; the runtime fires after 0.2..1.0 s): logged only
    if ((b & kXLShoulder) && (b & kXDpadUp)) {
        if (!s.up_since) {
            s.up_since = now;
            if (s.has && pos_ok)
                logf(VISE_LOG_INFO, "go-to hold started (LB + d-pad up); marker guess %.1f m away", dist2d(s.pos, p));
            else
                logf(VISE_LOG_INFO, "go-to hold started (LB + d-pad up); no marker placed by us this session");
        }
    } else if (s.up_since) {
        logf(VISE_LOG_INFO, "go-to hold released after %llu ms", now - s.up_since);
        s.up_since = 0;
    }

    // teleport follow
    if (pos_ok) {
        if (s.have_prev_pos) {
            const float dx = p.x - s.prev_pos.x, dy = p.y - s.prev_pos.y, dz = p.z - s.prev_pos.z;
            const float jump = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (jump > s.jump_m) {
                st.teleport = true;
                st.x = p.x;
                st.y = p.y;
                const bool near_marker = s.has && dist2d(s.pos, p) < 10.0f;
                const float base_z = near_marker ? std::max(s.pos.z, p.z) : p.z;
                st.probe_z = base_z + probe_up;
                logf(VISE_LOG_INFO, "teleport detected: skater jumped %.1f m in one tick (%.1f, %.1f, %.1f) -> (%.1f, %.1f, "
                                    "%.1f)%s; resample there, probes from z %.1f (%s z + %.1f)",
                     jump, s.prev_pos.x, s.prev_pos.y, s.prev_pos.z, p.x, p.y, p.z,
                     near_marker ? " = MARKER RETURN" : (s.has ? " (not near our marker guess)" : ""), st.probe_z,
                     near_marker ? "marker" : "skater", probe_up);
                if (near_marker)
                    logf(VISE_LOG_INFO, "arrived %.2f m from the marker guess (%.2f, %.2f, %.2f); tile %s", dist2d(s.pos, p),
                         s.pos.x, s.pos.y, s.pos.z,
                         s.tile_floor.empty() ? "NONE"
                         : (cur.have && inside(s.pos.x, s.pos.y, cur.cx, cur.cy, cur.half - s.margin))
                             ? "not needed (marker inside the current sample)"
                             : "was in the last push");
            }
        }
        s.prev_pos = p;
        s.have_prev_pos = true;
    }
    return st;
}

void on_inactive() {
    State& s = S();
    s.prev_buttons = 0;
    s.have_prev_pos = false;
    s.up_since = 0;
}

uint32_t append(std::vector<SvHostTri>& out, const Current& cur) {
    State& s = S();
    if (!s.tile_on || !s.has || (s.tile_floor.empty() && s.tile_walls.empty())) return 0;
    // Marker well inside the current sample: the current set covers it.
    if (cur.have && inside(s.pos.x, s.pos.y, cur.cx, cur.cy, cur.half - s.margin)) {
        if (s.last_mode != 0)
            logf(VISE_LOG_INFO, "tile left out: marker inside the current sample g%u (centre (%.1f, %.1f))", cur.generation,
                 cur.cx, cur.cy);
        s.last_mode = 0;
        return 0;
    }
    const size_t before = out.size();
    size_t skipped = 0;
    for (const SvHostTri& t : s.tile_floor) {
        const float mx = (t.a.x + t.b.x + t.c.x) / 3.0f, my = (t.a.y + t.b.y + t.c.y) / 3.0f;
        if (cur.have && inside(mx, my, cur.cx, cur.cy, cur.half)) {
            ++skipped;  // the current heightfield has this spot
            continue;
        }
        out.push_back(t);
    }
    out.insert(out.end(), s.tile_walls.begin(), s.tile_walls.end());
    const uint32_t added = static_cast<uint32_t>(out.size() - before);
    const int mode = skipped ? 1 : 2;
    if (s.last_mode != mode)
        logf(VISE_LOG_INFO, "tile joins the push: %u triangles (%zu heightfield of g%u, %zu overlapping the current sample "
                            "left out, %zu walls); marker (%.1f, %.1f, %.1f)",
             added, s.tile_floor.size() - skipped, s.tile_gen, skipped, s.tile_walls.size(), s.pos.x, s.pos.y, s.pos.z);
    s.last_mode = mode;
    return added;
}

bool has_tile() { return S().has && !S().tile_floor.empty(); }

uint32_t place_count() { return S().places; }
bool last_place_doubtful() { return S().last_doubtful; }
float distance_from(const SvVec3& p) {
    const State& s = S();
    if (!s.has || !std::isfinite(p.x + p.y)) return -1.0f;
    return dist2d(s.pos, p);
}

}  // namespace marker
