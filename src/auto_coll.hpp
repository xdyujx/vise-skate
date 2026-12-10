// vise-skate: "Auto collision" switch (2026-12-09, user: find out whether glitchy spots come from auto-generated
// collision). Off = the host-world push leaves out the live ray-sampled ground (coarse heightfield + fine cells) and
// the live walls, so only the world cache / bakes, ramps, props and rails reach Skate. The "nothing under the skater"
// safety patch still runs (a 1.5 m patch at the probed ground, so a cache gap never drops the skater through).
// ini: auto_collision=0 (default off since 2026-12-09, user). Set from the menu thread, read on the script thread.
#pragma once
#include <atomic>

namespace autocoll {
inline std::atomic<bool> g_on{false};
inline bool on() { return g_on.load(std::memory_order_relaxed); }
inline void set(bool v) { g_on.store(v, std::memory_order_relaxed); }
}  // namespace autocoll
