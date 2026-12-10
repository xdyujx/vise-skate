// vise-skate: GTA VI 1.0.2.1 ped skeleton reader / one-bone writer (stage A of "body pose").
// Layout, RVAs and evidence: code/brain/character/notes/ped-skeleton.md. No natives here (the caller runs those in the
// tick); every engine call and memory access is build-checked, signature-checked and SEH-guarded, and the first
// fault switches the whole module off for the session.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace skel {

constexpr uint32_t kMaxBones = 2048, kMaxParts = 16;

// One resolved skeleton (valid for the tick it was resolved in).
struct Pose {
    uintptr_t base = 0;     // game image base (larp-image-*.dll under larp)
    uintptr_t ped = 0;      // CPed* (0x0526E340 resolver)
    uintptr_t getter = 0;   // ped vtable +0xA8 target (absolute)
    uintptr_t skel = 0;     // the skeleton object S (ped vtable +0xA8 result)
    uintptr_t buf = 0;      // S+0x00 pose buffer
    uintptr_t ent = 0;      // S+0x08 entity matrix (4 rows x 16 bytes)
    uint32_t parts = 0;     // S+0x14 skeleton-data parts
    uintptr_t part[kMaxParts] = {};      // S+0x18 + 8*i  (crSkeletonData*)
    uint32_t part_bones[kMaxParts] = {}; // part +0x6C (u16)
    uint32_t part0 = 0;     // S+0x1D0 bones of part 0
    uint32_t total = 0;     // S+0x1D4 bones in all parts
    uint32_t slots = 0;     // S+0x1D8 K: animated transforms (records) in the pose buffer
    // pose buffer: [K locals][root][K objects][i16 slot[total]][i16 parent[total]], records 0x30 = quat, trans, scale
    uintptr_t local_at(int slot) const { return buf + uintptr_t(slot) * 0x30; }
    uintptr_t root_at() const { return buf + uintptr_t(slots) * 0x30; }
    uintptr_t object_at(int slot) const { return buf + (uintptr_t(slots) + 1 + uintptr_t(slot)) * 0x30; }
    uintptr_t slot_table() const { return buf + (uintptr_t(slots) * 2 + 1) * 0x30; }
    uintptr_t parent_table() const { return slot_table() + uintptr_t(total) * 2; }
};

struct Rec {  // one pose record (0x30)
    float q[4], t[4], s[4];
};

struct Bone {
    int index = -1;
    uint32_t id32 = 0;      // bone record +0x1C (key map; not joaat of the name)
    uint16_t id16 = 0;      // bone record +0x4A (key map)
    int16_t parent_data = -1;  // bone record +0x46 (index within its part)
    int16_t parent = -1;       // pose buffer parent table (global index)
    int16_t slot = -1;         // pose buffer slot table (-1 = not animated)
    uint32_t part = 0;
    char name[64] = {};
    float bq[4] = {}, bt[3] = {}, bs[3] = {};  // bind local (bone record)
    bool live = false;
    Rec local{}, object{};
};

struct Status {
    bool off = false;       // switched off after a fault or a failed build/signature check
    std::string why;        // last reason
};

// Image base + build + signature checks (once; cached). false = unusable this session.
bool ready(std::string& why);
const Status& status();

// Resolves the skeleton of the ped behind a 16-byte handle and validates the layout. Calls two engine functions
// (resolver, ped vtable +0xA8) under SEH.
bool resolve(uint64_t lo, uint64_t hi, Pose& out, std::string& why);

// Reads every bone (names, ids, parents, bind locals, live local/object records). Guarded reads only.
bool read_bones(const Pose& p, std::vector<Bone>& out, std::string& why);

bool read_rec(uintptr_t at, Rec& out);
bool write_quat(uintptr_t rec_at, const float q[4]);  // targeted, writable check, SEH; returns false on fault
bool read_bytes(uintptr_t at, void* dst, size_t n);

