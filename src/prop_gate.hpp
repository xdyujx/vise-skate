// vise-skate 2026-12-11 (user): bnd_props_all load gate. An object no other rule makes a body loads only while it is
// within `near_m` of the skater, or ahead of the skater: inside a ~30 deg cone along the velocity, out to
// near_m + speed * ahead_s (at most 30 m). `slack` > 1 widens it (1.5 = keep a loaded one: hysteresis, no flicker at
// the edge). Pure: no VISE, no game (tests/prop_gate_test.cpp).
#pragma once

#include <algorithm>
#include <cmath>

namespace propgate {

inline bool in_gate(float dx, float dy, float dz, float vx, float vy, float vz, float near_m, float ahead_s,
                    float slack = 1.0f) {
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (d <= near_m * slack) return true;
    const float sp = std::sqrt(vx * vx + vy * vy + vz * vz);
    if (!(sp > 1.0f)) return false;  // standing / pushing off: near ring only (NaN velocity too)
    if (d > std::min(near_m + sp * ahead_s, 30.0f) * slack) return false;
    return (dx * vx + dy * vy + dz * vz) >= d * sp * (slack > 1.0f ? 0.80f : 0.866f);  // cos 37 / 30 deg
}

}  // namespace propgate
