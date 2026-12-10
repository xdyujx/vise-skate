// 2026-12-10 (user): standalone checks of auto_coll.hpp's skater body collision Auto / On / Off (Skate state -> the
// sv_set_world_collision mask). No VISE, no game. Build: cmake -DVISE_SKATE_TESTS=ON, target auto_coll_test.
#include "../src/auto_coll.hpp"

#include <cstdio>
#include <initializer_list>

static int g_fail = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                                \
        }                                                            \
    } while (0)

int main() {
    using namespace diagcoll;
    // riding on the board: ground, air, grinds, plants
    for (uint32_t s : {100u, 103u, 104u, 105u, 200u, 202u, 400u, 405u, 600u, 602u}) CHECK(riding_state(s));
    // body stays on: wipeouts, biped (incl. LandingOnDeck), sleeping / teleporting, no state, unknown
    for (uint32_t s : {0u, 106u, 300u, 500u, 501u, 502u, 503u, 700u, 701u, 702u}) CHECK(!riding_state(s));
    // Auto: riding = cars only (4), otherwise the world (1); the deck bit is independent
    CHECK(world_mask(kBodyAuto, true, true) == 6u);
    CHECK(world_mask(kBodyAuto, false, true) == 3u);
    CHECK(world_mask(kBodyAuto, true, false) == 4u);
    // On / Off ignore the state
    CHECK(world_mask(kBodyOn, true, true) == 3u && world_mask(kBodyOn, false, false) == 1u);
    CHECK(world_mask(kBodyOff, false, true) == 2u && world_mask(kBodyOff, true, false) == 0u);
    std::printf(g_fail ? "auto_coll_test: %d FAILED\n" : "auto_coll_test: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
