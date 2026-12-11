// vise-skate: game-UI pieces (2026-12-08, 0.5.0-exp). See code/brain/world/skate/PORT.md section 14 (menu order:
// section 37; Ramps: 42; Mark for rail review: 41; direct sub-lists for the quick menu: 39) and the controls table in
// code/brain/world/skate/README.md.
//
// Current main list (2026-12-09 overnight merge, open_menu): "Board: <model>", "Teleport" (sub-list: Skate park),
// "Ramps" (when ramps=1; sub-list: Model, Place in front of me, Rotate nearest, Remove nearest, Clear all),
// "Mark for rail review" (orails::request_mark), "Start skating" (on foot only). Item 2 below is the 2026-12-09
// board-picker state of the list and is kept as history.
//
// 1. Session-marker hint: while LB is held while skating, the game's own hint box (VISE::_SHOW_HINT, HUD message type
//    7, lower third) shows "Session marker" / "D-pad down: place   Hold d-pad up: go to marker"; cleared with
//    HUD::_CLEAR_MESSAGE_REQUEST(7, id) on release, on stop, when the skate menu opens. ini marker_hint=1.
// 2. Skate list menu: Back + LB (raw pad) on foot or skating opens the game's HUD list menu (the call sequence of
//    VISE-game-ui-native's scripts/lib/list_menu_helpers.luau, proven by its F7 demo). Rows (2026-12-09 board picker):
//    "Start skating" (on foot only; LB + d-pad right starts and stops), "Teleport: skate park", "Board: <model>". The
//    Board row opens the board groups (Boards / Jokes / Weapons, board::group_*), a group opens its models
//    (board::model_*; the current one marked "(current)"): A picks (board::select_model: saved, applied live), B goes
//    back one list. No Stop / Close rows (LB + d-pad right stops; B / Back + LB / LB + d-pad left close). Switching lists closes this one and opens the next one on the next
//    tick. Rows use lent text labels (VISE::_SET_TEXT_LABEL). Buttons: IS_CONTROL_JUST_PRESSED
//    INPUT_GAME_MENU_UP/DOWN/ACCEPT/CANCEL. Closes on a pick, B, Back + LB again, pause (Start / pause-state edge) or
//    stop; any failed call switches the menu off for the session. ini skate_menu=1.
// 3. Teleport to the skate park: SET_ENTITY_COORDS_NO_OFFSET + freeze, ground probe each tick (from z + 50 down, up to
//    park_wait_ms), place at ground + the ped's measured origin height, unfreeze, read back. ini park_pos /
//    park_heading (degrees).
//
// Natives only from the tick. Log prefixes "[skate] hint:", "[skate] menu:", "[skate] park:".
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include <string>

namespace skate_ui {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// ---- hint (tick) ----
void hint_tick(bool want);
void hint_clear(const char* why);

// ---- list menu (tick) ----
// board = the Board row / a board model (handled inside skate_ui; menu_tick returns none for it).
enum class Pick { none, toggle_skate, park, close, board };
// Every tick. `pad` = the raw pad; `can_open` = player on foot (or skating) and not blocked; `skating` picks the first
// row's words.
Pick menu_tick(const SvPad& pad, bool can_open, bool skating);
bool menu_open();
// 0.7.0: the LB + d-pad left chord. The next menu_tick treats it like the Back + LB edge (opens, or closes when open).
void menu_request_toggle();
// 2026-12-09 quickmenu: open a sub-list straight away (the LB quick menu's Tools page). The next menu_tick opens it
// when the menu is closed and can_open holds (plugin_entry computes can_open while direct_pending()); B in it goes
// back to the skate list as usual. Ignored while the menu is open.
enum class Direct { none, boards, teleport };
void menu_request_direct(Direct d);
bool direct_pending();
// True while the menu is open and after it closed until every pad button is up: feed the runtime a neutral pad.
bool pad_blocked(const SvPad& pad);
void menu_close(const char* why);

// ---- skate park teleport (tick) ----
// Starts the teleport of `ped` (not skating, not held). `origin_guess` = ped origin above ground if it can't be measured.
// 2026-12-10: to = x, y, z (null = park_pos / park_heading)
void park_begin(const vise::NativeHandle& ped, float origin_guess, const float* to = nullptr, float heading_deg = 0);
// 2026-12-11: VISE Menu's preload first (frozen in place; focus + collision + 60 m load scene, up to park_wait_ms),
// then the move. True once, when the ped is placed and released (focus / load scene cleared); ground = the ground point
// there (then resample the host world and start skating).
bool park_tick(vise::Vec3* ground = nullptr);
bool park_busy();

// Plugin unload (no natives): logs what is left on screen.
void shutdown();

}  // namespace skate_ui
