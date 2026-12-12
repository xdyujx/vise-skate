// vise-skate 2026-12-11 (user): bnd_props_all load gate. An object no other rule makes a body loads only while it is
// within `near_m` of the skater, or ahead of the skater: inside a ~30 deg cone along the velocity, out to
// near_m + speed * ahead_s (at most 30 m). `slack` > 1 widens it (1.5 = keep a loaded one: hysteresis, no flicker at
// the edge). Pure: no VISE, no game (tests/prop_gate_test.cpp).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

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

// 2026-12-11 bnd_props_all vegetation rule. The archetype flags cannot tell trees from bushes in this build: every
// logged `veg_*` model (trees, palms, bushes, hedges, pots, fronds) carries 0x82010, beach garbage / buoys 0x2010
// (combined test 2026-12-11). The model name does: only `veg_tree_*` may collide (when `trees`); any other `veg_*`
// never; unnamed foliage (flag 0x80000, name unknown) never. `name` lowercase ("" = unknown), `flags` 0 = not read.
inline bool veg_refused(const std::string& name, uint32_t flags, bool trees) {
    const bool tree = name.rfind("veg_tree_", 0) == 0;
    if (tree) return !trees;
    return name.rfind("veg_", 0) == 0 || (flags & 0x80000u) != 0;
}

// 2026-12-11 (user): litter, grass and small / mounted lights never block. Lowercase name parts; footprints from
// index.tsv (pathlights 0.15-0.28 m, floorlight 0.16, navlight 0.40, walllight 0.35 deep). Street / traffic lights,
// light towers, work lights and big signs are not listed and stay solid. Extend here (or per user: bnd_props_all_skip).
inline constexpr const char* kSmallRefused[] = {
    "rub_litter", "rub_cardboard_flat", "rub_glass", "rub_polystyrene", "grass",  // litter, flat debris, grass
    "pathlight", "floorlight", "walllight", "ceilinglight", "navlight", "exitlight",  // small / mounted lights
    "light_pendant", "light_table", "light_floor", "light_sconce", "light_vanity", "light_under_cabinet",
    "light_flush", "light_chandelier", "light_glass_candle", "light_track", "light_fan", "light_panel",
    "light_utility",
};

inline bool small_refused(const std::string& name) {
    for (const char* part : kSmallRefused)
        if (name.find(part) != std::string::npos) return true;
    return false;
}

}  // namespace propgate
