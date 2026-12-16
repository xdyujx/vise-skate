// vise-skate: cars and peds as solid bodies. See world_dynamic.hpp and code/brain/world/skate/PORT.md section 12.
//
// Natives and evidence (2026-12-08; [vise-doc] = code/VISE/docs natives-verified / re-shards rows, [static] = the
// game's decompiled scripts, [game] = seen working in our own plugins):
//   GET_PED_NEARBY_VEHICLES 0x05DEF27D30079634: h ped, ptr out -> ; GET_PED_NEARBY_PEDS 0x8173B594DC070A03: h ped,
//     ptr out, i32 ignoreType (-1) -> . Both write a GC-managed script array pointer into *out: header q[2] = count,
//     16-byte handles from +0x28 [vise-doc: re-deep "allocate RAGE 9 GC-managed script arrays ... store the pointer
//     into *(scrArray**)outArg"; vise-menu scarlett_runtime.cpp scan_managed_entity_array; scripts iterate
//     `local.Length` / `foreach`]. Read here with SEH-guarded copies.
//   GET_ENTITY_COORDS 0x6C660BB25792A0F9 (h, b -> v3), GET_ENTITY_HEADING 0x91D0AAF83DCF226A (h -> f32 radians),
//     DOES_ENTITY_EXIST, IS_PED_IN_ANY_VEHICLE (h,b,b,b), IS_PED_DEAD_OR_DYING (h,b): PORT.md section 3.
//   GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS 0x4F1ED7B7E7660CD7: h, v3 -> v3 [game: board.cpp deck-up readback err 0.0
//     deg]. Axes = offset(unit) - offset(0): model-to-world columns with scale (GET_ENTITY_MATRIX is not in 1.0.2.1's
//     native table).
//   GET_ENTITY_MODEL 0x6DEF2C9A2589560C: h -> u64 model key [game: skeleton probe].
//   GET_MODEL_DIMENSIONS 0x2FAB58182347222A: u64 model, ptr min, ptr max -> [vise-doc: "u64,u64,u64", p0 a full
//     64-bit key]. Outs 16-byte aligned (vmovaps safety, as the other vector outs).
//   GET_ENTITY_VELOCITY 0x27306B56B7FA2D4E: h, i32 -1 (root) -> v3 [vise-doc: "MUST pass -1 for root velocity"].
//   GET_ENTITY_ROTATION_VELOCITY 0x9749C5EA51F1FB46: h -> v3 [vise-doc, model-listed; units/space unverified: sent
//     only with dyn_angular=1, logged raw].
//   GET_ENTITY_BONE_INDEX_BY_NAME 0x3893EDB145357016: h, i32 joaat(bone name) -> i32 [vise-doc "h,i32->i32";
//     static: scripts pass hashes, e.g. 0xD418625E = joaat("chassis") on vehicles]. bumper_r = 0x8D48FD33 (not
//     used by the scripts: existence unverified).
//   GET_WORLD_POSITION_OF_ENTITY_BONE 0xCB97E35A7D305AF1: h, i32 index -> v3 [game: skeleton probe].
//   2026-12-09 dynbounds (ped parts, ped_shapes_core.hpp): GET_PED_BONE_INDEX 0x41A551CEC0BD72F7 (h, i32 id16 -> i32
//     index) and GET_PED_BONE_COORDS 0xBF1794B1E83F8039 (h, i32 id16, v3 offset -> v3) [game: board.cpp hand bone and
//     the skeleton probe on the player; NPCs: first use here]. sv_set_ped_parts (SK8V ABI 8, SvPedPart 108 bytes):
//     optional export, looked up next to sv_set_dynamic_bodies.
//   IS_VEHICLE_SEAT_FREE 0x355B131B1FAD3E4E: h vehicle, i32 seat -> b [vise-doc natives-verified "h,i32->b", seat -1 =
//     the driver, as in GTA V]. A vehicle whose driver seat is taken is sent SV_BODY_DRIVEN.

#include "world_dynamic.hpp"

#include "reactions.hpp"  // 2026-12-09 reactions: hits / impulses -> ped ragdoll, car pushes
#include "entity_bounds.hpp"  // 2026-12-09 entity bounds: exact templates, props, entity rails
#include "ramps.hpp"          // 2026-12-09 forge: placed pieces are static triangles already (skip them here)
#include "world_rails.hpp"    // 2026-12-09 entity bounds: rails::set_entity_rails
#include "object_rails.hpp"   // 2026-12-09 rail-editor: user rails may replace a model's auto lips
#include "ped_shapes_core.hpp"  // 2026-12-09 dynbounds: ped body parts (capsules / rounded boxes) for sv_set_ped_parts
#include "mover_core.hpp"       // 2026-12-10 (user): mover / fixed tiers, pose deltas, derived turn speed
#include "bridge_sites_core.hpp"  // 2026-12-14 (owner): bridges as world collision with a cached pose
#include "board.hpp"            // 2026-12-11 live prop shapes: board::game_image (build-checked image base)
#include "stats.hpp"            // 2026-12-11 live stats
#include "prop_gate.hpp"        // 2026-12-11 bnd_props_all: load gate (near ring + velocity cone)
#include "prop_state_core.hpp"  // body flags from the game's mass / held state
#include "impulse_core.hpp"      // the runtime's impulses summed per entity

#include <skatev_runtime.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dynamic {
namespace {

// interaction reach (send loop): base reach, look-ahead time, how fast it shrinks, hysteresis
constexpr float kReachR0 = 6.0f;
constexpr float kReachH = 1.0f;
constexpr float kReachDecay = 2.0f;  // m/s
constexpr float kReachKeepM = 5.0f;
// A push at least this hard (N s) plays GTA's own impact sound. The value is the plugin's car-push threshold, kept
// since the first import (also bail_vehicle_min_ns's default); no derivation is recorded for it.
constexpr float kAudibleImpulseNs = 150.0f;

namespace nh {
constexpr uint64_t GET_PED_NEARBY_VEHICLES = 0x05DEF27D30079634ull;
constexpr uint64_t GET_PED_NEARBY_PEDS = 0x8173B594DC070A03ull;
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;
constexpr uint64_t GET_ENTITY_HEADING = 0x91D0AAF83DCF226Aull;
constexpr uint64_t GET_OFFSET_IN_WORLD = 0x4F1ED7B7E7660CD7ull;
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;
constexpr uint64_t GET_MODEL_DIMENSIONS = 0x2FAB58182347222Aull;
constexpr uint64_t GET_ENTITY_VELOCITY = 0x27306B56B7FA2D4Eull;
constexpr uint64_t GET_ENTITY_ROTATION_VELOCITY = 0x9749C5EA51F1FB46ull;
constexpr uint64_t GET_ENTITY_BONE_INDEX_BY_NAME = 0x3893EDB145357016ull;
constexpr uint64_t GET_WORLD_POSITION_OF_ENTITY_BONE = 0xCB97E35A7D305AF1ull;
// 2026-12-11 hinge movers: h, i32 bone index -> v3 world rotation (order 2, radians) [game: Luau drawbridge probe run 3]
constexpr uint64_t GET_WORLD_ROTATION_OF_ENTITY_BONE = 0x8D09B8C0C54C5889ull;
constexpr uint64_t IS_PED_IN_ANY_VEHICLE = 0xE2DA35F466854298ull;
constexpr uint64_t IS_PED_DEAD_OR_DYING = 0x7736AFC7CCE82124ull;
constexpr uint64_t GET_PED_BONE_INDEX = 0x41A551CEC0BD72F7ull;   // 2026-12-09 dynbounds
constexpr uint64_t GET_PED_BONE_COORDS = 0xBF1794B1E83F8039ull;  // 2026-12-09 dynbounds
// 2026-12-09 keep cars: nearby cars held as mission entities (the game's cleanup never removes those)
constexpr uint64_t SET_ENTITY_AS_MISSION_ENTITY = 0xF7D1A79123E63D77ull;      // h, b, b [vise-doc]
constexpr uint64_t IS_ENTITY_A_MISSION_ENTITY = 0xB24B442EEC7E6F09ull;        // h -> b (reactions.cpp)
// 2026-12-11 bnd_props_all exclusions (natives.1.0.2.1.json; the story scripts call both with one entity, return bool)
constexpr uint64_t IS_ENTITY_ATTACHED = 0x40A63F48119529C5ull;              // h -> b
constexpr uint64_t GET_ENTITY_COLLISION_DISABLED = 0xF0BA562555D0522Cull;   // h -> b
constexpr uint64_t SET_VEHICLE_AS_NO_LONGER_NEEDED = 0xBE729DC69D64058Bull;   // ptr to 16-aligned handle [verified doc]
constexpr uint64_t SET_PED_AS_NO_LONGER_NEEDED = 0xC9AB631CDA6A22BDull;       // ptr to handle [guess: next to the vehicle one]
// the game's mass and held state (VISE native hashes; all handle -> value)
constexpr uint64_t GET_ENTITY_MASS = 0xA558E927B96DD88Cull;          // h -> f32 kg
constexpr uint64_t IS_ENTITY_STATIC = 0x5F09479E79B97520ull;         // h -> b
constexpr uint64_t IS_ENTITY_FROZEN = 0xA848BFF0F7C2B682ull;         // h -> b
constexpr uint64_t DOES_ENTITY_HAVE_PHYSICS = 0x4D5F4AE35AED4C0Eull;  // h -> b
constexpr uint64_t IS_VEHICLE_SEAT_FREE = 0x355B131B1FAD3E4Eull;      // h vehicle, i32 seat -> b
}  // namespace nh

constexpr int32_t kBumperR = static_cast<int32_t>(0x8D48FD33u);  // joaat("bumper_r")
constexpr uint32_t kKindVehicle = 0, kKindPed = 1;                // SK8V tag kinds (bits 28..30)
constexpr uint32_t kKindObject = 2;  // 2026-12-09 entity bounds: props from the object scan (runtime kind 2 = object)

struct alignas(16) Out16 {
    float v[4];
};

struct Cfg {
    bool on = true;
    float radius = 40.0f;
    int max_bodies = 32;
    int scan_ms = 250;
    float ped_half = 0.3f;
    bool angular = false;
    bool skitch = true;
    float vanish_near = 10.0f;
    // 0.6.0 (2026-12-08): fast list refresh near movement, lookahead, widening
    int scan_fast_ms = 100;      // list re-read interval while the skater or a nearby car moves fast
    float fast_speed = 4.0f;     // m/s: "fast"
    float lookahead_s = 0.06f;   // bodies are sent where they will be this far ahead (runtime latency)
    float widen_s = 0.05f;       // box grown along its motion by speed * this (each end), capped
    float widen_max = 1.0f;
    // 2026-12-09 dynbounds: peds as body parts (sv_set_ped_parts) instead of boxes
    bool ped_parts = true;        // dyn_ped_parts
    int ped_bones_max = 8;        // dyn_ped_bones_max: nearest peds posed from their bones each tick
    float ped_bones_radius = 15;  // dyn_ped_bones_radius (m)
    float ped_radius = 0.25f;     // dyn_ped_radius: the column capsule of the other peds
    float ped_part_scale = 1.0f;  // dyn_ped_part_scale: body part radii / half widths times this
    float ped_mass = 75.0f;       // dyn_ped_mass (kg), split over the parts
    bool ped_box_too = false;     // dyn_ped_box_too: also send the solid box (2026-12-09: parts alone do not stop the skater)
    // 2026-12-09 keep cars: cars within keep_radius are claimed as mission entities, released past 2x keep_radius
    bool keep_cars = true;      // dyn_keep_cars
    bool log_verbose = false;   // log_verbose (2026-12-10 review S10): the "1 s" blocks
    bool keep_peds = true;      // dyn_keep_peds (2026-12-09: NPCs vanished too)
    float keep_radius = 15.0f;  // dyn_keep_cars_radius (m)
    // dynobj: stable prop identity (notes/2026-12-09-dynamic-objects.md)
    int obj_miss_scans = 3;        // dyn_obj_miss_scans: full scans in a row without the object before it is dropped
    float obj_match_m = 0.75f;     // dyn_obj_match_m: a scanned object within this of a tracked one (same model) is it
    float obj_keep_margin = 5.0f;  // dyn_obj_keep_margin: dropped past bnd_props_radius + this
    int follow_scan_ms = 100;      // dyn_obj_follow_scan_ms: focused-scan radius of the mover re-find (obj_follow)
    int tri_budget_props = 6000;   // 2026-12-09 dynobj2: bnd_tri_budget_props (props' own template triangle budget)
    // tiered pose reads (movers fast while moving, fixed read once)
    int mover_ms = 100;            // dyn_mover_ms: mover re-read while it moved in the last dyn_mover_idle_ms
    int mover_idle_ms = 3000;      // dyn_mover_idle_ms
    int mover_max_per_tick = 8;    // dyn_mover_max_per_tick: mover re-finds per tick
    int tri_budget_movers = 64000; // bnd_tri_budget_movers: movers' own template triangle budget
    int mover_static_ms = 3000;    // 2026-12-11 dyn_mover_static_ms: a mover still this long goes static (0 never)
};

struct Track {
    uint32_t id = 0;
    uint32_t kind = 0;
    vise::NativeHandle h{};
    uint64_t model = 0;
    int32_t bone = -2;  // -2 not asked yet, -1 none
    vise::Vec3 pos{};
    float dist = 1e9f;
    ULONGLONG listed = 0, last_hit = 0, last_hit_log = 0, near_since = 0;
    ULONGLONG first_listed = 0, last_sent = 0;  // 0.6.0
    uint32_t sent = 0;                          // 0.6.0: times this entity was in a sv_set_dynamic_bodies call
    float speed = 0;                            // 0.6.0: last |velocity|
    uint32_t hits = 0;
    // 2026-12-09 entity bounds
    bool exact = false;           // sent with its exact template this tick
    ULONGLONG still_since = 0;    // speed below bnd_rails_still_speed since (0 = moving)
    float ax[3][3] = {};          // model axes with scale (right, forward, up) and origin of the last make_body
    vise::Vec3 origin{};
    bool axes_ok = false;
    vise::Vec3 vel{};  // 2026-12-09 vehicle-ragdoll: last GET_ENTITY_VELOCITY (for the bail's vehicle-contact test)
    uint8_t ped_shape = 0;  // 2026-12-09 dynbounds: last send 0 box, 1 body parts, 2 column
    int ped_reject = 0;     // 2026-12-09 dynbounds: last pedshape::Reject of its bones
    uint8_t keep = 0;       // 2026-12-09 keep cars: 0 not asked, 1 claimed by us, 2 already a mission entity (left alone)
    // 2026-12-09 dynobj: props keyed by identity (map key {0, kObjKey | seq}), handle refreshed by scans
    bool obj = false;
    std::pair<uint64_t, uint64_t> key{};  // 2026-12-09 dynobj2: its map key (sent_keys must name it, not the handle)
    bool live = false;            // the handle names it this tick (fresh from a scan, or handle_resolves)
    bool stale = false;           // the handle stopped resolving: no natives on it until a scan refreshes it
    ULONGLONG scanned = 0;        // tick time of the scan that gave the current handle
    uint64_t scanned_tick = 0;    // dynamic tick (State::dyn_ticks) of that scan
    uint64_t resolved_tick = 0;   // dynamic tick handle_resolves last proved the handle and read `pos` with it
    uint64_t pushed_tick = 0;     // dynamic tick of the last impulse applied to it
    uint8_t miss = 0;             // full scans in a row that should have seen it
    bool marked = false;          // a user-marked model
    vise::Vec3 spawn{};           // where it stood when first seen
    SvDynamicBody body{};         // last body built from a live pose (re-sent while the handle is stale)
    bool have_body = false;
    bool present = false;         // in the last send
    ULONGLONG sent_tick = 0;      // `now` of the last send it was in
    mover::Pose sent_pose;        // its body's pose in that send (position with the lookahead, axes as sent)
    ULONGLONG posed_tick = 0;     // `now` of the last pose read (sent or not: lips and still-since use it)
    // interaction reach: approach speed toward the skater from the distance change between frames (velocity
    // is only read for bodies), and whether it was in reach last send (hysteresis)
    float reach_dist = NAN;
    ULONGLONG reach_t = 0;
    float closing = 0;
    bool in_reach = false;
    const char* why_absent = "";  // reason of the last absent tick
    uint32_t ticks_present = 0, ticks_absent = 0, drops = 0, returns = 0;
    ULONGLONG next_drop_log = 0;
    // The readback after an impulse applied to a prop not held (sampled for kSampleMs),
    // and the sticky "GTA holds this prop" verdict (the impulse implied a visible velocity change and GTA did not move
    // it). The verdict belongs to one model + own-shape key: a change of either resets it.
    bool rb_active = false;       // sampling after an applied impulse (until rb_end), then the verdict
    ULONGLONG rb_end = 0, rb_follow_until = 0, rb_follow_cap = 0;  // sample window end; follow a moving prop until / at most
    vise::Vec3 rb_pos{};          // where it stood when the impulse was applied
    impulse::Apply rb_apply{};    // the impulse applied
    float rb_mass = 0;            // the mass (kg) it is judged against
    impulse::Observed rb_obs{};
    bool held_gta = false;
    vise::Vec3 held_pos{};        // where it stood when judged held: a scan that finds it elsewhere frees it
    uint64_t held_model = 0;
    uint32_t held_inst = 0;
    ULONGLONG next_follow = 0;    // next focused re-find while following a moving prop
    ULONGLONG next_imp_log = 0;   // log_verbose: one impulse line per entity per second
    // 2026-12-10 (user): pose tier (mover_core.hpp), mover motion (reference pose, derived velocity, move log)
    uint8_t tier = mover::kProp;
    ULONGLONG next_pose = 0, moved_at = 0, ref_t = 0, move_start = 0, next_move_log = 0;
    mover::Pose ref, start;
    bool have_ref = false, moving = false;
    float vlin[3] = {}, vang[3] = {};
    // 2026-12-11 (user): hinge-following movers: hinge bone (-1 none yet; bones scanned at most once a second), its
    // angle from the entity (deg), tip bone (farthest, > 5 m) local to the hinge frame and its read-back drift (m)
    int8_t hinge = -1, tip = -1;
    ULONGLONG next_bone_scan = 0;
    float hinge_deg = 0, tip_local[3] = {}, tip_drift = 0;
    // 2026-12-11 (user): own shape key of a damaged fragment (0: the model's), last logged parts word
    uint32_t inst_key = 0, inst_parts = 0;
    bool budget_warned = false;  // 2026-12-11: a mover sent as its box over bnd_tri_budget_movers (WARN once)
    // 2026-12-11 (user, bridge-static): in the static host world since promoted_at, at the pose (sax, sorg) of then
    bool promoted = false;
    const char* static_no = nullptr;  // why it stays dynamic, last logged
    ULONGLONG promoted_at = 0;
    uint32_t static_gen = 0;  // the host push that first carried this promotion's static copy (0: not sent yet)
    float sax[3][3] = {};
    vise::Vec3 sorg{};
    std::vector<SvHostTri> scopy;  // the static copy the runtime built from its installed model at promotion
    bool extra = false;          // 2026-12-11 bnd_props_all: loaded by the gate only (dropped when it leaves it)
    bool ledgered = false;       // 2026-12-11: counted once in the unknown-shape ledger
    int site = -1;               // 2026-12-14 bridge sites: index in State::sites (-1: not a site)
    // the game's mass (read once per handle; again on a model or own-shape-key change)
    // and held state (static / frozen / mission, re-read on a cadence, not every frame)
    float mass_kg = -1;          // -1 not read yet
    uint64_t mass_model = 0, mass_h_lo = 0, mass_h_hi = 0;
    uint32_t mass_parts = 0;     // broken children (low 16 bits of inst_parts) when the mass was read
    uint32_t mass_inst = 0;      // inst_key when the mass was read
    bool f_static = false, f_frozen = false, f_mission = false;
    bool f_driven = false;  // a vehicle whose driver seat is taken
    ULONGLONG facts_t = 0;       // tick of the last facts read (0 never)
};

struct Dims {
    bool ok = false;
    float lo[3] = {}, hi[3] = {};
};

struct Sec {
    uint32_t scans = 0, listed_veh = 0, listed_ped = 0, list_fail = 0;
    uint32_t sends = 0, accepted_calls = 0, rejected_calls = 0, bodies_sum = 0, bodies_max = 0, veh_sum = 0,
             ped_sum = 0;
    uint32_t skipped_in_vehicle = 0, skipped_dead = 0, skipped_bad = 0;
    uint32_t hit_records = 0, impulses = 0, vanished = 0, dropped = 0;
    uint32_t fast_scans = 0, first_sent = 0, first_delay_ms_max = 0;  // 0.6.0
    uint32_t out_of_reach_sum = 0;  // tracked and posed, not sent (interaction reach)
    float reach_sum = 0;
    uint32_t exact_sum = 0, exact_tris_sum = 0, over_budget = 0, objects_listed = 0, obj_sum = 0;  // 2026-12-09 entity bounds
    // 2026-12-09 dynbounds: peds sent as body parts / columns / boxes (summed per tick), bone sets refused by reason,
    // models without the bones, parts summed, sv_set_ped_parts calls accepted / rejected, bone read time
    uint32_t ped_body_sum = 0, ped_col_sum = 0, ped_box_sum = 0, bone_rejects[5] = {}, no_bones = 0, parts_sum = 0,
             parts_calls = 0, parts_rejected = 0;
    double bones_us_sum = 0, bones_us_max = 0;
    double us_sum = 0, us_max = 0;
    uint32_t ticks = 0;
    // dynobj: prop identity / presence (the flicker proof)
    uint32_t o_scans = 0, o_scan_fail = 0, o_found = 0, o_by_handle = 0, o_by_place = 0, o_new = 0, o_capped = 0;
    uint32_t o_missed = 0, o_drop_miss = 0, o_drop_range = 0, o_stale_ticks = 0, o_live_ticks = 0, o_reused = 0;
    uint32_t o_sent_sum = 0, o_p2a = 0, o_a2p = 0, o_follow_scans = 0;
    uint32_t imp_applied = 0, imp_held = 0, imp_skipped = 0, imp_rb_skipped = 0;  // impulses applied / of them to a prop held so far / no live handle / readbacks without a reading
    uint32_t o_evicted = 0, o_over_budget = 0;  // 2026-12-09 dynobj2
    uint32_t m_reads = 0, m_lost = 0, f_reused = 0, r_reused = 0, r_woke = 0, o_near_added = 0;  // movers / fixed
    // 2026-12-14: full scans at the native's 256 cap (last where), bridge site scans and what they found
    uint32_t o_scan_capped = 0, site_scans = 0, site_found = 0;
    vise::Vec3 capped_at{NAN, NAN, NAN};
    // 2026-12-11 bnd_props_all: candidates scanned, refused by the cover filter, loaded / dropped by the gate, bodies
    // and triangles sent (summed per tick), scan_props time
    uint32_t pa_seen = 0, pa_refused = 0, pa_new = 0, pa_dropped = 0, pa_sent_sum = 0, pa_tris_sum = 0, pa_excluded = 0;
    double pa_scan_us = 0;
};

// 2026-12-09 vehicle-ragdoll: vehicle-contact ring size (a hit + an impulse per tick on a roof fills ~2 s)
constexpr uint32_t kVehRing = 256;

using SetBodiesFn = SvSetDynamicBodiesFn;
using GetHitsFn = SvGetDynamicHitsFn;
using GetImpulsesFn = SvGetDynamicImpulsesFn;
using SetPartsFn = SvSetPedPartsFn;  // 2026-12-09 dynbounds

struct State {
    const vise_host_api_v1* host = nullptr;
    uint64_t dyn_ticks = 0;  // dynamic::tick calls: the prop handles' freshness
    Cfg cfg;
    std::atomic<bool> toggle{true};
    HMODULE bound = nullptr;
    SetBodiesFn set_bodies = nullptr;
    SvNotePropEntityFn note_prop = nullptr;  // live prop shapes (null: an older runtime)
    SvNotePropInstanceFn note_inst = nullptr;  // 2026-12-11 damaged fragments' own shapes (null: older runtime)
    SvPropTrianglesFn prop_tris = nullptr;     // the prop caches' count per model (budgets)
    const void* rt = nullptr;                  // this tick's runtime (cached_tris)
    bool props_off = false;                  // 2026-12-11: ResolveEntity failed its checks / faulted, or runtime off
    int notes_left = 0;                      // 2026-12-11: notes per object scan
    std::unordered_map<uint64_t, int32_t> mem;  // per model: propstate::live_shape_state
    // 2026-12-11 bridge-static: promoted set of the last push the runtime took, next "movers" push retry, and the
    // installed area's host generation (null: older runtime or faulted, movers stay dynamic)
    uint64_t sent_sig = 0;
    ULONGLONG static_ask_at = 0;
    SvInstalledHostGenerationFn installed_gen = nullptr;
    SvGetStaticCopyFn static_copy = nullptr;  // the runtime's copy of a still mover (null: movers stay dynamic)
    GetHitsFn get_hits = nullptr;
    GetImpulsesFn get_impulses = nullptr;
    std::map<std::pair<uint64_t, uint64_t>, Track> tracks;
    std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> by_id;
    std::unordered_map<uint64_t, Dims> dims;
    uint32_t next_id = 1;
    ULONGLONG next_scan = 0, next_log = 0;
    bool sent_nonzero = false;
    bool was_active = false;
    Sec sec;
    uint64_t total_sends = 0, total_hits = 0, total_impulses = 0, total_vanished = 0;
    uint32_t last_sent = 0, last_ret = 0;
    LARGE_INTEGER freq{};
    std::vector<SvDynamicBody> bodies;
    // 2026-12-09 entity bounds
    std::vector<std::pair<uint64_t, uint64_t>> sent_keys;  // track key per entry of `bodies`
    ULONGLONG next_obj_scan = 0, next_rails = 0;
    // 2026-12-14 (owner) bridge sites: bridges.tsv + bridge_poses.tsv (bounds cache), on radius = wcache_radius
    std::vector<bsite::Site> sites;
    float site_on = 96.0f;
    // the prop scan in progress (begun and finished in one tick: an itemset must not outlive it); what the whole scan
    // matched so far, its per-pool counts and engine-resolve budget, where it was centred
    ebounds::ScanJob scan_job;
    std::vector<const Track*> scan_taken;
    int scan_counts[2] = {0, 0};
    int scan_cover_budget = 0;
    uint64_t rails_hash = 0;
    bool rails_sent = false;
    size_t rails_count = 0;
    // lips by world pose, not by track. Key: the entity's model + its pose (10 cm / ~1 degree), so a prop that drops
    // out of tracking and is found again under a new track id gives the same rail keys (by track, 40 of 144 lips came
    // back under 2-3 ids in one ride, each a runtime rebuild).
    struct LipSpot {
        uint64_t model = 0;
        vise::Vec3 origin{};
        std::vector<rails::EntityRail> rails;
        ULONGLONG confirmed = 0;
        bool emitted = false;  // published last update (keeps it out to kLipKeepM past bnd_rails_radius)
    };
    std::unordered_map<uint64_t, LipSpot> lips;
    std::unordered_map<uint64_t, std::vector<uint64_t>> lips_by_model;  // spot ids per model (rebuilt each update)
    uint32_t lips_added = 0, lips_moved = 0, lips_gone = 0, lips_capped = 0;
    // 2026-12-09 vehicle-ragdoll: vehicle contacts ring (bail handoff), skater velocity this / previous tick
    VehContact veh_ring[kVehRing] = {};
    uint32_t veh_next = 0, veh_count = 0;
    SvVec3 sk_vel{NAN, NAN, NAN}, sk_vel_prev{NAN, NAN, NAN};
    float reach = 0;          // interaction reach (m), see the send loop
    ULONGLONG reach_t = 0;
    // 2026-12-11 bnd_props_all: per model archetype type flags (once an instance answered), models logged at first
    // load, unknown-shape ledger (plugins\skate\unknown-shapes.tsv, one row per model, rewritten every 30 s if changed)
    std::unordered_map<uint64_t, uint32_t> pa_flags;
    std::unordered_map<uint64_t, int8_t> pa_verdict;  // extra_verdict's settled answer (0 / 1) per model
    std::unordered_set<uint64_t> pa_logged;
    struct Unknown {
        std::string name, first;
        float pos[3] = {}, dims[3] = {};
        bool inst = false;
        uint32_t flags = 0, count = 0;
    };
    std::map<uint64_t, Unknown> ledger;
    std::wstring ledger_path;
    bool ledger_dirty = false;
    ULONGLONG ledger_next = 0;
    // 2026-12-09 dynbounds: ped parts
    SetPartsFn set_parts = nullptr;
    std::atomic<bool> parts_toggle{true};
    std::vector<SvPedPart> parts;                 // sent last (also drawn by ped_part_lines)
    bool parts_nonzero = false;
    bool parts_off = false;                       // switched off for the session (runtime refused 3 calls in a row)
    int parts_rejects_row = 0;
    uint32_t parts_last_sent = 0, parts_last_ret = 0;
    uint64_t parts_total_calls = 0;
    std::set<std::pair<uint64_t, uint8_t>> facts_logged;  // (model, static, frozen) combinations already logged
    std::unordered_map<uint64_t, bool> bones_ok;  // ped model -> every body bone key resolves (GET_PED_BONE_INDEX)
    // 2026-12-09 dynobj
    uint64_t obj_seq = 0;
    uint64_t total_p2a = 0, total_a2p = 0;
};
constexpr uint64_t kObjKey = 0x0B1E000000000000ull;  // 2026-12-09 dynobj: map key hi of identity-keyed props (lo = 0)

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[900];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] dynamic: ") + buf);
}
#define DLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define DLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

