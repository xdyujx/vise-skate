// vise-skate 2026-12-09 anim-inject: placement of the ped by its entity matrix. Evidence and history:
// code/brain/world/skate/notes/2026-12-09-anim-inject.md (PORT.md section 45) and the 2026-12-10 alignment review (S4:
// the anim-batch diag, hook placement and the "moved by something else" readback were deleted: 1 player anim batch per
// tick, nothing else moves the root).
//
// - Gun aim (set_aim_hold, confirmed 2026-12-10): while aiming the tick writes the ped's entity matrix (rotation rows
//   from the heading, translation against the current sector) instead of SET_ENTITY_COORDS_NO_OFFSET +
//   SET_ENTITY_HEADING, which end GTA's gun task 0x152. The row formula is checked once against the matrix an ordinary
//   native placement leaves (review H2); a mismatch turns matrix placement off for the session (logged).
// - ainj_matrix_place (default 0; menu A/B, NEEDS TEST): the same while riding; the natives still run every
//   ainj_native_ms and whenever the write is refused.
#pragma once

#include <vise.hpp>

#include <cstdint>
#include <string>

namespace ainj {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// Skate tick, with the ped origin wanted this tick (skater + ped_z_offset) and the heading (radians). Returns true
// when the caller must skip the teleport natives this tick (the matrix was written, or a refused write while aiming
// skips placement). secmo_place_mode != 0 disables matrix placement (secmo places).
bool place(const vise::NativeHandle& ped, const vise::Vec3& target, float heading_rad, bool secmo_owns);

// Every tick with the player ped (skating = runtime active this tick): ride state reset when idle.
void tick(bool skating);

// Skating stopped.
void on_stop();

// Menu (atomics only)
void VISE_CALL menu_matrix_place_toggle(void*, int32_t on);
bool matrix_place_on();
void set_aim_hold(bool on);  // 2026-12-10: matrix placement (no teleport natives) while the gun aims; logs a per-aim summary

}  // namespace ainj
