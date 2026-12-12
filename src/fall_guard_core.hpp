// vise-skate 2026-12-11: the fall guard's decision per tick (plugin_entry.cpp fall_guard_tick does the probes).
// Pure: no VISE, no game (tests/fall_guard_test.cpp).
#pragma once

#include <algorithm>
#include <cmath>

namespace fallguard {

struct Timers {
    float below_s = 0, nofloor_s = 0;
    float prev_z = NAN;
    float top_z = NAN;     // highest skater z since the last safe spot (set to the skater's z when one is stored)
    bool falling = false;  // sampler / fine grid: don't recentre on this position
};

// One tick. `floor_near`: GTA floor within 3 m under the skater. `above`: GTA ground probed down from above the
// skater and the safe spot (NaN = none / not probed). `safe_z`: the last safe spot's ground (NaN = none).
// Returns true when the guard should fire: more than `depth` below a surface the skater has been above since the last
// safe spot, for 0.25 s; or falling (> 2 m/s down) with no floor within 3 m for `fall_s`, counted only once the
// skater is back under the floor it last stood on.
inline bool step(Timers& t, float z, float dt, bool floor_near, float above, float safe_z, float depth, float fall_s) {
    t.top_z = std::isfinite(t.top_z) ? std::max(t.top_z, z) : t.top_z;
    // 2026-12-11: a surface the skater has not been above is a ceiling, not the ground they fell through (park,
    // -970.4 122.9: airborne at z 7.05 under a deck at 9.72, no floor within 3 m -> false respawn)
    const bool below = !floor_near && std::isfinite(above) && z < above - depth && !(t.top_z < above - 1.0f);
    t.below_s = below ? t.below_s + dt : 0.0f;
    const float vz = std::isfinite(t.prev_z) ? (z - t.prev_z) / dt : 0.0f;
    t.prev_z = z;
    // 2026-12-11: a jump (boost_jump_mps 25-40 = 32-82 m up) comes down for seconds with no floor within 3 m; above
    // the floor it took off from it is known air, not a fall
    const bool under_takeoff = !(z >= safe_z);
    t.nofloor_s = (vz < -2.0f && !floor_near && under_takeoff) ? t.nofloor_s + dt : 0.0f;
    t.falling = t.below_s > 0.1f || t.nofloor_s > 0.3f;
    return t.below_s > 0.25f || t.nofloor_s > fall_s;
}

}  // namespace fallguard