// Entity transform: rows R0..R2 (unit axes), scale (x = y = row1.w + 1, z = row2.w + 1; row0.w is not a scale) and
// the sector-packed translation row.
struct Entity {
    float r[3][3];
    float scale[3];
    float t_rem[3];
    int16_t sector[2];
    float t_world[3];  // t_rem + 32 * sector (x, y)
};
bool read_entity(const Pose& p, Entity& e);
// model-space point -> world, as the game's 0x04FB4F10 does (translation from the decoded row)
void to_world(const Entity& e, const float p[3], float out[3]);

// Background change-timing sampler for one record (reads only; own thread, bounded).
void timing_start(uintptr_t rec_at, const float ours[4], uint32_t ms);
void timing_note_tick();      // the tick's start time (QPC)
void timing_set_ours(const float ours[4]);
void timing_retarget(uintptr_t rec_at);  // the record moved (new pose buffer): watch the new address, no event
bool timing_done();
std::string timing_summary();

// Description of the last fault (module + RVA), "" if none.
std::string last_fault();

// Pose buffer address history (S+0 changes every 0.3-0.5 s in game): every address, dwell, reuse vs new.
void buf_reset();
bool buf_note(uintptr_t buf);  // true = the buffer moved since the last note
std::string buf_summary();

// "Find pose writer": hardware write watch (DR0-DR3, write, 8 bytes) on the bone's object record, its local record,
// the buffer's first record and S+0 on every thread of the process (threads that already use debug registers are
// left alone). A first-in VEH records RIP, thread, registers, unwind and a call-preceded stack scan into a fixed
// ring. Stops at max_hits or ms; re-arms when the buffer moves; clears every thread at the end, on a fault, and in
// watch_shutdown(). No natives.
bool watch_start(const Pose& p, int slot, uint32_t max_hits, uint32_t ms, std::string& msg);
bool watch_active();
void watch_tick(const Pose* p, std::vector<std::string>& lines);  // once per tick; p = this tick's resolve or null
void watch_stop(const char* why, std::vector<std::string>& lines);
void watch_shutdown();  // plugin unload: clear the debug registers, remove the VEH

// ---- stage B: post-writer pose hook (detour of the per-frame pose writer 0x04DA5740) ----
// The tick fills the back frame and publishes it (lock-free triple buffer); the hook, on the game's anim worker,
// right after the writer, applies the latest frame to the target skeleton's current buffer (S+0 read per call).
enum PoseMode : uint8_t {
    kPoseSetObject = 0,    // object := (q, t) given in model space; local derived from the parent as it is now
    kPoseFollow = 1,       // object := parent object * the game's local (children of posed bones)
    kPoseRotateLocal = 2,  // local.q := local.q * q, then object := parent object * local (tests)
    kPoseSetLocal = 3,     // local.q/t := (q, t) (the game's local scale kept), object := parent object * local
    kPoseGameRot = 4,      // 2026-12-10 gun aim: object.q := nlerp(q, the game's object q, lt[0]); object.t := t
    kPoseFollowLook = 5,   // 2026-12-10 gun aim: follow, then turn the bone so its forward (q[0..2], bone object
                           // frame) points at t (model-space unit direction): lt[0] share of the angle, at most lt[1] rad
                           // (2026-12-08: ini pose_bind, helpers held at their bind local instead of the game's)
};
struct PoseEntry {
    int16_t slot = -1;
    int16_t parent_slot = -1;  // -1 = the root record
    uint8_t mode = kPoseFollow;
    uint8_t inject = 0;        // 0.7.2 pose_mode=output: write lq/lt into the anim output before the writer runs
    int16_t bone = -1;         // global bone index (row of the writer's index table)
    float q[4] = {0, 0, 0, 1};
    float t[3] = {};
    float lq[4] = {0, 0, 0, 1};  // 0.7.2: the local (parent-relative) rotation / translation for the anim output
    float lt[3] = {};
};
// 0.8.0 (2026-12-08, PORT.md section 21): anim output injection, per channel (rotation / translation) categories.
// Table codes (per bone channel, from the index table): kInjOk writable, kInjMisaligned (offset not a multiple of 4 or
// bone out of range), kInjShared (another plain track reads the same floats), kInjSharedBit15 (only bit-15 tracks read
// them: refused only in bit-15 mode "frame"), kInjBit15 (the channel's own offset has bit 15: in mode "other" it does
// not address this frame), kInjOverlap (rotation and translation overlap). Value codes (per frame): kInjBind (a bind
// marker / non-finite value: written when pose_inject_over_bind), kInjValue (finite but implausible: refused).
enum InjCat : int { kInjOk = 0, kInjMisaligned, kInjShared, kInjSharedBit15, kInjBit15, kInjOverlap, kInjBind, kInjValue,
                    kInjCats };