std::wstring wide(const char* s) {
    std::wstring w;
    for (; *s; ++s) w.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*s)));
    return w;
}
double ini_num(const std::wstring& path, const char* key, double def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", wide(key).c_str(), L"", buf, 64, path.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double v = std::wcstod(buf, &end);
    return end == buf ? def : v;
}

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            DLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        }
        return false;
    }
    return true;
}

bool ent_bool(uint64_t hash, const vise::NativeHandle& h, const char* what) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(hash, c, what) && c.return_bool(0);
}

// 2026-12-09 keep cars. Parked cars the skater touched kept vanishing (vise.log 12:19 / 12:24: 6-9 per session, 15-90
// ms after contact, mostly with no push from us; the placement warp flag only made it rarer). Whatever game system
// removes them (population / unstick cleanup), it never removes mission entities: a car near the skater is claimed
// with SET_ENTITY_AS_MISSION_ENTITY(car, 1, 1) and handed back with SET_VEHICLE_AS_NO_LONGER_NEEDED once far. Cars
// that already are mission entities (story scripts) are left alone. NOT run in game.
struct KeepStats {
    uint32_t claimed = 0, claim_failed = 0, released = 0, foreign = 0, held = 0;
    uint64_t total_claimed = 0, total_released = 0;
} g_keep;

uint32_t held_now() {
    uint32_t n = 0;
    for (const auto& kv : S().tracks) n += kv.second.keep == 1;
    return n;
}

void keep_release(Track& t) {
    if (t.keep != 1) return;
    t.keep = 0;
    alignas(16) vise::NativeHandle a = t.h;  // the native reads (and may zero) the handle at the pointer
    vise::NativeCall c;
    c.push_u64(reinterpret_cast<uint64_t>(&a));
    if (t.kind == kKindPed) nat(nh::SET_PED_AS_NO_LONGER_NEEDED, c, "SET_PED_AS_NO_LONGER_NEEDED");
    else nat(nh::SET_VEHICLE_AS_NO_LONGER_NEEDED, c, "SET_VEHICLE_AS_NO_LONGER_NEEDED");
    ++g_keep.released;
    ++g_keep.total_released;
}

void keep_claim(Track& t) {
    if (ent_bool(nh::IS_ENTITY_A_MISSION_ENTITY, t.h, "IS_ENTITY_A_MISSION_ENTITY")) {
        t.keep = 2;
        ++g_keep.foreign;
        return;
    }
    vise::NativeCall c;
    c.push_handle(t.h);
    c.push_bool(true);
    c.push_bool(true);
    nat(nh::SET_ENTITY_AS_MISSION_ENTITY, c, "SET_ENTITY_AS_MISSION_ENTITY");
    if (ent_bool(nh::IS_ENTITY_A_MISSION_ENTITY, t.h, "IS_ENTITY_A_MISSION_ENTITY")) {  // rule 10: read it back
        t.keep = 1;
        ++g_keep.claimed;
        ++g_keep.total_claimed;
    } else {
        t.keep = 2;  // do not retry every tick
        ++g_keep.claim_failed;
    }
}

vise::Vec3 ent_v3(uint64_t hash, const vise::NativeHandle& h, const char* what) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(hash, c, what) ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}

vise::Vec3 coords(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_bool(false);
    return nat(nh::GET_ENTITY_COORDS, c, "GET_ENTITY_COORDS") ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}

vise::Vec3 offset(const vise::NativeHandle& h, vise::Vec3 o) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_vec3(o);
    return nat(nh::GET_OFFSET_IN_WORLD, c, "GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS") ? c.return_vec3(0)
                                                                                    : vise::Vec3{NAN, NAN, NAN};
}

bool finite3(const vise::Vec3& v) { return std::isfinite(v.x + v.y + v.z); }

