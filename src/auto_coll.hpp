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

// 2026-12-09 (user: which collider causes the ramp / ledge mess-ups): Debug switches, live, not saved. ped = the GTA
// ped's own collision while skating (normally off, apply_hold); body / deck = the Skate solve's world contacts of the
// skater's parts / the board deck + trucks (wheels always), sent with sv_set_world_collision. Menu thread sets.
namespace diagcoll {
enum Which : int { kPed = 0, kBody = 1, kDeck = 2 };  // kBody: the row is the 3-way g_body below (2026-12-10)
inline std::atomic<bool> g_on[3] = {false, true, true};
inline bool on(int w) { return g_on[w].load(std::memory_order_relaxed); }

// 2026-12-10 (user: body collision off fixed the bowl glitches and the mega-ramp floor snag, but bails fell through
// the world and on foot walked through walls): "Skater body collision: Auto / On / Off", ini body_collision.
enum BodyMode : int { kBodyAuto = 0, kBodyOn = 1, kBodyOff = 2 };
inline std::atomic<int> g_body{kBodyAuto};
inline const char* body_mode_name(int m) { return m == kBodyOn ? "On" : m == kBodyOff ? "Off" : "Auto"; }
// Riding on the board (Skate PhysicalStateId, skate-core player/state.rs): ground 100-105 (PhysicsGround, SlideGround,
// RevertGround, GroundAnimation, Skitching, FollowPath), air 200-202, grinds 400-405, plants 600-602. Everything else
// keeps the body on the world: WipeoutGround 300 (air bails too), biped 500-503 (BipedGround, BipedAir,
// OffBoardPushing, LandingOnDeck), Sleeping / Nonspecific / Teleporting 700-702, and no state.
inline bool riding_state(uint32_t s) {
    return (s >= 100 && s <= 105) || (s >= 200 && s <= 202) || (s >= 400 && s <= 405) || (s >= 600 && s <= 602);
}
// sv_set_world_collision mask: bit 0 body vs the world, bit 1 deck + trucks, bit 2 (bit 0 off) body vs cars / props
// only. Auto riding = 4: the body skips the static world but still meets cars.
inline uint32_t world_mask(int body, bool riding, bool deck) {
    const uint32_t b = body == kBodyOn ? 1u : body == kBodyOff ? 0u : riding ? 4u : 1u;
    return b | (deck ? 2u : 0u);
}
inline uint32_t world_mask(bool riding) {
    return world_mask(g_body.load(std::memory_order_relaxed), riding, on(kDeck));
}
}  // namespace diagcoll