const char* inj_cat_name(int c);
// pose_bit15: 0 = "frame" (bit-15 offsets index this frame too: 0.7.2 behaviour), 1 = "other" (they do not: their
// floats are left out of the overlap count and the channel is not written). pose_inject_over_bind: see kInjBind.
void inj_config(int bit15_mode, bool over_bind);

struct PoseFrame {
    uintptr_t skel = 0;  // only this skeleton is posed
    uint32_t slots = 0, total = 0;  // must match S+0x1D8 / S+0x1D4 at apply time
    uint32_t n = 0;                 // entries, parents before children
    uint64_t made_ms = 0;           // set by hook_publish; frames older than 400 ms are not applied
    PoseEntry e[kMaxBones];
};
struct HookStats {
    uint64_t calls = 0, matches = 0, applied = 0, moves = 0, stale = 0, empty = 0, mismatch = 0, busy = 0;
    // 0.7.2 pose_mode=output: frames whose anim output got our locals, bones written, bones refused by the index
    // table check (shared / overlapping / out-of-range offsets), calls refused whole (table or frame check failed)
    uint64_t injected = 0, inj_bones = 0, inj_refused = 0, inj_failed = 0;
    // 0.8.0: bones with one channel written; channel counts per InjCat (kInjOk = channels written)
    uint64_t inj_partial = 0, inj_cat[kInjCats] = {};
    // 0.8.0 sibling skeletons (clothes / hair / hat posed from the player's anim output): plans live, calls applied,
    // bones written, calls skipped (header changed / no fresh snapshot / torn snapshot)
    uint64_t sib_plans = 0, sib_calls = 0, sib_bones = 0, sib_skipped = 0, sib_torn = 0;
    // 0.8.0b: post pass entries redone / skipped (already right from the injected frame), garment bones re-anchored
    uint64_t post_done = 0, post_skipped = 0, reanchored = 0;
    std::string inj_why;  // last whole-call refusal reason
    bool off = false, installed = false;
    float last_q[4] = {};  // local quat of the first entry after the last apply
    std::string fault;
};
bool hook_install(std::string& msg);  // build + signature checks, stub within 2 GB, atomic 8-byte patch, readback
void hook_uninstall();                // restores the 8 bytes (the stub stays allocated)
bool hook_installed();
void hook_set_target(uintptr_t skel); // 0 = pose nothing
uintptr_t hook_target();
PoseFrame& hook_back_frame();         // tick only
void hook_publish();                  // tick only
void hook_clear();                    // publish an empty frame
void hook_stats(HookStats& s);

// ---- 0.7.2 (2026-12-08, PORT.md section 20): clothes / attachments follow the pose ----
// pose_mode: false = after_writer (0.3-0.7.1: only S's records are rewritten after the writer), true = output (the
// player's anim output frame gets our posed locals BEFORE the writer, then the after-writer pass runs as before).
// The frame is the writer's source; later jobs of the same chain (0x048AA870: attachments, fragment sync) read
// the frame through the same index table, not S's records.
void hook_set_output_mode(bool on);
bool hook_output_mode();

// ---- 0.8.0 (2026-12-08, PORT.md section 21): FPS profile and A/B ----
// Pass-through: the detour only calls the original writer (nothing read or written; timing still counted).
void hook_set_passthrough(bool on);
bool hook_passthrough();
// Hook timing since the last call (consumed): player writer calls timed, our time before / after the original
// (pre = rewrite check + anim output injection, post = S's records), the original writer for the player, the slowest
// call of ours, and every 32nd other ped's writer as a baseline. vq_calls = VirtualQuery walks inside the hook.
struct HookPerf {
    uint64_t calls = 0, matches = 0, busy = 0;  // totals (the caller diffs them)
    uint64_t timed = 0, other_n = 0, vq_calls = 0;
    double pre_us = 0, post_us = 0, orig_us = 0, max_ours_us = 0, other_us = 0;  // sums (max: max)
    double sib_us = 0;  // sibling skeleton passes (sum)
    bool pass = false, output = false, target = false;
};
void hook_perf(HookPerf& p);
// Re-reads S's header (buffer, entity matrix, counts) from memory only (SEH, no engine call); false = counts changed
// or unreadable: resolve again.
bool reread(Pose& p);

