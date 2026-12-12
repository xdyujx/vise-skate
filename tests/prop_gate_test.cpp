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
    std::printf(g_fail ? "prop_gate_test: %d FAILED\n" : "prop_gate_test: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
