// vise-skate 2026-12-09 anim-review: secondary motion (hair, clothes, cloth sims, garment / hat bones) while the
// skeleton is overridden. Evidence and the update-order map: code/brain/world/skate/notes/2026-12-09-anim-review.md
// (PORT.md section 40).
//
// 2026-12-10 review S12: the placement experiments were deleted (secmo_place_mode 1 = one combined coords-and-heading
// call; 2 = unfrozen ped + SET_ENTITY_VELOCITY, tested 2026-12-10 and rejected: GTA ignores script velocity on the
// unfrozen ped and it disabled aim matrix placement; secmo_force_update). What is left is the read-only diag:
//
// secmo_diag (default off): per-stage readout once a second while skating for secmo_diag_bones: our target (runtime pose this
//    tick), S's object record (after the hook), GET_WORLD_POSITION_OF_ENTITY_BONE and _GET_LAST_DRAWN_POSITION (the
//    drawn skeleton: not world space, so compared as offsets from SKEL_Pelvis), WAS_PED_SKELETON_UPDATED, the entity
//    velocity and the frozen flag. Read-only.
//
// Natives only from the tick. Log prefix "[skate] secmo:".
#pragma once

#include <vise.hpp>

#include <string>

namespace secmo {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// Every tick with the player ped (skating = runtime active this tick).
void tick(const vise::NativeHandle& ped, bool skating);

// Skating stopped (diag state reset).
void on_stop();

}  // namespace secmo