// Diagnostics, armed by the tick at a ride start. Category per slot: 0 SKEL_, 1 RB_, 2 GM_ (garment / cloth bones),
// 3 FB_/FACIAL_ (face), 4 other helpers (MH_, BM_, PH_, ...).
constexpr int kCats = 5;
struct HookDiag {
    // "rewrite" check: the records right after our write vs the same slots at the player's next writer call
    bool rewrite_done = false;
    uint32_t slots = 0;
    uint32_t changed_local[kCats] = {}, changed_object[kCats] = {}, total[kCats] = {};
    float max_obj_dt[kCats] = {}, max_obj_deg[kCats] = {};
    int16_t first_changed[kCats][6] = {};  // up to 6 changed slots per category (-1 = none)
    bool buf_moved = false;
    uint32_t ms_between = 0;
    // "siblings" check: other writer calls (other skeletons) sharing the player's anim output or index table
    bool sib_done = false;
    uint32_t player_calls = 0, src_changes = 0;
    uintptr_t player_ret = 0;  // return address of the player's writer call (image RVA; absolute if outside)
    struct Sib {
        uintptr_t skel = 0, ret = 0;  // ret: caller's return address (image RVA)
        uint32_t calls = 0, same_src = 0, same_idx = 0, slots = 0, total = 0;
    } sib[8];
    uint32_t nsib = 0, sib_overflow = 0;
    // index table check (output mode, or computed once for the diag): bones, table bytes, frame floats spanned,
    // bones whose rotation + translation tracks are private (injectable), offsets with the 0x8000 bit
    uint32_t tab_bones = 0, tab_bytes = 0, frame_floats = 0, private_bones = 0, high_bit = 0;
    uint32_t chan_codes[2][kInjCats] = {};  // 0.8.0: bones per table code, [0] rotation, [1] translation
    bool tab_ok = false;
};
// cat: one byte per slot (copied); window_ms: how long the sibling check runs
void hook_diag_arm(const uint8_t* cat, uint32_t n, uint32_t window_ms);
// true once both checks finished (or timed out); copies the results and disarms
bool hook_diag_take(HookDiag& out);

// ---- 0.8.0 sibling skeletons (PORT.md section 21) ----
// The hook notes every other skeleton posed from the player's anim output (same output pointer as the player's last
// writer call). sib_tick (tick) turns each into a plan: its bones mapped to the player's by id16 (else id32);
// mapped bones whose parent maps to the player bone's parent copy the player's local (as posed by us), other mapped
// bones copy the player's object record when both roots agree, unmapped descendants follow. After the original writer
// runs for that skeleton, the hook applies the plan from a snapshot of the player's records taken after our apply
// (double-buffered, sequence-checked: no lock). Plans unseen for 3 s are dropped. `log` gets one line per plan made.
void sib_set_enabled(bool on);  // 0.8.0b: off by default (animation-pipeline.md section 4: false positives)

// ---- 0.8.0b garment / helper re-anchoring (animation-pipeline.md to-do 3) ----
// Per bone: slot, its parent's slot (-1 root), the anchor's slot (nearest SKEL_Pelvis / SKEL_Spine* ancestor) and the
// path below the anchor down to the bone (global bone indices + bind locals), parents first.
struct ReanchorBone {
    int16_t slot = -1, parent_slot = -1, anchor_slot = -1;
    uint16_t path_off = 0, path_len = 0;
};
struct ReanchorPath {
    int16_t bone = -1;
    float bq[4] = {0, 0, 0, 1}, bt[3] = {};
};
struct ReanchorPlan {
    uintptr_t skel = 0;
    uint32_t total = 0, slots = 0;
    bool use_bind = false;  // 0.8.8: the path below the anchor from bind locals (no frame read in the hook)
    std::vector<ReanchorBone> b;
    std::vector<ReanchorPath> path;
};
void reanchor_set(ReanchorPlan* plan);  // tick; takes ownership (nullptr = off)

