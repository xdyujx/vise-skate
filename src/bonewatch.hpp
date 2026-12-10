// vise-skate 2026-12-09 bone watch: hardware watchpoints (debug registers DR0-DR3 + a vectored exception handler) on
// the player's skeleton, to find which game code writes and reads a garment bone's object record (the shirt and hat
// follow GTA's standing pose while the body follows ours: code/brain/world/skate/notes/2026-12-09-garments.md).
//
// Off until the debug row "A/B: Bone watch (5 s, hardware)" is switched on while skating. Then, for bonewatch_seconds:
//   DR0 write      on bone A's object record translation (bonewatch_bone, default GM_U01_C_Spine3_CF)
//   DR1 read/write on the same 8 bytes (a hit without DR0 = a read)
//   DR2 write      on SKEL_Head's object record translation (the body: compare who writes it)
//   DR3 write      on S+0x00 (the pose buffer pointer: does the buffer swap?)
// A worker thread sets the registers on every thread of the process (one thread suspended at a time, nothing
// allocated while one is suspended; threads that already use debug registers are skipped and counted), sleeps, then
// clears them. The handler only counts instruction addresses (fixed tables, no allocation) and continues. The tick
// logs the table once the worker is done: "[skate] bonewatch:" lines, module + RVA per instruction, counts, threads,
// the last value written. No game memory is written; no natives. NOT run in game.
#pragma once

#include <vise.hpp>

#include <string>

namespace bonewatch {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);
void tick(bool skating);  // tick only
void shutdown();          // plugin unload: clears the registers (if armed) and removes the handler

void VISE_CALL menu_toggle(void*, int32_t on);  // atomic only
// 2026-12-09: the same on the anim output frame's tracks (bonewatch_bone's and SKEL_Spine3's rotation): who reads /
// writes / copies the frame (frame dictionary capture 0x0435EC20, cloth / hair consumers), first-hit registers logged
void VISE_CALL menu_toggle_frame(void*, int32_t on);
bool armed_or_pending();

}  // namespace bonewatch
