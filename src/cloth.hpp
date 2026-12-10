// vise-skate 0.8.8 (2026-12-09): clothes / hat diagnostics and the prop-hide fallback. See
// code/brain/world/skate/PORT.md section 29 and code/brain/character/animation-pipeline.md section 10.
//
// 1. Diag (ini cloth_diag=1): every tick, world distances between a Skate-posed bone and the garment / hat bone that
//    hangs from it, from two stages: the skeleton S (GET_WORLD_POSITION_OF_ENTITY_BONE: S's object records, after our
//    hook) and the drawn skeleton (_GET_LAST_DRAWN_POSITION_OF_ENTITY_BONE: its values are not world coordinates, ~970 m
//    off in 0.8.x logs, but a distance between two of its bones is space-independent). One line per second while
//    skating, one every 10 s while standing (the baseline the skating line compares with), plus the entity velocity
//    the physics reports (GET_ENTITY_VELOCITY) against the measured motion (the ped is frozen and moved by
//    SET_ENTITY_COORDS while skating: a secondary-motion sim that takes its reference velocity from the physics would
//    see 0).
// 2. Prop hide (ini cloth_hide_props=0, menu toggle): while skating, PED::_REQUEST_PED_ALL_PROPS_VISIBILITY(ped, 0)
//    (re-asserted every 2 s); at the stop PED::_RESET_ALL_PED_PROPS_VISIBILITY(ped) (VISE re-deep: restores visibility
//    on up to 6 attached props). Visibility only: no prop is removed, nothing is respawned (CLAUDE.md rules 6-7).
//
// Natives only from the tick. Log prefix "[skate] cloth:".
#pragma once

#include <vise.hpp>

#include <string>

namespace cloth {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// Menu toggle "Hide hat / props while skating": atomics only; the tick applies it.
void VISE_CALL menu_toggle(void* user, int32_t enabled);
bool hide_enabled();

// Every tick with the player ped (skating = runtime active and the pose is published).
void tick(const vise::NativeHandle& ped, bool skating);

// Skating stopped: restores prop visibility if we hid it.
void on_stop(const vise::NativeHandle& ped);

}  // namespace cloth