// Flagged entries whose channel the index table refuses (for the once-per-ride per-bone log). Tick only.
struct InjCode {
    int16_t bone;
    uint8_t rot, trans;  // InjCat
};
uint32_t inj_codes(const PoseFrame& f, InjCode* out, uint32_t max);
void sib_tick(const Pose& player, std::vector<std::string>& log);
struct SibInfo {
    uintptr_t skel = 0;
    uint32_t total = 0, slots = 0, mapped_local = 0, mapped_object = 0, follow = 0;
    uint64_t applied = 0;
};
uint32_t sib_list(SibInfo* out, uint32_t max);

// ---- 2026-12-09 anim-inject (PORT.md section 45, notes/2026-12-09-anim-inject.md) ----
// The player's anim batch (motion tree -> frame -> POSE job / our hook -> CONSUMER job: attachments 0x04EE3000,
// fragment sync) runs on a job worker at its own time, and at times only every other game frame ([mem] 2026-12-09:
// 12 player writer calls vs 25 published frames in a second). World-space outputs of that batch (attached props
// such as a hat: 0x04EE3000 -> 0x00075A70 reads entity matrices at +0x50, sector-packed translation at +0x80
// [ghidra]) use the entity matrix as it is at that moment, while the body is skinned with the matrix at render time.
//
// Anim stamp: at each player writer call (pre_writer, under `reading`) the hook records the call count, its QPC time
// and the entity's world translation (S+8 = entity +0x50 matrix: rows at +0x00/+0x10/+0x20, translation remainder at
// +0x30 and int16 sector x/y at +0x3C/+0x3E: world = rem + 32 * sector) before and after the optional hook placement.
struct AnimStamp {
    uint64_t calls = 0, qpc = 0;          // player writer calls seen by pre_writer (total), QPC of the last one
    float before[3] = {}, after[3] = {};  // entity world translation at that call: as found / after hook placement
    uint64_t hp_writes = 0, hp_skips = 0; // hook placements written / refused (move above max, pointer changed)
    uint64_t hp_idle = 0;                 // hook placement on, but the call came early after the tick (not needed)
    double hp_move_sum = 0;               // metres moved by the hook placements (sum)
    float hp_move_max = 0;
};
bool anim_stamp(AnimStamp& out);  // tick; false = torn read or no call yet
// Hook placement (ainj_hook_place): at each player writer call, before the original, the entity translation becomes
// base + vel * lead_s (where the next script tick will put the ped), when that is within max_m of the current one
// and the matrix pointer is `ent` (validated on the tick). Translation lanes only (w lanes / sector, rows untouched).
struct HookPlace {
    bool on = false;
    uintptr_t ent = 0;
    float base[3] = {}, vel[3] = {};
    float lead_s = 0, max_m = 1.5f;
    // adaptive lead: a call less than min_elapsed_qpc after pub_qpc (the tick that published this) belongs to the frame
    // of that tick (the matrix already holds base): nothing is written. 0 = always write.
    uint64_t pub_qpc = 0, min_elapsed_qpc = 0;
};
void hook_place_set(const HookPlace& hp);  // tick
// Entity matrix by pointer (S+8). read: guarded. write (ainj_matrix_place): rows (nullptr = keep) xyz lanes and the
// world translation as remainder against the CURRENT sector (refused if the remainder would exceed 96 m or the move
// exceeds max_move_m); w lanes untouched; region + SEH guarded. Tick only.
bool read_entity_at(uintptr_t ent, Entity& e);
bool write_entity_at(uintptr_t ent, const float (*rows)[3], const float t_world[3], float max_move_m, std::string& why);
// DOF coverage of the player's index table as the hook last checked it (all bones, not only the posed ones).
struct DofCoverage {
    uint32_t bones = 0;
    uint32_t rot[kInjCats] = {}, trans[kInjCats] = {};  // bones per table code (kInjOk = private track)
    bool ok = false;
};
bool dof_coverage(DofCoverage& out);