// SEH-guarded copy (the managed array lives in a script heap; never trust it).
bool safe_copy(void* dst, uintptr_t src, size_t n) noexcept {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Reads the managed array whose pointer the native stored in buf[0]. Returns false when the header is unreadable.
bool read_array(const uint64_t* buf, std::vector<vise::NativeHandle>& out, size_t cap) {
    const uintptr_t arr = static_cast<uintptr_t>(buf[0]);
    if (arr < 0x10000u) return false;
    uint64_t header[5] = {};
    if (!safe_copy(header, arr, sizeof(header))) return false;
    const uint64_t count = header[2];
    if (count > 512u) return false;
    for (uint64_t i = 0; i < count && out.size() < cap; ++i) {
        uint64_t pair[2] = {};
        if (!safe_copy(pair, arr + 0x28u + static_cast<uintptr_t>(i) * 16u, sizeof(pair))) return false;
        const vise::NativeHandle h{pair[0], pair[1]};
        if (h.valid()) out.push_back(h);
    }
    return true;
}

template <class F>
bool guarded(F& f) noexcept {
    __try {
        f();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void bind(HMODULE mod) {
    State& s = S();
    if (s.bound == mod) return;
    s.bound = mod;
    s.set_bodies = mod ? reinterpret_cast<SetBodiesFn>(GetProcAddress(mod, "sv_set_dynamic_bodies")) : nullptr;
    s.get_hits = mod ? reinterpret_cast<GetHitsFn>(GetProcAddress(mod, "sv_get_dynamic_hits")) : nullptr;
    s.get_impulses = mod ? reinterpret_cast<GetImpulsesFn>(GetProcAddress(mod, "sv_get_dynamic_impulses")) : nullptr;
    s.set_parts = mod ? reinterpret_cast<SetPartsFn>(GetProcAddress(mod, "sv_set_ped_parts")) : nullptr;  // dynbounds
    {  // live prop shapes: the runtime reads a model's shape from GTA's memory when its caches lack it
        s.note_prop = mod ? reinterpret_cast<SvNotePropEntityFn>(GetProcAddress(mod, "sv_note_prop_entity")) : nullptr;
        s.note_inst = mod ? reinterpret_cast<SvNotePropInstanceFn>(GetProcAddress(mod, "sv_note_prop_instance")) : nullptr;
        s.prop_tris = mod ? reinterpret_cast<SvPropTrianglesFn>(GetProcAddress(mod, "sv_prop_triangles")) : nullptr;
        if (mod) DLOGI("live prop shapes: sv_note_prop_entity %s, sv_note_prop_instance %s, sv_prop_triangles %s",
                       s.note_prop ? "yes" : "NO (cached shapes and boxes only)", s.note_inst ? "yes" : "NO",
                       s.prop_tris ? "yes" : "NO (baked models are not counted in the triangle budgets)");
    }
    s.installed_gen = mod ? reinterpret_cast<SvInstalledHostGenerationFn>(GetProcAddress(mod, "sv_installed_host_generation")) : nullptr;
    s.static_copy = mod ? reinterpret_cast<SvGetStaticCopyFn>(GetProcAddress(mod, "sv_get_static_copy")) : nullptr;
    if (mod)
        DLOGI("runtime exports: sv_set_dynamic_bodies %s, sv_get_dynamic_hits %s, sv_get_dynamic_impulses %s, "
              "sv_set_ped_parts %s, sv_installed_host_generation %s, sv_get_static_copy %s",
              s.set_bodies ? "yes" : "NO", s.get_hits ? "yes" : "NO", s.get_impulses ? "yes" : "NO",
              s.set_parts ? "yes" : "NO (peds stay boxes)",
              s.installed_gen ? "yes" : "NO (still movers stay dynamic)",
              s.static_copy ? "yes" : "NO (still movers stay dynamic)");
}

const char* kind_name(uint32_t k) { return k == kKindVehicle ? "vehicle" : k == kKindObject ? "object" : "ped"; }

// One of the game's nearby lists around `player` (GET_PED_NEARBY_PEDS / _VEHICLES; copied in this tick: the array is
// reclaimed at the next wait). -1: the native failed, 0: the array was unreadable, 1: read.
int list_nearby(const vise::NativeHandle& player, bool peds, std::vector<vise::NativeHandle>& hs) {
    alignas(16) uint64_t buf[8] = {};
    vise::NativeCall c;
    c.push_handle(player);
    c.push_u64(reinterpret_cast<uint64_t>(buf));
    if (peds) c.push_i32(-1);
    if (!nat(peds ? nh::GET_PED_NEARBY_PEDS : nh::GET_PED_NEARBY_VEHICLES, c,
             peds ? "GET_PED_NEARBY_PEDS" : "GET_PED_NEARBY_VEHICLES"))
        return -1;
    return read_array(buf, hs, 128) ? 1 : 0;
}

void scan(const vise::NativeHandle& player, ULONGLONG now) {
    State& s = S();
    ++s.sec.scans;
    auto list = [&](bool peds, uint32_t kind) {
        std::vector<vise::NativeHandle> hs;
        const int got = list_nearby(player, peds, hs);
        if (got < 0) return;
        if (got == 0) {
            ++s.sec.list_fail;
            return;
        }
        (peds ? s.sec.listed_ped : s.sec.listed_veh) += static_cast<uint32_t>(hs.size());
        for (const auto& h : hs) {
            if (h.lo == player.lo && h.hi == player.hi) continue;
            auto [it, fresh] = s.tracks.try_emplace({h.lo, h.hi});
            Track& t = it->second;
            if (fresh) {
                t.first_listed = now;
                t.id = s.next_id++ & 0x0FFFFFFFu;
                if (t.id == 0) t.id = s.next_id++ & 0x0FFFFFFFu;
                t.kind = kind;
                t.h = h;
                s.by_id[t.id] = {h.lo, h.hi};
            }
            t.listed = now;
        }
    };
    list(false, kKindVehicle);
    list(true, kKindPed);
}

const Dims& model_dims(uint64_t model) {
    State& s = S();
    auto [it, fresh] = s.dims.try_emplace(model);
    if (fresh) {
        Out16 lo{}, hi{};
        vise::NativeCall c;
        c.push_u64(model);
        c.push_u64(reinterpret_cast<uint64_t>(&lo));
        c.push_u64(reinterpret_cast<uint64_t>(&hi));
        Dims& d = it->second;
        if (nat(nh::GET_MODEL_DIMENSIONS, c, "GET_MODEL_DIMENSIONS")) {
            for (int k = 0; k < 3; ++k) d.lo[k] = lo.v[k], d.hi[k] = hi.v[k];
            d.ok = std::isfinite(d.lo[0] + d.lo[1] + d.lo[2] + d.hi[0] + d.hi[1] + d.hi[2]) && d.hi[0] > d.lo[0] &&
                   d.hi[1] > d.lo[1] && d.hi[2] > d.lo[2];
        }
        DLOGI("model %016llX dims: min (%.2f, %.2f, %.2f) max (%.2f, %.2f, %.2f) -> %s",
              static_cast<unsigned long long>(model), d.lo[0], d.lo[1], d.lo[2], d.hi[0], d.hi[1], d.hi[2],
              d.ok ? "ok" : "UNUSABLE (no body)");
    }
    return it->second;
}

SvQuat quat_from_axes(const float r[3], const float f[3], const float u[3]) {
    // Rotation matrix with columns right, forward, up (local x, y, z -> world).
    const float m00 = r[0], m01 = f[0], m02 = u[0], m10 = r[1], m11 = f[1], m12 = u[1], m20 = r[2], m21 = f[2],
                m22 = u[2];
    SvQuat q{};
    const float tr = m00 + m11 + m22;
    if (tr > 0) {
        const float k = std::sqrt(tr + 1.0f) * 2.0f;
        q.w = 0.25f * k, q.x = (m21 - m12) / k, q.y = (m02 - m20) / k, q.z = (m10 - m01) / k;
    } else if (m00 > m11 && m00 > m22) {
        const float k = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q.w = (m21 - m12) / k, q.x = 0.25f * k, q.y = (m01 + m10) / k, q.z = (m02 + m20) / k;
    } else if (m11 > m22) {
        const float k = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q.w = (m02 - m20) / k, q.x = (m01 + m10) / k, q.y = 0.25f * k, q.z = (m12 + m21) / k;
    } else {
        const float k = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q.w = (m10 - m01) / k, q.x = (m02 + m20) / k, q.y = (m12 + m21) / k, q.z = 0.25f * k;
    }
    return q;
}

// ---- 2026-12-11 (user): hinge-following movers (mover_core.hpp pick_hinge / hinge_pose) --------------------------
mover::BoneRead read_bone(const Track& t, int i, bool rotation = true) {
    mover::BoneRead r;
    vise::NativeCall c;
    c.push_handle(t.h);
    c.push_i32(i);
    const vise::Vec3 p = nat(nh::GET_WORLD_POSITION_OF_ENTITY_BONE, c, "GET_WORLD_POSITION_OF_ENTITY_BONE")
                             ? c.return_vec3(0)
                             : vise::Vec3{NAN, NAN, NAN};
    vise::Vec3 q{0, 0, 0};
    if (rotation) {
        vise::NativeCall d;
        d.push_handle(t.h);
        d.push_i32(i);
        q = nat(nh::GET_WORLD_ROTATION_OF_ENTITY_BONE, d, "GET_WORLD_ROTATION_OF_ENTITY_BONE") ? d.return_vec3(0)
                                                                                                : vise::Vec3{NAN, NAN, NAN};
    }
    r.ok = finite3(p) && finite3(q);
    r.p[0] = p.x, r.p[1] = p.y, r.p[2] = p.z;
    r.rot[0] = q.x, r.rot[1] = q.y, r.rot[2] = q.z;
    return r;
}

// A mover whose model has a bone at its origin turned away from the entity (the drawbridge leaf's hinge) is posed
// from that bone: r / f / u (the entity's axes, scale included) are replaced by the hinge's, so the template and box
// turn with the leaf and mover_read sees the turn as motion (fast reads, derived velocity). Bones 0..7 are scanned
// until a hinge is found (at most once a second), then the hinge and the tip (read-back) are read each pose read.
void mover_hinge(Track& t, float r[3], float f[3], float u[3]) {
    mover::Pose ent;
    for (int k = 0; k < 3; ++k) ent.ax[0][k] = r[k], ent.ax[1][k] = f[k], ent.ax[2][k] = u[k];
    ent.o[0] = t.pos.x, ent.o[1] = t.pos.y, ent.o[2] = t.pos.z;
    mover::BoneRead hb;
    float ang = 0;
    bool found = false;
    if (t.hinge < 0) {
        const ULONGLONG now = GetTickCount64();
        if (now < t.next_bone_scan) return;
        // 2026-12-11 bridge-static: a promoted leaf's first turn must bring it back at once (16 bone natives a scan)
        t.next_bone_scan = now + (t.promoted ? static_cast<ULONGLONG>(S().cfg.mover_ms) : 1000);
        mover::BoneRead b[8];
        for (int i = 0; i < 8; ++i) b[i] = read_bone(t, i);
        const int h = mover::pick_hinge(b, 8, ent, &ang);
        if (h < 0) return;
        t.hinge = static_cast<int8_t>(h), hb = b[h], found = true;
        t.tip = static_cast<int8_t>(mover::pick_tip(b, 8, hb.p));  // farthest sane bone (bone 4 on the drawbridge)
    } else {
        hb = read_bone(t, t.hinge);
        if (!hb.ok) return;  // the entity pose this read
        ang = mover::delta(ent, mover::pose_from_euler(hb.rot, hb.p), 0).angle_deg / 57.29578f;
    }
    const mover::Pose p = mover::hinge_pose(ent, hb.rot);
    for (int k = 0; k < 3; ++k) r[k] = p.ax[0][k], f[k] = p.ax[1][k], u[k] = p.ax[2][k];
    t.hinge_deg = ang * 57.29578f;
    if (t.tip >= 0) {  // read-back: the tip bone should stay put in the hinge frame (else the euler order is wrong)
        const mover::BoneRead tb = read_bone(t, t.tip, false);
        float l[3];
        mover::local_of(p, tb.p, l);  // in the hinge frame: stays put while the leaf turns if the pose is right
        if (found && !tb.ok) {
            t.tip = -1;
        } else if (found) {
            for (int i = 0; i < 3; ++i) t.tip_local[i] = l[i];
        } else if (tb.ok) {
            t.tip_drift = std::sqrt((l[0] - t.tip_local[0]) * (l[0] - t.tip_local[0]) +
                                    (l[1] - t.tip_local[1]) * (l[1] - t.tip_local[1]) +
                                    (l[2] - t.tip_local[2]) * (l[2] - t.tip_local[2]));
        }
    }
    if (found)
        DLOGI("mover #%u %s hinge bone %d at %.2f deg from the entity (rot %.3f, %.3f, %.3f rad); tip bone %d; "
              "the body turns with it (the model's shape: its own memory shape is already posed, own_shape)",
              t.id, ebounds::name_of(t.model), t.hinge, t.hinge_deg, hb.rot[0], hb.rot[1], hb.rot[2], t.tip);
}

// the game's mass and held state for a track, then the research line once per model.
// Mass: once per handle, again when the model or the instance key changed. Static / frozen / mission: at most every
// kFactsMs (the full-scan cadence), not every frame. Mission = a script's claim: ours (keep cars / peds, keep == 1)
// does not count.
constexpr ULONGLONG kFactsMs = 250;

void refresh_facts(Track& t, ULONGLONG now) {
    State& s = S();
    const bool due = !t.facts_t || now - t.facts_t >= kFactsMs;
    const bool changed = propstate::mass_reread_due(t.mass_kg, {t.mass_model, t.mass_inst, t.mass_h_lo, t.mass_h_hi, t.mass_parts},
                                                    {t.model, t.inst_key, t.h.lo, t.h.hi, propstate::broken_count(t.inst_parts)});
    if ((t.mass_kg < 0 && due) || changed) {  // a failed read stays -1 (held) and is retried on the cadence
        vise::NativeCall c;
        c.push_handle(t.h);
        const float m = nat(nh::GET_ENTITY_MASS, c, "_GET_ENTITY_MASS") ? c.return_f32(0) : NAN;
        if (std::isfinite(m)) {
            t.mass_kg = m;
            t.mass_model = t.model, t.mass_inst = t.inst_key, t.mass_h_lo = t.h.lo, t.mass_h_hi = t.h.hi;
            t.mass_parts = propstate::broken_count(t.inst_parts);
            t.facts_t = 0;  // read the rest with it
        } else {
            t.mass_kg = -1;
        }
    }
    if (t.facts_t && now - t.facts_t < kFactsMs) return;
    t.facts_t = now;
    t.f_static = ent_bool(nh::IS_ENTITY_STATIC, t.h, "IS_ENTITY_STATIC");
    t.f_frozen = ent_bool(nh::IS_ENTITY_FROZEN, t.h, "_IS_ENTITY_FROZEN");
    t.f_mission = t.keep != 1 && ent_bool(nh::IS_ENTITY_A_MISSION_ENTITY, t.h, "IS_ENTITY_A_MISSION_ENTITY");
    if (t.kind == kKindVehicle) {
        vise::NativeCall c;
        c.push_handle(t.h);
        c.push_i32(-1);  // the driver seat
        // a failed read counts as driven: its motion stays a strike, as before the runtime knew of drivers
        t.f_driven = !(nat(nh::IS_VEHICLE_SEAT_FREE, c, "IS_VEHICLE_SEAT_FREE") && c.return_bool(0));
    }
    const uint8_t bits = (t.f_static ? 1 : 0) | (t.f_frozen ? 2 : 0);
    if (!s.facts_logged.insert({t.model, bits}).second) return;  // each distinct (model, static, frozen) logs once
    const bool phys = ent_bool(nh::DOES_ENTITY_HAVE_PHYSICS, t.h, "DOES_ENTITY_HAVE_PHYSICS");
    DLOGI("prop facts %s: mass %.2f kg, static %d, frozen %d, has_physics %d, mission %d, tier %s",
          ebounds::name_of(t.model), t.mass_kg, t.f_static, t.f_frozen, phys, t.f_mission,
          t.tier == mover::kMover ? "mover" : t.tier == mover::kFixed ? "fixed" : "prop");
}

// The flags a body is sent with: the game's facts (propstate::body_flags) plus the sticky verdict "GTA held this prop
// when the runtime's impulse should have moved it" (apply_impulse's readback). The verdict is for one model + own-shape
// key; a track that changed either starts over.
bool held_by_gta(const Track& t) { return t.held_gta; }
// The verdict belongs to one model + own-shape key: a track that changed either starts over.
void sync_held(Track& t) {
    if (t.held_gta && (t.held_model != t.model || t.held_inst != t.inst_key)) t.held_gta = false;
}
// A pushed prop is re-found every tick while it is sampled / followed (its body follows the moving prop).
bool following(const Track& t, ULONGLONG now) { return t.rb_active || now < t.rb_follow_until; }

uint32_t track_flags(const Track& t) {
    return propstate::body_flags({t.f_static, t.f_frozen, t.f_mission, t.tier == mover::kMover, t.mass_kg, t.f_driven}) |
           (held_by_gta(t) ? SV_BODY_HELD : 0u);
}

// Fills one body. Returns false (and counts why) when the entity is skipped.
int mem_tris(uint64_t model);  // 2026-12-11 live prop shapes (below scan_props)
// the triangles the runtime installs for the model from its prop caches (the Setup bake, the runtime cache;
// sv_prop_triangles), 0 when they have none. Known before the runtime reads the model.
uint32_t cached_tris(uint64_t model) {
    const State& s = S();
    return s.prop_tris && s.rt ? s.prop_tris(s.rt, static_cast<uint32_t>(model)) : 0u;
}

// light (interaction reach): a pose for still-since / lips only, no angular velocity, no skitch bone
bool make_body(Track& t, SvDynamicBody& b, bool light) {
    State& s = S();
    if (t.kind == kKindPed) {
        vise::NativeCall c;
        c.push_handle(t.h);
        c.push_bool(false);
        c.push_bool(false);
        c.push_bool(true);
        if (nat(nh::IS_PED_IN_ANY_VEHICLE, c, "IS_PED_IN_ANY_VEHICLE") && c.return_bool(0)) {
            ++s.sec.skipped_in_vehicle;  // the vehicle's box covers them
            return false;
        }
        vise::NativeCall d;
        d.push_handle(t.h);
        d.push_bool(true);
        if (nat(nh::IS_PED_DEAD_OR_DYING, d, "IS_PED_DEAD_OR_DYING") && d.return_bool(0)) {
            ++s.sec.skipped_dead;  // lying down: an upright box would be wrong
            return false;
        }
    }
    if (!t.model) {
        vise::NativeCall c;
        c.push_handle(t.h);
        t.model = nat(nh::GET_ENTITY_MODEL, c, "GET_ENTITY_MODEL") ? c.return_u64(0) : 0;
        if (!t.model) return ++s.sec.skipped_bad, false;
    }
    const Dims& dm = model_dims(t.model);
    if (!dm.ok) return ++s.sec.skipped_bad, false;
    vise::Vec3 o = t.pos;
    // 0.6.0: velocity first, so the box can be sent where the body will be when the runtime steps.
    vise::NativeCall v;
    v.push_handle(t.h);
    v.push_i32(-1);
    vise::Vec3 lv = nat(nh::GET_ENTITY_VELOCITY, v, "GET_ENTITY_VELOCITY") ? v.return_vec3(0) : vise::Vec3{0, 0, 0};
    if (!finite3(lv)) lv = {0, 0, 0};
    t.speed = std::sqrt(lv.x * lv.x + lv.y * lv.y + lv.z * lv.z);
    t.vel = lv;  // 2026-12-09 vehicle-ragdoll
    const float la = s.cfg.lookahead_s;
    float r[3], f[3], u[3];
    if (t.kind == kKindVehicle || t.kind == kKindObject) {  // 2026-12-09 entity bounds: objects too (any rotation)
        const vise::Vec3 ox = offset(t.h, {1, 0, 0}), oy = offset(t.h, {0, 1, 0}), oz = offset(t.h, {0, 0, 1}),
                         o0 = offset(t.h, {0, 0, 0});
        if (!finite3(ox) || !finite3(oy) || !finite3(oz) || !finite3(o0)) return ++s.sec.skipped_bad, false;
        r[0] = ox.x - o0.x, r[1] = ox.y - o0.y, r[2] = ox.z - o0.z;
        f[0] = oy.x - o0.x, f[1] = oy.y - o0.y, f[2] = oy.z - o0.z;
        u[0] = oz.x - o0.x, u[1] = oz.y - o0.y, u[2] = oz.z - o0.z;
        if (t.kind == kKindObject && t.tier == mover::kMover) mover_hinge(t, r, f, u);  // 2026-12-11 (user)
    } else {
        vise::NativeCall c;
        c.push_handle(t.h);
        const float hd = nat(nh::GET_ENTITY_HEADING, c, "GET_ENTITY_HEADING") ? c.return_f32(0) : NAN;
        if (!std::isfinite(hd)) return ++s.sec.skipped_bad, false;
        // GTA heading (radians): forward = (-sin h, cos h, 0), right = (cos h, sin h, 0).
        r[0] = std::cos(hd), r[1] = std::sin(hd), r[2] = 0;
        f[0] = -std::sin(hd), f[1] = std::cos(hd), f[2] = 0;
        u[0] = 0, u[1] = 0, u[2] = 1;
    }
    auto len = [](const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
    const float sx = len(r), sy = len(f), sz = len(u);
    if (!(sx > 1e-4f && sy > 1e-4f && sz > 1e-4f && sx < 100.0f && sy < 100.0f && sz < 100.0f))
        return ++s.sec.skipped_bad, false;
    const float nr[3] = {r[0] / sx, r[1] / sx, r[2] / sx}, nf[3] = {f[0] / sy, f[1] / sy, f[2] / sy},
                nu[3] = {u[0] / sz, u[1] / sz, u[2] / sz};
    const float cx = (dm.lo[0] + dm.hi[0]) * 0.5f, cy = (dm.lo[1] + dm.hi[1]) * 0.5f, cz = (dm.lo[2] + dm.hi[2]) * 0.5f;
    b = {};
    b.size = sizeof(SvDynamicBody);
    b.model_hash = static_cast<uint32_t>(t.model);  // runtime key: low 32 bits (bake, runtime cache, live read)
    const vise::Vec3 shift{lv.x * la, lv.y * la, lv.z * la};
    o = {o.x + shift.x, o.y + shift.y, o.z + shift.z};
    b.position = {o.x, o.y, o.z};
    b.right = {r[0], r[1], r[2]};
    b.forward = {f[0], f[1], f[2]};
    b.up = {u[0], u[1], u[2]};
    b.fallback.tag = (t.kind << 28) | (t.id & 0x0FFFFFFFu);
    b.fallback.center = {o.x + r[0] * cx + f[0] * cy + u[0] * cz, o.y + r[1] * cx + f[1] * cy + u[1] * cz,
                         o.z + r[2] * cx + f[2] * cy + u[2] * cz};
    b.fallback.rotation = quat_from_axes(nr, nf, nu);
    b.fallback.half_extents = {(dm.hi[0] - dm.lo[0]) * 0.5f * sx, (dm.hi[1] - dm.lo[1]) * 0.5f * sy,
                               (dm.hi[2] - dm.lo[2]) * 0.5f * sz};
    if (t.kind == kKindPed) {  // model bounds include the arm span; a body is narrower (SK8V AddBody)
        b.fallback.half_extents.x = std::min(b.fallback.half_extents.x, s.cfg.ped_half);
        b.fallback.half_extents.y = std::min(b.fallback.half_extents.y, s.cfg.ped_half);
    }
    {  // 0.6.0: grow along the motion (each end) so a fast body is not missed between ticks
        const float vr = std::fabs(lv.x * nr[0] + lv.y * nr[1] + lv.z * nr[2]);
        const float vf = std::fabs(lv.x * nf[0] + lv.y * nf[1] + lv.z * nf[2]);
        b.fallback.half_extents.x += std::min(vr * s.cfg.widen_s, s.cfg.widen_max);
        b.fallback.half_extents.y += std::min(vf * s.cfg.widen_s, s.cfg.widen_max);
    }
    const SvVec3& he = b.fallback.half_extents;
    if (!(he.x > 0.02f && he.y > 0.02f && he.z > 0.02f && he.x < 39.0f && he.y < 39.0f && he.z < 39.0f))
        return ++s.sec.skipped_bad, false;
    b.flags = 1;  // the runtime may use the box (no exact GTA VI template exists)
    {  // 2026-12-09 entity bounds: exact template (the runtime's <low32>.svwc) or the box (model 0: never a lookup)
        t.exact = false;
        for (int k = 0; k < 3; ++k) t.ax[0][k] = r[k], t.ax[1][k] = f[k], t.ax[2][k] = u[k];
        t.origin = t.pos;
        t.axes_ok = true;
        const float still = ebounds::cfg().still_speed;
        if (t.speed < still) {
            if (!t.still_since) t.still_since = GetTickCount64();
        } else {
            t.still_since = 0;
        }
        if (ebounds::cfg().on) {
            const ebounds::Status st = t.kind == kKindPed ? ebounds::kNone : ebounds::status(t.model);
            if (t.kind != kKindPed && cached_tris(t.model) > 0) {
                t.exact = true;  // the runtime's prop caches have the model (budgeted below)
            } else if (t.kind == kKindObject && mem_tris(t.model) > 0) {
                t.exact = true;  // the runtime has the model's shape from memory
            } else if (st == ebounds::kReady && ebounds::note_dims(t.model, dm.lo, dm.hi)) {
                t.exact = true;
            } else {  // no template, still loading, or rejected by note_dims (index.tsv lists it: not wanted.txt)
                if (st == ebounds::kNone) ebounds::note_missing(t.model, t.kind, dm.lo, dm.hi);
                // objects and vehicles keep their model hash; the runtime decides (its prop bake / runtime cache may
                // have the model, else it uses the box). Peds never send one.
                if (t.kind == kKindPed) b.model_hash = 0;
            }
        }
    }
    b.linear_velocity = {lv.x, lv.y, lv.z};
    refresh_facts(t, GetTickCount64());
    b.mass_kg = t.mass_kg;
    sync_held(t);
    b.body_flags = track_flags(t);
    if (light) return true;
    if (s.cfg.angular) {
        const vise::Vec3 av = ent_v3(nh::GET_ENTITY_ROTATION_VELOCITY, t.h, "GET_ENTITY_ROTATION_VELOCITY");
        if (finite3(av)) b.angular_velocity = {av.x, av.y, av.z};
    }
    if (t.kind == kKindVehicle && s.cfg.skitch) {
        if (t.bone == -2) {
            vise::NativeCall c;
            c.push_handle(t.h);
            c.push_i32(kBumperR);
            t.bone = nat(nh::GET_ENTITY_BONE_INDEX_BY_NAME, c, "GET_ENTITY_BONE_INDEX_BY_NAME") ? c.return_i32(0) : -1;
            if (t.bone < -1) t.bone = -1;
        }
        if (t.bone >= 0) {
            vise::NativeCall c;
            c.push_handle(t.h);
            c.push_i32(t.bone);
            const vise::Vec3 gp = nat(nh::GET_WORLD_POSITION_OF_ENTITY_BONE, c, "GET_WORLD_POSITION_OF_ENTITY_BONE")
                                      ? c.return_vec3(0)
                                      : vise::Vec3{NAN, NAN, NAN};
            const float dx = gp.x - o.x, dy = gp.y - o.y, dz = gp.z - o.z;
            if (finite3(gp) && dx * dx + dy * dy + dz * dz < 100.0f) {  // a bone 10 m away is a bad read
                b.grab_point = {gp.x + shift.x, gp.y + shift.y, gp.z + shift.z};
                b.grab_flags = 1;
            }
        }
    }
    return true;
}

// ---- 2026-12-09 dynbounds: peds as body parts (ped_shapes_core.hpp; PORT.md section 47) -----------------------
bool parts_active() {
    const State& s = S();
    return s.cfg.ped_parts && s.parts_toggle.load() && !s.parts_off && s.set_parts != nullptr;
}

// Once per ped model: every body bone key resolves (GET_PED_BONE_INDEX >= 0). Logged with the first missing key.
bool model_has_bones(const Track& t) {
    State& s = S();
    if (auto it = s.bones_ok.find(t.model); it != s.bones_ok.end()) return it->second;
    int missing = -1, idx[pedshape::kBones] = {};
    for (int i = 0; i < pedshape::kBones; ++i) {
        vise::NativeCall c;
        c.push_handle(t.h);
        c.push_i32(pedshape::kBoneKey[i]);
        idx[i] = nat(nh::GET_PED_BONE_INDEX, c, "GET_PED_BONE_INDEX") ? c.return_i32(0) : -1;
        if (idx[i] < 0 && missing < 0) missing = i;
    }
    const bool ok = missing < 0;
    s.bones_ok[t.model] = ok;
    if (ok)
        DLOGI("ped model %016llX: all %d body bones found (head %d, pelvis-side thighs %d / %d, hands %d / %d): body parts",
              static_cast<unsigned long long>(t.model), pedshape::kBones, idx[pedshape::kHead], idx[pedshape::kLThigh],
              idx[pedshape::kRThigh], idx[pedshape::kLHand], idx[pedshape::kRHand]);
    else
        DLOGW("ped model %016llX: bone %s (key %d) not found: column capsule only", static_cast<unsigned long long>(t.model),
              pedshape::kBoneName[missing], pedshape::kBoneKey[missing]);
    return ok;
}

// Appends the ped's parts to s.parts: body parts from its live bones (bones = true and the model has them), else a
// column from its model box. `b` = the body make_body filled (position already moved by the lookahead). Returns
// 0 none (the caller sends the box), 1 body, 2 column.
uint8_t build_ped_parts(Track& t, const SvDynamicBody& b, bool bones) {
    State& s = S();
    pedshape::Tuning tu;
    tu.scale = s.cfg.ped_part_scale;
    tu.column_radius = s.cfg.ped_radius;
    tu.total_mass = s.cfg.ped_mass;
    const uint32_t tag = b.fallback.tag;
    const pedshape::V vel{b.linear_velocity.x, b.linear_velocity.y, b.linear_velocity.z};
    const float la = s.cfg.lookahead_s;
    const pedshape::V shift = vel * la;
    const size_t mark = s.parts.size();
    if (bones && model_has_bones(t)) {
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        pedshape::V p[pedshape::kBones];
        for (int i = 0; i < pedshape::kBones; ++i) {
            vise::NativeCall c;
            c.push_handle(t.h);
            c.push_i32(pedshape::kBoneKey[i]);
            c.push_vec3({0, 0, 0});
            const vise::Vec3 w = nat(nh::GET_PED_BONE_COORDS, c, "GET_PED_BONE_COORDS") ? c.return_vec3(0)
                                                                                        : vise::Vec3{NAN, NAN, NAN};
            p[i] = pedshape::V{w.x, w.y, w.z} + shift;
        }
        QueryPerformanceCounter(&t1);
        const double us = s.freq.QuadPart ? static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 /
                                                static_cast<double>(s.freq.QuadPart)
                                          : 0.0;
        s.sec.bones_us_sum += us;
        s.sec.bones_us_max = std::max(s.sec.bones_us_max, us);
        const pedshape::V origin = pedshape::V{t.pos.x, t.pos.y, t.pos.z} + shift;
        t.ped_reject = pedshape::body(p, origin, tag, vel, tu, s.parts);
        if (t.ped_reject == pedshape::kOk) {
            bool ok = true;
            for (size_t i = mark; i < s.parts.size(); ++i) ok = ok && pedshape::valid(s.parts[i]);
            if (ok) return 1;
            s.parts.resize(mark);
            t.ped_reject = pedshape::kNotFinite;
        }
        s.sec.bone_rejects[std::clamp(t.ped_reject, 0, 4)] += 1;
    } else if (bones) {
        ++s.sec.no_bones;
    }
    const Dims& dm = model_dims(t.model);  // cached by make_body
    const float zlo = b.position.z + (dm.ok ? dm.lo[2] : -1.0f), zhi = b.position.z + (dm.ok ? dm.hi[2] : 0.8f);
    if (pedshape::column(pedshape::V{b.position.x, b.position.y, 0}, zlo, zhi, tag, vel, tu, s.parts) &&
        pedshape::valid(s.parts.back()))
        return 2;
    s.parts.resize(mark);
    return 0;
}

bool send_parts(void* rt) {
    State& s = S();
    if (!s.set_parts) return true;
    const uint32_t n = static_cast<uint32_t>(s.parts.size());
    uint32_t ret = 0;
    auto f = [&] { ret = s.set_parts(rt, n ? s.parts.data() : nullptr, n); };
    if (!guarded(f)) return false;
    ++s.parts_total_calls;
    ++s.sec.parts_calls;
    s.parts_last_sent = n;
    s.parts_last_ret = ret;
    s.parts_nonzero = n > 0;
    if (ret != n) {
        ++s.sec.parts_rejected;
        if (++s.parts_rejects_row >= 3 && !s.parts_off) {
            s.parts_off = true;  // peds go back to boxes from the next tick
            DLOGW("sv_set_ped_parts(%u) -> %u three times in a row: ped parts OFF for this session (peds are boxes "
                  "again); first part: kind %u tag %08X centre (%.2f %.2f %.2f) half (%.3f %.3f %.3f) r %.3f m %.1f",
                  n, ret, n ? s.parts[0].kind : 0u, n ? s.parts[0].tag : 0u, n ? s.parts[0].centre.x : 0.0f,
                  n ? s.parts[0].centre.y : 0.0f, n ? s.parts[0].centre.z : 0.0f, n ? s.parts[0].half_extents.x : 0.0f,
                  n ? s.parts[0].half_extents.y : 0.0f, n ? s.parts[0].half_extents.z : 0.0f, n ? s.parts[0].radius : 0.0f,
                  n ? s.parts[0].mass_kg : 0.0f);
        }
    } else {
        s.parts_rejects_row = 0;
    }
    return true;
}
// ---- end 2026-12-09 dynbounds ----------------------------------------------------------------------------------

// 2026-12-09 vehicle-ragdoll: one vehicle contact into the ring (bail handoff reads it).
void note_vehicle_contact(const Track& t, bool impulse, const SvVec3& point, const SvVec3& dir, float mag,
                          ULONGLONG now) {
    State& s = S();
    VehContact& c = s.veh_ring[s.veh_next];
    s.veh_next = (s.veh_next + 1) % kVehRing;
    s.veh_count = std::min<uint32_t>(s.veh_count + 1, kVehRing);
    c.t = now;
    c.id = t.id;
    c.model = t.model;
    c.impulse = impulse;
    c.point = point;
    c.normal = dir;
    c.impulse_ns = mag;
    c.car_vel = t.vel;
    c.sk_vel = s.sk_vel;
    c.sk_vel_prev = s.sk_vel_prev;
}

constexpr int kFollowBudget = 4;  // focused scans per tick for pushed props (re-finds of stale handles)
void apply_impulse(Track& t, const impulse::Apply& a, ULONGLONG now, int& follow_budget);  // below

void log_hits_and_impulses(ULONGLONG now, void* rt) {
    State& s = S();
    if (s.get_hits) {
        SvDynamicHit hits[32] = {};
        uint32_t n = 0;
        auto f = [&] { n = s.get_hits(rt, hits, 32); };
        if (!guarded(f)) throw 1;
        s.sec.hit_records += n;
        for (uint32_t i = 0; i < n && i < 32; ++i) {
            const uint32_t tag = hits[i].tag & 0x7FFFFFFFu;
            auto id = s.by_id.find(tag & 0x0FFFFFFFu);
            if (id == s.by_id.end()) continue;
            auto it = s.tracks.find(id->second);
            if (it == s.tracks.end()) continue;
            Track& t = it->second;
            t.last_hit = now;
            ++t.hits;
            if (t.kind == kKindVehicle)  // 2026-12-09 vehicle-ragdoll
                note_vehicle_contact(t, false, hits[i].point, hits[i].normal, 0.0f, now);
            if (t.kind != kKindObject)  // entity bounds: props are moved by their impulses only
                react::on_hit(t.kind, t.h, t.id, hits[i], now);  // 2026-12-09 reactions (cooldown inside)
            if (now >= t.last_hit_log) {
                t.last_hit_log = now + 2000;
                DLOGI("hit: %s #%u (model %016llX, %.1f m) at (%.2f, %.2f, %.2f) normal (%.2f, %.2f, %.2f)",
                      kind_name(t.kind), t.id, static_cast<unsigned long long>(t.model), t.dist, hits[i].point.x,
                      hits[i].point.y, hits[i].point.z, hits[i].normal.x, hits[i].normal.y, hits[i].normal.z);
            }
        }
    }
    if (s.get_impulses) {
        // drain everything (128 records a call, until fewer come back), sum per entity, hand the sum to GTA unchanged.
        // The Skate solve already used the game's mass.
        std::vector<SvDynamicImpulse> all;
        SvDynamicImpulse imp[128] = {};
        for (;;) {
            imp[0].size = sizeof(SvDynamicImpulse);
            uint32_t n = 0;
            auto f = [&] { n = s.get_impulses(rt, imp, 128); };
            if (!guarded(f)) throw 2;
            n = std::min<uint32_t>(n, 128);
            all.insert(all.end(), imp, imp + n);
            if (n < 128) break;
        }
        const bool hulk = react::hulk_on();  // read once per tick
        int follow_budget = kFollowBudget;
        std::vector<uint32_t> tags;  // distinct body tags, in first-seen order
        for (const SvDynamicImpulse& m : all)
            if (std::find(tags.begin(), tags.end(), m.tag) == tags.end()) tags.push_back(m.tag);
        for (size_t i = 0; i < all.size(); ++i) {
            ++s.sec.impulses;
            const SvDynamicImpulse& m = all[i];
            const uint32_t id = m.tag & 0x0FFFFFFFu;
            const float mag = std::sqrt(m.impulse.x * m.impulse.x + m.impulse.y * m.impulse.y + m.impulse.z * m.impulse.z);
            const uint32_t kind = (m.tag >> 28) & 7u;
            const bool applies = impulse::applies(m);  // else a record of who struck the rider (vehicle-ragdoll)
            if (applies && kind == kKindPed) {  // peds keep their own path (reactions.cpp)
                if (auto bi = s.by_id.find(id); bi != s.by_id.end())
                    if (auto ti = s.tracks.find(bi->second); ti != s.tracks.end() && ti->second.kind == kind)
                        react::on_impulse(kind, ti->second.h, id, m, now);
            } else if (applies && kind == kKindVehicle && hulk) {  // the Hulk debug toggle keeps its own fling
                if (auto bi = s.by_id.find(id); bi != s.by_id.end())
                    if (auto ti = s.tracks.find(bi->second); ti != s.tracks.end() && ti->second.kind == kind)
                        react::on_impulse(kind, ti->second.h, id, m, now);
            }
            if (kind == kKindVehicle && mag > 0.0f && std::isfinite(mag))  // vehicle-ragdoll
                if (auto bi = s.by_id.find(id); bi != s.by_id.end())
                    if (auto ti = s.tracks.find(bi->second); ti != s.tracks.end() && ti->second.kind == kind)
                        note_vehicle_contact(ti->second, true, m.point,
                                             SvVec3{m.impulse.x / mag, m.impulse.y / mag, m.impulse.z / mag}, mag, now);
            if (s.sec.impulses <= 6) {  // per second
                const auto bi = s.by_id.find(id);  // which prop (model) was touched
                const auto ti = bi != s.by_id.end() ? s.tracks.find(bi->second) : s.tracks.end();
                const bool known = ti != s.tracks.end() && ti->second.obj;
                DLOGI("impulse: %s #%u%s%s%s%s tick %llu at (%.2f, %.2f, %.2f) J (%.1f, %.1f, %.1f) "
                      "|%.1f| N s, mass %.0f kg, dw (%.2f, %.2f, %.2f)",
                      kind_name(kind), id, known ? " " : "", known ? ebounds::name_of(ti->second.model) : "",
                      known && ti->second.extra ? " (props_all)" : "", applies ? "" : " (record, not applied)", static_cast<unsigned long long>(m.tick), m.point.x, m.point.y,
                      m.point.z, m.impulse.x, m.impulse.y, m.impulse.z, mag, m.mass_kg, m.angular_velocity_change.x,
                      m.angular_velocity_change.y, m.angular_velocity_change.z);
            }
        }
        // One application per entity per tick. Props not held first (held by GTA's verdict or by game fact: frozen, no
        // mass): a held prop's push needs a focused re-find on most ticks (its handle lives one tick), and those re-finds
        // share follow_budget.
        for (const bool held_pass : {false, true}) {
            for (const uint32_t tag : tags) {
                const uint32_t kind = (tag >> 28) & 7u;
                if (kind == kKindPed || (kind == kKindVehicle && hulk)) continue;
                auto bi = s.by_id.find(tag & 0x0FFFFFFFu);
                if (bi == s.by_id.end()) continue;
                auto ti = s.tracks.find(bi->second);
                if (ti == s.tracks.end() || ti->second.kind != kind) continue;
                if (((track_flags(ti->second) & SV_BODY_HELD) != 0) != held_pass) continue;
                if (kind == kKindVehicle && !react::cars_on()) continue;  // ini react_cars / the menu toggle
                const impulse::Apply a = impulse::plan(all, tag);
                if (a.any) apply_impulse(ti->second, a, now, follow_budget);
            }
        }
    }
}

bool send(void* rt, const SvDynamicBody* b, uint32_t n) {
    State& s = S();
    if (!s.set_bodies) return true;
    uint32_t ret = 0;
    auto f = [&] { ret = s.set_bodies(rt, b, n); };
    if (!guarded(f)) return false;
    ++s.sec.sends;
    ++s.total_sends;
    (ret == n ? s.sec.accepted_calls : s.sec.rejected_calls) += 1;
    if (ret != n && n > 0) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            DLOGW("sv_set_dynamic_bodies(%u) -> %u: REJECTED (a record failed the runtime's checks)", n, ret);
        }
    }
    s.last_sent = n;
    s.last_ret = ret;
    s.sent_nonzero = n > 0;
    return true;
}

double qpc_us(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
    return S().freq.QuadPart ? static_cast<double>(b.QuadPart - a.QuadPart) * 1e6 / static_cast<double>(S().freq.QuadPart)
                             : 0.0;
}

// 2026-12-09 entity bounds: model point -> world with a track's last axes (scale included).
void to_world(const Track& t, const float p[3], float o[3]) {
    const float org[3] = {t.origin.x, t.origin.y, t.origin.z};
    for (int k = 0; k < 3; ++k) o[k] = org[k] + t.ax[0][k] * p[0] + t.ax[1][k] * p[1] + t.ax[2][k] * p[2];
}

// ---- 2026-12-09 dynobj: props by identity (notes/2026-12-09-dynamic-objects.md) ---------------------------------
// Cause of the flicker [game: vise.log 2026-12-09 14:41, 1152 "vanished: object" lines; "1 s exact: ... 0.1 props
// (object scan listed 4)"]: the scan's object handles stop resolving 1-2 ticks after the scan; the tick loop erased the
// track at once (DOES_ENTITY_EXIST false) and the next scan (bnd_props_ms later) created it again with a new id. So a
// prop collided for 1-2 ticks every 500 ms: the skater stood inside it and was pushed out when it popped in.
float dist3(const vise::Vec3& a, const vise::Vec3& b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// 2026-12-10 (user): longest side of the model box (0 when unusable)
float model_longest(uint64_t model) {
    const Dims& d = model_dims(model);
    return d.ok ? std::max({d.hi[0] - d.lo[0], d.hi[1] - d.lo[1], d.hi[2] - d.lo[2]}) : 0.0f;
}

// Kept while within this of the skater. 2026-12-10 (user): a mover's origin is its pivot, so a skater at the far end
// of a 28 m deck is farther than bnd_props_radius from it: movers keep their own length on top (their follow scans
// refresh them, the full scan may not list them). 2026-12-14: a bridge site's entity is kept as far as the site is active.
float keep_reach(const Track& t) {
    if (t.site >= 0) return S().site_on + bsite::kOffExtra;
    const float base = ebounds::cfg().props_radius + S().cfg.obj_keep_margin;
    return t.tier == mover::kMover ? base + model_longest(t.model) : base;
}

// A held prop's pushes are not sampled (impulse::held_after_scan): any pose read of it (a scan, a focused scan,
// handle_resolves) frees one GTA moved.
void release_held_if_moved(Track& t) {
    if (!t.held_gta) return;
    const float moved = dist3(t.pos, t.held_pos);
    if (impulse::held_after_scan(true, moved)) return;
    t.held_gta = false;
    DLOGI("prop no longer held by GTA: %s #%u found %.3f m from where it was held", ebounds::name_of(t.model), t.id,
          moved);
}

void obj_refresh(Track& t, const ebounds::Obj& o, ULONGLONG now) {
    t.h = o.h;
    t.live = true;
    t.stale = false;
    t.scanned = now;
    t.scanned_tick = S().dyn_ticks;
    t.miss = 0;
    t.listed = now;
    t.pos = o.pos;
    t.marked = o.marked;
    release_held_if_moved(t);
}

Track* obj_new(const ebounds::Obj& o, ULONGLONG now) {
    State& s = S();
    const std::pair<uint64_t, uint64_t> key{0, kObjKey | (++s.obj_seq & 0x0000FFFFFFFFFFFFull)};
    Track& t = s.tracks[key];
    t.key = key;  // 2026-12-09 dynobj2
    t.first_listed = now;
    t.id = s.next_id++ & 0x0FFFFFFFu;
    if (t.id == 0) t.id = s.next_id++ & 0x0FFFFFFFu;
    t.kind = kKindObject;
    t.obj = true;
    t.model = o.model;
    t.spawn = o.pos;
    t.tier = ebounds::tier(o.model);  // 2026-12-10 (user)
    t.extra = o.extra;                // 2026-12-11 bnd_props_all
    s.sec.pa_new += o.extra;
    s.by_id[t.id] = key;
    obj_refresh(t, o, now);
    if (t.tier == mover::kMover) {  // 2026-12-14 bridge sites: the entity of a site (model + origin)
        const float p[3] = {o.pos.x, o.pos.y, o.pos.z};
        for (size_t i = 0; i < s.sites.size(); ++i) {
            bsite::Site& st = s.sites[i];
            if (st.bound || !bsite::same_site(st, o.model, p)) continue;
            st.bound = t.id;
            st.shape = bsite::File::kPending;
            t.site = static_cast<int>(i);
            DLOGI("bridge site %zu %s bound to entity #%u at (%.2f, %.2f, %.2f); site %s, %s pose", i, st.name.c_str(),
                  t.id, o.pos.x, o.pos.y, o.pos.z, st.dyn ? "DYNAMIC" : "static", st.cached ? "cached" : "placement");
            break;
        }
        // 2026-12-14 (review finding 2): a site's model near an active site that did not bind leaves the site's copy
        // standing while this entity moves (and both static while still): say which site and why
        for (size_t i = 0; t.site < 0 && i < s.sites.size(); ++i) {
            const bsite::Site& st = s.sites[i];
            if (!st.active || st.model != o.model || !bsite::same_site(st, o.model, p, 5.0f)) continue;
            DLOGW("bridge site %zu %s: entity #%u of its model at (%.2f, %.2f, %.2f), %.2f m from the site origin, did NOT "
                  "bind (%s): the site's static copy does not follow it", i, st.name.c_str(), t.id, o.pos.x, o.pos.y,
                  o.pos.z, std::sqrt((p[0] - st.o[0]) * (p[0] - st.o[0]) + (p[1] - st.o[1]) * (p[1] - st.o[1]) +
                                     (p[2] - st.o[2]) * (p[2] - st.o[2])),
                  st.bound ? "the site is bound to another entity" : "farther than 1 m from the origin");
            break;
        }
    }
    return &t;
}

// The tracked object for a scanned one: same handle (unless another track of the model stands nearer to it), else the
// same model nearest within `reach`. `taken` = already matched by this scan.
// How much further a prop that may have travelled unfollowed (impulse::travels_unfollowed) may be matched (m)
constexpr float kFollowMatchM = 3.0f;

float nearest_other_track_m(const Track& self, const vise::Vec3& p);

// Pushes come at the end of a tick, after its scans: one in the tick of the last scan came after it.
bool pushed_since_scan(const Track& t) { return t.pushed_tick != 0 && t.pushed_tick >= t.scanned_tick; }

float match_slack(const Track& t, ULONGLONG now) {
    const bool travels = impulse::travels_unfollowed(following(t, now), t.stale, t.held_gta, pushed_since_scan(t));
    return travels ? kFollowMatchM : 0.0f;
}

Track* obj_match(const ebounds::Obj& o, float reach, const std::vector<const Track*>& taken, ULONGLONG now) {
    State& s = S();
    Track* best = nullptr;
    float bd = reach;
    for (auto& kv : s.tracks) {
        Track& t = kv.second;
        if (!t.obj || t.model != o.model) continue;
        if (std::find(taken.begin(), taken.end(), &t) != taken.end()) continue;
        // a handle that lived on (an uprooted prop's) names it however far a car knocked it, unless another track of
        // the model stands nearer to it
        if (t.h.lo == o.h.lo && t.h.hi == o.h.hi &&
            impulse::names_tracked_prop(dist3(t.pos, o.pos), INFINITY, false, nearest_other_track_m(t, o.pos)))
            return &t;
    }
    for (auto& kv : s.tracks) {
        Track& t = kv.second;
        if (!t.obj || t.model != o.model) continue;
        if (std::find(taken.begin(), taken.end(), &t) != taken.end()) continue;
        // a prop that moved unfollowed may be metres from its last pose (else a duplicate track would collide, and a
        // held one would stay where GTA uprooted it from), but never on an object another track of the model stands
        // nearer to: that is the neighbour's.
        const float slack = match_slack(t, now);
        const float from_last_pose = dist3(t.pos, o.pos);
        if (slack > 0.0f && nearest_other_track_m(t, o.pos) < from_last_pose) continue;
        const float d = from_last_pose - slack;
        if (d < bd) bd = d, best = &t;
    }
    return best;
}

void obj_erase(std::map<std::pair<uint64_t, uint64_t>, Track>::iterator it, const char* why, ULONGLONG now) {
    State& s = S();
    const Track& t = it->second;
    if (!t.extra)  // 2026-12-11 bnd_props_all: gate churn is counted (pa_dropped), not logged per object
    DLOGI("object #%u %s (%016llX) dropped: %s; tracked %llu ms, present %u ticks, absent %u ticks, %u drop-outs, "
          "%u returns",
          t.id, ebounds::name_of(t.model), static_cast<unsigned long long>(t.model), why,
          static_cast<unsigned long long>(now - t.first_listed), t.ticks_present, t.ticks_absent, t.drops, t.returns);
    if (t.site >= 0) {  // 2026-12-14 bridge sites: a site left while its entity moved stays dynamic (pose unknown)
        bsite::Site& st = s.sites[static_cast<size_t>(t.site)];
        st.bound = 0;
        if (st.dyn)
            DLOGI("bridge site %d %s unbound while DYNAMIC: no static copy until its entity is bound again", t.site,
                  st.name.c_str());
    }
    s.by_id.erase(t.id);
    s.tracks.erase(it);
}

// dynobj2: at bnd_props_max, the farthest tracked prop (not matched by this scan) farther than
// `d` + 2 m gives its slot to a nearer one. True when one was dropped. 2026-12-11 bnd_props_all: `extra` picks the
// pool: an extra only evicts extras, a listed prop only listed ones (each pool has its own bnd_props_max).
bool obj_evict_farther(float d, const std::vector<const Track*>& taken, ULONGLONG now, bool extra) {
    State& s = S();
    auto farthest = s.tracks.end();
    float fd = d + 2.0f;
    for (auto it = s.tracks.begin(); it != s.tracks.end(); ++it) {
        const Track& t = it->second;
        if (!t.obj || t.extra != extra || t.tier == mover::kMover || following(t, now) ||  // not mid-readback
            std::find(taken.begin(), taken.end(), &t) != taken.end())
            continue;
        if (t.dist > fd) fd = t.dist, farthest = it;
    }
    if (farthest == s.tracks.end()) return false;
    obj_erase(farthest, "farthest at bnd_props_max: a nearer prop takes its slot", now);
    return true;
}

// ---- live prop shapes (the runtime's live read for models its caches lack) ---
// Script handle -> CObject entity through the engine's ResolveEntity (RVA 0x007BA630, `const scrGuid*` -> entity, RTTI
// 0x291DD2F1; VISE scarlett_runtime kRvaEntityResolve, used there for peds). Its bytes were checked against the running
// game 2026-12-11 (extracted/_analysis/engine-decomp/2026-12-11-live-prop-shapes/resolve_entity_bytes_live.txt).
// Called from the tick right after the scan that returned the handle; build + signature checked once, SEH-wrapped,
// off for the session on a fault. The runtime does the rest (entity -> instance -> archetype -> bound, prop_shapes.rs).
constexpr uintptr_t kRvaResolveEntity = 0x007BA630;
constexpr uint8_t kResolveSig0[] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8};
constexpr uint8_t kResolveSig1[] = {0x48, 0x85, 0xC0, 0x74, 0x1E, 0x48, 0x89, 0xC6, 0x48, 0x8B, 0x00,
                                    0xBA, 0xF1, 0xD2, 0x1D, 0x29, 0x48, 0x89, 0xF1, 0xFF, 0x50, 0x08};  // at +0x0A

uintptr_t resolve_fn() {
    static uintptr_t fn = [] {
        const uintptr_t img = board::game_image();
        uint8_t b[0x20] = {};
        SIZE_T got = 0;
        const bool ok = img && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(img + kRvaResolveEntity), b,
                                                 sizeof(b), &got) && got == sizeof(b) &&
                        !std::memcmp(b, kResolveSig0, sizeof(kResolveSig0)) && !std::memcmp(b + 0x0A, kResolveSig1, sizeof(kResolveSig1));
        DLOGI("live prop shapes: ResolveEntity image+0x%llX %s", static_cast<unsigned long long>(kRvaResolveEntity),
              ok ? "signature ok" : img ? "SIGNATURE MISMATCH: off" : "no 1.0.2.1 image: off");
        return ok ? img + kRvaResolveEntity : uintptr_t{0};
    }();
    return fn;
}

// UINTPTR_MAX = faulted. POD only (__try).
uintptr_t seh_resolve(uintptr_t fn, uint64_t lo, uint64_t hi) noexcept {
    alignas(16) uint64_t ref[2] = {lo, hi};
    __try {
        return reinterpret_cast<uintptr_t(__fastcall*)(const void*)>(fn)(ref);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return UINTPTR_MAX;
    }
}

// GTA's own fields read fault-free from the entity (offsets [live], note 2026-12-11-live-prop-shapes.md): physics
// instance (+0x38), archetype (instance +0x8) type / include flags (+0x28).
uint64_t read_q(uintptr_t a) {  // fault-free qword read (0 when unreadable)
    uint64_t v = 0;
    SIZE_T got = 0;
    return a > 0x10000 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(a), &v, 8, &got) ? v : 0ull;
}

