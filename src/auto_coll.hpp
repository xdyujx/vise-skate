// vise-skate: "Auto collision" switch (2026-12-09, user: find out whether glitchy spots come from auto-generated
// collision). Off = the host-world push leaves out the live ray-sampled ground (coarse heightfield + fine cells) and
// the live walls, so only the world cache / bakes, ramps, props and rails reach Skate. The "nothing under the skater"
// safety patch still runs (a 1.5 m patch at the probed ground, so a cache gap never drops the skater through).
// ini: auto_collision=0 (default off since 2026-12-09, user). Set from the menu thread, read on the script thread.
#pragma once
#include <atomic>
#include <cstdint>

namespace autocoll {
inline std::atomic<bool> g_on{false};
inline bool on() { return g_on.load(std::memory_order_relaxed); }
inline void set(bool v) { g_on.store(v, std::memory_order_relaxed); }
}  // namespace autocoll

// 2026-12-09 (user: which collider causes the ramp / ledge mess-ups): Debug switches, live. body / deck = the Skate
// solve's world contacts of the skater's parts / the board deck + trucks (wheels always), sent with
// sv_set_world_collision; ped = the GTA ped's own collision while held (normally off, apply_hold). Menu thread sets.
// 2026-12-10 (user): one Debug row per collider with a skating (X) and a walking (B) value; ini *_coll_skating /
// *_coll_walking. Body skating: Off / Cars / On (Cars = cars and dynamic bodies only, not the static map: fixed the bowl
// glitches and the mega-ramp floor snag); the rest On / Off. Walking = every non-riding state (bails, biped, get-up).
namespace diagcoll {
enum Body : int { kBody = 0, kPed = 1, kDeck = 2 };
enum Skate : int { kOff = 0, kCars = 1, kOn = 2 };  // g_skate[kBody] only; the others are 0 / 1
inline std::atomic<int> g_skate[3] = {kCars, 0, 0};  // 0.12.1 (user): board deck off while skating
inline std::atomic<int> g_walk[3] = {1, 0, 1};
// 2026-12-10 (user): a third value for falling (Y): WipeoutGround 300 (bails, air bails) and BipedAir 501 (off the
// board in the air); defaults = the walking ones (what falling used before)
inline std::atomic<int> g_fall[3] = {1, 0, 1};
enum Mode : int { kWalk = 0, kRide = 1, kFall = 2 };  // kWalk / kRide match the old riding bool (false / true)
inline const char* mode_name(int m) { return m == kRide ? "skating" : m == kFall ? "falling" : "walking"; }
inline std::atomic<int>* mode_values(int m) { return m == kRide ? g_skate : m == kFall ? g_fall : g_walk; }
inline const char* body_name(int b) { return b == kBody ? "Skater body" : b == kPed ? "GTA ped" : "Board deck"; }
inline const char* skate_name(int b, int v) {
    return b != kBody ? (v ? "On" : "Off") : v == kOn ? "On" : v == kCars ? "Cars" : "Off";
}
inline int next_skate(int b, int v) { return b == kBody ? (v + 1) % 3 : !v; }  // body: Off -> Cars -> On
inline bool on(int b, int mode) { return mode_values(mode)[b].load(std::memory_order_relaxed) != 0; }
// Riding on the board (Skate PhysicalStateId, skate-core player/state.rs): ground 100-105 (PhysicsGround, SlideGround,
// RevertGround, GroundAnimation, Skitching, FollowPath), air 200-202, grinds 400-405, plants 600-602. Everything else
// keeps the body on the world: WipeoutGround 300 (air bails too), biped 500-503 (BipedGround, BipedAir,
// OffBoardPushing, LandingOnDeck), Sleeping / Nonspecific / Teleporting 700-702, and no state.
inline bool riding_state(uint32_t s) {
    return (s >= 100 && s <= 105) || (s >= 200 && s <= 202) || (s >= 400 && s <= 405) || (s >= 600 && s <= 602);
}
// sv_set_world_collision mask: bit 0 body vs the world, bit 1 deck + trucks, bit 2 (bit 0 off) body vs cars / props
// only. body = kOff / kCars / kOn.
inline uint32_t world_mask(int body, bool deck) {
    return (body == kOn ? 1u : body == kCars ? 4u : 0u) | (deck ? 2u : 0u);
}
inline int mode_of(uint32_t s) { return riding_state(s) ? kRide : s == 300 || s == 501 ? kFall : kWalk; }
// 2026-12-12 (user: the same rail sometimes sticks): Nonspecific (701) is also the engine's grind hand-off between
// rail pieces (skate-host physics/frame.rs advances it with grind::advance). mode_of() calls it walking, so every
// hand-off turned the body and the deck back on mid-grind (vise.log: GrindFiveO -> Nonspecific "skater body on
// (walking...)", sv_set_world_collision(3)) and the overlap with the rail became a contact: all 3 grind bails in the
// log came straight out of Nonspecific. After a riding state it keeps the riding mode; otherwise as mode_of().
inline int mode_after(uint32_t s, int prev_mode) { return s == 701 && prev_mode == kRide ? kRide : mode_of(s); }
inline uint32_t world_mask(int mode) {
    const int body = mode == kRide ? g_skate[kBody].load(std::memory_order_relaxed) : on(kBody, mode) ? kOn : kOff;
    return world_mask(body, on(kDeck, mode));
}
}  // namespace diagcoll