// ---- 2026-12-09 garments (code/brain/world/skate/notes/2026-12-09-garments.md, PORT.md section 46). NOT run in game.
// "Linked" skeletons: skeleton objects other than S whose entity matrix pointer (+8) is the player's. Found by the
// writer hook, the render palette hook (0x04E332B0) and the tick's pointer scan; each gets a plan by id16 (the
// sibling machinery: copy object / follow from our post-writer snapshot) applied at its own writer call, right before
// its palette is built, and (link_post) from the player's post-writer pass.
struct LinkConfig {
    bool on = false;     // detection + plans (logged)
    bool apply = false;  // write our pose into linked skeletons
    bool post = false;   // also from the player's post-writer pass
};
void link_config(const LinkConfig& c);
LinkConfig link_config_now();
void link_set_player(const Pose& p);              // tick: publishes S+8 and the part pointers for the hooks
void link_watch(const int16_t* slots, uint32_t n);  // slots the palette hook compares with our snapshot (max 8)
void link_note_scan(uintptr_t S);                 // tick scan found S
// true when S looks like a skeleton object of the entity matrix `ent` (header sane, guarded read)
bool skeleton_of_entity(uintptr_t S, uintptr_t ent, uint32_t* total, uint32_t* slots);
void link_tick(const Pose& player, std::vector<std::string>& log);  // plans for new candidates
void link_forget();
struct LinkCandInfo {
    uintptr_t skel = 0;
    uint32_t src = 0;  // 1 writer, 2 palette, 4 scan, 8 shares a data part only
    uint64_t writer = 0, palette = 0, shared = 0;
    uintptr_t ret = 0;  // last caller RVA
};
uint32_t link_candidates(LinkCandInfo* out, uint32_t max);
struct PlanInfo {
    uintptr_t skel = 0;
    bool linked = false;
    uint32_t total = 0, slots = 0, mapped_local = 0, mapped_object = 0, follow = 0;
    uint64_t applied = 0, by_writer = 0, by_palette = 0, by_post = 0;
};
uint32_t plan_list(PlanInfo* out, uint32_t max);
// render palette builder detour (0x04E332B0): counts calls per skeleton, compares the player's watched records with
// our snapshot at palette time (did a later writer overwrite us?), writes linked skeletons right before their palette.
bool pal_hook_install(std::string& msg);
void pal_hook_uninstall();
bool pal_hook_installed();
struct PalStats {
    bool installed = false;
    uint64_t calls = 0;  // all palette builds (approximate, total)
    uint64_t player = 0, linked = 0, shared = 0, applied = 0, checked = 0, held = 0;  // since the last call
    float max_cm = 0;    // worst watched-bone distance S vs our snapshot at a player palette build
    const char* fault = "";
};
void pal_stats(PalStats& o);
// ini garm_pal_reapply: copy our post-writer snapshot back into S right before the player's palette build
void pal_set_reapply(bool on);
bool pal_reapply_on();
uint64_t pal_reapplied();
// header of any skeleton object S (counts, parts, buffer, entity matrix pointer); guarded
bool pose_of(uintptr_t S, Pose& p, std::string& why);
// the object record our post-writer pass last wrote for `slot` (model space); false = not written / torn
bool snap_object(int slot, Rec& out);
// CPed -> fragment instance (0x04E258F0, signature-checked, SEH); 0 = unavailable
uintptr_t frag_inst(uintptr_t ped);

// 2026-12-09 frag sync (bone watch run 2): detour on the fragment-instance skeleton sync 0x04E2B9F0, which rewrites
// the player's S with the game's pose on another thread after our pass. After each call for the player's fragment
// instance our full post-pass snapshot (every local + object record) is written back (reapply), or only measured.
bool frag_hook_install(std::string& msg);
void frag_hook_uninstall();
void frag_config(bool on, bool reapply);
bool frag_reapply_on();
void frag_set_player(uintptr_t fragment_instance);
struct FragStats {
    bool installed = false, off = false;
    uint64_t calls = 0, player = 0, restored = 0, stale = 0, changed = 0;
    float max_cm = 0;  // largest object move by the game's sync vs our pass (since the last call)
    const char* fault = nullptr;
};
void frag_stats(FragStats& o);  // per-call counters reset