// One object per unsettled model (at most notes_left per scan): its entity goes to the runtime, which reads the
// model's bound from memory (used when its prop caches lack the model).
void note_prop(void* rt, const ebounds::Obj& o) {
    State& s = S();
    if (!s.note_prop || s.props_off || !rt || s.notes_left <= 0) return;
    if (const auto it = s.mem.find(o.model); it != s.mem.end() && it->second != propstate::kMemRetry) return;
    const uintptr_t fn = resolve_fn();
    if (!fn) {
        s.props_off = true;
        return;
    }
    --s.notes_left;
    const uintptr_t e = seh_resolve(fn, o.h.lo, o.h.hi);
    if (e == UINTPTR_MAX) {
        s.props_off = true;
        DLOGW("live prop shapes: ResolveEntity FAULTED: off for this session (cached shapes and boxes only)");
        return;
    }
    if (!e) return;  // handle already dead: another object of the model next scan
    const uint32_t r = s.note_prop(rt, static_cast<uint32_t>(o.model), e, o.pos.x, o.pos.y, o.pos.z);
    if (r == 0) {
        s.props_off = true;
        DLOGI("live prop shapes: the runtime is off (no GTA VI 1.0.2.1 image)");
        return;
    }
    s.mem[o.model] = propstate::live_shape_state(r);
}

// 2026-12-11 bnd_props_all: may this extra model load? GTA's archetype type flags (entity +0x38 instance -> +0x8
// archetype -> +0x28, read_q), cached per model once an instance answers. Census of ~350 objects
// (note 2026-12-11-piece-keys-and-prop-solidity.md) [inferred from GTA V flag names]. Vegetation by name
// (propgate::veg_refused: flags 0x82010 on trees and bushes alike [log, combined test 2026-12-11]). cover mode
// also needs 0x10 or the static-map set 0x3e and a longest side >= 0.3 m (no litter / lights / balls). The skip list
// (bnd_props_all_skip) is checked first. 1 load, 0 never, -1 no answer yet (no instance / handle gone / resolve off /
// dims not readable): not loaded, asked again next scan.
int extra_verdict_uncached(const ebounds::Obj& o, int& budget);

// performance near props: the verdict depends on the model only (name, archetype flags, dims), so a settled answer is
// kept per model: no lowercasing / name matching per object per scan. -1 (ask again) is not kept.
int extra_verdict(const ebounds::Obj& o, int& budget) {
    State& s = S();
    const auto it = s.pa_verdict.find(o.model);
    if (it != s.pa_verdict.end()) return it->second;
    const int v = extra_verdict_uncached(o, budget);
    if (v >= 0) s.pa_verdict.emplace(o.model, static_cast<int8_t>(v));
    return v;
}

int extra_verdict_uncached(const ebounds::Obj& o, int& budget) {
    State& s = S();
    const ebounds::Cfg& bc = ebounds::cfg();
    if (bc.props_all_skip_keys.count(o.model)) return 0;
    std::string n = ebounds::name_of(o.model);
    for (char& ch : n) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (const std::string& part : bc.props_all_skip_names)
        if (!n.empty() && n.find(part) != std::string::npos) return 0;
    if (propgate::veg_refused(n, 0, bc.props_all_trees) || propgate::small_refused(n)) return 0;  // by name, before any engine read
    auto it = s.pa_flags.find(o.model);
    if (it == s.pa_flags.end()) {
        const uintptr_t fn = s.props_off ? 0 : resolve_fn();
        if (!fn) {
            static bool said = false;
            if (!said) said = true, DLOGW("bnd_props_all: ResolveEntity is off (signature / earlier fault): no extra "
                                          "props load this session");
            s.props_off = true;
            return -1;
        }
        if (budget <= 0) return -1;
        --budget;
        const uintptr_t e = seh_resolve(fn, o.h.lo, o.h.hi);
        if (e == UINTPTR_MAX) {
            s.props_off = true;
            DLOGW("bnd_props_all: ResolveEntity FAULTED: off for this session (no new extra props)");
            return -1;
        }
        const uint64_t inst = e ? read_q(e + 0x38) : 0, arch = inst ? read_q(inst + 8) : 0;
        if (!arch) return -1;
        it = s.pa_flags.emplace(o.model, static_cast<uint32_t>(read_q(arch + 0x28))).first;
    }
    const uint32_t f = it->second;
    if (propgate::veg_refused(n, f, bc.props_all_trees)) return 0;  // unnamed foliage
    if (bc.props_all == 1) return 1;
    if (!((f & 0x10) || f == 0x3e)) return 0;
    if (!model_dims(o.model).ok) {  // dims not readable yet (model streaming?): ask again, don't cache
        s.dims.erase(o.model);
        return -1;
    }
    return model_longest(o.model) >= 0.3f ? 1 : 0;
}

// 2026-12-11 (user): never an extra: our board, anything attached (phones / bags in ped hands, parts on cars or the
// player) and anything GTA does not collide with (our frozen board has collision disabled, ghosts). Ramps are
// skipped earlier (ramps::owns_entity). Two natives per gated extra per scan.
bool extra_excluded(const ebounds::Obj& o) {
    return board::owns_entity(o.h) || ent_bool(nh::IS_ENTITY_ATTACHED, o.h, "IS_ENTITY_ATTACHED") ||
           ent_bool(nh::GET_ENTITY_COLLISION_DISABLED, o.h, "GET_ENTITY_COLLISION_DISABLED");
}

// 2026-12-11 (user): unknown-shape ledger for later RE. An extra that loaded but has neither a file template nor a
// memory shape (memory read settled without one, or memory shapes off) gets no collision; its model gets one row in
// plugins\skate\unknown-shapes.tsv (count = objects met, once per track). Rows are kept in memory and the file is
// rewritten at most every 30 s (ledger_flush), never per frame.
// shortcut: the last <= 30 s of rows are lost when the game closes (no flush at unload), add one if it matters.
void note_unknown_shape(Track& t) {
    State& s = S();
    if (t.ledgered || ebounds::status(t.model) != ebounds::kNone) return;  // a template exists or is still loading
    const auto m = s.mem.find(t.model);
    const bool no_memory_shape = !s.note_prop || s.props_off || (m != s.mem.end() && m->second == propstate::kMemNoShape);
    if (!no_memory_shape) return;  // the memory read may still give a shape, or gave one (a shape with no collision too)
    t.ledgered = true;
    auto [it, fresh] = s.ledger.try_emplace(t.model);
    State::Unknown& u = it->second;
    if (fresh) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char ts[32];
        std::snprintf(ts, sizeof ts, "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                      st.wSecond);
        u.first = ts;
        u.name = ebounds::name_of(t.model);
        u.pos[0] = t.pos.x, u.pos[1] = t.pos.y, u.pos[2] = t.pos.z;
        const auto f = s.pa_flags.find(t.model);
        u.inst = f != s.pa_flags.end();
        u.flags = u.inst ? f->second : 0;
        const Dims& d = model_dims(t.model);
        for (int k = 0; k < 3; ++k) u.dims[k] = d.ok ? d.hi[k] - d.lo[k] : 0.0f;
        DLOGI("props_all unknown shape: %s (%016llX) #%u at (%.1f, %.1f, %.1f): no file template, no memory shape -> no "
              "collision; flags %08X, dims %.2f x %.2f x %.2f (unknown-shapes.tsv)",
              u.name.empty() ? "?" : u.name.c_str(), static_cast<unsigned long long>(t.model), t.id, t.pos.x, t.pos.y,
              t.pos.z, u.flags, u.dims[0], u.dims[1], u.dims[2]);
    }
    ++u.count;
    s.ledger_dirty = true;
}

void ledger_load() {
    State& s = S();
    std::ifstream f(s.ledger_path);
    for (std::string line; std::getline(f, line);) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream in(line);
        std::string key, inst, flags;
        State::Unknown u;
        std::getline(in, key, '\t');
        std::getline(in, u.name, '\t');
        std::getline(in, u.first, '\t');
        in >> u.pos[0] >> u.pos[1] >> u.pos[2] >> inst >> flags >> u.dims[0] >> u.dims[1] >> u.dims[2] >> u.count;
        if (key.empty() || !in) continue;
        u.inst = inst == "yes";
        u.flags = static_cast<uint32_t>(std::strtoul(flags.c_str(), nullptr, 16));
        s.ledger[std::strtoull(key.c_str(), nullptr, 16)] = u;
    }
}

void ledger_flush(ULONGLONG now) {
    State& s = S();
    if (!s.ledger_dirty || now < s.ledger_next || s.ledger_path.empty()) return;
    s.ledger_next = now + 30000;
    s.ledger_dirty = false;
    std::ofstream f(s.ledger_path, std::ios::trunc);
    f << "# vise-skate bnd_props_all: props with no file template and no memory shape (no collision). One row per "
         "model; count = objects met. For RE: find the bound of these models.\n"
         "# key64\tname\tfirst_seen\tx\ty\tz\tinstance\tflags\tdx\tdy\tdz\tcount\n";
    char b[320];
    for (const auto& [k, u] : s.ledger) {
        std::snprintf(b, sizeof b, "%016llX\t%s\t%s\t%.2f\t%.2f\t%.2f\t%s\t%08X\t%.2f\t%.2f\t%.2f\t%u\n",
                      static_cast<unsigned long long>(k), u.name.c_str(), u.first.c_str(), u.pos[0], u.pos[1], u.pos[2],
                      u.inst ? "yes" : "no", u.flags, u.dims[0], u.dims[1], u.dims[2], u.count);
        f << b;
    }
    if (!f) DLOGW("unknown-shapes.tsv: write failed (%ls)", s.ledger_path.c_str());
}

// Memory shape triangles the runtime read for the model, else 0.
int mem_tris(uint64_t model) {
    const auto it = S().mem.find(model);
    return it != S().mem.end() && it->second > 0 ? it->second : 0;
}

// 2026-12-11 (user: a half-broken bridge gate arm still collided where its broken piece was): each scan, every object
// of a model whose memory shape is in use asks the runtime whether its own composite lost children (a fragment piece
// broke off); if so the body is sent with the object's own shape key (send loop). Logged when that state changes.
void note_instance(void* rt, Track& t, const ebounds::Obj& o) {
    State& s = S();
    if (!s.note_inst || s.props_off || !rt || mem_tris(o.model) <= 0) return;
    const uintptr_t fn = resolve_fn();
    const uintptr_t e = fn ? seh_resolve(fn, o.h.lo, o.h.hi) : 0;
    if (e == UINTPTR_MAX) {
        s.props_off = true;
        DLOGW("live prop shapes: ResolveEntity FAULTED: off for this session (cached shapes and boxes only)");
        return;
    }
    if (!e) return;
    uint32_t parts = 0;
    const uint32_t key = s.note_inst(rt, static_cast<uint32_t>(o.model), e, o.pos.x, o.pos.y, o.pos.z, &parts);
    const bool interesting = (parts & 0x8000FFFFu) != 0 || key != 0;
    if (key != t.inst_key || (parts != t.inst_parts && (interesting || t.inst_parts & 0x8000FFFFu))) {
        char src[64];
        if (key) std::snprintf(src, sizeof src, "this object's own memory shape (key %08X)", key);
        DLOGI("fragment %s #%u at (%.2f, %.2f, %.2f): %u of %u parts broken%s -> collision from %s", ebounds::name_of(t.model),
              t.id, o.pos.x, o.pos.y, o.pos.z, parts & 0xFFFFu, (parts >> 16) & 0x7FFFu,
              parts & 0x80000000u ? " (own bound)" : "", key ? src : "the model's shape");
    }
    t.inst_key = key;
    t.inst_parts = parts;
}

