// vise-skate 2026-12-09 garments: make the shirt, hat and hair follow the skating pose by writing EVERY bone of the
// player's skeleton(s) ourselves. Evidence and the stage map: code/brain/world/skate/notes/2026-12-09-garments.md
// (PORT.md section 46). NOT run in game.
//
// What the static RE says (details in the note):
// - The CPU skinning matrices of every ped drawable (body, garments, hat) are built by 0x00079D80 -> 0x04E332B0 ->
//   0x04E333F0 from a skeleton object's CURRENT pose buffer: S = entity vt+0xA8 (our hooked S), or, for the render
//   set at render object +0x1D8, the fragment cache's second skeleton (cache+0x110). Bones of parts 1..8 (garments
//   GM_*, the hat band, face rig, shoe kit) come out relative to a reference bone with their part's inverse binds;
//   bones flagged in S's per-bone bitset collapse onto their nearest unflagged ancestor.
// - S itself already gets our pose for all 830 bones (post-writer pass: SetObject for SKEL_/RB_, Follow for every
//   animated descendant), so a garment that still shows the standing torso reads ANOTHER buffer, or S is rewritten
//   between the writer and the render, or the garment is not a bone-skinned drawable at all (GPU cloth / hair sim).
//
// This module (all ini / menu switchable; natives none; engine writes guarded, off on fault):
// 1. Linked skeletons: any skeleton object whose entity matrix pointer equals the player's (S'+8 == S+8), found by
//    the writer hook (every writer call), the render palette hook (every palette build) and a periodic pointer scan
//    from the ped / its fragment instance / fragment cache. Each gets a full-bone plan by id16 (copy object from our
//    post-writer snapshot, or follow) written at its own writer call, right before its palette build, and
//    optionally from the player's post-writer pass. ini garm_link=1, garm_link_apply=1, garm_link_post=0.
// 2. Render palette hook (0x04E332B0, pass-through): at each player palette build, compares the watched bones of S
//    with what our pass wrote (did anything rewrite S before render?); garm_pal_reapply=1 copies our snapshot back into
//    S right there (the last CPU write before skinning). ini garm_pal_hook=1, garm_pal_reapply=0.
// 3. Full-skeleton write for S: pose.cpp ovr_rel (0 game-relative, 1 bind chain) + a coverage line once per ride.
// 4. Per-second diag "[skate] garm:" while skating: per watched bone (PH_Hat, hat band, shirt GM_ bones, head),
//    expected world position (our pass) vs S now vs every linked skeleton; linked candidates / plans; palette stats.
#pragma once

#include <vise.hpp>

#include <string>

namespace garments {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);
// every tick with the player ped (skating = runtime active this tick). Tick only (no natives used).
void tick(bool skating);
void on_stop();
void shutdown();  // plugin unload: palette hook out

// menu (atomics only; the tick applies)
void VISE_CALL menu_link_apply_toggle(void*, int32_t on);
void VISE_CALL menu_link_post_toggle(void*, int32_t on);
void VISE_CALL menu_pal_reapply_toggle(void*, int32_t on);
void VISE_CALL menu_ovr_bind_toggle(void*, int32_t on);
void VISE_CALL menu_frag_reapply_toggle(void*, int32_t on);  // 2026-12-09 frag sync re-apply
bool frag_reapply_on();
void VISE_CALL menu_cap_inject_toggle(void*, int32_t on);  // 2026-12-09 capture hook: inject before the dictionary copy
bool cap_inject_on();
bool link_apply_on();
bool link_post_on();
bool pal_reapply_on();
bool ovr_bind_on();
// 2026-12-09 garments2 (notes/2026-12-09-garments.md section 7): render copy fix + A/B probe
void VISE_CALL menu_clone_toggle(void*, int32_t on);
bool clone_fix_on();
int probe_cycle();  // part off -> 0 .. parts-1 -> all -> off; returns the new part (-1 off, 99 all)
int probe_part();
bool probe_target_copy();
void probe_target_toggle();

}  // namespace garments
