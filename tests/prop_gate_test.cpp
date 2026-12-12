// 2026-12-11: standalone checks of prop_gate.hpp (bnd_props_all load gate). No VISE, no game.
#include "../src/prop_gate.hpp"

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
    using propgate::in_gate;
    // standing still: the 5 m ring only
    CHECK(in_gate(4, 0, 0, 0, 0, 0, 5, 1.5f));
    CHECK(!in_gate(6, 0, 0, 0, 0, 0, 5, 1.5f));
    CHECK(!in_gate(6, 0, 0, NAN, NAN, NAN, 5, 1.5f));
    // 10 m/s along +y: ahead to 5 + 15 = 20 m, not behind, not off to the side
    CHECK(in_gate(0, 19, 0, 0, 10, 0, 5, 1.5f));
    CHECK(!in_gate(0, 21, 0, 0, 10, 0, 5, 1.5f));
    CHECK(!in_gate(0, -10, 0, 0, 10, 0, 5, 1.5f));
    CHECK(!in_gate(10, 10, 0, 0, 10, 0, 5, 1.5f));  // 45 deg off the heading
    CHECK(in_gate(4, 12, 0, 0, 10, 0, 5, 1.5f));    // ~18 deg
    // fast: capped at 30 m
    CHECK(!in_gate(0, 31, 0, 0, 40, 0, 5, 1.5f));
    // hysteresis: a loaded one is kept a little past the load edge
    CHECK(!in_gate(6, 0, 0, 0, 0, 0, 5, 1.5f, 1.0f));
    CHECK(in_gate(6, 0, 0, 0, 0, 0, 5, 1.5f, 1.5f));
    CHECK(in_gate(0, 25, 0, 0, 10, 0, 5, 1.5f, 1.5f));
    // vegetation rule, names and flags from the combined test 2026-12-11 (cover mode first loads)
    using propgate::veg_refused;
    for (const char* n : {"veg_bush_naupaka_med_01", "veg_hedge_e_10m_01", "veg_pot_laurel_med_01",
                          "veg_debris_palm_frond_01", "veg_debris_trash_bouy_02"}) {
        CHECK(veg_refused(n, 0x82010, true));
        CHECK(veg_refused(n, 0x2010, true));
    }
    CHECK(veg_refused("veg_tree_palm_royal_med_02", 0x82010, false));  // trees off (default)
    CHECK(!veg_refused("veg_tree_palm_royal_med_02", 0x82010, true));
    CHECK(veg_refused("", 0x82010, true));                              // unnamed foliage
    CHECK(!veg_refused("", 0, true));                                   // unnamed, flags not read yet: asked later
    CHECK(!veg_refused("prop_am_streetlight_08a", 0x2010, false));
    CHECK(!veg_refused("prop_am_busstop_04a", 0x2010, false));
    // litter / small lights (names from the combined test first loads); street / traffic lights and signs stay
    for (const char* n : {"prop_am_rub_litter_04a", "prop_am_rub_litter_medallion_02a", "prop_am_pathlight_02a",
                          "prop_am_pathlight_08a", "prop_am_floorlight_01a", "prop_am_walllight_01a",
                          "prop_am_navlight_02a"})
        CHECK(propgate::small_refused(n));
    for (const char* n : {"prop_am_streetlight_08a", "prop_am_trafficlight_01a", "prop_am_light_highway_sign_01b",
                          "prop_am_busstop_04a", "prop_am_beach_safety_sign_01a", "prop_am_rub_sofa_01a",
                          "prop_am_flightcase_01a", ""})
        CHECK(!propgate::small_refused(n));
    std::printf(g_fail ? "prop_gate_test: %d FAILED\n" : "prop_gate_test: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