// 2026-12-11 (user, build d: "lifted the bridge up halfway, but the collisions are for the bridge a little higher"):
// an object's own memory shape is read at its live pose (child matrices +0x78), and a mover posed from its hinge bone
// is turned by that bone too: the lifted leaf collided at twice its angle (hit normals ~34 deg at 16.6 deg). Such a
// mover uses the model's shape (read lowered, verdict Matched) unless a piece broke off.
// shortcut: a hinge mover with a broken piece still turns twice; strip the pose from its own shape if that shows up.
bool own_shape(const Track& t) { return mover::use_own_shape(t.inst_key, t.hinge >= 0, t.inst_parts); }

// Full scan every bnd_props_ms: refresh handles, add new props (nearest first, bnd_props_max), count misses.
// the game's own object list confirms cached lip spots. Every scanned object (before the bnd_props_all gate, which
// tracks only a few metres around / ahead of the skater) of a cached spot's model at its place keeps the spot alive.
constexpr float kNearScanM = 10.0f;  // the second scan's radius when the game's list is full

void lip_sighted(uint64_t model, const vise::Vec3& p, ULONGLONG now) {
    State& s = S();
    const auto it = s.lips_by_model.find(model);
    if (it == s.lips_by_model.end()) return;
    for (const uint64_t id : it->second) {
        const auto l = s.lips.find(id);
        if (l != s.lips.end() && dist3(l->second.origin, p) < 0.5f) l->second.confirmed = now;
    }
}

void scan_props(const vise::Vec3& me, ULONGLONG now, void* rt) {
    State& s = S();
    const ebounds::Cfg& bc = ebounds::cfg();
    if (!bc.on || !bc.props || !finite3(me)) return;
    ebounds::ScanJob& job = s.scan_job;
    if (!job.active) {
        // interaction reach: standing still (under 1 m/s), the scan (10-20 ms spikes) runs every 2 s;
        // moving again brings the next one within bnd_props_ms
        const float sp = finite3({s.sk_vel.x, s.sk_vel.y, s.sk_vel.z})
                             ? std::sqrt(s.sk_vel.x * s.sk_vel.x + s.sk_vel.y * s.sk_vel.y + s.sk_vel.z * s.sk_vel.z)
                             : 99.0f;
        const ULONGLONG every = static_cast<ULONGLONG>(sp < 1.0f ? std::max(bc.props_ms, 2000) : bc.props_ms);
        if (s.next_obj_scan > now + every) s.next_obj_scan = now + every;
        if (now < s.next_obj_scan) return;
        s.next_obj_scan = now + every;
        // shortcut: the scan reads at most 256 entities (enumeration order) within bnd_props_radius; a denser spot
        // loses some, upgrade to a second small scan centred ahead if pa_seen sits at the cap
        if (!ebounds::scan_begin(me, bc.props_radius, bc.props_all ? 256 : std::max(bc.props_max * 4, 64), job)) {
            ++s.sec.o_scan_fail;  // a failed scan counts no misses
            return;
        }
        s.notes_left = 4;  // live prop shapes: a model's read is a few hundred us; bounded per scan
        s.scan_taken.clear();
        s.scan_counts[0] = s.scan_counts[1] = 0;  // bnd_props_all: tracked listed props / extras
        for (const auto& kv : s.tracks)
            if (kv.second.obj) ++s.scan_counts[kv.second.extra];
        s.scan_cover_budget = 16;  // engine resolves per scan for models whose archetype flags are not read yet
        ++s.sec.o_scans;
    }
    // the whole list in this tick. Spread over ticks (64 entries a tick) the itemset broke: the first scan
    // gave 131 of 256 and every later scan 0 entities, so no prop loaded for the session.
    // An itemset lives within one tick: never keep one across ticks.
    std::vector<ebounds::Obj> objs;
    const int step = ebounds::scan_step(job, 1 << 30, objs, true);
    if (step < 0) {
        ++s.sec.o_scan_fail;  // a failed scan counts no misses
        s.scan_taken.clear();
        return;
    }
    // the game's query returns at most 256 entities, in its own order, not nearest first. At the cap a second, small
    // scan around the skater (same tick) makes sure what is near is seen; its objects not already listed are added.
    if (job.count >= 256) {
        ++s.sec.o_scan_capped;
        s.sec.capped_at = me;
        std::vector<ebounds::Obj> close_objs;
        if (ebounds::scan_objects(me, kNearScanM, 256, close_objs)) {
            for (const ebounds::Obj& o : close_objs) {
                bool dup = false;
                for (const ebounds::Obj& x : objs)
                    if (x.h.lo == o.h.lo && x.h.hi == o.h.hi) {
                        dup = true;
                        break;
                    }
                if (!dup) objs.push_back(o), ++s.sec.o_near_added;
            }
        }
    }
    // 2026-12-14 (owner) bridge sites: a 2 m scan at each active site's origin (never capped) finds its entity, however
    // far or dense; its movers join the list once (by handle), bind in obj_new and are refreshed like any listed prop
    for (const bsite::Site& st : s.sites) {
        if (!st.active) continue;
        std::vector<ebounds::Obj> at;
        ++s.sec.site_scans;
        if (!ebounds::scan_objects({st.o[0], st.o[1], st.o[2]}, bsite::kScanR, 8, at)) continue;
        for (const ebounds::Obj& o : at) {
            if (o.model != st.model) continue;
            bool dup = false;
            for (const ebounds::Obj& e : objs) dup = dup || (e.h.lo == o.h.lo && e.h.hi == o.h.hi);
            if (!dup) objs.push_back(o), ++s.sec.site_found;
        }
    }
    const SvVec3 v = s.sk_vel;
    auto gate = [&](const vise::Vec3& p, float slack) {
        return propgate::in_gate(p.x - me.x, p.y - me.y, p.z - me.z, v.x, v.y, v.z, bc.props_all_near,
                                 bc.props_all_ahead_s, slack);
    };
    int& cover_budget = s.scan_cover_budget;
    s.sec.objects_listed += static_cast<uint32_t>(objs.size());
    s.sec.o_found += static_cast<uint32_t>(objs.size());
    std::sort(objs.begin(), objs.end(),
              [&](const ebounds::Obj& a, const ebounds::Obj& b) { return dist3(a.pos, me) < dist3(b.pos, me); });
    int* counts = s.scan_counts;  // bnd_props_max each
    std::vector<const Track*>& taken = s.scan_taken;
    for (const ebounds::Obj& o : objs) {
        if (ramps::owns_entity(o.h)) continue;  // 2026-12-09 forge: ramps.cpp sends its exact triangles (no double)
        lip_sighted(o.model, o.pos, now);  // the game still has it there
        if (o.extra) {  // 2026-12-11 bnd_props_all: kept inside the wide gate, loaded inside the narrow one
            ++s.sec.pa_seen;
            if (!gate(o.pos, 1.5f)) continue;  // an unmatched loaded one is dropped below
            // the model's verdict (cached per model) first, then the two per-object natives
            if (extra_verdict(o, cover_budget) != 1) {
                ++s.sec.pa_refused;
                continue;
            }
            if (extra_excluded(o)) {
                ++s.sec.pa_excluded;
                continue;
            }
        }
        Track* t = obj_match(o, s.cfg.obj_match_m, taken, now);
        if (!t && o.extra && !gate(o.pos, 1.0f)) continue;
        if (t) {
            (t->h.lo == o.h.lo && t->h.hi == o.h.hi ? s.sec.o_by_handle : s.sec.o_by_place) += 1;
            obj_refresh(*t, o, now);
        } else if (counts[o.extra] < bc.props_max || ebounds::tier(o.model) == mover::kMover) {  // 2026-12-10 (user): movers always
            t = obj_new(o, now);
            ++counts[o.extra];
            ++s.sec.o_new;
        } else if (obj_evict_farther(dist3(o.pos, me), taken, now, o.extra)) {  // 2026-12-09 dynobj2: nearest props first
            t = obj_new(o, now);
            ++s.sec.o_new;
            ++s.sec.o_evicted;
        } else {
            ++s.sec.o_capped;
            continue;
        }
        taken.push_back(t);
        note_prop(rt, o);  // 2026-12-11 live prop shapes
        note_instance(rt, *t, o);  // 2026-12-11 damaged fragments
    }
    if (step == 0) return;  // more of the scan next tick; misses once all of it was read
    // misses: a tracked prop well inside the scan radius that no scanned object matched
    for (auto it = s.tracks.begin(); it != s.tracks.end();) {
        Track& t = it->second;
        if (!t.obj || std::find(taken.begin(), taken.end(), &t) != taken.end()) {
            ++it;
            continue;
        }
        const float d = dist3(t.pos, me);
        if (!job.cut && t.extra && !following(t, now)) {  // bnd_props_all: left the gate (or the scan): unload now
            ++s.sec.pa_dropped;
            const auto next = std::next(it);
            obj_erase(it, "left the bnd_props_all gate", now);
            it = next;
            continue;
        }
        if (d > keep_reach(t)) {
            ++s.sec.o_drop_range;
            const auto next = std::next(it);
            obj_erase(it, "out of range", now);
            it = next;
            continue;
        }
        // inside the radius the scan covered (centred where it began: it spans a few ticks)
        if (!job.cut && dist3(t.pos, job.at) < bc.props_radius - 1.0f && !following(t, now)) {  // a pushed prop: own scans
            ++s.sec.o_missed;
            if (++t.miss >= s.cfg.obj_miss_scans) {
                ++s.sec.o_drop_miss;
                const auto next = std::next(it);
                obj_erase(it, "not in the last scans (gone / streamed out / model swapped)", now);
                it = next;
                continue;
            }
        }
        ++it;
    }
}

// The handle and pose of `t` are from this tick: its scan or a handle_resolves.
bool fresh_this_tick(const Track& t) {
    const uint64_t tick = S().dyn_ticks;
    return t.scanned_tick == tick || t.resolved_tick == tick;
}

// Another prop track was given `h` this tick, so `h` names that prop.
bool handle_taken_by_other(const Track& self, const vise::NativeHandle& h) {
    for (const auto& kv : S().tracks) {
        const Track& u = kv.second;
        if (&u != &self && u.obj && u.h.lo == h.lo && u.h.hi == h.hi && fresh_this_tick(u)) return true;
    }
    return false;
}

// How far `p` is from the nearest other track of self's model (INFINITY: none).
float nearest_other_track_m(const Track& self, const vise::Vec3& p) {
    float nearest = INFINITY;
    for (const auto& kv : S().tracks) {
        const Track& u = kv.second;
        if (&u != &self && u.obj && u.model == self.model) nearest = std::min(nearest, dist3(u.pos, p));
    }
    return nearest;
}

float follow_radius(const Track& t) { return impulse::follow_radius_m(t.speed, S().cfg.follow_scan_ms); }

bool names_tracked_prop(const Track& t, const vise::NativeHandle& h, const vise::Vec3& p) {
    return impulse::names_tracked_prop(dist3(p, t.pos), follow_radius(t), handle_taken_by_other(t, h),
                                       nearest_other_track_m(t, p));
}

// Focused scan around one prop (a mover): a fresh handle + live pose for this tick. False: not found.
bool obj_follow(Track& t, ULONGLONG now) {
    State& s = S();
    ++s.sec.o_follow_scans;
    std::vector<ebounds::Obj> objs;
    if (!ebounds::scan_objects(t.pos, follow_radius(t), 32, objs)) return false;
    const ebounds::Obj* best = nullptr;  // the same model nearest to where `t` was
    float bd = INFINITY;
    for (const ebounds::Obj& o : objs) {
        if (o.model != t.model || !names_tracked_prop(t, o.h, o.pos)) continue;
        const float d = dist3(o.pos, t.pos);
        if (d < bd) bd = d, best = &o;
    }
    if (!best) return false;
    obj_refresh(t, *best, now);
    return true;
}

// The existing handle still names this prop: it exists, has the model, and its pose passes names_tracked_prop, as
// obj_follow would judge it. A resting prop is not live-checked each tick, so "not live" often only means nobody
// looked. Cheaper than a focused scan (3 natives); the pose it read stands for the rest of the tick (resolved_tick).
bool handle_resolves(Track& t) {
    if (fresh_this_tick(t)) return true;
    if (!t.h.valid() || t.stale) return false;
    if (!ent_bool(nh::DOES_ENTITY_EXIST, t.h, "DOES_ENTITY_EXIST")) return t.stale = true, false;
    vise::NativeCall mc;
    mc.push_handle(t.h);
    if (!(nat(nh::GET_ENTITY_MODEL, mc, "GET_ENTITY_MODEL") && mc.return_u64(0) == t.model)) return t.stale = true, false;
    const vise::Vec3 p = coords(t.h);
    if (!finite3(p) || !names_tracked_prop(t, t.h, p)) return t.stale = true, false;
    t.pos = p;
    t.live = true;
    t.resolved_tick = S().dyn_ticks;
    release_held_if_moved(t);
    return true;
}

constexpr ULONGLONG kSampleMs = 100, kFollowMs = 300, kFollowMaxMs = 3000;

// The one place the plugin hands the runtime's impulse to GTA. J is the plain sum of the exchanged momentum of this tick
// (N s, GTA world), P its impulse-weighted contact point; nothing is clamped, scaled or rate-limited here: the Skate
// solve already used the game's mass. It goes in as an external impulse (react::apply_world_impulse), so GTA itself
// wakes a sleeping prop, uproots a map prop past the game's own threshold or leaves a fixture standing.
//
// Fixtures are found from game state: a prop not held is sampled (linear and rotational velocity, position) on every
// tick for kSampleMs after the push, before friction can stop it; impulse::verdict decides (pure, tested). If GTA did
// not move it although the horizontal push implied a speed change friction cannot have removed in that window, the
// track is held (sent HELD: immovable in the solve). A held prop still gets every push, unsampled: the regular scan
// frees it once it finds it moved (release_held_if_moved), so a harder push can still uproot it. A prop that did move
// is followed (re-found by focused scans) while it moves, so its body is not left at the pose it had before the push.
void apply_impulse(Track& t, const impulse::Apply& a, ULONGLONG now, int& follow_budget) {
    State& s = S();
    sync_held(t);
    if (track_flags(t) & SV_BODY_NO_REPLY)
        return;  // a script owns it / a mover: the runtime reports its rows flagged, as records only
    const vise::Vec3 jv{a.jx, a.jy, a.jz};
    const float jm = std::sqrt(jv.x * jv.x + jv.y * jv.y + jv.z * jv.z);
    if (!(jm > 0.0f) || !std::isfinite(jm)) return;
    if (t.obj && !handle_resolves(t)) {  // stale handle: re-find it now
        if (follow_budget <= 0 || (--follow_budget, !obj_follow(t, now))) {
            ++s.sec.imp_skipped;
            return;
        }
    }
    const vise::Vec3 origin = t.obj ? t.pos : coords(t.h);
    const vise::Vec3 off = finite3(origin) ? vise::Vec3{a.px - origin.x, a.py - origin.y, a.pz - origin.z} : vise::Vec3{0, 0, 0};
    const bool ok = react::apply_world_impulse(t.h, jv, off, jm >= kAudibleImpulseNs);
    const bool held = held_by_gta(t);
    ++s.sec.imp_applied;
    if (held) ++s.sec.imp_held;
    if (s.cfg.log_verbose && now >= t.next_imp_log) {
        t.next_imp_log = now + 1000;
        DLOGI("apply impulse: %s #%u %s J (%.1f, %.1f, %.1f) |%.1f| N s at offset (%.2f, %.2f, %.2f), mass %.1f kg%s%s",
              kind_name(t.kind), t.id, ebounds::name_of(t.model), jv.x, jv.y, jv.z, jm, off.x, off.y, off.z, t.mass_kg,
              held ? ", held by GTA so far" : "", ok ? "" : " CALL FAILED");
    }
    if (ok && t.kind == kKindObject) {
        t.still_since = 0;  // its rails drop while it moves
        t.pushed_tick = s.dyn_ticks;
        if (!held && !t.rb_active && t.mass_kg > 0.0f && finite3(t.pos)) {  // judge one impulse at a time
            t.rb_active = true;
            t.rb_end = now + kSampleMs;
            t.rb_follow_cap = now + kFollowMaxMs;
            t.rb_pos = t.pos;
            t.rb_apply = a;
            t.rb_mass = t.mass_kg;
            t.rb_obs = {};
        }
    }
}

// Per tick: sample the pushed props. A handle of a map prop names it only in the tick its scan ran (a tick later
// DOES_ENTITY_EXIST reads 0 and GET_ENTITY_COORDS (0, 0, 0)), so a handle not from this tick is proved again
// (handle_resolves) before it is read, and re-found by a focused scan when it no longer names the prop (every tick
// while sampling, every dyn_obj_follow_scan_ms while following a moving one).
void impulse_readback_tick(ULONGLONG now) {
    State& s = S();
    int budget = kFollowBudget;
    for (auto& kv : s.tracks) {
        Track& t = kv.second;
        if (!t.obj || !following(t, now)) continue;
        if (t.rb_active && now >= t.rb_end + kFollowMs) {  // hard deadline: a starved track gives up
            t.rb_active = false;
            ++s.sec.imp_rb_skipped;
            continue;
        }
        if (!handle_resolves(t)) {  // stale: a focused re-find
            if (!t.rb_active && now < t.next_follow) continue;
            if (budget-- <= 0) continue;
            t.next_follow = now + static_cast<ULONGLONG>(s.cfg.follow_scan_ms);
            if (!obj_follow(t, now)) continue;
        }
        const vise::Vec3 p = t.pos;  // this tick's, from the scan, the re-find or handle_resolves
        vise::NativeCall c;
        c.push_handle(t.h);
        c.push_i32(-1);
        const vise::Vec3 lv = nat(nh::GET_ENTITY_VELOCITY, c, "GET_ENTITY_VELOCITY") ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
        const vise::Vec3 av = ent_v3(nh::GET_ENTITY_ROTATION_VELOCITY, t.h, "GET_ENTITY_ROTATION_VELOCITY");
        if (!finite3(lv) || !finite3(av) || !finite3(p)) continue;  // the deadline above ends a track that never reads
        const float lin = std::sqrt(lv.x * lv.x + lv.y * lv.y + lv.z * lv.z);
        const float ang = std::sqrt(av.x * av.x + av.y * av.y + av.z * av.z);
        if (t.rb_active) {
            t.rb_obs.add(lin, ang, dist3(p, t.rb_pos));
            if (now < t.rb_end) continue;
            t.rb_active = false;
            const impulse::Verdict v = impulse::verdict(t.rb_apply, t.rb_mass, t.rb_obs);
            const float jm = std::sqrt(t.rb_apply.jx * t.rb_apply.jx + t.rb_apply.jy * t.rb_apply.jy +
                                       t.rb_apply.jz * t.rb_apply.jz);
            if (s.cfg.log_verbose)
                DLOGI("impulse readback: %s #%u: %.1f N s on %.1f kg (%.2f m/s): seen at most %.2f m/s, %.2f rad/s, "
                      "%.3f m -> %s",
                      ebounds::name_of(t.model), t.id, jm, t.rb_mass, t.rb_mass > 0.0f ? jm / t.rb_mass : 0.0f,
                      t.rb_obs.max_lin, t.rb_obs.max_ang, t.rb_obs.moved,
                      v == impulse::Verdict::Held ? "held" : v == impulse::Verdict::Moved ? "moved" : "no verdict");
            const bool held = impulse::held_after(t.held_gta, v);
            if (held && !t.held_gta) {
                DLOGI("prop held by GTA: %s did not move under %.1f N s (mass %.1f kg)", ebounds::name_of(t.model), jm,
                      t.rb_mass);
                t.held_pos = t.rb_pos;
            }
            t.held_gta = held;
            t.held_model = t.model;
            t.held_inst = t.inst_key;
            if (v == impulse::Verdict::Moved) t.rb_follow_until = std::min(now + kFollowMs, t.rb_follow_cap);
        } else if (lin > impulse::kMeasureTolMps || ang > impulse::kMeasureTolRadS) {
            t.rb_follow_until = std::min(now + kFollowMs, t.rb_follow_cap);  // still moving: keep following
        } else {
            t.rb_follow_until = 0;
        }
    }
}

// ---- 2026-12-10 (user): movers (bridge decks / barriers) ----------------------------------------------------------
void log_move(const Track& t, const char* what, const mover::Pose& now_pose) {
    const mover::Delta d = mover::delta(t.start, now_pose, 0);
    char hg[96] = "";  // 2026-12-11 (user): hinge movers
    if (t.hinge >= 0)
        std::snprintf(hg, sizeof hg, "; hinge bone %d at %.2f deg, tip bone %d drift %.2f m", t.hinge, t.hinge_deg,
                      t.tip, t.tip_drift);
    DLOGI("mover #%u %s %s at (%.2f, %.2f, %.2f): moved %.3f m, turned %.2f deg (yaw %+.2f, pitch %+.2f, roll %+.2f) "
          "in %llu ms; speed %.2f m/s, turn %.2f deg/s%s",
          t.id, ebounds::name_of(t.model), what, now_pose.o[0], now_pose.o[1], now_pose.o[2], d.moved_m, d.angle_deg,
          d.dypr[0], d.dypr[1], d.dypr[2], static_cast<unsigned long long>(t.moved_at - t.move_start),
          std::sqrt(t.vlin[0] * t.vlin[0] + t.vlin[1] * t.vlin[1] + t.vlin[2] * t.vlin[2]),
          std::sqrt(t.vang[0] * t.vang[0] + t.vang[1] * t.vang[1] + t.vang[2] * t.vang[2]) * 57.29578f, hg);
}

// After a live make_body: compare with the reference pose (the last read that showed motion, or <= 1 s old), derive
// the velocity from the change (instead of GET_ENTITY_VELOCITY / the unverified rotation-velocity native: a moving
// deck must carry the skater) and log the motion. The reference only moves on when the change passes 1 cm / 0.2 deg,
// so a slow deck (a few deg/s, under 0.2 deg per tick) is still seen.
void mover_read(Track& t, SvDynamicBody& b, ULONGLONG now) {
    State& s = S();
    mover::Pose p;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) p.ax[i][k] = t.ax[i][k];
    p.o[0] = t.origin.x, p.o[1] = t.origin.y, p.o[2] = t.origin.z;
    if (!t.have_ref) {
        t.ref = p, t.ref_t = now, t.have_ref = true;
    } else {
        const mover::Delta d = mover::delta(t.ref, p, static_cast<float>(now - t.ref_t) / 1000.0f);
        if (mover::moved(d)) {
            for (int k = 0; k < 3; ++k) t.vlin[k] = d.lin[k], t.vang[k] = d.ang[k];
            t.moved_at = now;
            if (!t.moving) {
                t.moving = true;
                t.move_start = now;
                t.start = t.ref;
                t.next_move_log = now + 2000;
                log_move(t, "STARTS MOVING", p);
            } else if (now >= t.next_move_log) {
                t.next_move_log = now + 2000;
                log_move(t, "moving", p);
            }
            t.next_pose = std::min(t.next_pose, now + static_cast<ULONGLONG>(s.cfg.mover_ms));  // back to fast
            t.ref = p, t.ref_t = now;
        } else if (now - t.ref_t > 1000) {  // still for a second: no velocity
            for (int k = 0; k < 3; ++k) t.vlin[k] = 0, t.vang[k] = 0;
            t.ref = p, t.ref_t = now;
        }
    }
    // the runtime puts the contact body at the box centre: the velocity there is v(origin) + w x (centre - origin)
    const float r[3] = {b.fallback.center.x - p.o[0], b.fallback.center.y - p.o[1], b.fallback.center.z - p.o[2]};
    const float* w = t.vang;
    b.linear_velocity = {t.vlin[0] + w[1] * r[2] - w[2] * r[1], t.vlin[1] + w[2] * r[0] - w[0] * r[2],
                         t.vlin[2] + w[0] * r[1] - w[1] * r[0]};
    b.angular_velocity = {w[0], w[1], w[2]};
}

// Per tick: a mover whose handle went stale is re-found (focused scan, obj_follow) every
// dyn_mover_ms while it moved in the last dyn_mover_idle_ms, else every bnd_props_ms; at most dyn_mover_max_per_tick
// re-finds a tick. Logs when a mover stops.
void mover_tick(ULONGLONG now) {
    State& s = S();
    int budget = s.cfg.mover_max_per_tick;
    for (auto& kv : s.tracks) {
        Track& t = kv.second;
        if (!t.obj || t.tier != mover::kMover) continue;
        if (t.moving && now - t.moved_at >= static_cast<ULONGLONG>(s.cfg.mover_idle_ms)) {
            t.moving = false;
            log_move(t, "STOPPED", t.ref);
        }
        if (now < t.next_pose || budget <= 0) continue;
        t.next_pose = mover::next_read(now, t.moved_at, s.cfg.mover_ms, s.cfg.mover_idle_ms, ebounds::cfg().props_ms);
        if (t.scanned_tick == s.dyn_ticks || (t.live && !t.stale)) continue;  // the handle still resolves: read this tick anyway
        --budget;
        ++s.sec.m_reads;
        if (!obj_follow(t, now)) ++s.sec.m_lost;
    }
}

