// 2026-12-10 (user): standalone checks of auto_coll.hpp's per-body skating / walking collision (Skate state -> the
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
    // walking: wipeouts, biped (incl. LandingOnDeck), sleeping / teleporting, no state, unknown
    for (uint32_t s : {0u, 106u, 300u, 500u, 501u, 502u, 503u, 700u, 701u, 702u}) CHECK(!riding_state(s));
    // Deck contacts default off while riding and on while walking or falling.
    CHECK(world_mask(kRide) == 4u && world_mask(kWalk) == 3u && world_mask(kFall) == 3u);
    g_skate[kDeck] = 1;
    CHECK(world_mask(kRide) == 6u);
    // 2026-12-12: Nonspecific (701) is the engine's grind hand-off between rail pieces (skate-host physics/frame.rs runs
    // grind::advance for it): after a riding state it keeps the riding value (the 2026-12-12 log turned the body and
    // deck on mid-grind at every hand-off and bailed out of it); from walking / falling it stays what it was.
    CHECK(mode_after(701, kRide) == kRide);
    CHECK(mode_after(701, kWalk) == kWalk && mode_after(701, kFall) == kWalk);
    CHECK(mode_after(403, kRide) == kRide && mode_after(500, kRide) == kWalk && mode_after(300, kRide) == kFall);
    CHECK(mode_after(700, kRide) == kWalk && mode_after(702, kRide) == kWalk);
    CHECK(!on(kPed, true) && !on(kPed, false));
    CHECK(world_mask(kOn, true) == 3u && world_mask(kCars, false) == 4u && world_mask(kOff, true) == 2u);
    // the skating and walking values are independent
    g_skate[kBody] = kOn, g_walk[kBody] = 0, g_skate[kDeck] = 0, g_walk[kDeck] = 1;
    CHECK(world_mask(true) == 1u && world_mask(false) == 2u);
    // body skating cycles Off -> Cars -> On -> Off; the others toggle
    CHECK(next_skate(kBody, kOff) == kCars && next_skate(kBody, kCars) == kOn && next_skate(kBody, kOn) == kOff);
    CHECK(next_skate(kPed, 0) == 1 && next_skate(kDeck, 1) == 0);
    // falling: wipeouts and off-board air; its own values (default = walking)
    CHECK(mode_of(300) == kFall && mode_of(501) == kFall && mode_of(500) == kWalk && mode_of(200) == kRide);
    g_fall[kBody] = 0, g_fall[kDeck] = 0;
    CHECK(world_mask(kFall) == 0u && world_mask(kWalk) == 2u);
    std::printf(g_fail ? "auto_coll_test: %d FAILED\n" : "auto_coll_test: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
