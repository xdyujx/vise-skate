// vise-skate 2026-12-09 anim-inject: the ped's placement vs the game's anim batch (hat / attached props, garment and
// hair sims lag while moving). Evidence and the stage map: code/brain/world/skate/notes/2026-12-09-anim-inject.md
// (PORT.md section 45). NOT run in game.
//
// What the evidence says (details in the note):
// - The pose is in the anim output frame already (pose_mode=output: 94 flagged bones per frame, refused 0; only
//   translation channels without a track stay at bind) and S / the drawn skeleton hold it (secmo tgt-S < 1 cm, cloth
//   diag pair distances S vs drawn within ~3 %). The user sees hat / shirt right when standing on the board and wrong
//   only while moving: a motion / timing fault, not a pose fault.
// - The player's anim batch ran only 12 times in a second where the tick published 25 frames (and 0.4-0.8 per tick in
//   ~40 % of the logged skating seconds) [mem]. Its consumer job places attachments from entity matrices read at that
//   moment [ghidra 0x04EE3000 -> 0x00075A70]; the body is skinned with the matrix at render time. So anything placed
//   in the batch stays where the ped was at the last batch: behind the body by speed x age.
// - Each tick moves the ped with SET_ENTITY_COORDS_NO_OFFSET + SET_ENTITY_HEADING: the engine's set-matrix / teleport
//   path (anim-review, PORT.md 40), every tick.
//
// This module (all behind ini / menu switches; natives only on the tick, engine memory writes guarded):
// 1. ainj_diag (default 1, read-only): once a second while skating: ticks vs player anim batches (0 / 1 / 2+ per
//    tick), when the batch runs relative to our placement, and how far behind the body (along the travel direction)
//    the ped was when the batch ran ("lag").
// 2. ainj_hook_place (default 0; menu A/B): the pose hook writes the entity translation, right before the game's
//    writer, to where the next tick will put the ped (last target + velocity x ainj_hook_lead ticks), so the batch's
//    consumer job (attachments) works at the body's position. Translation lanes only, max ainj_hook_max_m.
// 3. ainj_matrix_place (default 0; menu A/B): the tick moves the ped by writing its entity matrix (rotation rows from
//    the heading, translation against the current sector) instead of the two teleport natives; the natives still run
//    every ainj_native_ms (spatial grid / physics resync) and whenever the write is refused. The rotation formula is
//    checked against the matrix the natives produce before the first write and at every resync; a mismatch turns
//    the mode off for the session (logged).
#pragma once

#include <vise.hpp>

#include <cstdint>
#include <string>

namespace ainj {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// Skate tick, with the ped origin wanted this tick (skater + ped_z_offset) and the heading (radians). Runs the diag
// and publishes the hook placement. Returns true when it moved the ped itself (matrix placement): the caller then
// skips the teleport natives this tick. secmo_place_mode != 0 disables matrix placement (secmo places).
bool place(const vise::NativeHandle& ped, const vise::Vec3& target, float heading_rad, bool secmo_owns);

// Every tick with the player ped (skating = runtime active this tick): per-second log, hook placement off when idle.
void tick(bool skating);

// Skating stopped: hook placement off, ride summary.
void on_stop();

// Menu (atomics only)
void VISE_CALL menu_hook_place_toggle(void*, int32_t on);
void VISE_CALL menu_matrix_place_toggle(void*, int32_t on);
bool hook_place_on();
bool matrix_place_on();
void set_aim_hold(bool on);  // 2026-12-10: matrix placement (no teleport natives) while the gun aims

}  // namespace ainj
