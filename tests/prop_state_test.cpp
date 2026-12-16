// standalone checks of prop_state_core.hpp (body flags from game facts).
#include "../src/prop_state_core.hpp"

#include <cmath>
#include <cstdio>

static int g_fail = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                                \
        }                                                            \
    } while (0)

int main() {
    {
        using namespace propstate;
        CHECK(live_shape_state(1) == kMemRetry);
        CHECK(live_shape_state(2) == kMemNoShape);
        CHECK(live_shape_state(0x80000000u | 36u) == 36);
        CHECK(live_shape_state(0x80000000u) == kMemNoCollision);  // read: nothing people collide with, settled
    }
    using propstate::Facts;
    using propstate::body_flags;
    CHECK(body_flags(Facts{true, false, false, false, 12.0f}) == 0);                              // static = asleep: free
    CHECK(body_flags(Facts{true, false, false, false, 8.0f}) == 0);
    CHECK(body_flags(Facts{true, false, true, false, 20.0f}) == SV_BODY_NO_REPLY);
    CHECK(body_flags(Facts{false, false, true, true, 12.0f}) == (SV_BODY_HELD | SV_BODY_NO_REPLY));
    CHECK(body_flags(Facts{false, true, false, false, 12.0f}) == SV_BODY_HELD);                  // frozen
    CHECK(body_flags(Facts{false, false, true, false, 20.0f}) == SV_BODY_NO_REPLY);              // mission, not held
    CHECK(body_flags(Facts{false, false, false, true, 12.0f}) == (SV_BODY_HELD | SV_BODY_NO_REPLY));  // mover
    CHECK(body_flags(Facts{false, false, false, false, 0.0f}) == SV_BODY_HELD);                  // no mass
    CHECK(body_flags(Facts{false, false, false, false, -1.0f}) == SV_BODY_HELD);                 // not read
    CHECK(body_flags(Facts{false, false, false, false, NAN}) == SV_BODY_HELD);
    CHECK(body_flags(Facts{false, false, false, false, 12.0f}) == 0);                            // free prop
    CHECK(body_flags(Facts{false, false, false, false, 1530.0f, true}) == SV_BODY_DRIVEN);       // someone at the wheel
    CHECK(body_flags(Facts{false, false, true, false, 1530.0f, true}) == (SV_BODY_NO_REPLY | SV_BODY_DRIVEN));
    // the mass is read again when the shape key changes (a piece broke off: a different mass), never estimated
    using propstate::MassKey;
    const MassKey read{7u, 0u, 1u, 2u};
    CHECK(!propstate::mass_reread_due(12.0f, read, MassKey{7u, 0u, 1u, 2u}));   // same model, key and handle
    CHECK(propstate::mass_reread_due(12.0f, read, MassKey{7u, 0x9001u, 1u, 2u}));  // broke: own shape key
    CHECK(propstate::mass_reread_due(12.0f, MassKey{7u, 0x9001u, 1u, 2u}, read));  // repaired: back to the model
    CHECK(propstate::mass_reread_due(12.0f, read, MassKey{8u, 0u, 1u, 2u}));    // another model
    CHECK(propstate::mass_reread_due(12.0f, read, MassKey{7u, 0u, 5u, 2u}));    // handle reused
    CHECK(!propstate::mass_reread_due(-1.0f, read, MassKey{7u, 0x9001u, 1u, 2u}));  // never read: the cadence rule reads it
    // a second piece breaks off a fragment that already has its own key: same key, more broken children
    CHECK(propstate::mass_reread_due(12.0f, MassKey{7u, 0x9001u, 1u, 2u, 1u}, MassKey{7u, 0x9001u, 1u, 2u, 2u}));
    CHECK(!propstate::mass_reread_due(12.0f, MassKey{7u, 0x9001u, 1u, 2u, 1u}, MassKey{7u, 0x9001u, 1u, 2u, 1u}));
    // only the own-bound flag / model's child count bits of inst_parts changed: the broken count (low 16 bits) is the same
    CHECK(propstate::broken_count(1u | 3u << 16) == propstate::broken_count(1u | 3u << 16 | 0x80000000u));
    CHECK(propstate::broken_count(2u | 3u << 16 | 0x80000000u) == 2u);
    // the budgets count what the runtime installs, bake models included, before they are read
    CHECK(propstate::shape_triangles(57000u, 0, 0) == 57000);           // bake-only: the cache index's count
    CHECK(propstate::shape_triangles(1200u, 300, 40) == 1200);          // the caches win, as in the runtime's lookup
    CHECK(propstate::shape_triangles(0u, 300, 40) == 300);              // then the memory read
    CHECK(propstate::shape_triangles(0u, 0, 40) == 40);                 // then the plugin's template
    CHECK(propstate::shape_triangles(0u, 0, 0) == 0);                   // nothing: the box
    CHECK(propstate::shape_triangles(0xFFFFFFFFu, 0, 0) == 0x7FFFFFFF);  // never negative
    {  // bnd_tri_budget_props 6000, nearest first: a 20k / 57k bake-only model can't slip past it; a small one fits
        int used = 0;
        const int budget = 6000;
        int big = 0x7FFFFFF0;

        const bool took_20k = propstate::budget_take(used, propstate::shape_triangles(20000u, 0, 0), budget);
        const bool took_57k = propstate::budget_take(used, propstate::shape_triangles(57000u, 0, 0), budget);
        const bool took_1200 = propstate::budget_take(used, propstate::shape_triangles(1200u, 0, 0), budget);
        const bool took_4800 = propstate::budget_take(used, propstate::shape_triangles(0u, 4800, 0), budget);
        const int used_when_full = used;
        const bool took_one_more = propstate::budget_take(used, propstate::shape_triangles(1u, 0, 0), budget);
        const bool overflowed = propstate::budget_take(big, 0x7FFFFFFF, 0x7FFFFFFF);

        CHECK(!took_20k);
        CHECK(!took_57k);
        CHECK(took_1200);
        CHECK(took_4800);
        CHECK(used_when_full == 6000);
        CHECK(!took_one_more);  // full
        CHECK(used == 6000);
        CHECK(!overflowed);
    }
    if (!g_fail) std::printf("prop_state_test: all passed\n");
    return g_fail ? 1 : 0;
}
