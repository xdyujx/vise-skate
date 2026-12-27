// vise-skate: stage B "body pose" (2026-12-08). Drives the player's GTA VI skeleton from the SK8V runtime's
// character pose through the post-writer hook in skeleton.cpp (detour of the per-frame pose writer 0x04DA5740), and
// a one-shot head-turn test of that path. Runs in the tick (no natives here: the caller passes the ped handle and
// model); the hook side never calls natives. Evidence: code/brain/character/notes/ped-skeleton.md section 9.
#pragma once

#include <cstdint>
#include <string>

struct SvOutput;
namespace skel {
struct Pose;
}

namespace pose {

using LogFn = void (*)(bool warn, const char* text);

// ini: pose=1 (on while skating), pose_test_seconds_hook=5, pose_test_degrees_hook=45; 0.7.1: pose_scale_skeleton=1
// (the runtime gets the live skeleton scaled by the entity scale), pose_twist_max_deg=120 (roll-bone twist clamp),
// pose_skip_<MODEL16HEX> / pose_bind_<MODEL16HEX> (added to pose_skip / pose_bind for that model only).
void init(const std::wstring& ini_path, const std::wstring& skate_dir, LogFn log);

// 0.7.1 (2026-12-08): natives the tick reads for the "Character report (logged)" row (pose.cpp does the rest from
// the skeleton records: no natives there).
struct ReportIn {
    float origin[3] = {0, 0, 0};    // GET_ENTITY_COORDS (world)
    bool origin_ok = false;
    float ground_z = 0;             // GET_GROUND_Z_AND_NORMAL under the origin (from origin + 1 m)
    bool ground_ok = false;
    float height_above_ground = 0;  // ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND 0x5F709C16F2C4A451 (h, b) -> f32
    bool hag_ok = false;
    float ped_z_offset = 1.0f;      // ini: ped origin above Skate's ground contact while skating
    bool skating = false;
};

struct TickIn {
    const SvOutput* ride = nullptr;
    uint64_t ped_lo = 0, ped_hi = 0;  // player ped (16-byte handle), 0 = none
    uint64_t model = 0;               // GET_ENTITY_MODEL of the player (64-bit key), 0 = unknown
    bool skating = false;             // runtime ACTIVE this tick (after sv_get_output)
    void* rt = nullptr;               // sv_create handle (null = layer mode / no runtime)
    void* mod = nullptr;              // SkateVRuntime.dll HMODULE
    uint32_t presentation_flags = 1;  // the runtime's create flags (bit 0 = GTA renders the ped: pose published)
    // Optional idle-only callback probes flat ground under an actual foot, in world space.
    bool (*contact_ground)(float x, float y, float z, float& ground) = nullptr;
    const ReportIn* report = nullptr; // 0.7.1: non-null = write the character report this tick
};
void probe_before_start(const TickIn& in);
void tick(const TickIn& in);
// Visual world-space translation of the last published pose, for a carried board (tick thread).
float contact_shift_z();
float board_scale();
float physics_scale();
// Tick thread. Zero means the current skeleton is still loading.
float preflight_size(const TickIn& in);
void set_physics_size(float size);

void set_enabled(bool on);  // menu toggle (atomic only)
// 2026-12-10 gun aim (any thread, atomic only): on = the bones below SKEL_Spine3 (arms, neck, head) keep GTA's local
// pose on top of Skate's hips and spine (kPoseFollow) instead of Skate's.
void set_upper_gta(bool on);
void set_spine_full(int d);  // 2026-12-10: SKEL_Spine<d> fully GTA's from this d while aiming (lower ones blend)
void set_one_arm(bool on);   // 2026-12-10: while aiming, the left arm stays Skate's (one-arm aim behind the board)
bool body_heading(float& rad);  // 2026-12-10: Skate's pelvis facing as a GTA heading (radians), false if stale (> 500 ms)
void set_aim_look(bool on, float yaw_rel, float pitch);  // 2026-12-10: neck / head look (radians, rel. to the ped)
bool enabled();
void request_test();        // menu action (atomic only)
void request_report();      // 0.7.1 menu action (atomic only)
bool report_pending();      // the tick reads the report natives only then (consumed by tick with report set)
void shutdown();            // plugin unload: unhook
void runtime_recreated();   // 0.8.3: a new runtime handle needs sv_set_character again

// 2026-12-09 transition (PORT.md section 33), ini pose_prewarm=1: while on foot, every 2 s the tick passes the
// model (TickIn.model) when this is true; tick() then resolves the skeleton, writes skeleton.json on a worker thread
// and sends sv_set_character once per (model, scale, runtime), so a start does none of that on its first frame.
bool wants_model();

// 2026-12-09 anim-review: per-stage readout for the secondary-motion diag (secmo.cpp). No natives: the caller adds the
// engine's own answers (GET_WORLD_POSITION_OF_ENTITY_BONE, _GET_LAST_DRAWN_POSITION_OF_ENTITY_BONE). For each named
// bone: our target (the runtime's model-space transform this tick, only for Skate-posed bones) and S's object record
// as it is now (after the hook's last apply), both also in world space through S's entity matrix.
struct StageBone {
    int index = -1, slot = -1;      // global bone index / pose-buffer slot (-1 = not found / not animated)
    bool target_ok = false, obj_ok = false;
    float target_model[3] = {}, target_world[3] = {}, target_q[4] = {0, 0, 0, 1};
    float obj_model[3] = {}, obj_world[3] = {}, obj_q[4] = {0, 0, 0, 1};
    float ang_deg = -1.0f;          // target vs object rotation (deg), -1 = no target
};
// false = no resolved skeleton this session (or a skeleton change): nothing filled. Tick only.
bool stage_bones(const char* const* names, uint32_t n, StageBone* out, uint32_t& bones_total);
// 2026-12-09 anim-inject: the player's skeleton S and its entity matrix pointer (S+8) from the cached resolve, re-read
// now (no natives). false = nothing resolved this session / the skeleton changed. Tick only.
bool player_matrix(uintptr_t& skel, uintptr_t& ent);
// 2026-12-09 garments (PORT.md section 46): ini ovr_rel A/B (0 game-relative, 1 bind chain for every non-SKEL_/RB_
// bone except ovr_bind_keep); the next tick with a known model rebuilds the flags.
void set_ovr_bind(bool on);  // menu (atomic only)
bool ovr_bind_on();
// The player's bone `name`: global index, slot, its nearest Skate-posed ancestor (itself when posed) and that
// ancestor's target model transform this tick (have_target false when not skating). Tick only.
bool garm_bone(const char* name, int& index, int& slot, int& anc, float anc_q[4], float anc_t[3], bool& have_target);
const char* bone_name(int index);
// the player's cached resolve (ped, S, parts, entity matrix pointer), re-read now. Tick only.
bool player_pose(skel::Pose& out);

// 0.8.0 (2026-12-08, PORT.md section 21): A/B "publish to the hook" (off: the tick computes the pose, the hook gets
// no target) and the per-second pose tick timing (consumed by perf()).
void set_publish(bool on);  // menu (atomic only)
bool publish();
struct Perf {
    uint64_t ticks = 0, skate_ticks = 0, resolves = 0, cached = 0, entries = 0;
    double tick_us = 0, tick_max_us = 0, getpose_us = 0, resolve_us = 0;  // sums (max: max)
    double read_us = 0, pass_us = 0, pub_us = 0;  // the rest: entity + root reads, pass 1 + 2, coverage/publish
    uint32_t bones = 0;
};
void perf(Perf& out);

}  // namespace pose
