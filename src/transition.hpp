// vise-skate: start / stop transition timing (2026-12-09 transition, PORT.md section 33).
//
// The user saw a short pause on every start and stop (vise.log: "audio: pause ON ... no tick for 250+ ms" right after
// each "chord: LB + right -> start / stop"). This measures every tick of a window after start_skating / stop_skating
// (ini transition_ticks, default 120): the tick's own time (QPC around tick_body), the wall gap before it (the GTA
// frame + other plugins + anything that blocked the script thread between our ticks), the perf.cpp sections of that
// tick and finer named steps (Scope) inside start / stop / pose / camera. At the window's end one summary is logged:
//   [skate] transition: start: worst tick 312.4 ms at t3 +51 ms (steps: pose.resolve 280.1 ms, ...); worst gap ...
// ini transition_timing=1 (default on: a QPC read per scope, nothing logged outside a window).
// Tick thread only (no locks). No natives.
#pragma once

#include <vise.hpp>

#include <cstdint>
#include <string>

namespace transition {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);
bool on();

// start_skating / stop_skating: opens a window ("start" | "stop"); the tick that calls it is tick 0. A window still
// open is summarised first (cut short).
void begin(const char* kind);
// true while a window is open (other modules defer optional one-off work then, e.g. bake cell reloads).
bool busy();
// ticks since the window opened (0 = the opening tick), -1 = no window
int tick_index();

// on_tick: around the whole tick (tick_body + the pending start).
void tick_begin();
void tick_end();

// Named step time inside the current tick (only recorded while a window is open). `name` must be a string literal.
void add(const char* name, int64_t qpc_t0);
int64_t now();
struct Scope {
    const char* name;
    int64_t t0;
    explicit Scope(const char* n) : name(n), t0(now()) {}
    ~Scope() { add(name, t0); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

// A one-off event in the window (first ACTIVE tick, camera live, ...): logged with its tick index and ms since begin.
void mark(const char* what);

}  // namespace transition
