// vise-skate: GTA-side reactions to Skate contacts (2026-12-09 reactions, 0.9.0-exp). See
// code/brain/world/skate/PORT.md section 32 and code/brain/world/skate/notes/2026-12-09-hit-reactions-bail-handoff.md.
//
// A. Peds the runtime reports as hit (sv_get_dynamic_hits, via world_dynamic.cpp) are put in GTA ragdoll
//    (PED::_REQUEST_RAGDOLL_FOR_PED, the 1.0.2.1 replacement of SET_PED_TO_RAGDOLL) and, once IS_PED_RAGDOLL is true,
//    pushed along the skater's velocity (SET_ENTITY_VELOCITY by default, APPLY_FORCE_TO_ENTITY optional), scaled by the
//    hit speed. Skipped: the player, peds in vehicles, dead / dying peds, mission entities (ini), hits below
//    react_min_speed; a per-ped cooldown keeps one contact from firing every tick.
// B. Vehicles (and props) get the impulse Skate's solve applied to them (sv_get_dynamic_impulses, N s, GTA world),
//    summed per entity per tick and applied unchanged with APPLY_FORCE_TO_ENTITY (type 3 = external impulse, not
//    mass-scaled):
//    world_dynamic.cpp through apply_world_impulse below. Only the Hulk debug toggle keeps a car path in here.
// Also the shared ragdoll / velocity helpers the bail handoff (plugin_entry.cpp) uses. Natives only from the tick.
//
// 2026-12-09 nativebump (code/brain/world/skate/notes/2026-12-09-native-bump.md): ped contacts are scaled by the
// skater's speed into GTA's own reactions (ini react_bump=1):
//   bump    (react_bump_min_speed .. react_bump_max_speed m/s): _REQUEST_PED_FLINCH_AT_ENTITY at the player, ambient
//           speech "BUMP" (PLAY_PED_AMBIENT_SPEECH_NATIVE, the context GTA's bump lines use) and TASK_REACT
//           (ped, player, "default_angry"): turn, look, gesture; per-ped react_bump_cooldown_ms.
//   stumble (.. react_stumble_max_speed): a short "script" ragdoll (trip_default, as the scripts' car-bump reaction in
//           carcrash.cs) with a small push + "GENERIC_SHOCKED_HIGH"; after the get-up TASK_REACT + "GENERIC_CURSE_HIGH".
//   push    (faster): the 0.9.0 ragdoll + velocity push above (+ the same get-up reaction, react_getup_react).
// Hulk (debug, pad card Debug > "Hulk", ini react_hulk): every vehicle contact flings the car away
// (APPLY_FORCE_TO_ENTITY, react_hulk_car_ns), the GTA bail handoff is skipped, and SKATEV_HULK=1 is set in the process
// environment for the runtime (overlay patch 0053: host-body contacts never reach the wipeout decision).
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

namespace react {

constexpr uint32_t kKindVehicle = 0, kKindPed = 1;  // SK8V tag kinds (world_dynamic.cpp)

// RagdollParams type hashes (JOAAT32 at +0x00; VISE re-deep ped-flags-anims-tasks + the scripts' literals)
constexpr uint32_t kRagdollScript = 0xE7A8CDF1u;  // "script"
constexpr uint32_t kRagdollRelax = 0x4349E22Bu;   // "relax"

// Plugin entry (no natives): ini keys react_*.
void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// Menu toggle "Hit reactions: peds + cars" (atomic only).
void VISE_CALL menu_toggle(void* user, int32_t enabled);
bool peds_on();  // toggle && ini react_peds
bool cars_on();  // toggle && ini react_cars
bool configured();

// 2026-12-09 nativebump: Hulk debug toggle (atomic + process env SKATEV_HULK; safe from any thread, no natives).
void set_hulk(bool on);
bool hulk_on();
void VISE_CALL menu_hulk_toggle(void* user, int32_t enabled);

// Each tick from plugin_entry: the skater's velocity (SvOutput::velocity, GTA world m/s) and whether it is riding.
// 2026-12-09 nativebump2: + the skater position (GTA world; the bump tier's proximity check).
void set_skater(const SvVec3& velocity, const SvVec3& position, bool riding);

// From world_dynamic.cpp's tick (script thread). `h` = the tracked entity, `id` = its 28-bit tag id.
void on_hit(uint32_t kind, const vise::NativeHandle& h, uint32_t id, const SvDynamicHit& hit, ULONGLONG now);
void on_impulse(uint32_t kind, const vise::NativeHandle& h, uint32_t id, const SvDynamicImpulse& imp, ULONGLONG now);

// Every tick (script thread): pending ped pushes (wait for the ragdoll), car impulse flushes, readbacks, the
// per-second summary.
void tick(ULONGLONG now);

// ---- shared helpers (tick only) ----
// APPLY_FORCE_TO_ENTITY(h, type 3 external impulse, j, offset, ...): j in world axes (N s), offset from the entity origin
// in world axes (contact point - origin), not scaled by mass. GTA wakes, uproots or holds the entity as a collision would
// (reactions.cpp kApplyTypeExternalImpulse). False = the call itself failed.
bool apply_world_impulse(const vise::NativeHandle& h, const vise::Vec3& j, const vise::Vec3& offset, bool audio);
uint32_t ragdoll_type(const std::string& name);  // "relax" / "script" / 0x... -> hash (default relax)
const char* ragdoll_type_name(uint32_t hash);
// _REQUEST_RAGDOLL_FOR_PED(ped, &params): params = 128-byte RagdollParams (+0 type, +4 min ms, +8 max ms, +0xC
// script mode: 0xAEF795DB for "script" as the scripts pass it, else 0). `ret` = the native's BOOL. False = the call
// itself failed (invoke_native status).
bool request_ragdoll(const vise::NativeHandle& ped, uint32_t type, int32_t min_ms, int32_t max_ms, bool& ret);
bool is_ragdoll(const vise::NativeHandle& ped);
bool getting_up(const vise::NativeHandle& ped);
bool set_velocity(const vise::NativeHandle& h, const vise::Vec3& v);
vise::Vec3 velocity(const vise::NativeHandle& h);  // GET_ENTITY_VELOCITY(h, -1); NaN on failure
float speed(const vise::NativeHandle& h);          // GET_ENTITY_SPEED; NaN on failure

}  // namespace react
