// vise-skate 2026-12-09 anim-review: secondary motion (hair, clothes, cloth sims, garment / hat bones) while the
// skeleton is overridden. Evidence and the update-order map: code/brain/world/skate/notes/2026-12-09-anim-review.md
// (PORT.md section 40).
//
// Everything here is an ini experiment (block "; ---- 2026-12-09 anim-review (PORT.md section 40) ----" in vise-skate.ini); the defaults
// keep the 0.9.1 behaviour except the read-only stage diag (logging only, once a second while skating).
//
// 1. secmo_place_mode: how the held ped follows the skater each tick.
//    0 = 0.9.1: SET_ENTITY_COORDS_NO_OFFSET(place_bools) + SET_ENTITY_HEADING (two full set-matrix calls: [ghidra]
//        0x1B74440 -> 0x59BF440 -> 0x1CAAD90, which also flags attached entities' components and pokes the render
//        snapshot's per-entity history, every tick).
//    1 = one call: ENTITY::_SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET (0xA3DF0FC3F6E71CA9; [ghidra] the same 0x1B74440
//        with a heading instead of FLT_MAX): half the set-matrix calls, same placement.
//    2 = physics-driven: the ped is NOT frozen while skating (collision and gravity stay off), each tick
//        SET_ENTITY_VELOCITY = the skater's velocity + a correction toward the target, and a hard placement only when
//        the error exceeds secmo_snap_m (or every secmo_snap_ms). The heading is set when it differs by more than
//        secmo_heading_deg. GET_ENTITY_VELOCITY is read back (the cloth diag showed 0.00 while frozen).
// 2. secmo_force_update: after the placement, PED::FORCE_PED_AI_AND_ANIMATION_UPDATE(ped, a, b) ([ghidra] 0x4BEC7B0:
//    a = 0 runs the ped's update now (0x58AE6E0), a = 1 queues it (CPed+0xE5B |= 0x80); always CPed+0x214 |= 0x20 and the
//    render snapshot's component +0x119 |= 8; b = 1 adds +0x214 |= 0x40). Args from secmo_force_args (default "0,0",
//    the scripts' form). 0 = off.
// 3. secmo_diag: per-stage readout once a second while skating for secmo_diag_bones: our target (runtime pose this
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

int place_mode();
// apply_hold's freeze value while held for skating (mode 2: not frozen).
bool hold_freezes(bool for_skate);

// Skate tick: replaces place_ped + set_heading when place_mode() != 0 (returns false: the caller places as before).
// target = ped origin wanted (skater + ped_z_offset), heading in radians (GTA ped forward), dt in seconds.
bool place(const vise::NativeHandle& ped, const vise::Vec3& target, float heading_rad, float dt);

// After the placement (both modes): the optional forced AI / anim update.
void after_place(const vise::NativeHandle& ped);

// Every tick with the player ped (skating = runtime active this tick).
void tick(const vise::NativeHandle& ped, bool skating);

// Skating stopped (summary line, state reset).
void on_stop();

}  // namespace secmo