// The prop's body this tick: from its live pose, else the last one (the prop did not move while its handle is
// stale). False = not sent (why_absent says why).
// performance near chairs etc.: a plain prop at rest is not re-read every tick (8 natives each:
// DOES_ENTITY_EXIST, model, coords, velocity, 4 offsets): still for 1 s, not touched for 2 s.
// The prop scan (bnd_props_ms) still reads its position: moved > 1 cm -> a full read, and the speed wakes it.
bool resting(const Track& t, ULONGLONG now) {
    return t.obj && t.tier == mover::kProp && t.have_body && t.axes_ok && t.still_since && now - t.still_since >= 1000 &&
           !t.rb_active && (!t.last_hit || now - t.last_hit > 2000);
}

bool obj_body(Track& t, SvDynamicBody& b, ULONGLONG now) {
    State& s = S();
    bool ok = false;
    // 2026-12-10 (user): a fixed prop is read once; a scan that finds it displaced (> 1 cm) reads it again
    const bool rest = resting(t, now);
    const bool fixed_same = (t.tier == mover::kFixed || rest) && t.have_body && dist3(t.pos, t.origin) < 0.01f;
    if (rest && !fixed_same && t.live) ++s.sec.r_woke;
    if (t.live && !fixed_same) {
        ok = make_body(t, b, false);
        if (ok && t.tier == mover::kMover) mover_read(t, b, now);
        if (ok) t.body = b, t.have_body = true;
    }
    if (fixed_same) ++(rest ? s.sec.r_reused : s.sec.f_reused);
    if (!ok && t.have_body) {
        b = t.body;
        // 2026-12-10 (user): a mover keeps its derived turn speed between reads (zeroed by mover_read after 1 s still)
        const bool keep_v = t.tier == mover::kMover && now - t.ref_t <= 1000;
        if (!keep_v) {
            b.linear_velocity = {0, 0, 0};
            b.angular_velocity = {0, 0, 0};
        }
        if (ebounds::cfg().on) {  // template loads are budgeted per tick: the status may have changed
            t.exact = ebounds::status(t.model) == ebounds::kReady || mem_tris(t.model) > 0 || cached_tris(t.model) > 0;
            b.model_hash = static_cast<uint32_t>(t.model);  // always sent; the runtime decides (bake, cache, live)
        }
        ++s.sec.o_reused;
        ok = true;
    }
    if (!ok) {
        t.why_absent = t.live ? "body refused (model box unusable / bad axes)" : "no pose yet";
        return false;
    }
    return true;
}

// ---- 2026-12-11 (user, drawbridge: "once we detect that it's not moving after a few seconds ... treat it as a regular
// static object instead of an entity ... When it does start moving, detect that"): bridge-static ---------------------
// the static copy is the runtime's own: the model it installed for the body, posed at the body's last sent pose
// (sv_get_static_copy), so static and dynamic collision are the same shape (the file template could be posed
// differently from the memory shape in use: a gate arm, memory raised while the file is lowered). It is fetched at
// promotion (`promote_check`). A bridge site's entity has no copy of its own: its site emits the site's file template
// (`append_static`). Returns why a mover may not go static now (null: it may).
constexpr const char* kNoSiteTemplate = "no raw file template";
constexpr const char* kOwnDamagedShape = "own damaged shape";
constexpr const char* kNoPose = "no pose";
constexpr const char* kShapeUnread = "the runtime's static copy is not read yet";
constexpr const char* kShapeDiffers = "the runtime's shape is not the file template";
const char* static_refusal(const Track& t) {
    State& s = S();
    if (t.site >= 0) {
        const ebounds::Model* m = ebounds::model(t.model);
        if (!m || m->tris.empty() || m->rejected) return kNoSiteTemplate;
    }
    if (own_shape(t)) return kOwnDamagedShape;  // its key changes when another piece breaks off
    if (!t.axes_ok || !t.have_body) return kNoPose;
    if (!s.installed_gen) return "runtime has no sv_installed_host_generation";  // else both channels for good
    if (t.site < 0 && !s.static_copy) return "runtime has no sv_get_static_copy";
    return nullptr;
}

// A bound bridge site entity's refusal as the site reads it (bsite::on_bound): template or pose not read yet (wait),
// a damaged shape or a runtime shape that is not the file template (the site's file-template copy is wrong), anything
// else not decided yet, or none (file-true).
bsite::File site_file(const char* no) {
    if (no == kNoSiteTemplate || no == kNoPose) return bsite::File::kNoPose;
    if (no == kOwnDamagedShape || no == kShapeDiffers) return bsite::File::kRefused;
    return no ? bsite::File::kPending : bsite::File::kTrue;
}

// ---- 2026-12-14 (owner) bridge sites: bridges.tsv (game placements, generated) + bridge_poses.tsv (settled poses) ----
// shortcut: bridges.tsv comes from the 2026-12-10 bridges scan (extracted/_analysis/engine-decomp/2026-12-14-bridge11/
// make_bridges_tsv.py), not from setup; have vise-skate-gen entity-bounds write it from placements.sqlite before a release
void load_sites() {
    State& s = S();
    s.sites.clear();
    std::ifstream f(ebounds::dir() + L"\\bridges.tsv");
    std::string line;
    bsite::Site st;
    while (std::getline(f, line))
        if (bsite::parse_site(line, st)) s.sites.push_back(st);
    std::ifstream c(ebounds::dir() + L"\\bridge_poses.tsv");
    uint32_t cached = 0;
    while (std::getline(c, line)) {
        uint64_t model = 0;
        float o[3];
        mover::Pose p;
        if (!bsite::parse_cache(line, model, o, p)) continue;
        for (bsite::Site& x : s.sites)
            if (bsite::apply_cache(x, model, o, p)) {
                ++cached;
                break;
            }
    }
    DLOGI("bridge sites: %zu from bridges.tsv (%u with a cached pose from bridge_poses.tsv), active within %.0f m "
          "(wcache_radius), off past %.0f m%s", s.sites.size(), cached, s.site_on, s.site_on + bsite::kOffExtra,
          s.sites.empty() ? ": none (no bridges.tsv in the bounds cache): bridges are found by the prop scan only" : "");
}

// Rewritten whole (tmp + rename) when a site settles in a new pose: a few dozen lines, rare.
void save_site_poses() {
    const State& s = S();
    const std::wstring path = ebounds::dir() + L"\\bridge_poses.tsv", tmp = path + L".tmp";
    std::string body =
        "# vise-skate bridge sites: settled pose per site (model key, site origin, axes right / forward / up, origin); "
        "written by the plugin, delete to fall back to the placement poses\n";
    for (const bsite::Site& st : s.sites)
        if (st.cached) body += bsite::cache_line(st);
    bool ok = false;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(body.data(), static_cast<std::streamsize>(body.size()));
        f.close();
        ok = !f.fail();
    }
    // 2026-12-14 (review finding 4): a short tmp (full disk, I/O error) must not replace a good cache
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    ok = ok && GetFileAttributesExW(tmp.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeHigh == 0 &&
         fa.nFileSizeLow == body.size();
    if (!ok) {
        DLOGW("bridge sites: writing %ls failed (stream or size, %zu bytes expected): the old bridge_poses.tsv is kept, "
              "this session's settled poses stay in memory only", tmp.c_str(), body.size());
        DeleteFileW(tmp.c_str());
        return;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        DLOGW("bridge sites: cannot replace %ls (error %lu): the old file is kept", path.c_str(), GetLastError());
}

// Each tick: reach (with hysteresis) and the template load (ebounds' per-tick budget).
void sites_tick(const vise::Vec3& me) {
    State& s = S();
    for (size_t i = 0; i < s.sites.size(); ++i) {
        bsite::Site& st = s.sites[i];
        const bool on = bsite::next_active(st.active, std::hypot(st.o[0] - me.x, st.o[1] - me.y), s.site_on);
        if (on != st.active) {
            st.active = on;
            st.gen = 0;  // out of the push while off: its copy is sent again before an entity may leave the send
            DLOGI("bridge site %zu %s %s at %.0f m (%s pose%s)", i, st.name.c_str(), on ? "ACTIVE" : "off",
                  std::hypot(st.o[0] - me.x, st.o[1] - me.y), st.cached ? "cached" : "placement",
                  st.dyn ? ", dynamic" : "");
        }
        if (st.active) ebounds::status(st.model);
    }
}

bool site_emits(const bsite::Site& st) { return bsite::emits(st, ebounds::model(st.model) != nullptr); }

// The runtime's static copy of `t` (sv_get_static_copy by its body tag): empty when the runtime has none (no installed
// model, or the body was not in its latest send) or the call faulted.
std::vector<SvHostTri> fetch_static_copy(void* rt, const Track& t) {
    State& s = S();
    std::vector<SvHostTri> out;
    if (!s.static_copy || !rt) return out;
    const uint32_t tag = t.body.fallback.tag;
    uint32_t n = 0;
    auto count = [&] { n = s.static_copy(rt, tag, nullptr, 0); };
    if (!guarded(count) || n == 0 || n > (1u << 20)) return out;
    out.resize(n);
    uint32_t got = 0;
    auto fill = [&] { got = s.static_copy(rt, tag, out.data(), n); };
    if (!guarded(fill) || got != n) out.clear();  // the runtime's latest job changed between the calls: next tick
    return out;
}

// A bound site entity's shape, decided once per bind (bsite::shape_check, bsite::kept_shape): the runtime's static
// copy of its body and the site's file template, both boxed in the body's frame at its last sent pose (the runtime
// poses the copy at a sent body's position and axes: HostBody::point). Null: the file template is the shape the
// runtime uses.
const char* site_shape_refusal(void* rt, const Track& t, bsite::Site& site, ULONGLONG now) {
    if (site.shape == bsite::File::kPending && !t.moving) {
        bsite::Box copy, file;
        for (const SvHostTri& tri : fetch_static_copy(rt, t))
            for (const SvVec3& w : {tri.a, tri.b, tri.c}) {
                const float wp[3] = {w.x, w.y, w.z};
                float l[3];
                bsite::to_frame(t.sent_pose, wp, l);
                bsite::grow(copy, l);
            }
        const ebounds::Model& m = *ebounds::model(t.model);  // static_refusal: the site's template is loaded
        for (size_t i = 0; i + 3 <= m.tris.size(); i += 3) bsite::grow(file, &m.tris[i]);
        float gap = 0;
        const ULONGLONG still_ms = now - std::max(t.moved_at, t.first_listed);
        site.shape = bsite::kept_shape(bsite::shape_check(copy, file, &gap), t.moving, still_ms,
                                       static_cast<uint64_t>(S().cfg.mover_idle_ms));
        if (site.shape != bsite::File::kPending)
            DLOGI("bridge site %d %s: entity #%u %s (%016llX) runtime shape %s its file template, largest box face gap "
                  "%.2f m (tolerance %.2f m)%s", t.site, site.name.c_str(), t.id, ebounds::name_of(t.model),
                  static_cast<unsigned long long>(t.model), site.shape == bsite::File::kTrue ? "matches" : "DIFFERS from",
                  gap, bsite::kShapeBoxTolM, site.shape == bsite::File::kTrue ? "" : ": the site stays dynamic");
    }
    if (site.shape == bsite::File::kTrue) return nullptr;
    return site.shape == bsite::File::kRefused ? kShapeDiffers : kShapeUnread;
}

// Each tick a mover is posed (obj_body ok). Promote: the pose has not moved (mover_read) for dyn_mover_static_ms, and
// the runtime gave its static copy (`fetch_static_copy`; none: wait dyn_mover_static_ms again).
// Demote at once: mover_read saw motion, or the pose drifted from the promoted one (1 cm / 0.2 deg), or it is no
// longer file-true. A demoted mover waits dyn_mover_static_ms again (moved_at).
void promote_check(void* rt, Track& t, ULONGLONG now) {
    State& s = S();
    if (!t.obj || t.tier != mover::kMover) return;
    mover::Pose cur, st;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) cur.ax[i][k] = t.ax[i][k], st.ax[i][k] = t.sax[i][k];
    cur.o[0] = t.origin.x, cur.o[1] = t.origin.y, cur.o[2] = t.origin.z;
    st.o[0] = t.sorg.x, st.o[1] = t.sorg.y, st.o[2] = t.sorg.z;
    const mover::Delta d = mover::delta(st, cur, 0);
    bsite::Site* site = t.site >= 0 ? &s.sites[static_cast<size_t>(t.site)] : nullptr;
    const char* no = static_refusal(t);
    if (site && !no) no = site_shape_refusal(rt, t, *site, now);
    const ULONGLONG since = std::max(t.moved_at, t.first_listed);
    if (site) {  // 2026-12-14 (owner) bridge sites: start static at the site's pose, or take its copy out of the world
        const mover::Delta sd = mover::delta(site->pose, cur, 0);
        switch (bsite::on_bound(*site, t.promoted, site_file(no), cur)) {
            case bsite::Bind::kStartStatic:
                t.promoted = true;
                t.promoted_at = now;
                t.static_gen = site->gen;  // the runtime has the site's copy from that push: the body leaves then
                for (int i = 0; i < 3; ++i)
                    for (int k = 0; k < 3; ++k) t.sax[i][k] = site->pose.ax[i][k];
                t.sorg = {site->pose.o[0], site->pose.o[1], site->pose.o[2]};
                t.static_no = no;
                DLOGI("mover #%u %s starts STATIC at bridge site %d's %s pose (%.3f m, %.2f deg off%s): no still wait",
                      t.id, ebounds::name_of(t.model), t.site, site->cached ? "cached" : "placement", sd.moved_m,
                      sd.angle_deg, t.hinge >= 0 ? ", hinge bone" : "");
                return;
            case bsite::Bind::kGoDynamic:
                site->dyn = true;
                DLOGI("bridge site %d %s DYNAMIC: %s (%.3f m, %.2f deg from its %s pose%s): its static copy leaves the "
                      "host world, entity #%u is a dynamic body until it stands still", t.site, site->name.c_str(),
                      no ? no : "its entity stands elsewhere", sd.moved_m, sd.angle_deg,
                      site->cached ? "cached" : "placement", t.hinge >= 0 ? ", hinge bone" : "", t.id);
                break;
            case bsite::Bind::kKeep:
                break;
        }
    }
    switch (mover::static_step(t.promoted, t.moving, t.promoted && mover::moved(d), !no, now - since, s.cfg.mover_static_ms)) {
        case mover::StaticStep::kDemote:
            t.promoted = false;
            t.moved_at = now;
            t.why_absent = "";  // back in the send this tick (the next handover logs again)
            if (site) site->dyn = true;  // 2026-12-14: the site's copy leaves with it
            DLOGI("mover #%u %s back to DYNAMIC after %llu ms static: %s (moved %.3f m, turned %.2f deg%s)", t.id,
                  ebounds::name_of(t.model), static_cast<unsigned long long>(now - t.promoted_at),
                  no ? no : "its pose changed", d.moved_m, d.angle_deg, t.hinge >= 0 ? ", hinge bone" : "");
            break;
        case mover::StaticStep::kPromote:
            if (!site) t.scopy = fetch_static_copy(rt, t);
            if (!site && t.scopy.empty()) {  // no installed model (box fallback) or not in the runtime's latest send: wait again
                t.moved_at = now;
                no = "the runtime has no static copy (no installed model, or not in its latest send)";
                if (no != t.static_no && s.cfg.mover_static_ms) DLOGI("mover #%u %s stays dynamic: %s", t.id, ebounds::name_of(t.model), no);
                break;
            }
            t.promoted = true;
            t.promoted_at = now;
            t.static_gen = 0;
            for (int i = 0; i < 3; ++i)
                for (int k = 0; k < 3; ++k) t.sax[i][k] = t.ax[i][k];
            t.sorg = t.origin;
            if (site) {  // 2026-12-14: the settled pose is the site's (and the cache's) from now on
                bsite::settle(*site, cur);
                save_site_poses();
                DLOGI("mover #%u %s STATIC: still %llu ms at (%.2f, %.2f, %.2f)%s: bridge site %d's %u file triangles go "
                      "into the host world at this pose (cached), the dynamic body leaves the send once the runtime "
                      "installed them", t.id, ebounds::name_of(t.model), static_cast<unsigned long long>(now - since),
                      t.origin.x, t.origin.y, t.origin.z, t.hinge >= 0 ? " (hinge pose)" : "", t.site,
                      ebounds::model(t.model)->n_tris);
                break;
            }
            DLOGI("mover #%u %s STATIC: still %llu ms at (%.2f, %.2f, %.2f)%s: the runtime's %zu model triangles go into "
                  "the host world, the dynamic body leaves the send once the runtime installed them", t.id,
                  ebounds::name_of(t.model), static_cast<unsigned long long>(now - since), t.origin.x, t.origin.y,
                  t.origin.z, t.hinge >= 0 ? " (hinge pose)" : "", t.scopy.size());
            break;
        case mover::StaticStep::kStay:
            if (!t.promoted && no && no != t.static_no && s.cfg.mover_static_ms)
                DLOGI("mover #%u %s stays dynamic: %s", t.id, ebounds::name_of(t.model), no);
            break;
    }
    t.static_no = no;
}
}  // namespace

// push_host_world (push kind `kind`): the promoted movers' static copies (the runtime's model at the promoted pose),
// and the active bridge sites' file templates at their static pose, whether or not GTA has the entity (a bound,
// promoted entity is emitted through its site, not twice).
uint32_t append_static(std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds, uint8_t kind) {
    const size_t before = all.size();
    for (const bsite::Site& st : S().sites) {
        if (!site_emits(st)) continue;
        const ebounds::Model& m = *ebounds::model(st.model);
        const auto& ax = st.pose.ax;
        const float* o = st.pose.o;
        auto c = [&](int k, const float* p) { return o[k] + ax[0][k] * p[0] + ax[1][k] * p[1] + ax[2][k] * p[2]; };
        auto w = [&](const float* p) { return SvVec3{c(0, p), c(1, p), c(2, p)}; };
        for (size_t i = 0; i + 9 <= m.tris.size(); i += 9)
            all.push_back({w(&m.tris[i]), w(&m.tris[i + 3]), w(&m.tris[i + 6]), m.material});
    }
    for (const auto& kv : S().tracks)
        if (kv.second.promoted && kv.second.site < 0) all.insert(all.end(), kv.second.scopy.begin(), kv.second.scopy.end());
    kinds.resize(all.size(), kind);
    return static_cast<uint32_t>(all.size() - before);
}

// The static set (0: none): changes when a mover is promoted, demoted, drops out of range or is forgotten, and when a
// bridge site comes into / leaves reach, gets its template, turns dynamic or settles in a new pose.
uint64_t static_sig() {
    uint64_t h = 0;
    auto mix = [&](uint64_t v) { h = ((h ? h : 0xCBF29CE484222325ull) ^ v) * 0x100000001B3ull; };
    const State& s = S();
    for (size_t i = 0; i < s.sites.size(); ++i)
        if (site_emits(s.sites[i])) mix((1ull << 63) | (static_cast<uint64_t>(i) << 32) | s.sites[i].ver);
    for (const auto& kv : s.tracks)
        if (kv.second.promoted && kv.second.site < 0)
            mix(static_cast<uint64_t>(kv.second.id) << 32 ^ kv.second.promoted_at);
    return h;
}

void static_sent(uint64_t sig, uint32_t gen) {
    State& s = S();
    if (sig != static_sig()) return;  // the set changed while the push was out: the next "movers" push carries it
    s.sent_sig = sig;
    for (bsite::Site& st : s.sites)
        if (site_emits(st) && !st.gen) st.gen = gen;
    for (auto& kv : s.tracks)
        if (kv.second.promoted && !kv.second.static_gen) kv.second.static_gen = gen;
}