// 2026-12-09 frame-dictionary capture hook (job 0x0435EC20, garments note result 8): our pose into the player's anim
// frame before the game copies it into the frame dictionary (the copy made before the pre-writer injection).
bool cap_hook_install(std::string& msg);
void cap_hook_uninstall();
void cap_config(bool on, bool inject);
struct CapStats {
    bool installed = false, off = false;
    uintptr_t player_dir = 0;
    uint64_t calls = 0, player = 0, injected = 0, busy = 0, stale = 0, learned = 0, unmatched = 0, dir_changes = 0;
    const char* fault = nullptr;
};
void cap_stats(CapStats& o);  // counters reset
// 2026-12-09 simulated layers (garments note section 8): the secondary-motion / CPU cloth job 0x048B0590 reads the anim
// frame, not S. feed = our pose into that frame before the job (the fix); freeze = no cloth step for the player (A/B);
// weight0 = the player's items' secmo weight byte (item+0x1B8) to 0 (fallback, undone when off).
bool sim_hook_install(std::string& msg);
void sim_hook_uninstall();
void sim_config(bool on, bool feed, bool freeze, bool weight0);
uint32_t sim_restore() noexcept;  // tick: weight0 undo (saved weight bytes back); returns how many
struct SimStats {
    bool installed = false, off = false;
    uintptr_t player_dir = 0;
    uint64_t calls = 0, player = 0, injected = 0, stale = 0, busy = 0, frozen = 0, same_src = 0, zeroed = 0,
             zero_read = 0, restored = 0, items = 0, faults = 0, skipped = 0, bad = 0;
    // feed (result 13): injected into the writer's own src; skipped: layout not the writer src's / bad size, writer
    // older than 40 ms, index table larger than the frame; track channels refused past the frame end; sizes in bytes
    uint64_t inj_src = 0, sk_layout = 0, sk_lag = 0, sk_table = 0, clipped = 0, frame_bytes = 0, tab_bytes = 0;
    // result 14: layout A = the writer table's (dir+8); layout B = the other (compact) layout: frames fed through its own
    // bone map (built maps, B tracks, bones mapped per channel), channels written, B frames refused (no map / nothing)
    uintptr_t layout_a = 0, b_layout = 0;
    uint64_t b_bytes = 0, b_tracks = 0, b_mapped_r = 0, b_mapped_t = 0, injected_b = 0, b_channels = 0, sk_map = 0,
             maps_built = 0;
    // result 15: B map source (1 engine table of B's own director, 2 track match); B channels refused: no room before
    // the next track / implausible rotation / implausible translation
    uint64_t b_src = 0, b_room = 0, b_val_q = 0, b_val_t = 0;
    // result 17: B jobs with none of our posed bones (job reason); channels: B track but bone not posed by us, all-ones
    // marker left, unset entry skipped; our posed bones B carries (sum over jobs); B's bone index range
    uint64_t b_no_overlap = 0, b_no_pose = 0, b_nan = 0, b_unset = 0, b_cand = 0;
    int b_lo = -1, b_hi = -1;
    const char* bad_field = nullptr;  // the first bad field seen (sticky), with its value
    uintptr_t bad_value = 0;
    double dt_min_us = -1, dt_max_us = -1;  // cloth job time minus the player's last writer call (-1 = none)
    const char* fault = nullptr;
};
void sim_stats(SimStats& o);  // counters reset
bool sim_take_dump(std::string& out);  // tick: a pending raw B-frame dump (rate-limited), once
void sim_set_dump_every(bool on);      // lean: after the first 3 dumps per map, one every 10 s only when on
// 2026-12-09 lean: our cost in the two hooks since the last call (player calls only): pose writer detour (pre + post)
// and the cloth job detour (match + feed, every job)
struct LeanPerf {
    uint64_t writer_n = 0, cloth_n = 0;
    double writer_avg_us = 0, writer_max_us = 0, cloth_avg_us = 0, cloth_max_us = 0;
    // result 17: the cloth hook per path: 0 other peds' jobs, 1 player layout A, 2 player layout B, 3 player other
    uint64_t path_n[4] = {};
    double path_avg_us[4] = {}, path_max_us[4] = {};
};
void lean_perf(LeanPerf& o);
// the full post-pass snapshot's object record of slot (taken only while garm_frag_hook is on), when it was taken from
// pose buffer uf; qpc = QueryPerformanceCounter at the snapshot. No allocation, any thread.
bool full_snap_object(uintptr_t buf, int slot, float q[4], float t[3], uint64_t& qpc) noexcept;
// the player's anim output frame (as the pose hook last saw it) and global bone one's rotation / translation track
// addresses in it (index table: 12 bytes per bone, u16 float offsets). Any thread.
bool frame_track(int bone, uintptr_t& rot, uintptr_t& trans, uintptr_t& src) noexcept;

