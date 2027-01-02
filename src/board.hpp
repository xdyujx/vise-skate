// vise-skate: the visible skateboard (2026-12-08). A script-owned prop under the skater, placed every tick from the
// runtime's board transform (SvOutput.board_position / board_rotation).
//
// Model: mint_skateboards_dsp_01a (the shop rack prop), rewritten by code/tools/re/gen_skateboard_zdr.py
// into one deck with trucks and wheels and installed as a vise-vfs stream override (bin\mods\stream\vise_skate\).
// Without that file the stock rack (five decks) shows instead. Details: code/brain/world/skate/PORT.md "Board".
//
// Natives only from the tick (board::tick, board::on_start / on_stop when called from the tick). The object is
// created through the task-token pattern (OBJECT::CREATE_OBJECT_NO_OFFSET returns a task; pin, poll, unpin only when
// finished), ported from vise-menu's scarlett_runtime.cpp with signature checks on the pin/unpin helpers.
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <cstdint>
#include <string>

namespace board {

// Plugin entry (not the tick): keeps the host, reads the [skate] board* keys of vise-skate.ini.
void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// Skating started (runtime activation requested) / stopped. Call from the tick. On stop the board is left lying on
// the ground (ini board_on_stop=ground, default; the next start rides it again) or deleted (board_on_stop=delete).
void on_start();
void on_stop(const char* why);

// 2026-12-09 lifecycle (PORT.md section 35). Tick only.
// on_put_away: the lifecycle put-away (LB + d-pad right): out of the hand and hidden, the entity kept for the next start
// (no ground drop, no create task next time). prewarm: while not skating, the engine checks once and the selected model
// requested every 2 s while no board entity exists.
void on_put_away(const char* why);
void prewarm();

// Every tick. `out`: the runtime's output while skating is ACTIVE, else nullptr. `rt_mod` / `rt`: the runtime DLL and
// its sv_create handle (nullptr when not loaded or not live), for sv_lifecycle_get_state (board in hand: placed at the
// runtime's carried board transform, or attached to the right hand / hidden; ini board_in_hand, PORT.md 21c).
void tick(const SvOutput* out, HMODULE rt_mod, const void* rt);

// Menu row "Board: ...": the callback only sets an atomic; the tick spawns a test board in front of the player when
// none exists and skating is off, deletes it when one exists, logs the state while skating.
void VISE_CALL menu_action(void* user);
const char* menu_label();  // "Board: none" / "Board: spawned" / "Board: loading model" ...

// ---- 2026-12-09 board picker (PORT.md "Board picker") ----
// Board models: 0 = the skateboard (default), then game props (surfboards, boogie board, planks, jokes, weapon models). The choice is
// saved in <plugin dir>\skate\board_model.json ({"board_model": "<id>"}; ini board_model when absent).
int model_count();
const char* model_display(int i);  // menu text, e.g. "Surfboard (short)"
const char* model_id(int i);       // ini / json name, e.g. "surf_short"
int model_selected();
// Tick only: show/hide the loaded underside image without replacing the board.
bool graphic_enabled();
void set_graphic_enabled(bool on);
int live_graphic_slots();
bool graphic_textures_ready();
void select_graphic_slot(int slot);
// 2026-12-09 board picker: menu sub-lists (0 Boards, 1 Jokes, 2 Weapons); model_group(i) = the list of model i.
int group_count();
const char* group_name(int g);
int model_group(int i);
// Tick only: saves the choice and applies it live (a live board is deleted and the new model requested, loaded and
// created on the usual path; a model that fails to load within board_model_load_ticks falls back to the skateboard).
void select_model(int i, const char* why);

// 2026-12-09 boardhand (PORT.md section 48): the in-hand rule. true (ini board_in_hand_rule=1, default) = only Skate's
// possession "held" counts as in hand: a board dropped / thrown on foot (LT / RT) stays free where it lands until the
// LT / RT fetch (or Y) brings it back; false = the 0.9.1 rule (phase RELEASED also counted: the board snapped into the
// hand). Pad menu Boards page toggle. Tick only (no natives; applied on the next board::tick).
bool drop_stays();
void set_drop_stays(bool on);

// Menu row "Delete all skate boards": the tick deletes every board handle this plugin spawned this session that still
// exists (and holds the board model), with a next-tick DOES_ENTITY_EXIST readback per handle.
void VISE_CALL menu_delete_all(void* user);

// The GTA VI 1.0.2.1 image base (PE size + timestamp checked; game_scarlett_master.exe or larp's larp-image-*.dll),
// 0 when absent. Memory reads only; callable outside the tick.
uintptr_t game_image();

// Plugin unload (not the tick): natives can't run, so a live board can't be deleted here; logs it.
void shutdown();

// ---- 2026-12-09 ramps: the board's proven object create path, for other modules' props (ramps.cpp) ----
// CREATE_OBJECT_NO_OFFSET with the current program's object task token (type 0x5A67CA801EB43EC7 from its type table,
// scanned in batches), the task pinned, its status polled ((q[2] >> 16) & 0xFF >= 5 = finished) and unpinned only
// then (CLAUDE.md rules 5 / 8: build + signature checks, SEH, off for the session after a fault). Tick only. One job
// object per create; a job that is still running after 300 polls is left pinned (never unpinned while running).
struct SpawnJob {
    uint64_t holder[4] = {};
    uint32_t strong = 0;
    int32_t slot = -1;
    int frames = 0;
    uintptr_t program = 0;  // script program current at the submit (the owner hypothesis, as board.cpp logs)
    bool pinned = false;
};
enum class SpawnRes { pending, done, failed };
bool owns_entity(const vise::NativeHandle& h);  // 2026-12-11: the live board object (world_dynamic skips it); no natives
bool spawn_ready();  // build + pin / unpin signatures ok and no fault this session
// Submits the create. false: `why` says; reasons starting with "no_" are transient (retry next tick).
bool spawn_submit(uint64_t model, const vise::Vec3& at, SpawnJob& job, const char*& why);
// Polls a submitted job: done -> `h` = the new object (status 5, no error); failed -> `why`.
SpawnRes spawn_poll(SpawnJob& job, vise::NativeHandle& h, const char*& why);
// end 2026-12-09 ramps

}  // namespace board