bool static_push_due(ULONGLONG now) {
    State& s = S();
    if (static_sig() == s.sent_sig || now < s.static_ask_at) return false;
    s.static_ask_at = now + 250;  // retried until a push is sent (a push can be busy, throttled or skipped)
    return true;
}
namespace {
// ---- end bridge-static -----------------------------------------------------------------------------------------------

// After the send: present / absent per prop. An unexpected drop-out (not out of reach / extra / promoted) is a WARN: with
// the identity fix there should be none while the prop is in range.
void obj_presence(ULONGLONG now) {
    State& s = S();
    for (auto& kv : s.tracks) {
        Track& t = kv.second;
        if (!t.obj) continue;
        const bool p = t.sent_tick == now;
        if (p) {
            ++t.ticks_present;
            ++s.sec.o_sent_sum;
        } else {
            ++t.ticks_absent;
        }
        if (t.present && !p) {
            ++t.drops;
            // 2026-12-11 bnd_props_all: an extra without a shape yet / over budget is left out on purpose (no box)
            const bool expected = t.extra || t.promoted ||  // bridge-static
                                  !t.in_reach;  // interaction reach
            if (!expected) {
                ++s.sec.o_p2a;
                ++s.total_p2a;
                if (now >= t.next_drop_log) {
                    t.next_drop_log = now + 2000;
                    DLOGW("object #%u %s (%016llX) dropped OUT of the send: %s; %.1f m away, handle %s, %u drop-outs so far",
                          t.id, ebounds::name_of(t.model), static_cast<unsigned long long>(t.model), t.why_absent, t.dist,
                          t.live ? "live" : "stale", t.drops);
                }
            }
        } else if (!t.present && p && t.ticks_present > 1) {
            ++t.returns;
            ++s.sec.o_a2p;
            ++s.total_a2p;
        }
        t.present = p;
    }
}
// ---- end 2026-12-09 dynobj -----------------------------------------------------------------------------------------

// 2026-12-09 entity bounds: grind lips of still entities with exact templates -> world_rails (kind 3, keyed).
void update_entity_rails(const vise::Vec3& me, ULONGLONG now, bool active) {
    State& s = S();
    const ebounds::Cfg& bc = ebounds::cfg();
    if (!bc.on || !bc.rails) return;
    if (!active) {  // the cache stays: spots near the skater are confirmed again when skating resumes
        if (s.rails_sent) {
            rails::set_entity_rails({});
            s.rails_sent = false;
            s.rails_hash = 0;
            s.rails_count = 0;
            for (auto& kv : s.lips) kv.second.emitted = false;
        }
        return;
    }
    if (now < s.next_rails || !finite3(me)) return;
    s.next_rails = now + static_cast<ULONGLONG>(bc.rails_ms);
    const auto q = [](float v, float step) { return static_cast<uint64_t>(static_cast<int64_t>(std::lround(v / step))); };
    const auto mixh = [](uint64_t h, uint64_t v) {
        h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        return h * 0xBF58476D1CE4E5B9ull;
    };
    // a spot of the same model within this of an entity is that entity (it moved, or its pose key changed)
    constexpr float kSame = 0.5f;
    // a published spot stays published until this far past bnd_rails_radius (hysteresis, step 4)
    constexpr float kLipKeepM = 15.0f;
    // spots a still entity holds this pass are never taken by drop_near: two identical props within kSame (stacked
    // chairs, pallets) would each erase the other's new spot on every update, a lip-set change, a host push and a
    // runtime rebuild each time.
    const auto spot_id = [&](const Track& t) {
        uint64_t id = mixh(0xEBull, t.model);
        id = mixh(id, q(t.origin.x, 0.1f)), id = mixh(id, q(t.origin.y, 0.1f)), id = mixh(id, q(t.origin.z, 0.1f));
        id = mixh(id, q(t.ax[1][0], 0.02f)), id = mixh(id, q(t.ax[1][1], 0.02f)), id = mixh(id, q(t.ax[2][2], 0.02f));
        return id & 0xFFFFFFFFFFFFull;  // 48 bits: key = EB | id | rail index
    };
    std::unordered_set<uint64_t> held;
    auto drop_near = [&](uint64_t model, const vise::Vec3& p, uint64_t keep) {
        for (auto it = s.lips.begin(); it != s.lips.end();) {
            if (it->first != keep && !held.count(it->first) && it->second.model == model &&
                dist3(it->second.origin, p) < kSame) {
                ++s.lips_moved;
                it = s.lips.erase(it);
            } else {
                ++it;
            }
        }
    };
    // 1. tracked entities: a still one adds / confirms its spot, a moving / broken one takes its spot away. First the
    // spots the still ones hold (`held`, see drop_near), then the changes.
    // only tracks in this tick's send (make_body refreshed their still_since / origin / axes; the others, past dyn_max,
    // keep stale state: a parked car that drove off while out of the send kept confirming its old spot). Unsent tracks
    // neither hold, add nor take spots; their spots age out (step 2, far_fresh) unless seen.
    const auto lip_track = [&](const Track& t, const ebounds::Model*& m) {
        if (t.posed_tick != now) return false;  // posed this tick (sent or out of reach)
        if (t.kind == kKindPed || !t.axes_ok) return false;
        if (t.obj && t.tier == mover::kMover) return false;
        m = ebounds::model(t.model);
        return m && !m->rails.empty() && !orails::replaces_auto(t.model);
    };
    const auto holds = [&](const Track& t) {
        const bool unstill = !t.still_since || t.moving;
        if (unstill) return false;
        const bool shape = t.exact || (t.obj && ebounds::model(t.model) != nullptr);
        const int need_ms = t.kind == kKindVehicle ? std::max(bc.still_ms, bc.rails_vehicle_still_ms) : bc.still_ms;
        return shape && t.dist <= bc.rails_radius + kLipKeepM && now - t.still_since >= static_cast<ULONGLONG>(need_ms);
    };
    for (const auto& kv : s.tracks) {
        const ebounds::Model* m = nullptr;
        if (lip_track(kv.second, m) && holds(kv.second)) held.insert(spot_id(kv.second));
    }
    for (const auto& kv : s.tracks) {
        const Track& t = kv.second;
        if (t.posed_tick != now) continue;  // stale body state (see lip_track)
        if (t.kind == kKindPed || !t.axes_ok) continue;
        if (t.obj && t.tier == mover::kMover) continue;  // never template lips on a mover (bridge rails)
        const ebounds::Model* m = ebounds::model(t.model);
        if (!m || m->rails.empty()) continue;
        if (orails::replaces_auto(t.model)) continue;  // 2026-12-09 rail-editor: the user's rails replace these lips
        const bool unstill = !t.still_since || t.moving;
        if (unstill) {
            drop_near(t.model, t.origin, 0);
            if (dist3(t.pos, t.origin) >= kSame) drop_near(t.model, t.pos, 0);
            continue;
        }
        const bool shape = t.exact || (t.obj && ebounds::model(t.model) != nullptr);  // dynobj2
        // a vehicle needs bnd_rails_vehicle_still_ms (parked), props bnd_rails_still_ms: traffic stopping at lights
        // made hundreds of lip-set changes, each a host push and a runtime rebuild
        const int need_ms = t.kind == kKindVehicle ? std::max(bc.still_ms, bc.rails_vehicle_still_ms) : bc.still_ms;
        // confirmed out to the keep range, so a published spot past bnd_rails_radius stays fresh (step 4)
        if (!shape || t.dist > bc.rails_radius + kLipKeepM || now - t.still_since < static_cast<ULONGLONG>(need_ms)) continue;
        const uint64_t id = spot_id(t);
        auto it = s.lips.find(id);
        if (it != s.lips.end()) {
            it->second.confirmed = now;
            continue;
        }
        drop_near(t.model, t.origin, id);  // the same entity at an older pose
        State::LipSpot sp;
        sp.model = t.model;
        sp.origin = t.origin;
        sp.confirmed = now;
        for (size_t i = 0; i < m->rails.size() && i < 255; ++i) {
            rails::EntityRail er{};
            to_world(t, m->rails[i].a, er.a);
            to_world(t, m->rails[i].b, er.b);
            er.width = bc.rail_width;
            er.key = (0xEBull << 56) | (id << 8) | i;
            char src[96];
            std::snprintf(src, sizeof(src), "%s#%u.%zu", m->name.c_str(), t.id, i);
            er.src = src;
            sp.rails.push_back(std::move(er));
        }
        s.lips.emplace(id, std::move(sp));
        ++s.lips_added;
    }
    // 2. near the skater every cached spot must be confirmed: nothing still there for bnd_rails_gone_ms -> it is gone
    for (auto it = s.lips.begin(); it != s.lips.end();) {
        const State::LipSpot& sp = it->second;
        if (dist3(sp.origin, me) < bc.rails_confirm_m && now - sp.confirmed > static_cast<ULONGLONG>(bc.rails_gone_ms)) {
            ++s.lips_gone;
            it = s.lips.erase(it);
        } else {
            ++it;
        }
    }
    // 3. size cap: the farthest spots go
    if (s.lips.size() > static_cast<size_t>(bc.rails_cache_max)) {
        std::vector<std::pair<float, uint64_t>> far_list;
        far_list.reserve(s.lips.size());
        for (const auto& kv : s.lips) far_list.emplace_back(dist3(kv.second.origin, me), kv.first);
        const size_t n = s.lips.size() - static_cast<size_t>(bc.rails_cache_max);
        std::partial_sort(far_list.begin(), far_list.begin() + static_cast<std::ptrdiff_t>(n), far_list.end(),
                          [](const auto& x, const auto& y) { return x.first > y.first; });
        for (size_t i = 0; i < n; ++i) s.lips.erase(far_list[i].second);
        s.lips_capped += static_cast<uint32_t>(n);
    }
    s.lips_by_model.clear();
    for (const auto& kv : s.lips) s.lips_by_model[kv.second.model].push_back(kv.first);
    // 4. emit the cached spots within bnd_rails_radius (in key order: the hash does not depend on map order).
    // Beyond bnd_rails_confirm_m (where step 2 does not judge spots) only spots confirmed within 10 x
    // bnd_rails_gone_ms (30 s): a parked car that left while untracked kept its lips, and their clearance volumes kept
    // cutting the ground, until the skater came within 12 m. A far object a capped scan misses now and then stays.
    // A published spot stays published out to bnd_rails_radius + kLipKeepM (else 30 rail-layer installs in 90 s at one
    // stair, parked entities crossing the radius as the skater moved about).
    const ULONGLONG far_fresh = 10ull * static_cast<ULONGLONG>(bc.rails_gone_ms);
    std::vector<const State::LipSpot*> emit;
    for (auto& kv : s.lips) {
        const float d = dist3(kv.second.origin, me);
        const float reach = kv.second.emitted ? bc.rails_radius + kLipKeepM : bc.rails_radius;
        kv.second.emitted = !kv.second.rails.empty() && d <= reach &&
                            (d < bc.rails_confirm_m || now - kv.second.confirmed <= far_fresh);
        if (kv.second.emitted) emit.push_back(&kv.second);
    }
    std::sort(emit.begin(), emit.end(), [](const State::LipSpot* x, const State::LipSpot* y) { return x->rails[0].key < y->rails[0].key; });
    std::vector<rails::EntityRail> out;
    uint64_t hash = 0xCBF29CE484222325ull;
    size_t entities = 0;
    for (const State::LipSpot* sp : emit) {
        if (sp->rails.empty()) continue;
        ++entities;
        for (const rails::EntityRail& er : sp->rails) {
            hash = (hash ^ er.key) * 0x100000001B3ull;
            out.push_back(er);
        }
    }
    // refresh every bnd_rails_ms even when unchanged (world_rails drops stale kind-3 rails)
    rails::set_entity_rails(out);
    s.rails_sent = true;
    if (hash != s.rails_hash) {
        s.rails_hash = hash;
        DLOGI("entity rails: %zu lips on %zu still entities within %.0f m (were %zu); lip cache %zu spots (since start: "
              "%u added, %u moved, %u gone, %u over bnd_rails_cache_max)",
              out.size(), entities, bc.rails_radius, s.rails_count, s.lips.size(), s.lips_added, s.lips_moved,
              s.lips_gone, s.lips_capped);
        s.rails_count = out.size();
    }
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    ebounds::init(host, ini);  // 2026-12-09 entity bounds: index + runtime template copy (file I/O, no natives)
    QueryPerformanceFrequency(&s.freq);
    if (ebounds::cfg().props_all) {  // 2026-12-11 unknown-shape ledger next to the skate folder's other files
        s.ledger_path = ini.substr(0, ini.find_last_of(L"\\/") + 1) + L"skate\\unknown-shapes.tsv";
        ledger_load();
    }
    Cfg& c = s.cfg;
    c.on = ini_num(ini, "world_dynamic", 1) != 0;
    c.radius = std::clamp(static_cast<float>(ini_num(ini, "dyn_radius", 40)), 5.0f, 150.0f);
    c.max_bodies = std::clamp(static_cast<int>(ini_num(ini, "dyn_max", 32)), 1, 128);
    c.scan_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_scan_ms", 250)), 50, 5000);
    c.ped_half = std::clamp(static_cast<float>(ini_num(ini, "dyn_ped_half", 0.3)), 0.1f, 1.0f);
    c.angular = ini_num(ini, "dyn_angular", 0) != 0;
    c.skitch = ini_num(ini, "dyn_skitch", 1) != 0;
    c.vanish_near = std::clamp(static_cast<float>(ini_num(ini, "dyn_vanish_near", 10)), 1.0f, 100.0f);
    c.keep_cars = ini_num(ini, "dyn_keep_cars", 1) != 0;
    c.log_verbose = ini_num(ini, "log_verbose", 0) != 0;
    c.keep_peds = ini_num(ini, "dyn_keep_peds", 1) != 0;
    c.ped_box_too = ini_num(ini, "dyn_ped_box_too", 0) != 0;
    c.keep_radius = std::clamp(static_cast<float>(ini_num(ini, "dyn_keep_cars_radius", 15)), 3.0f, 60.0f);
    c.scan_fast_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_scan_fast_ms", 100)), 33, 5000);
    c.fast_speed = std::clamp(static_cast<float>(ini_num(ini, "dyn_fast_speed", 4)), 0.5f, 50.0f);
    c.lookahead_s = std::clamp(static_cast<float>(ini_num(ini, "dyn_lookahead_s", 0.06)), 0.0f, 0.5f);
    c.widen_s = std::clamp(static_cast<float>(ini_num(ini, "dyn_widen_s", 0.05)), 0.0f, 0.5f);
    c.widen_max = std::clamp(static_cast<float>(ini_num(ini, "dyn_widen_max", 1.0)), 0.0f, 5.0f);
    // 2026-12-09 dynbounds
    c.ped_parts = ini_num(ini, "dyn_ped_parts", 1) != 0;
    c.ped_bones_max = std::clamp(static_cast<int>(ini_num(ini, "dyn_ped_bones_max", 8)), 0, 32);
    c.ped_bones_radius = std::clamp(static_cast<float>(ini_num(ini, "dyn_ped_bones_radius", 15)), 1.0f, 60.0f);
    c.ped_radius = std::clamp(static_cast<float>(ini_num(ini, "dyn_ped_radius", 0.25)), 0.1f, 0.6f);
    c.ped_part_scale = std::clamp(static_cast<float>(ini_num(ini, "dyn_ped_part_scale", 1.0)), 0.5f, 2.0f);
    c.ped_mass = std::clamp(static_cast<float>(ini_num(ini, "dyn_ped_mass", 75)), 1.0f, 200.0f);  // 2026-12-10 (user): >= 1 kg (light NPCs: the skater plows through)
    // 2026-12-09 dynobj
    c.obj_miss_scans = std::clamp(static_cast<int>(ini_num(ini, "dyn_obj_miss_scans", 3)), 1, 50);
    c.obj_match_m = std::clamp(static_cast<float>(ini_num(ini, "dyn_obj_match_m", 0.75)), 0.05f, 5.0f);
    c.obj_keep_margin = std::clamp(static_cast<float>(ini_num(ini, "dyn_obj_keep_margin", 5)), 0.0f, 50.0f);
    c.follow_scan_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_obj_follow_scan_ms", 100)), 33, 2000);
    c.tri_budget_props = std::clamp(static_cast<int>(ini_num(ini, "bnd_tri_budget_props", 6000)), 0, 100000);
    // tiered pose reads
    c.mover_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_mover_ms", 100)), 16, 5000);
    c.mover_idle_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_mover_idle_ms", 3000)), 0, 60000);
    c.mover_max_per_tick = std::clamp(static_cast<int>(ini_num(ini, "dyn_mover_max_per_tick", 8)), 0, 64);
    c.tri_budget_movers = std::clamp(static_cast<int>(ini_num(ini, "bnd_tri_budget_movers", 64000)), 0, 100000);
    c.mover_static_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_mover_static_ms", 3000)), 0, 60000);
    // 2026-12-14 (owner) bridge sites: the same reach as the world-cache tiles (wcache_radius, world_cache.cpp clamp)
    s.site_on = static_cast<float>(std::clamp(ini_num(ini, "wcache_radius", 96.0), 16.0, 512.0));
    load_sites();
    DLOGI("config movers: a mover whose pose has not changed for %d ms goes into the static world (its file template at "
          "that pose) and out of the dynamic send; the first pose change brings it back at once%s",
          c.mover_static_ms, c.mover_static_ms ? "" : " (dyn_mover_static_ms=0: OFF, movers stay dynamic)");
    DLOGI("config movers: re-read every %d ms while moved in the last %d ms (else bnd_props_ms), at most %d re-finds a "
          "tick, own budget %d triangles; velocity from matrix deltas",
          c.mover_ms, c.mover_idle_ms, c.mover_max_per_tick, c.tri_budget_movers);
    DLOGI("config dynobj2: props' exact shapes have their own budget of %d triangles (bnd_tri_budget_props; cars / NPCs "
          "keep bnd_tri_budget), nearest first; at bnd_props_max a nearer prop takes the farthest one's slot",
          c.tri_budget_props);
    DLOGI("config dynobj: props kept by identity (model + place; a stale handle keeps the last pose), dropped after %d "
          "missed scans or past bnd_props_radius + %.1f m, match %.2f m; the runtime's impulses move them through GTA "
          "(APPLY_FORCE_TO_ENTITY as an external impulse: GTA wakes, uproots or holds), mover re-find scan radius from %d ms",
          c.obj_miss_scans, c.obj_keep_margin, c.obj_match_m, c.follow_scan_ms);
    DLOGI("config dynbounds: ped parts %s (sv_set_ped_parts): nearest %d peds within %.0f m as %d body parts from "
          "their bones each tick (%d bone reads each), the others one %.2f m column capsule (model box height); part "
          "scale %.2f, %.0f kg a ped; peds sent as parts get no box",
          c.ped_parts ? "ON" : "off (ini dyn_ped_parts=0: boxes)", c.ped_bones_max, c.ped_bones_radius,
          pedshape::kBodyParts, pedshape::kBones, c.ped_radius, c.ped_part_scale, c.ped_mass);
    DLOGI("config 0.6.0: lists every %d ms while the skater or a car within 20 m moves > %.1f m/s; bodies sent %.0f ms "
          "ahead along their velocity, boxes grown by speed x %.2f s per end (max %.1f m)",
          c.scan_fast_ms, c.fast_speed, c.lookahead_s * 1000.0f, c.widen_s, c.widen_max);
    DLOGI("config: %s; nearest %d within %.0f m, lists re-read every %d ms, ped half width %.2f m, angular velocity %s, "
          "skitch grab points %s",
          c.on ? "on" : "OFF (ini world_dynamic=0)", c.max_bodies, c.radius, c.scan_ms, c.ped_half,
          c.angular ? "sent" : "not sent", c.skitch ? "on" : "off");
}

void set_enabled(bool on) { S().toggle = on; }
void set_ped_parts(bool on) { S().parts_toggle = on; }  // 2026-12-09 dynbounds
bool ped_parts_enabled() { return S().cfg.ped_parts && S().parts_toggle.load(); }
bool ped_parts_configured() { return S().cfg.ped_parts; }
bool keep_claimed(const vise::NativeHandle& h) {
    const auto it = S().tracks.find({h.lo, h.hi});
    return it != S().tracks.end() && it->second.keep == 1;
}

// 2026-12-09 nativebump2
void near_peds(const vise::Vec3& at, float radius, std::vector<NearPed>& out) {
    out.clear();
    if (!finite3(at)) return;
    for (const auto& kv : S().tracks) {
        const Track& t = kv.second;
        if (t.kind != kKindPed || !finite3(t.pos) || t.dist > 20.0f) continue;
        const float dx = t.pos.x - at.x, dy = t.pos.y - at.y, dz = t.pos.z - at.z;
        const float d = std::sqrt(dx * dx + dy * dy);
        if (d <= radius && std::fabs(dz) <= 1.5f) out.push_back({t.h, t.id, d, t.vel});
    }
}
// ---- 2026-12-09 dynobj --------------------------------------------------------------------------------------------
bool object_state(uint64_t model, const vise::Vec3& at, ObjInfo& out) {
    out = ObjInfo{};
    const Track* best = nullptr;
    float bd = 2.0f;
    for (const auto& kv : S().tracks) {
        const Track& t = kv.second;
        if (!t.obj || t.model != model) continue;
        const float d = dist3(t.pos, at);
        if (d < bd) bd = d, best = &t;
    }
    if (!best) return false;
    out.tracked = true;
    out.present = best->present;
    out.exact = best->exact;
    out.live = best->live;
    out.id = best->id;
    out.drops = best->drops;
    out.dist = bd;
    return true;
}
void request_object_scan() { S().next_obj_scan = 0; }

// ---- 2026-12-09 vehicle-ragdoll -----------------------------------------------------------------------------------
void set_skater_velocity(const SvVec3& v) {
    State& s = S();
    s.sk_vel_prev = s.sk_vel;
    s.sk_vel = v;
}

void vehicle_contacts(ULONGLONG since, std::vector<VehContact>& out) {
    const State& s = S();
    out.clear();
    for (uint32_t k = 0; k < s.veh_count; ++k) {  // oldest first
        const VehContact& c = s.veh_ring[(s.veh_next + kVehRing - s.veh_count + k) % kVehRing];
        if (c.t >= since) out.push_back(c);
    }
}

bool nearest_vehicle(const SvVec3& p, float& dist, float& speed, uint32_t& id) {
    const State& s = S();
    bool any = false;
    dist = 1e9f;
    for (const auto& kv : s.tracks) {
        const Track& t = kv.second;
        if (t.kind != kKindVehicle) continue;
        const float dx = t.pos.x - p.x, dy = t.pos.y - p.y, dz = t.pos.z - p.z;
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d < dist) {
            dist = d;
            speed = t.speed;
            id = t.id;
            any = true;
        }
    }
    return any;
}
bool configured() { return S().cfg.on; }
bool enabled() { return S().cfg.on && S().toggle.load(); }