// ---- 2026-12-09 garments2 (notes/2026-12-09-garments.md section 7; NOT run in game) ----
// [ghidra] Per render entity, 0x035B3B30 builds skinning set A (+0x220) from S (0x003B1680 -> 0x0534D620 ->
// 0x0534DBA0: object record x inverse bind). For the entity in the "render player" global image+0xA02DFD0 (gate
// 0x0527F5C0, flag byte image+0x98C15A4) it then runs 0x035B6940: a CLONE of S on the stack (0x040A8FF0: same parts and
// entity matrix pointer, locals reset to bind by 0x012F6B30), posed by the writer 0x04DA5670 -> 0x04DA5740 from the anim
// frame at the render-snapshot component +0x100 -> +0x4D8 (GTA's pose, not ours), objects recomposed by 0x04DA4DB0, and
// paletted into set B (+0x900). Draws use set B when render entity +0xAC8 has bits 8 (set B built) and 2 (entity +0x31
// & 0x10) (0x04EE02A0). Our writer detour skips that call (S != the player's S), so set B keeps GTA's pose.
// Fix (ini garm_clone=1): in the writer detour, a skeleton with the player's entity matrix pointer (S+8) and part 0
// (S+0x18) and the same record layout is a copy of the player: after the game's writer, our full post-pass snapshot
// (every local + object record) is copied into it.
void clone_config(bool on);
bool clone_on();
struct CloneStats {
    bool on = false, off = false;
    uint64_t matched = 0, stack = 0, heap = 0, applied = 0, stale = 0, layout = 0;  // since the last call
    float before_cm = 0;  // largest object distance copy vs our pass before our copy (GTA's pose in the copy)
    float after_cm = 0;   // the same after our copy (readback; 0 = written)
    int before_slot = -1;
    uintptr_t chain[6] = {};  // the last matched call's callers (image RVAs; absolute outside the image)
    uint32_t nchain = 0;
    const char* fault = nullptr;
};
void clone_stats(CloneStats& o);  // counters reset
// render-player gate as the game reads it (guarded reads; RIP operands of 0x0527F5C0 checked against this build)
struct RenderGate {
    bool code_ok = false;   // 0x0527F5C0 bytes / RIP targets as analysed
    bool read_ok = false;
    uintptr_t render_player = 0;  // qword image+0xA02DFD0
    uint8_t flag = 0;             // byte image+0x98C15A4 (gate(entity,0,0,0))
    uint8_t ped31 = 0;            // ped+0x31 (bit 0x10 -> +0xAC8 bit 2)
};
bool render_gate(uintptr_t ped, RenderGate& g);
// A/B probe: lift one kit part's records by probe_cm (objects of every bone in the part in model space; locals of the
// part's root bones in their parent's space), either in S after our pass (target 0) or in the render copy after our
// copy (target 1). part -1 = off, 0..kMaxParts-1, 99 = every bone. Tick builds the slot -> part map (probe_map).
void probe_config(int part, int target, float cm);
int probe_part();
int probe_target();
float probe_cm();
void probe_map(const Pose& p);
struct ProbeStats {
    uint64_t s = 0, copy = 0;  // applications since the last call
    uint32_t slots = 0;        // slots moved per application
};
void probe_stats(ProbeStats& o);

}  // namespace skel
