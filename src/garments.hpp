// vise-skate 2026-12-09 garments: make the shirt, hat and hair follow the skating pose. Evidence and the stage map:
// code/brain/world/skate/notes/2026-12-09-garments.md (PORT.md section 46).
//
// What stays (2026-12-10 review S9 deleted the linked skeletons, the palette / frag sync / capture hooks, the render
// copy fix and the A/B probe; ini garm_link*, garm_pal_*, garm_frag_*, garm_cap_*, garm_clone, garm_probe_*):
// 1. Full-skeleton write for S: pose.cpp ovr_rel (0 game-relative, 1 bind chain) + a coverage line once per ride.
// 2. Simulated layers: the cloth job hook (skeleton.cpp sim_*; ini garm_sim_hook, garm_sim_feed) feeds our pose into the
//    frame the CPU cloth step reads; "cloth job:" line every 5 s while skating.
// 3. garm_diag: the player's skeleton, the watched bones (garm_bones) and any hair-named bones, once per skeleton.
#pragma once

#include <vise.hpp>

#include <string>

namespace garments {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);
// every tick with the player ped (skating = runtime active this tick). Tick only (no natives used).
void tick(bool skating);
void on_stop();
void shutdown();  // plugin unload: cloth job hook out

// menu (atomics only; the tick applies)
void VISE_CALL menu_ovr_bind_toggle(void*, int32_t on);
bool ovr_bind_on();

}  // namespace garments