bool tick(const vise::NativeHandle& player, bool skating, HMODULE rt_mod, void* rt) {
    State& s = S();
    ++s.dyn_ticks;
    bind(rt_mod);
    s.rt = rt;  // cached_tris asks this runtime
    const ULONGLONG now = GetTickCount64();
    const bool active = enabled() && skating && rt && player.valid();
    if (!active) {
        if (s.was_active) {
            s.was_active = false;
            DLOGI("off (%s): %zu tracked entities forgotten; %llu sends, %llu hit records, %llu impulses, %llu vanished",
                  !enabled() ? "toggle/ini" : "not skating", s.tracks.size(),
                  static_cast<unsigned long long>(s.total_sends), static_cast<unsigned long long>(s.total_hits),
                  static_cast<unsigned long long>(s.total_impulses), static_cast<unsigned long long>(s.total_vanished));
            for (auto& kv : s.tracks) keep_release(kv.second);  // 2026-12-09 keep cars: hand them back
            ebounds::scan_abort(s.scan_job);  // its matched tracks are gone
            s.scan_taken.clear();
            s.tracks.clear();
            s.by_id.clear();
            s.sent_keys.clear();  // 2026-12-09 entity bounds
            for (bsite::Site& st : s.sites) st.active = false, st.bound = 0, st.gen = 0;  // 2026-12-14 bridge sites
        }
        update_entity_rails(vise::Vec3{}, now, false);  // entity bounds: withdraw entity rails
        if (s.sent_nonzero && rt) {  // withdraw the bodies
            if (!send(rt, nullptr, 0)) return false;
        }
        if (s.parts_nonzero && rt) {  // 2026-12-09 dynbounds: withdraw the ped parts
            s.parts.clear();
            if (!send_parts(rt)) return false;
        }
        return true;
    }
    if (!s.was_active) {
        s.was_active = true;
        s.next_scan = 0;
        DLOGI("on: gathering vehicles and peds around the player");
    }
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    // Update every tracked entity; detect the ones that stopped existing.
    const vise::Vec3 me = coords(player);
    {  // 0.6.0: re-read the game's lists faster while the skater or a car within 20 m moves fast
        static vise::Vec3 prev{NAN, NAN, NAN};
        static ULONGLONG prev_t = 0;
        float my_speed = 0;
        if (finite3(prev) && finite3(me) && now > prev_t)
            my_speed = std::hypot(me.x - prev.x, me.y - prev.y) * 1000.0f / static_cast<float>(now - prev_t);
        prev = me;
        prev_t = now;
        bool fast = my_speed > s.cfg.fast_speed;
        for (const auto& kv : s.tracks)
            if (kv.second.kind == kKindVehicle && kv.second.dist < 20.0f && kv.second.speed > s.cfg.fast_speed) fast = true;
        const ULONGLONG every = static_cast<ULONGLONG>(fast ? std::min(s.cfg.scan_fast_ms, s.cfg.scan_ms) : s.cfg.scan_ms);
        if (s.next_scan > now + every) s.next_scan = now + every;  // speed-up takes effect at once
        if (now >= s.next_scan) {
            s.next_scan = now + every;
            if (fast) ++s.sec.fast_scans;
            scan(player, now);
        }
    }
    ebounds::begin_tick();  // 2026-12-09 entity bounds
    if (finite3(me)) sites_tick(me);  // 2026-12-14 (owner) bridge sites: reach + templates (no natives)
    {
        LARGE_INTEGER q0, q1;
        QueryPerformanceCounter(&q0);
        scan_props(me, now, rt);  // 2026-12-09 entity bounds; 2026-12-09 dynobj: identity, misses, nearest-first cap
        QueryPerformanceCounter(&q1);
        s.sec.pa_scan_us += qpc_us(q0, q1);  // 2026-12-11: the prop scan's own cost (all props, not only extras)
    }
    impulse_readback_tick(now);  // did GTA move what we pushed
    mover_tick(now);        // 2026-12-10 (user): movers re-found at their tier's cadence
    std::vector<Track*> nearby;
    for (auto it = s.tracks.begin(); it != s.tracks.end();) {
        Track& t = it->second;
        if (t.obj) {  // 2026-12-09 dynobj: a stale handle keeps the prop (last pose); scans decide when it is gone
            // From this tick's scan or readback, else proved now (a pose read with it). A fixed prop with a body is not
            // re-checked between scans (read once), nor a plain prop at rest: the next scan refreshes its handle and
            // position.
            const bool live = fresh_this_tick(t) ||
                              (!(t.tier == mover::kFixed && t.have_body) && !resting(t, now) && handle_resolves(t));
            t.live = live;
            (live ? s.sec.o_live_ticks : s.sec.o_stale_ticks) += 1;
            t.dist = finite3(me) ? dist3(t.pos, me) : 1e9f;
            if (t.dist <= keep_reach(t)) nearby.push_back(&t);
            else t.why_absent = "out of range", t.promoted = false;  // 2026-12-11 bridge-static: its static copy goes too
            ++it;
            continue;
        }
        if (!ent_bool(nh::DOES_ENTITY_EXIST, t.h, "DOES_ENTITY_EXIST")) {
            if (t.dist <= s.cfg.vanish_near) {
                ++s.sec.vanished;
                ++s.total_vanished;
                const std::string touched = t.last_hit ? std::to_string(now - t.last_hit) + " ms ago" : "never";
                const std::string sent = t.sent ? "SENT to the runtime " + std::to_string(t.sent) + " times (last " +
                                                      std::to_string(now - t.last_sent) + " ms ago)"
                                                : "NEVER sent to the runtime";
                DLOGW("vanished: %s #%u (model %016llX) no longer exists; last seen %.1f m away at (%.1f, %.1f, %.1f) "
                      "moving %.1f m/s, first listed %llu ms ago, last listed %llu ms ago; %s; skater touched it %s (%u "
                      "hit records)",
                      kind_name(t.kind), t.id, static_cast<unsigned long long>(t.model), t.dist, t.pos.x, t.pos.y,
                      t.pos.z, t.speed, static_cast<unsigned long long>(now - t.first_listed),
                      static_cast<unsigned long long>(now - t.listed), sent.c_str(), touched.c_str(), t.hits);
            } else {
                ++s.sec.dropped;
            }
            s.by_id.erase(t.id);
            it = s.tracks.erase(it);
            continue;
        }
        t.pos = coords(t.h);
        release_held_if_moved(t);
        if (finite3(t.pos) && finite3(me)) {
            const float dx = t.pos.x - me.x, dy = t.pos.y - me.y, dz = t.pos.z - me.z;
            t.dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        } else {
            t.dist = 1e9f;
        }
        // interaction reach: closing speed (both moving), decaying so a frame without motion does not drop it at once
        if (t.dist < 1e8f && std::isfinite(t.reach_dist) && now > t.reach_t) {
            const float c = (t.reach_dist - t.dist) * 1000.0f / static_cast<float>(now - t.reach_t);
            const float keep = std::exp(-static_cast<float>(now - t.reach_t) * 0.001f / 0.22f);  // frame-rate independent
            t.closing = std::max(std::clamp(c, 0.0f, 80.0f), t.closing * keep);
        } else {
            t.closing = 0;
        }
        t.reach_dist = t.dist < 1e8f ? t.dist : NAN;
        t.reach_t = now;
        if ((t.kind == kKindVehicle && s.cfg.keep_cars) || (t.kind == kKindPed && s.cfg.keep_peds)) {  // keep cars / peds
            if (t.keep == 0 && t.dist <= s.cfg.keep_radius) keep_claim(t);
            else if (t.keep == 1 && t.dist > s.cfg.keep_radius * 2.0f) keep_release(t);
        } else if (t.keep == 1) {
            keep_release(t);
        }
        if (t.dist > s.cfg.radius * 1.5f && now - t.listed > 3000) {  // far and no longer in the game's lists
            keep_release(t);
            ++s.sec.dropped;
            s.by_id.erase(t.id);
            it = s.tracks.erase(it);
            continue;
        }
        if (t.dist <= s.cfg.radius) nearby.push_back(&t);
        ++it;
    }
    std::sort(nearby.begin(), nearby.end(), [](const Track* a, const Track* b) { return a->dist < b->dist; });
    // interaction reach:
    // only what can reach the skater within kReachH goes to the physics. Everything nearby is still tracked and posed
    // (lips, still-since, movers), so an entity entering reach costs nothing new. The reach shrinks slowly
    // (kReachDecay) so a bail keeps what the fling can reach.
    {
        const float sp = finite3({s.sk_vel.x, s.sk_vel.y, s.sk_vel.z})
                             ? std::sqrt(s.sk_vel.x * s.sk_vel.x + s.sk_vel.y * s.sk_vel.y + s.sk_vel.z * s.sk_vel.z)
                             : 0.0f;
        const float want = std::min(kReachR0 + sp * kReachH, s.cfg.radius);
        const float dt = s.reach_t && now > s.reach_t ? static_cast<float>(now - s.reach_t) * 0.001f : 0.0f;
        s.reach = std::max(want, s.reach - kReachDecay * dt);
        s.reach_t = now;
    }
    uint32_t out_of_reach = 0;
    s.bodies.clear();
    s.sent_keys.clear();       // 2026-12-09 entity bounds
    int exact_tris = 0;        // 2026-12-09 entity bounds: template triangles in this send (nearest first)
    int exact_tris_obj = 0;    // 2026-12-09 dynobj2: props' template triangles (own budget)
    int exact_tris_mover = 0;  // 2026-12-10 (user): movers' template triangles (own budget)
    uint32_t veh = 0, peds = 0, exact = 0, objs = 0;
    s.parts.clear();             // 2026-12-09 dynbounds
    const bool parts_on = parts_active();
    int taken = 0, posed = 0;    // bodies + peds as parts (dyn_max), peds posed from bones (dyn_ped_bones_max)
    uint32_t ped_body = 0, ped_col = 0, ped_box = 0;
    // 2026-12-11: sv_set_dynamic_bodies refuses the whole call above 128 bodies. Cars / peds (dyn_max) and movers are
    // never dropped for it: plain props get what is left (nearest first).
    int props_left = 128 - s.cfg.max_bodies;
    for (const Track* t : nearby) props_left -= t->obj && t->tier == mover::kMover;
    uint32_t installed = 0;  // 2026-12-11 bridge-static: the runtime's installed area's host push (handover)
    auto ig = [&] { installed = s.installed_gen(rt); };
    if (s.installed_gen && !guarded(ig)) s.installed_gen = nullptr;
    int posed_out = 0;  // cars posed out of reach (with `taken`, never more pose reads than dyn_max)
    for (Track* t : nearby) {
        const bool plain_prop = t->obj && t->tier != mover::kMover;
        {  // interaction reach, decided before any read; movers (bridges, lifts) always go: their static copy is
           // handed over below
            const bool mover = t->obj && t->tier == mover::kMover;
            const float eff = t->dist - t->closing * kReachH;
            t->in_reach = mover || eff <= s.reach || (t->in_reach && eff <= s.reach + kReachKeepM);
            if (!t->in_reach) {
                static constexpr const char* kOut = "out of reach (cannot meet the skater within 1 s)";
                t->why_absent = kOut;
                ++out_of_reach;
                // peds: no lips, and reactions read peds within react_bump_near_m (always in reach): nothing to read
                if (t->kind == kKindPed) continue;
                // cars / props: a light pose keeps still-since and the lip cache current
                if (!t->obj && taken + posed_out >= s.cfg.max_bodies) continue;
                SvDynamicBody lb{};
                if (t->obj ? obj_body(*t, lb, now) : make_body(*t, lb, true)) {
                    t->posed_tick = now;
                    posed_out += !t->obj;
                }
                continue;
            }
        }
        if (plain_prop && props_left <= 0) continue;
        if (!t->obj && taken >= s.cfg.max_bodies) continue;  // 2026-12-09 dynobj: props have their own cap
        SvDynamicBody b{};
        if (t->obj) {  // 2026-12-09 dynobj: live pose, else the last body (stale handle)
            if (!obj_body(*t, b, now)) continue;
            promote_check(rt, *t, now);  // bridge-static: a still mover is static host world, not a body
            if (mover::body_leaves(t->promoted, t->static_gen, installed)) {
                static constexpr const char* kStatic = "static (in the host world while it stands still)";
                if (t->why_absent != kStatic)
                    DLOGI("mover #%u %s handed over: the runtime installed host push %u (static copy sent in push %u, "
                          "%llu ms after the promotion); dynamic body out of the send", t->id, ebounds::name_of(t->model),
                          installed, t->static_gen, static_cast<unsigned long long>(now - t->promoted_at));
                t->why_absent = kStatic;
                continue;
            }
        } else if (!make_body(*t, b, false)) {
            continue;
        }
        t->posed_tick = now;
        if (t->kind == kKindPed) {  // 2026-12-09 dynbounds: body parts / column instead of the box
            t->ped_shape = 0;
            if (parts_on) {
                const bool bones = posed < s.cfg.ped_bones_max && t->dist <= s.cfg.ped_bones_radius;
                t->ped_shape = build_ped_parts(*t, b, bones);
                posed += bones ? 1 : 0;
            }
            if (t->ped_shape) {
                (t->ped_shape == 1 ? ped_body : ped_col) += 1;
                ++taken;
                if (!t->sent) {
                    ++s.sec.first_sent;
                    s.sec.first_delay_ms_max = std::max(s.sec.first_delay_ms_max, static_cast<uint32_t>(now - t->first_listed));
                }
                ++t->sent;
                t->last_sent = now;
                ++peds;
                // 2026-12-09: the runtime treats ped parts as another skater's body (soft character contact, no solid
                // stop: "NPCs don't collide with the player at all"); the box goes through the solid triangle path.
                if (!s.cfg.ped_box_too) continue;
            } else {
                ++ped_box;
                ++taken;
            }
        } else if (!t->obj) {
            ++taken;
        }
        if (t->exact) {  // 2026-12-09 entity bounds: over the triangle budget the rest go as boxes
            const ebounds::Model* m = ebounds::model(t->model);
            // what the runtime installs: its prop caches' count (bake models before they are read), else the memory
            // read's, else the template's
            const uint32_t cached = cached_tris(t->model);
            const int n = propstate::shape_triangles(cached, mem_tris(t->model), m ? static_cast<int>(m->n_tris) : 0);
            // 2026-12-09 dynobj2: props have their own budget (bnd_tri_budget_props), cars / peds bnd_tri_budget
            // 2026-12-10 (user): movers have their own (bnd_tri_budget_movers: a bridge deck is ~8.5k triangles)
            const bool mv = t->obj && t->tier == mover::kMover;
            int& used = mv ? exact_tris_mover : t->obj ? exact_tris_obj : exact_tris;
            const int budget = mv ? s.cfg.tri_budget_movers : t->obj ? s.cfg.tri_budget_props : ebounds::cfg().tri_budget;
            if (!propstate::budget_take(used, n, budget)) {
                t->exact = false;
                b.model_hash = 0;
                ++s.sec.over_budget;
                if (t->obj) ++s.sec.o_over_budget;
                // 2026-12-11 (user, drawbridge): a mover's box is a solid block (a deck leaf's reaches 1.2 m above
                // the road and over the seam): the rider stood on it / was pushed into the deck. Say so once.
                if (mv && !t->budget_warned) {
                    t->budget_warned = true;
                    DLOGW("mover #%u %s sent as its BOX: %d + %d triangles over bnd_tri_budget_movers=%d (raise it)",
                          t->id, ebounds::name_of(t->model), used, n, budget);
                }
            } else {
                if (t->extra) {  // 2026-12-11 bnd_props_all
                    s.sec.pa_tris_sum += static_cast<uint32_t>(n);
                    if (s.pa_logged.insert(t->model).second)  // (user) grow the skip list from these
                        DLOGI("props_all first load: %s (%016llX) #%u at (%.1f, %.1f, %.1f): shape from %s, %d triangles, "
                              "archetype flags %08X", ebounds::name_of(t->model), static_cast<unsigned long long>(t->model),
                              t->id, t->pos.x, t->pos.y, t->pos.z,
                              cached ? "the runtime's prop caches" : mem_tris(t->model) ? "GTA memory" : "a template",
                              n, s.pa_flags.count(t->model) ? s.pa_flags[t->model] : 0u);
                }
                ++exact;
                if (own_shape(*t) && b.model_hash) b.model_hash = t->inst_key;  // 2026-12-11: damaged fragment's own shape
            }
        }
        // 2026-12-11 (user): an extra never goes as a box: no shape (yet), or over budget = no collision
        if (t->extra && !t->exact) {
            note_unknown_shape(*t);
            continue;
        }
        // nor while the runtime reads its baked model (the first few ms): no box allowed
        if (t->extra) b.flags &= ~1u;
        objs += t->kind == kKindObject;
        props_left -= plain_prop;
        if (t->extra) s.sec.pa_sent_sum += 1;
        s.bodies.push_back(b);
        // 2026-12-09 dynobj2: props are keyed by identity, not by handle. The handle here made every lookup through
        // sent_keys miss them [game 15:39: benches drawn as red boxes, no green layer, no bench rails]
        s.sent_keys.push_back(t->obj ? t->key : std::pair<uint64_t, uint64_t>{t->h.lo, t->h.hi});
        if (!t->sent) {  // 0.6.0: how long from the first listing to the first send
            ++s.sec.first_sent;
            s.sec.first_delay_ms_max = std::max(s.sec.first_delay_ms_max, static_cast<uint32_t>(now - t->first_listed));
        }
        ++t->sent;
        t->last_sent = now;
        t->sent_tick = now;  // 2026-12-09 dynobj
        const SvVec3 sent[4] = {b.right, b.forward, b.up, b.position};
        for (int i = 0; i < 3; ++i)
            t->sent_pose.ax[i][0] = sent[i].x, t->sent_pose.ax[i][1] = sent[i].y, t->sent_pose.ax[i][2] = sent[i].z;
        t->sent_pose.o[0] = sent[3].x, t->sent_pose.o[1] = sent[3].y, t->sent_pose.o[2] = sent[3].z;
        if (t->kind != kKindObject) (t->kind == kKindVehicle ? veh : peds) += 1;  // 2026-12-09 dynobj: props were counted as peds
    }
    obj_presence(now);  // 2026-12-09 dynobj: present / absent transitions per prop (the flicker proof)
    const uint32_t n = static_cast<uint32_t>(s.bodies.size());
    if (!send(rt, s.bodies.empty() ? nullptr : s.bodies.data(), n)) return false;
    if ((!s.parts.empty() || s.parts_nonzero) && !send_parts(rt)) return false;  // 2026-12-09 dynbounds
    s.sec.ped_body_sum += ped_body;
    s.sec.ped_col_sum += ped_col;
    s.sec.ped_box_sum += ped_box;
    s.sec.parts_sum += static_cast<uint32_t>(s.parts.size());
    s.sec.bodies_sum += n;
    s.sec.bodies_max = std::max(s.sec.bodies_max, n);
    s.sec.out_of_reach_sum += out_of_reach;
    s.sec.reach_sum += s.reach;
    s.sec.veh_sum += veh;
    s.sec.ped_sum += peds;
    s.sec.exact_sum += exact;                                  // 2026-12-09 entity bounds
    s.sec.exact_tris_sum += static_cast<uint32_t>(exact_tris);
    s.sec.obj_sum += objs;
    update_entity_rails(me, now, true);
    try {
        log_hits_and_impulses(now, rt);
    } catch (int) {
        return false;
    }
    QueryPerformanceCounter(&t1);
    const double us = qpc_us(t0, t1);
    s.sec.us_sum += us;
    s.sec.us_max = std::max(s.sec.us_max, us);
    ++s.sec.ticks;
    if (now >= s.next_log) {
        s.next_log = now + 1000;
        const Sec& c = s.sec;
        const double tk = c.ticks ? c.ticks : 1;
        {  // 2026-12-11 live stats: the same counters, with or without log_verbose
            stats::Rec& r = stats::cur();
            r.have_dyn = true;
            r.d_scans = c.scans, r.d_veh = c.listed_veh, r.d_peds = c.listed_ped;
            r.d_tracked = static_cast<uint32_t>(s.tracks.size()), r.d_listed = c.objects_listed;
            r.d_oscans = c.o_scans, r.d_ofail = c.o_scan_fail, r.d_mreads = c.m_reads, r.d_mlost = c.m_lost;
            r.d_bodies = c.bodies_sum / tk, r.d_props = c.obj_sum / tk, r.d_us_avg = c.us_sum / tk, r.d_us_max = c.us_max;
            r.pa_on = ebounds::cfg().props_all != 0;  // 2026-12-11 bnd_props_all
            r.pa_seen = c.pa_seen, r.pa_excluded = c.pa_excluded, r.pa_refused = c.pa_refused, r.pa_new = c.pa_new, r.pa_dropped = c.pa_dropped;
            r.pa_bodies = c.pa_sent_sum / tk, r.pa_tris = c.pa_tris_sum / tk, r.pa_scan_us = c.pa_scan_us;
        }
        if (ebounds::cfg().props_all)
            DLOGI("1 s bnd_props_all=%s: %u candidates scanned, %u excluded (ours / attached / no collision), %u refused "
                  "(plants, trees off, skip list, cover flags, or flags not read yet), %u loaded, %u unloaded | avg %.1f "
                  "extra bodies, %.0f triangles (no boxes) | prop scans %.0f us this second; dynamic tick avg %.0f us, "
                  "max %.0f | unknown-shape models %zu",
                  ebounds::cfg().props_all == 1 ? "all" : "cover", c.pa_seen, c.pa_excluded, c.pa_refused, c.pa_new,
                  c.pa_dropped, c.pa_sent_sum / tk, c.pa_tris_sum / tk, c.pa_scan_us, c.us_sum / tk, c.us_max,
                  s.ledger.size());
        ledger_flush(now);  // 2026-12-11: at most every 30 s, only when changed
        if (s.cfg.log_verbose) {
        DLOGI("1 s: %u list reads (game listed %u vehicles, %u peds%s), %zu tracked | sent %u times, avg %.1f bodies "
              "(%.1f vehicles, %.1f peds), max %u; accepted %u, rejected %u (last %u -> %u) | skipped: %u in vehicles, "
              "%u dead, %u bad | hit records %u, impulses %u, vanished %u, dropped %u | %u fast list reads, %u newly "
              "sent (max %u ms from first listing) | %.0f us per tick avg, %.0f max | reach avg %.1f m, %.1f nearby "
              "left out of reach",
              c.scans, c.listed_veh, c.listed_ped, c.list_fail ? ", SOME LISTS UNREADABLE" : "", s.tracks.size(),
              c.sends, c.bodies_sum / tk, c.veh_sum / tk, c.ped_sum / tk, c.bodies_max, c.accepted_calls,
              c.rejected_calls, s.last_sent, s.last_ret, c.skipped_in_vehicle, c.skipped_dead, c.skipped_bad,
              c.hit_records, c.impulses, c.vanished, c.dropped, c.fast_scans, c.first_sent, c.first_delay_ms_max,
              c.us_sum / tk, c.us_max, c.reach_sum / tk, c.out_of_reach_sum / tk);
        if (s.cfg.keep_cars || s.cfg.keep_peds) {  // 2026-12-09 keep cars / peds
            DLOGI("1 s keep cars + peds (radius %.0f m): claimed %u (read back as mission entity), claim failed %u, released "
                  "%u, left alone (already mission) %u, held now %u; totals claimed %llu released %llu",
                  s.cfg.keep_radius, g_keep.claimed, g_keep.claim_failed, g_keep.released, g_keep.foreign,
                  held_now(), static_cast<unsigned long long>(g_keep.total_claimed),
                  static_cast<unsigned long long>(g_keep.total_released));
        }
        if (ebounds::cfg().on)  // 2026-12-09 entity bounds
            DLOGI("1 s exact: avg %.1f bodies with exact templates (%.0f triangles), %.1f props (object scan listed %u), "
                  "%u sends over the triangle budget, %zu entity rails",
                  c.exact_sum / tk, c.exact_tris_sum / tk, c.obj_sum / tk, c.objects_listed, c.over_budget, s.rails_count);
        if (ebounds::cfg().on && ebounds::cfg().props) {  // 2026-12-09 dynobj: prop identity / presence / knocks
            uint32_t tracked = 0, marked = 0;
            for (const auto& kv : s.tracks)
                if (kv.second.obj) ++tracked, marked += kv.second.marked;
            DLOGI("1 s objects: %u tracked (%u marked models) | %u full scans (%u failed) found %u: matched %u by "
                  "handle + %u by place, %u new, %u over bnd_props_max | %u scan misses, dropped %u (missed %d scans) + %u "
                  "(out of range) | avg %.1f props sent; handle live %u / stale %u prop-ticks, %u sends from the last pose | "
                  "present->absent %u (unexpected), absent->present %u; session %llu / %llu | impulses applied %u, "
                  "to props held by GTA so far %u, no live handle %u, readbacks without a reading %u, re-find scans %u | dynobj2: %u nearer props took a far one's slot, %u prop "
                  "sends as boxes over bnd_tri_budget_props",
                  tracked, marked, c.o_scans, c.o_scan_fail, c.o_found, c.o_by_handle, c.o_by_place, c.o_new,
                  c.o_capped, c.o_missed, c.o_drop_miss, s.cfg.obj_miss_scans, c.o_drop_range, c.o_sent_sum / tk,
                  c.o_live_ticks, c.o_stale_ticks, c.o_reused, c.o_p2a, c.o_a2p,
                  static_cast<unsigned long long>(s.total_p2a), static_cast<unsigned long long>(s.total_a2p), c.imp_applied,
                  c.imp_held, c.imp_skipped, c.imp_rb_skipped, c.o_follow_scans, c.o_evicted, c.o_over_budget);
            DLOGI("1 s movers: %u re-finds (%u lost) | fixed props: %u sends from the read-once pose | props at rest: %u "
                  "sends from the last pose, %u woken (a scan found them moved) | scans at the game's 256 cap: %u (last at %.1f, %.1f; +%u objects from the 10 m scan)",
                  c.m_reads, c.m_lost, c.f_reused, c.r_reused, c.r_woke, c.o_scan_capped, c.capped_at.x, c.capped_at.y,
                  c.o_near_added);
            uint32_t on = 0, emit = 0, dyn = 0, bound = 0;  // 2026-12-14 (owner) bridge sites
            for (const bsite::Site& st : s.sites)
                if (st.active) ++on, emit += site_emits(st), dyn += st.dyn, bound += st.bound != 0;
            DLOGI("1 s bridges: %u sites active (%u static in the host world, %u dynamic, %u bound to an entity) | %u site "
                  "scans found %u entities the full scan missed",
                  on, emit, dyn, bound, c.site_scans, c.site_found);
        }
        if (s.cfg.ped_parts)  // 2026-12-09 dynbounds
            DLOGI("1 s peds: %s; avg %.1f peds as body parts, %.1f as columns, %.1f as boxes, %.1f parts; "
                  "sv_set_ped_parts %u calls, %u rejected (last %u -> %u); bone sets refused: %u not finite, %u far, "
                  "%u limb, %u trunk; %u peds without the bones; bone reads %.0f us per tick avg, %.0f max per ped",
                  parts_active() ? "parts ON" : (s.parts_off ? "parts OFF (runtime refused)" : !s.set_parts ? "parts OFF (no export)" : "parts off (menu)"),
                  c.ped_body_sum / tk, c.ped_col_sum / tk, c.ped_box_sum / tk, c.parts_sum / tk, c.parts_calls,
                  c.parts_rejected, s.parts_last_sent, s.parts_last_ret, c.bone_rejects[1], c.bone_rejects[2],
                  c.bone_rejects[3], c.bone_rejects[4], c.no_bones, c.bones_us_sum / tk, c.bones_us_max);
        }
        g_keep.claimed = g_keep.claim_failed = g_keep.released = g_keep.foreign = g_keep.held = 0;
        s.total_hits += c.hit_records;
        s.total_impulses += c.impulses;
        s.sec = {};
    }
    return true;
}

void boxes(std::vector<SvBox>& out, int which) {  // 0.8.0 collision view
    const State& s = S();
    for (size_t i = 0; i < s.bodies.size(); ++i) {
        if (which != 0) {  // 2026-12-09 debuglegend: cars / peds vs props
            const auto kt = i < s.sent_keys.size() ? s.tracks.find(s.sent_keys[i]) : s.tracks.end();
            const bool obj = kt != s.tracks.end() && kt->second.kind == kKindObject;
            if (obj != (which == 2)) continue;
        }
        if (s.bodies[i].model_hash != 0 && ebounds::cfg().on && ebounds::cfg().view && i < s.sent_keys.size()) {
            auto it = s.tracks.find(s.sent_keys[i]);  // 2026-12-09 entity bounds: exact ones are drawn by exact_lines
            // 2026-12-11: a memory-only shape (no template edges to draw) keeps its box in the view
            if (it != s.tracks.end() && it->second.exact && ebounds::model(it->second.model)) continue;
        }
        out.push_back(s.bodies[i].fallback);
    }
}

// 2026-12-09 entity bounds: the exact templates sent last, as world-space edges (bnd_view_max_lines at most).
void exact_lines(const std::function<void(const float a[3], const float b[3])>& line, int which) {
    const State& s = S();
    const ebounds::Cfg& bc = ebounds::cfg();
    if (!bc.on || !bc.view) return;
    int left = bc.view_max_lines;
    for (size_t i = 0; i < s.bodies.size() && i < s.sent_keys.size() && left > 0; ++i) {
        auto it = s.tracks.find(s.sent_keys[i]);
        if (it == s.tracks.end() || !it->second.exact || !it->second.axes_ok) continue;
        if (which != 0 && (it->second.kind == kKindObject) != (which == 2)) continue;  // 2026-12-09 debuglegend
        const ebounds::Model* m = ebounds::model(it->second.model);
        if (!m) continue;
        for (size_t e = 0; e + 6 <= m->edges.size() && left > 0; e += 6, --left) {
            float a[3], b[3];
            to_world(it->second, &m->edges[e], a);
            to_world(it->second, &m->edges[e + 3], b);
            line(a, b);
        }
    }
}

// 2026-12-09 dynbounds: wireframes of the ped parts sent last.
void ped_part_lines(const std::function<void(const float a[3], const float b[3])>& line) {
    for (const SvPedPart& p : S().parts) pedshape::wire(p, line);
}

void log_stats(const char* why) {
    State& s = S();
    uint32_t veh = 0, peds = 0, bones = 0;
    for (const auto& kv : s.tracks) {
        (kv.second.kind == kKindVehicle ? veh : peds) += 1;
        bones += kv.second.bone >= 0;
    }
    DLOGI("stats (%s): %s, %s; tracked %u vehicles (%u with bumper_r) + %u peds, %zu models measured; last send %u -> "
          "%u; totals %llu sends, %llu hit records, %llu impulses, %llu vanished; exports set %d hits %d impulses %d",
          why, enabled() ? "ON" : (configured() ? "off (menu)" : "OFF (ini)"), s.was_active ? "active" : "idle", veh,
          bones, peds, s.dims.size(), s.last_sent, s.last_ret, static_cast<unsigned long long>(s.total_sends),
          static_cast<unsigned long long>(s.total_hits), static_cast<unsigned long long>(s.total_impulses),
          static_cast<unsigned long long>(s.total_vanished), s.set_bodies != nullptr, s.get_hits != nullptr,
          s.get_impulses != nullptr);
    ebounds::log_stats(why);  // 2026-12-09 entity bounds
    DLOGI("ped parts (%s): %s; last call %u parts -> %u, %llu calls; %zu ped models checked for bones",  // dynbounds
          why, parts_active() ? "ON" : (!s.cfg.ped_parts ? "OFF (ini)" : s.parts_off ? "OFF (runtime refused)" : !s.set_parts ? "OFF (no export)" : "off (menu)"),
          s.parts_last_sent, s.parts_last_ret, static_cast<unsigned long long>(s.parts_total_calls), s.bones_ok.size());
    for (const auto& kv : s.tracks) {
        const Track& t = kv.second;
        if (t.dist > 15.0f) continue;
        DLOGI("  %s #%u model %016llX at %.1f m, bone %d, %u hit records%s%s", kind_name(t.kind), t.id,
              static_cast<unsigned long long>(t.model), t.dist, t.bone, t.hits,
              t.kind != kKindPed ? "" : t.ped_shape == 1 ? ", body parts" : t.ped_shape == 2 ? ", column" : ", box",
              t.kind == kKindPed && t.ped_reject ? (std::string(" (bones refused: ") + pedshape::reject_name(t.ped_reject) + ")").c_str() : "");
    }
}

}  // namespace dynamic
