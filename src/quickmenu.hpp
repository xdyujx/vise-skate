// vise-skate: hold-LB quick menu with boosts (2026-12-09 quickmenu). See code/brain/world/skate/PORT.md section 39
// and code/brain/world/skate/notes/2026-12-09-quickmenu.md (UX choice, runtime patch proposal, test steps).
//
// While RIDING (skate state ACTIVE) and LB is held, the face buttons are quick slots, fired on their press edge (only
// when LB was already down the tick before; a face button held before LB never fires). A pressed slot button is
// masked from the Skate runtime until it is released, even if LB goes up first. Y = next page; the page goes back to
// page 1 when LB is released (ini quick_page_reset=1), so LB + A is always the speed boost without looking.
//
//   page 1 "Ride":  A = speed boost, X = jump boost
//   page 2 "Tools": A = board picker, X = teleport list
//   B = free on both pages (masked, no action) for later slots.
//
// Pages and slots are a table in quickmenu.cpp (kPages): to add a slot, add an Action, a table entry and (for host
// actions) a case in plugin_entry.cpp's quick-menu switch. LB alone still reaches Skate (marker modifier); the d-pad
// chords (marker / menu / stop) are unchanged and live on every page.
//
// Boosts (sv_add_velocity: optional export of the SK8V `boost` branch runtime, 2026-12-09, overlay patch 0050; older
// runtimes lack it and the fallbacks below are used):
//   speed: impulse (sv_add_velocity along the travel, used when present) | motor (sv_set_difficulty 3 = Skate 3's
//          "motorized" physics_mode, MotorTopSpeed 90 km/h, for boost_speed_ms, then back to boost_base_difficulty)
//          | push (synthetic A taps = Skate pushes).
//   jump:  impulse (sv_add_velocity, upward) | flick (a synthetic full right-stick ollie flick: RS down, then up).
// Each fire logs the speed / height read back from SvOutput ("[skate] quick: ... result: ...").
//
// Tick only (runtime calls SEH-guarded; no natives here).
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include "hud_overlay.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <cstdint>
#include <string>

namespace quickmenu {

// Slot actions. Boosts run inside quickmenu; the others come back in TickOut::host for plugin_entry to run.
enum class Action : uint8_t {
    none,
    next_page,
    speed_boost,
    jump_boost,
    open_boards,    // host: skate_ui::menu_request_direct(boards)
    open_teleport,  // host: skate_ui::menu_request_direct(teleport)
    camera,         // 2026-12-10 (user): LB + L3 toggles Skate 3's camera Low / High (camera::g_type)
    stance,         // 2026-12-10 (user): LB + R3 toggles regular / goofy (camera::g_goofy)
    gun,            // 2026-12-10 (user): LB + B toggles gun mode (camera::g_gun; RB aim, RB + RT fire)
    // (later slots: e.g. a ramps list, "Mark for rail review": add here, in kPages and in plugin_entry's switch)
};

void init(const vise_host_api_v1* host, const std::wstring& ini_path);

struct TickIn {
    uint16_t buttons = 0;          // raw pad
    bool riding = false;           // skate state ACTIVE and the runtime live
    bool on_board = false;         // riding and on the board (not off-board / wipeout / bail handoff)
    bool menu_open = false;        // skate list menu open (or holding the pad)
    const SvOutput* out = nullptr; // last runtime output (valid while riding)
    HMODULE mod = nullptr;         // runtime module (exports)
    void* rt = nullptr;            // runtime handle (null when not live)
};

struct TickOut {
    uint16_t mask = 0;        // buttons to remove from the pad sent to sv_step
    uint16_t add = 0;         // synthetic buttons to add (push boost)
    bool rs_override = false; // replace the right stick (flick jump)
    int16_t rs_x = 0, rs_y = 0;
    Action host = Action::none;  // a host action fired this tick
};

// Every tick, before skate_tick (run_pad is built from TickOut).
TickOut tick(const TickIn& in);

// Fills the quick rows of the legend (after tick, same tick).
void legend(hud_overlay::LegendIn& li);

// True while a boost changed a runtime setting that is not restored yet (diagnostics).
bool boost_active();

int page();  // 2026-12-10 test bridge: the current quick page (0 = Ride)

// Plugin unload (no runtime calls): logs a pending difficulty restore.
void shutdown();

}  // namespace quickmenu
