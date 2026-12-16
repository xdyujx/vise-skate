// Which SvDynamicBody flags a body gets, from what the game says about the entity. The runtime resolves contacts with
// the game's real mass; a body GTA holds in place is immovable there, and one a script owns is not carried and its
// impulses come back flagged, never applied. Pure: no VISE, no game (tests/prop_state_test.cpp).
#pragma once

#include <skatev_runtime.h>

#include <cstdint>

namespace propstate {

struct Facts {
    bool is_static;  // IS_ENTITY_STATIC: asleep, not a fixture (logged only; does not hold)
    bool frozen;     // _IS_ENTITY_FROZEN
    bool mission;    // mission entity a script owns (not one claimed by our keep-cars)
    bool mover;      // script-animated mover (the tier; no game-state signal for it yet)
    float mass_kg;   // _GET_ENTITY_MASS; <= 0, NaN or -1 (not read) = no usable mass
    bool driven = false;  // a vehicle with someone in the driver seat (IS_VEHICLE_SEAT_FREE(vehicle, -1) is false)
};

inline uint32_t body_flags(const Facts& f) {
    uint32_t fl = 0;
    if (f.frozen || f.mover || !(f.mass_kg > 0.0f)) fl |= SV_BODY_HELD;
    if (f.mission || f.mover) fl |= SV_BODY_NO_REPLY;
    if (f.driven) fl |= SV_BODY_DRIVEN;
    return fl;
}

// The plugin's record of a model's live shape (read from GTA memory), from sv_note_prop_entity's answer (not 0, off):
// kMemRetry (not read yet: another object of the model is offered), kMemNoShape (settled without one), kMemNoCollision
// (read: no part people collide with, so the runtime gives its objects no collision and no box; not offered again) or
// the shape's triangle count (> 0).
constexpr int32_t kMemRetry = 0, kMemNoShape = -1, kMemNoCollision = -2;
inline int32_t live_shape_state(uint32_t answer) {
    if (answer == 1) return kMemRetry;
    if (answer == 2) return kMemNoShape;
    const int32_t triangles = static_cast<int32_t>(answer & 0x7FFFFFFFu);
    return triangles > 0 ? triangles : kMemNoCollision;
}

// What a mass reading belongs to: the model, the instance (own-shape) key and the entity handle. A fragment that lost a
// piece has a new key and a different mass, so the reading is repeated; the mass is never estimated from the shape.
// The broken-children count of Track::inst_parts: its low 16 bits (the high bits are the model's child count and the
// own-bound flag, which do not change the mass).
inline uint32_t broken_count(uint32_t inst_parts) { return inst_parts & 0xFFFFu; }

struct MassKey {
    uint64_t model, inst, h_lo, h_hi;
    uint32_t broken = 0;  // children broken off (`broken_count`): a second break keeps the instance key
    bool operator==(const MassKey&) const = default;
};

// True when a mass already read (>= 0) was read for another key. A mass not read yet (< 0) is the cadence rule's.
inline bool mass_reread_due(float mass_kg, const MassKey& read_for, const MassKey& now) {
    return mass_kg >= 0 && read_for != now;
}

// the triangles a body's shape costs the plugin's budgets: what the runtime installs for its model. The runtime looks
// in its prop caches first (the Setup bake and its runtime cache: sv_prop_triangles, known from the cache index before
// the model is read), then uses the shape it read from GTA memory (sv_note_prop_entity), so the count follows that
// order; the plugin's own template is last. 0: no shape known (the body is its box).
inline int shape_triangles(uint32_t cached, int memory, int tmpl) {
    if (cached > 0) return cached > 0x7FFFFFFFu ? 0x7FFFFFFF : static_cast<int>(cached);
    if (memory > 0) return memory;
    return tmpl > 0 ? tmpl : 0;
}

// Takes `n` triangles of a budget of which `used` are spent (nearest first): false when they do not fit (the body is
// sent as its box, model 0, and the runtime installs nothing for it).
inline bool budget_take(int& used, int n, int budget) {
    if (n < 0 || static_cast<long long>(used) + n > budget) return false;
    used += n;
    return true;
}

}  // namespace propstate
