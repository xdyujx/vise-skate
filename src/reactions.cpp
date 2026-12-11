// vise-skate: GTA-side reactions to Skate contacts (2026-12-09 reactions). See reactions.hpp and
// code/brain/world/skate/PORT.md section 32.
//
// Natives and layout evidence ([vise-doc] = code/VISE/docs natives-verified / re-deep rows, [static] = the decompiled
// story scripts extracted/_analysis/decomp/story000, [sk8v] = code/SK8V/host/src/dynamic_world.cpp on GTA V):
//   PED::_REQUEST_RAGDOLL_FOR_PED 0x54B629567F80CD9A: h ped, ptr RagdollParams -> b. [vise-doc] re-deep
//     law-peds-world / ped-flags-anims-tasks "+0x00 Ped(16B), +0x10 const RagdollParams*", struct +0 u32 type hash,
//     +4 i32 min ms, +8 i32 max ms, +0xC mode. [static] the scripts build a Cells16 (128 bytes) and pass &local:
//     relax {0x4349E22B, 5000, 5000} on PLAYER_PED_ID (couchloader.cs 7146 / 8293), script {0xE7A8CDF1, 400, -1,
//     +0xC 0xAEF795DB} (emergentmeleeexpert.cs 1003; 6 more), explosion {0xDD91088F, ..., +0x10 v3, +0x20 1, +0x40 v3}
//     (BankHeistFinale.cs 60843; not used here).
//   PED::IS_PED_RAGDOLL 0xA7E3A4AAB81B1688: h -> b [vise-doc natives-verified row].
//   TASK::IS_PED_GETTING_UP 0x0D0FF113D58B1E2A: h -> b [static] `IS_PED_GETTING_UP(PLAYER.PLAYER_PED_ID()) == 0`.
//   PED::IS_PED_A_PLAYER 0x73934974EDACB3CB, ENTITY::IS_ENTITY_A_MISSION_ENTITY 0xB24B442EEC7E6F09: h -> b [static]
//     (48 / 40 one-argument calls).
//   PED::IS_PED_IN_ANY_VEHICLE (h, 0, 0, 1) and IS_PED_DEAD_OR_DYING (h, 1): PORT.md section 3 (as world_dynamic.cpp).
//   ENTITY::SET_ENTITY_VELOCITY 0x91692E90E3664484: h, v3 -> [vise-doc] "4 arg cells: handle + packed v3, m/s".
//   ENTITY::GET_ENTITY_VELOCITY 0x27306B56B7FA2D4E: h, i32 -1 -> v3 [vise-doc] "MUST pass -1 for root".
//   ENTITY::GET_ENTITY_SPEED 0x5ACC207E04945AEF: h -> f32 [vise-doc natives-verified].
//   ENTITY::APPLY_FORCE_TO_ENTITY 0xCCC0F63B0EA170A2: h, i32 type, v3 force, v3 offset, i32 bone, 5 x b (13 cells)
//     [vise-doc] re-deep law-peds-world "+0x10 i32 type, +0x18 Vec3, +0x28 Vec3, +0x38 i32 bone, +0x40..+0x60 5x
//     BOOL"; [static] `APPLY_FORCE_TO_ENTITY(veh, 1, force, zero, 0, 1, 1, 1, 0, 1)`, a ped `(ped, 1, force, zero, 0,
//     1, 1, 0, 0, 1)`. Bool meanings [guess, GTA V order, as SK8V passes them]: local force, local offset, scale by
//     mass, play audio, scale by time warp. Type 1 = impulse [sk8v: "Not 4 (APPLY_TYPE_TORQUE): a car took 0.136 of
//     an expected 1.875 m/s"].
// 2026-12-09 nativebump (notes/2026-12-09-native-bump.md; decompiles extracted/_analysis/engine-decomp/2026-12-09-nativebump):
//   AUDIO::PLAY_PED_AMBIENT_SPEECH_NATIVE 0xD72BDB9D71FB0122: h ped, ptr params -> b [vise-doc hash-proven "[rax]:16B h,
//     [rax+0x10]: u64"]. [static] params = the scripts' type_9F66AC747A40A5DB object (Native.cs 37742): +0x08 string ref
//     (0 = use the hash), +0x10 context hash, +0x14 voice (0 = the ped's own), +0x18 -1, +0x1C 0xA7D938A5, +0x20 0,
//     +0x24 4 (the scripts set 1), +0x28 2, +0x2C 16 B ped (0), +0x3C 2, +0x40 2, +0x44..0x47 1,1,1,0, +0x48 (scripts 1).
//     Impl 0x4C0D280 / 0x2AAA9E0 read exactly these offsets (p+8 string, p+0x10 hash, p+0x14 voice ...). Context
//     "BUMP" = joaat 0x9912B1F5 (police_speech.tsv has BUMP_01..05 lines; scripts use the hash 9 times).
//   TASK::TASK_REACT 0x6DF1E48F3B3CD3CE: h ped, h target, v3 coords (used when target is 0), u32 reaction, f32 seconds
//     (-1 = until stopped), f32 seconds (x1000 -> ms), i32 -> (10 cells) [static: handler 0x44C7EF0 reads cells 0..9;
//     impl 0x44DF710 gives script task type 0xA2 = GET_SCRIPT_TASK_STATUS id 162, as 0x5A4D41DC.cs 4397 / 4406].
//     Reaction hashes cracked: default_angry 0x502D5CE1 (scripts: (ped, player, coords, it, 3.0f, 0, 4) x12),
//     default_shocked 0xE9CB5DE5, default_curious 0x95FCA283, default_scared 0x8ABF53AE, default_panic 0x60767746.
//   TASK::GET_SCRIPT_TASK_STATUS 0x79CD772A880E4147: h, u32 id, b -> i32; the scripts treat 0 / 1 as still running.
//   PED::_REQUEST_PED_FLINCH_AT_ENTITY 0x13CB5954F167AFCE: h ped, u32 type, h entity, f32 -> [static handler
//     0x4BD4830: cells 0-1, 2, 3-4, 5; impl 0x4BE50F0 turns the ped-to-entity angle into a flinch]. The one script call
//     (nieauthored.cs 27020) passes type 0x551FFE92 (name not cracked) and -90.0f.
//   AUDIO::IS_AMBIENT_SPEECH_PLAYING 0x66F840526F8D374B h -> b, AUDIO::_GET_PLAYING_SPEECH_CONTEXT 0x56C92433B5671DD7
//     h -> u32 [vise-doc re-shards] (readbacks only).
//   PLAYER::PLAYER_PED_ID 0x6471F11FF69D8A77 -> h (as plugin_entry.cpp).
//   Stumble ragdoll: "script" 0xE7A8CDF1 with +0xC 0xAEF795DB = joaat "trip_default" (cracked 2026-12-09), the mode
//     every script "script" request passes; carcrash.cs 7541 ragdolls a ped the player's car touched / shoved
//     (_HAS_PED_BEEN_SHOVED_RECENTLY) with {script, 1200, 2300}.

#include "reactions.hpp"
#include "world_dynamic.hpp"  // 2026-12-09 keep_claimed

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <utility>
#include <vector>

namespace react {
namespace {

namespace nh {
constexpr uint64_t REQUEST_RAGDOLL_FOR_PED = 0x54B629567F80CD9Aull;
constexpr uint64_t IS_PED_RAGDOLL = 0xA7E3A4AAB81B1688ull;
constexpr uint64_t IS_PED_GETTING_UP = 0x0D0FF113D58B1E2Aull;
constexpr uint64_t IS_PED_A_PLAYER = 0x73934974EDACB3CBull;
constexpr uint64_t IS_ENTITY_A_MISSION_ENTITY = 0xB24B442EEC7E6F09ull;
constexpr uint64_t IS_PED_IN_ANY_VEHICLE = 0xE2DA35F466854298ull;
constexpr uint64_t IS_PED_DEAD_OR_DYING = 0x7736AFC7CCE82124ull;
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;
constexpr uint64_t SET_ENTITY_VELOCITY = 0x91692E90E3664484ull;
constexpr uint64_t GET_ENTITY_VELOCITY = 0x27306B56B7FA2D4Eull;
constexpr uint64_t GET_ENTITY_SPEED = 0x5ACC207E04945AEFull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;
constexpr uint64_t APPLY_FORCE_TO_ENTITY = 0xCCC0F63B0EA170A2ull;
// 2026-12-09 nativebump
constexpr uint64_t PLAY_PED_AMBIENT_SPEECH_NATIVE = 0xD72BDB9D71FB0122ull;
constexpr uint64_t IS_AMBIENT_SPEECH_PLAYING = 0x66F840526F8D374Bull;
constexpr uint64_t GET_PLAYING_SPEECH_CONTEXT = 0x56C92433B5671DD7ull;
constexpr uint64_t TASK_REACT = 0x6DF1E48F3B3CD3CEull;
constexpr uint64_t GET_SCRIPT_TASK_STATUS = 0x79CD772A880E4147ull;
constexpr uint64_t REQUEST_PED_FLINCH_AT_ENTITY = 0x13CB5954F167AFCEull;
constexpr uint64_t PLAYER_PED_ID = 0x6471F11FF69D8A77ull;
}  // namespace nh

constexpr int32_t kTaskReactId = 162;           // GET_SCRIPT_TASK_STATUS id of TASK_REACT (task type 0xA2) [static]
constexpr uint32_t kFlinchScript = 0x551FFE92u;  // the one script flinch type (nieauthored.cs 27020)

uint32_t joaat(const std::string& s) {
    uint32_t h = 0;
    for (char ch : s) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c + 32);
        h += c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

// "0x1234ABCD" -> that hash, "" / "0" / "off" -> 0, else joaat(name)
uint32_t hash_or_name(const std::string& n) {
    if (n.empty() || n == "0" || n == "off" || n == "none") return 0;
    if (n.size() > 2 && n[0] == '0' && (n[1] == 'x' || n[1] == 'X'))
        return static_cast<uint32_t>(std::strtoul(n.c_str(), nullptr, 16));
    return joaat(n);
}

// The scripts' speech params object (type_9F66AC747A40A5DB, 0x50 bytes) as its constructor fills it, with the two
// fields every script call sets (+0x24 = 1, +0x48 = 1). Padded with zeros to 0x80.
struct alignas(16) SpeechParams {
    uint64_t header = 0;        // +0x00 (object header, not read by the impl)
    uint64_t string_ref = 0;    // +0x08 0: the context hash below is used
    uint32_t context = 0;       // +0x10
    int32_t voice = 0;          // +0x14 0: the ped's own voice
    int32_t f18 = -1;           // +0x18
    uint32_t f1c = 0xA7D938A5u; // +0x1C
    int32_t f20 = 0;            // +0x20
    int32_t f24 = 1;            // +0x24 (constructor 4, every script call 1)
    int32_t f28 = 2;            // +0x28
    uint8_t f2c[16] = {};       // +0x2C 16-byte ped handle (0)
    int32_t f3c = 2;            // +0x3C
    int32_t f40 = 2;            // +0x40
    uint8_t f44 = 1, f45 = 1, f46 = 1, f47 = 0;  // +0x44..+0x47
    int32_t f48 = 1;            // +0x48
    int32_t f4c = 0;            // +0x4C
    uint8_t pad[0x30] = {};
};
static_assert(sizeof(SpeechParams) == 0x80, "speech params object padded to 0x80");
static_assert(offsetof(SpeechParams, context) == 0x10 && offsetof(SpeechParams, f2c) == 0x2C &&
                  offsetof(SpeechParams, f3c) == 0x3C && offsetof(SpeechParams, f48) == 0x48,
              "script object offsets");

constexpr uint32_t kScriptMode = 0xAEF795DBu;  // +0xC of every "script" request in the scripts [static]

struct alignas(16) RagdollParams {  // the scripts' Cells16 (16 cells = 128 bytes)
    uint32_t type = 0;
    int32_t min_ms = 0;
    int32_t max_ms = 0;
    uint32_t mode = 0;
    uint8_t rest[0x70] = {};
};
static_assert(sizeof(RagdollParams) == 128, "RagdollParams = 16 script cells");

struct Cfg {
    bool peds = true, cars = true;
    float min_speed = 2.0f;        // skater m/s for a ped reaction
    int cooldown_ms = 1500;        // per ped
    uint32_t ped_type = kRagdollRelax;
    int ped_ms = 2500;             // ragdoll min = max
    float ped_strength = 0.7f;     // dv = skater horizontal velocity x this
    float ped_lift = 1.5f;         // + this up (m/s)
    float ped_max_dv = 8.0f;       // m/s
    bool ped_force = false;        // false: SET_ENTITY_VELOCITY(v + dv); true: APPLY_FORCE_TO_ENTITY type 1, mass-scaled
    int ped_wait_ticks = 30;       // ticks to wait for IS_PED_RAGDOLL before the push is dropped
    bool skip_mission = true;
    float car_strength = 1.0f;     // x Skate's impulse (N s)
    float car_min = 30.0f;         // N s: summed impulse below this is resting contact, dropped
    float car_max = 2000.0f;       // N s clamp per application
    int car_cooldown_ms = 200;     // per vehicle; impulses in between are summed
    bool car_at_point = false;     // offset = contact point - entity origin (world axes) [guess]; off = at the origin
    // 2026-12-09 nativebump: GTA's own reactions by skater speed
    bool bump = true;              // react_bump
    float bump_min = 0.3f;         // react_bump_min_speed: below = resting contact, nothing
    float bump_max = 4.0f;         // react_bump_max_speed: up to here = bump (2026-12-09 nativebump2: 3 -> 4)
    float stumble_max = 8.0f;      // react_stumble_max_speed: up to here = stumble; above = push (nativebump2: 6 -> 8)
    // 2026-12-09 nativebump2 (in game 15:02: 0 bumps, every contact was >= 3.7 m/s of SKATER speed): the tier speed is
    // the contact's closing speed (launch impulse |J| = 2 x closing x ped mass, solve.rs) when known, else the
    // skater's; react_tier_speed=skater restores the old rule.
    bool tier_closing = true;      // react_tier_speed = closing | skater
    float near_m = 0.7f;           // react_bump_near_m: proximity bump (horizontal skater -> ped origin); 0 = off
    int bump_cooldown_ms = 4000;   // react_bump_cooldown_ms (per ped, bump tier)
    bool flinch = true;            // react_bump_flinch
    uint32_t flinch_type = kFlinchScript;  // react_bump_flinch_type
    float flinch_arg = -90.0f;     // react_bump_flinch_arg
    bool rumble = true;                     // react_rumble (2026-12-10 user): pad shake on an NPC hit
    uint32_t bump_speech = 0x9912B1F5u;     // react_bump_speech = BUMP
    uint32_t bump_task = 0x502D5CE1u;       // react_bump_task = default_angry
    float task_s = 3.0f;           // react_task_s (TASK_REACT 5th arg, seconds)
    int task_i = 4;                // react_task_flags (TASK_REACT last arg, as every script call)
    uint32_t stumble_speech = 0;   // react_stumble_speech = GENERIC_SHOCKED_HIGH
    int stumble_min_ms = 600, stumble_max_ms = 1400;  // react_stumble_ragdoll_ms_min / _max
    float stumble_strength = 0.3f; // react_stumble_strength (dv = skater xy velocity x this)
    float stumble_lift = 0.4f;     // react_stumble_lift
    bool getup = true;             // react_getup_react: after a stumble / push ragdoll
    uint32_t getup_task = 0x502D5CE1u;  // react_getup_task = default_angry
    uint32_t getup_speech = 0;     // react_getup_speech = GENERIC_CURSE_HIGH
    // Hulk (debug)
    float hulk_car_ns = 25000.0f;  // react_hulk_car_ns: horizontal impulse per fling
    float hulk_car_lift_ns = 8000.0f;  // react_hulk_car_lift_ns
    int hulk_car_cooldown_ms = 800;    // react_hulk_car_cooldown_ms
};

std::string hash_label(uint32_t h);  // below

struct PedPush {
    vise::NativeHandle h{};
    uint32_t id = 0;
    vise::Vec3 dv{};
    int frames = 0;
    bool ret = false;
    bool followup = false;  // 2026-12-09 nativebump: get-up reaction after the ragdoll
    ULONGLONG at = 0;
};

// 2026-12-09 nativebump: a ragdolled ped waiting to be back on its feet for its TASK_REACT + speech
struct Followup {
    vise::NativeHandle h{};
    uint32_t id = 0;
    ULONGLONG t0 = 0;
    int ticks = 0;
    bool seen_ragdoll = false;
};

// TASK_REACT readback: status at the 3rd tick, then until it ends (GET_SCRIPT_TASK_STATUS not 0 / 1)
struct TaskWatch {
    vise::NativeHandle h{};
    uint32_t id = 0;
    uint32_t reaction = 0;
    ULONGLONG t0 = 0;
    int ticks = 0;
    int first = -99;
    const char* what = "";
};

// speech readback ~10 ticks after the call
struct SpeechWatch {
    vise::NativeHandle h{};
    uint32_t id = 0;
    uint32_t ctx = 0;
    int ticks = 10;
    bool ret = false;
};

struct Car {
    vise::NativeHandle h{};
    uint32_t id = 0;
    SvVec3 sum{}, point{};
    float strongest = 0, mass = 0;
    uint32_t n = 0;
    ULONGLONG next_ok = 0;
};

struct Readback {
    vise::NativeHandle h{};
    uint32_t kind = 0, id = 0;
    vise::Vec3 before{}, want{};
    int ticks = 2;
};

struct Sec {
    uint32_t ped_hits = 0, reacted = 0, cooldown = 0, slow = 0, skip_player = 0, skip_vehicle = 0, skip_dead = 0,
             skip_mission = 0, skip_gone = 0, requests = 0, req_true = 0, req_fail = 0, pushes = 0, never = 0,
             already = 0, ped_impulses = 0;
    uint32_t car_hits = 0, car_impulses = 0, car_applied = 0, car_resting = 0, car_mission = 0, car_off = 0, peds_off = 0;
    float car_sum = 0, car_max = 0;
    // 2026-12-09 nativebump
    uint32_t near_bumps = 0, contacts = 0;  // 2026-12-09 nativebump2
    uint32_t bumps = 0, stumbles = 0, speech_true = 0, speech_false = 0, tasks = 0, flinches = 0, getups = 0, hulk_flings = 0;
    bool any() const {
        return ped_hits || ped_impulses || car_impulses || car_applied || car_hits || requests || pushes || never ||
               bumps || stumbles || getups || tasks;
    }
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    std::atomic<bool> toggle{true};
    SvVec3 skater_v{};
    SvVec3 skater_p{NAN, NAN, NAN};  // 2026-12-09 nativebump2
    std::vector<dynamic::NearPed> near_list;  // 2026-12-09 nativebump2 scratch
    bool riding = false;
    std::map<std::pair<uint64_t, uint64_t>, ULONGLONG> ped_cool;
    std::vector<PedPush> pending;
    std::map<std::pair<uint64_t, uint64_t>, Car> cars;
    std::vector<Readback> readbacks;
    // 2026-12-09 nativebump
    std::vector<Followup> followups;
    std::vector<TaskWatch> tasks;
    std::vector<SpeechWatch> speech;
    std::atomic<bool> hulk{false};
    vise::NativeHandle player{};  // PLAYER_PED_ID, refreshed each tick that needs it
    ULONGLONG player_at = 0;
    Sec sec;
    ULONGLONG next_sec = 0;
    uint32_t lines_this_sec = 0;
    uint64_t total_peds = 0, total_cars = 0;
};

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
    vise::Host(s.host).log(lvl, std::string("[skate] react: ") + buf);
}
#define RLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define RLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)
// detail lines: at most 8 per second (the per-second summary always comes)
#define RLOGD(...)                                                     \
    do {                                                               \
        if (S().lines_this_sec++ < 8) logf(VISE_LOG_INFO, __VA_ARGS__); \
    } while (0)

std::wstring wide(const char* s) {
    std::wstring w;
    for (; *s; ++s) w.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*s)));
    return w;
}
std::string ini_s(const std::wstring& path, const char* key, const char* def) {
    wchar_t buf[128] = {};
    GetPrivateProfileStringW(L"skate", wide(key).c_str(), wide(def).c_str(), buf, 128, path.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out.push_back(static_cast<char>(*p & 0x7F));
    return out;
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
            RLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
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

bool finite3(const vise::Vec3& v) { return std::isfinite(v.x + v.y + v.z); }
float len3(const vise::Vec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
float len3(const SvVec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }

vise::Vec3 coords(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_bool(false);
    return nat(nh::GET_ENTITY_COORDS, c, "GET_ENTITY_COORDS") ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}

// APPLY_FORCE_TO_ENTITY(h, 1 impulse, force, offset, bone 0, localForce, localOffset, scaleByMass, audio, timewarp)
bool apply_impulse(const vise::NativeHandle& h, const vise::Vec3& f, const vise::Vec3& off, bool scale_by_mass,
                   bool audio) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_i32(1);
    c.push_vec3(f);
    c.push_vec3(off);
    c.push_i32(0);
    c.push_bool(false);  // force in world axes
    c.push_bool(false);  // offset in world axes (relative to the origin) [guess]
    c.push_bool(scale_by_mass);
    c.push_bool(audio);
    c.push_bool(true);   // scale by time warp (as the scripts and SK8V)
    return nat(nh::APPLY_FORCE_TO_ENTITY, c, "APPLY_FORCE_TO_ENTITY");
}

// ---- 2026-12-09 nativebump helpers (tick only) ----

std::string hash_label(uint32_t h) {
    switch (h) {
        case 0: return "none";
        case 0x9912B1F5u: return "BUMP";
        case 0x502D5CE1u: return "default_angry";
        case 0xE9CB5DE5u: return "default_shocked";
        case 0x95FCA283u: return "default_curious";
        case 0x8ABF53AEu: return "default_scared";
        case 0x60767746u: return "default_panic";
        default: break;
    }
    if (h == joaat("GENERIC_SHOCKED_HIGH")) return "GENERIC_SHOCKED_HIGH";
    if (h == joaat("GENERIC_CURSE_HIGH")) return "GENERIC_CURSE_HIGH";
    char b[16];
    std::snprintf(b, sizeof(b), "0x%08X", h);
    return b;
}

vise::NativeHandle player_ped(ULONGLONG now) {
    State& s = S();
    if (now != s.player_at || (s.player.lo == 0 && s.player.hi == 0)) {
        vise::NativeCall c;
        s.player = nat(nh::PLAYER_PED_ID, c, "PLAYER_PED_ID") ? c.return_handle(0) : vise::NativeHandle{};
        s.player_at = now;
    }
    return s.player;
}

// PLAY_PED_AMBIENT_SPEECH_NATIVE(ped, &params). False = the call failed; `ret` = the native's BOOL.
bool play_speech(const vise::NativeHandle& ped, uint32_t ctx, bool& ret) {
    ret = false;
    if (!ctx) return false;
    SpeechParams prm;
    prm.context = ctx;
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_u64(reinterpret_cast<uint64_t>(&prm));
    if (!nat(nh::PLAY_PED_AMBIENT_SPEECH_NATIVE, c, "PLAY_PED_AMBIENT_SPEECH_NATIVE")) return false;
    ret = c.return_bool(0);
    return true;
}

// TASK_REACT(ped, target, zero coords, reaction, seconds, 0, flags) as the scripts call it.
bool task_react(const vise::NativeHandle& ped, const vise::NativeHandle& target, uint32_t reaction) {
    if (!reaction) return false;
    const Cfg& cf = S().cfg;
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_handle(target);
    c.push_vec3({0, 0, 0});
    c.push_u32(reaction);
    c.push_f32(cf.task_s);
    c.push_f32(0.0f);
    c.push_i32(cf.task_i);
    return nat(nh::TASK_REACT, c, "TASK_REACT");
}

int task_status(const vise::NativeHandle& ped, int32_t id) {
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_i32(id);
    c.push_bool(false);
    return nat(nh::GET_SCRIPT_TASK_STATUS, c, "GET_SCRIPT_TASK_STATUS") ? c.return_i32(0) : -1;
}

bool flinch_at(const vise::NativeHandle& ped, const vise::NativeHandle& at) {
    const Cfg& cf = S().cfg;
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_u32(cf.flinch_type);
    c.push_handle(at);
    c.push_f32(cf.flinch_arg);
    return nat(nh::REQUEST_PED_FLINCH_AT_ENTITY, c, "_REQUEST_PED_FLINCH_AT_ENTITY");
}

// speech + TASK_REACT on a standing ped, both read back later. `what` names the stage in the log.
void react_native(const vise::NativeHandle& h, uint32_t id, uint32_t speech, uint32_t reaction, ULONGLONG now,
                  const char* what) {
    State& s = S();
    bool sret = false;
    const bool scall = speech && play_speech(h, speech, sret);
    if (speech) {
        if (scall && sret) ++s.sec.speech_true;
        else ++s.sec.speech_false;
        if (scall) s.speech.push_back({h, id, speech, 10, sret});
    }
    bool tcall = false;
    if (reaction) {
        const vise::NativeHandle pl = player_ped(now);
        tcall = (pl.lo || pl.hi) && task_react(h, pl, reaction);
        if (tcall) {
            ++s.sec.tasks;
            s.tasks.push_back({h, id, reaction, now, 0, -99, what});
        }
    }
    RLOGD("ped #%u %s: speech %s -> %s, TASK_REACT(ped, player, %s, %.1f s, 0, %d) %s", id, what,
          hash_label(speech).c_str(), !speech ? "-" : scall ? (sret ? "1" : "0") : "CALL FAILED",
          hash_label(reaction).c_str(), s.cfg.task_s, s.cfg.task_i, !reaction ? "skipped" : tcall ? "given" : "CALL FAILED");
}

void queue_followup(const vise::NativeHandle& h, uint32_t id, ULONGLONG now) {
    State& s = S();
    for (const Followup& f : s.followups)
        if (f.h.lo == h.lo && f.h.hi == h.hi) return;
    if (s.followups.size() < 32) s.followups.push_back({h, id, now, 0, false});
}

const char* why_skip_ped(const vise::NativeHandle& h) {
    State& s = S();
    if (!ent_bool(nh::DOES_ENTITY_EXIST, h, "DOES_ENTITY_EXIST")) return ++s.sec.skip_gone, "gone";
    if (ent_bool(nh::IS_PED_A_PLAYER, h, "IS_PED_A_PLAYER")) return ++s.sec.skip_player, "a player";
    {
        vise::NativeCall c;
        c.push_handle(h);
        c.push_bool(false);
        c.push_bool(false);
        c.push_bool(true);
        if (nat(nh::IS_PED_IN_ANY_VEHICLE, c, "IS_PED_IN_ANY_VEHICLE") && c.return_bool(0))
            return ++s.sec.skip_vehicle, "in a vehicle";
    }
    {
        vise::NativeCall c;
        c.push_handle(h);
        c.push_bool(true);
        if (nat(nh::IS_PED_DEAD_OR_DYING, c, "IS_PED_DEAD_OR_DYING") && c.return_bool(0))
            return ++s.sec.skip_dead, "dead or dying";
    }
    // 2026-12-09: peds the skater tracker claimed (keep peds) are mission entities by our hand, not a story script's
    if (s.cfg.skip_mission && !dynamic::keep_claimed(h) && ent_bool(nh::IS_ENTITY_A_MISSION_ENTITY, h, "IS_ENTITY_A_MISSION_ENTITY"))
        return ++s.sec.skip_mission, "a mission entity (ini react_skip_mission)";
    return nullptr;
}

void push_ped(PedPush& p) {
    State& s = S();
    const vise::Vec3 before = velocity(p.h);
    vise::Vec3 want = p.dv;
    bool ok;
    if (s.cfg.ped_force) {
        ok = apply_impulse(p.h, p.dv, {0, 0, 0}, true, false);
        if (finite3(before)) want = {before.x + p.dv.x, before.y + p.dv.y, before.z + p.dv.z};
    } else {
        if (finite3(before)) want = {before.x + p.dv.x, before.y + p.dv.y, before.z + p.dv.z};
        ok = set_velocity(p.h, want);
    }
    ++s.sec.pushes;
    RLOGD("ped #%u pushed (%s) dv (%.2f, %.2f, %.2f) |%.2f| m/s after %d ticks in ragdoll wait: velocity before (%.2f, "
          "%.2f, %.2f) -> asked (%.2f, %.2f, %.2f)%s",
          p.id, s.cfg.ped_force ? "APPLY_FORCE_TO_ENTITY type 1, mass-scaled" : "SET_ENTITY_VELOCITY", p.dv.x, p.dv.y,
          p.dv.z, len3(p.dv), p.frames, before.x, before.y, before.z, want.x, want.y, want.z, ok ? "" : " CALL FAILED");
    if (ok) s.readbacks.push_back({p.h, kKindPed, p.id, before, want, 2});
    if (p.followup) queue_followup(p.h, p.id, p.at);  // 2026-12-09 nativebump
}

enum class Tier { bump, stumble, push };

bool already_busy(const vise::NativeHandle& h) {
    const State& s = S();
    for (const PedPush& p : s.pending)
        if (p.h.lo == h.lo && p.h.hi == h.hi) return true;  // waiting for its ragdoll
    for (const Followup& f : s.followups)
        if (f.h.lo == h.lo && f.h.hi == h.hi) return true;  // waiting to stand up (2026-12-09 nativebump)
    return false;
}

// Cooldown + skip checks shared by every tier. False = no reaction (counted / logged).
bool ped_gate(const vise::NativeHandle& h, uint32_t id, ULONGLONG now, const char* from, int cooldown_ms) {
    State& s = S();
    const auto key = std::make_pair(h.lo, h.hi);
    if (auto it = s.ped_cool.find(key); it != s.ped_cool.end() && now < it->second) {
        ++s.sec.cooldown;
        return false;
    }
    if (already_busy(h)) return false;
    if (const char* why = why_skip_ped(h)) {
        s.ped_cool[key] = now + static_cast<ULONGLONG>(s.cfg.cooldown_ms);  // don't re-check every tick
        RLOGD("ped #%u (%s) skipped: %s", id, from, why);
        return false;
    }
    if (s.ped_cool.size() > 512) s.ped_cool.clear();
    s.ped_cool[key] = now + static_cast<ULONGLONG>(cooldown_ms);
    ++s.sec.reacted;
    ++s.total_peds;
    return true;
}

// Ragdoll request + a push (dv) once IS_PED_RAGDOLL (the 0.9.0 path; the stumble tier uses it with a short
// "script" ragdoll and a small dv). `followup` = TASK_REACT + speech once the ped stands again.
void ragdoll_and_push(const vise::NativeHandle& h, uint32_t id, const vise::Vec3& dv, ULONGLONG now, const char* from,
                      uint32_t type, int min_ms, int max_ms, bool followup) {
    State& s = S();
    PedPush p;
    p.h = h;
    p.id = id;
    p.dv = dv;
    p.at = now;
    p.followup = followup;
    if (is_ragdoll(h)) {
        ++s.sec.already;
        RLOGD("ped #%u (%s): already in ragdoll: push now", id, from);
        push_ped(p);
        return;
    }
    bool ret = false;
    const bool called = request_ragdoll(h, type, min_ms, max_ms, ret);
    ++s.sec.requests;
    if (!called) {
        ++s.sec.req_fail;
        return;
    }
    if (ret) ++s.sec.req_true;
    p.ret = ret;
    RLOGD("ped #%u (%s): _REQUEST_RAGDOLL_FOR_PED(%s, %d..%d ms) -> %d; push dv (%.2f, %.2f, %.2f) waits for "
          "IS_PED_RAGDOLL",
          id, from, ragdoll_type_name(type), min_ms, max_ms, ret ? 1 : 0, dv.x, dv.y, dv.z);
    s.pending.push_back(p);
}

// A ped reaction with velocity change `dv` (already scaled and clamped): the 0.9.0 push.
void react_ped(const vise::NativeHandle& h, uint32_t id, const vise::Vec3& dv, ULONGLONG now, const char* from) {
    State& s = S();
    if (!ped_gate(h, id, now, from, s.cfg.cooldown_ms)) return;
    ragdoll_and_push(h, id, dv, now, from, s.cfg.ped_type, s.cfg.ped_ms, s.cfg.ped_ms, s.cfg.bump && s.cfg.getup);
}

// 2026-12-09 nativebump: GTA's own reaction for the bump / stumble tiers.
void react_tier(const vise::NativeHandle& h, uint32_t id, Tier t, float speed, ULONGLONG now, const char* from) {
    State& s = S();
    const Cfg& c = s.cfg;
    if (!ped_gate(h, id, now, from, t == Tier::bump ? c.bump_cooldown_ms : c.cooldown_ms)) return;
    if (t == Tier::bump) {
        ++s.sec.bumps;
        const vise::NativeHandle pl = player_ped(now);
        bool fl = false;
        if (c.flinch && (pl.lo || pl.hi)) {
            fl = flinch_at(h, pl);
            if (fl) ++s.sec.flinches;
        }
        RLOGD("ped #%u (%s): BUMP at %.1f m/s: flinch %s", id, from, speed,
              !c.flinch ? "off" : fl ? "requested (_REQUEST_PED_FLINCH_AT_ENTITY)" : "CALL FAILED");
        if (is_ragdoll(h)) return;  // a ped already down gets no task
        react_native(h, id, c.bump_speech, c.bump_task, now, "bump");
        return;
    }
    ++s.sec.stumbles;
    const SvVec3 v = s.skater_v;
    const float hs = std::hypot(v.x, v.y);
    vise::Vec3 dv{0, 0, c.stumble_lift};
    if (hs > 0.05f) {
        const float m = std::min(hs * c.stumble_strength, c.ped_max_dv);
        dv.x = v.x / hs * m;
        dv.y = v.y / hs * m;
    }
    bool sret = false;
    const bool scall = c.stumble_speech && play_speech(h, c.stumble_speech, sret);
    if (c.stumble_speech) {
        if (scall && sret) ++s.sec.speech_true;
        else ++s.sec.speech_false;
        if (scall) s.speech.push_back({h, id, c.stumble_speech, 10, sret});
    }
    RLOGD("ped #%u (%s): STUMBLE at %.1f m/s: speech %s -> %s", id, from, speed, hash_label(c.stumble_speech).c_str(),
          !c.stumble_speech ? "-" : scall ? (sret ? "1" : "0") : "CALL FAILED");
    ragdoll_and_push(h, id, dv, now, "stumble", kRagdollScript, c.stumble_min_ms, c.stumble_max_ms, c.getup);
}

// Contact on a ped at skater speed `sp`: the tiers (react_bump=1) or the 0.9.0 push only.
// 2026-12-09 nativebump2: `skater` = skater speed, `closing` = contact closing speed (NAN unknown), `jmag` = |J| N s
// (0 = a hit record). The tier speed is `closing` when known and react_tier_speed=closing, else `skater`.
void ped_contact(const vise::NativeHandle& h, uint32_t id, const vise::Vec3& push_dv, float skater, float closing,
                 float jmag, float mass, ULONGLONG now, const char* from) {
    State& s = S();
    const Cfg& c = s.cfg;
    const bool use_closing = c.tier_closing && std::isfinite(closing);
    const float sp = use_closing ? closing : skater;
    ++s.sec.contacts;
    // 2026-12-10 (user): controller rumble on an NPC hit, harder and longer with speed. PAD::SET_CONTROL_SHAKE(control,
    // duration ms, frequency 0..255) as the scripts call it ([scr] (0, 2000, 150)); react_rumble=0 off.
    if (c.rumble && sp >= c.bump_min) {
        static ULONGLONG next = 0;
        if (now >= next) {
            next = now + 150;
            vise::NativeCall sc;
            sc.push_i32(0);
            sc.push_i32(static_cast<int32_t>(std::clamp(120.0f + sp * 25.0f, 120.0f, 400.0f)));
            sc.push_i32(static_cast<int32_t>(std::clamp(90.0f + sp * 18.0f, 90.0f, 255.0f)));
            nat(0xECA72F2AB74C7793ull, sc, "SET_CONTROL_SHAKE");
        }
    }
    RLOGD("ped #%u contact (%s): skater %.2f m/s, closing %.2f m/s, |J| %.0f N s, mass %.0f kg -> tier speed %.2f (%s)",
          id, from, skater, closing, jmag, mass, sp, use_closing ? "closing" : "skater");
    if (!c.bump) {
        if (sp < c.min_speed) {
            ++s.sec.slow;
            return;
        }
        react_ped(h, id, push_dv, now, from);
        return;
    }
    if (sp < c.bump_min) {
        ++s.sec.slow;
        return;
    }
    const Tier t = sp <= c.bump_max ? Tier::bump : sp <= c.stumble_max ? Tier::stumble : Tier::push;
    if (t == Tier::push) react_ped(h, id, push_dv, now, from);
    else react_tier(h, id, t, sp, now, from);
}

vise::Vec3 skater_dv() {
    const Cfg& c = S().cfg;
    const SvVec3 v = S().skater_v;
    const float hs = std::hypot(v.x, v.y);
    vise::Vec3 dv{0, 0, c.ped_lift};
    if (hs > 0.05f) {
        const float m = std::min(hs * c.ped_strength, c.ped_max_dv);
        dv.x = v.x / hs * m;
        dv.y = v.y / hs * m;
    }
    return dv;
}

// 2026-12-09 nativebump Hulk: one strong impulse on a touched car, along the skater's horizontal velocity (or away
// along the summed contact impulse when the skater is nearly still), + lift; at most every react_hulk_car_cooldown_ms.
void hulk_fling(Car& c, const SvVec3& sum, uint32_t n, ULONGLONG now) {
    State& s = S();
    const Cfg& cf = s.cfg;
    if (!ent_bool(nh::DOES_ENTITY_EXIST, c.h, "DOES_ENTITY_EXIST")) return;
    if (cf.skip_mission && !dynamic::keep_claimed(c.h) &&
        ent_bool(nh::IS_ENTITY_A_MISSION_ENTITY, c.h, "IS_ENTITY_A_MISSION_ENTITY")) {
        ++s.sec.car_mission;
        c.next_ok = now + 2000;
        return;
    }
    float dx = s.skater_v.x, dy = s.skater_v.y;
    float hl = std::hypot(dx, dy);
    const char* dir_from = "skater velocity";
    if (hl < 0.5f) {
        dx = sum.x;
        dy = sum.y;
        hl = std::hypot(dx, dy);
        dir_from = "contact impulse";
    }
    if (!(hl > 1e-3f) || !std::isfinite(hl)) {  // no direction: away from the skater is unknown, push from the car
        const vise::Vec3 o = coords(c.h);
        dx = o.x - c.point.x;
        dy = o.y - c.point.y;
        hl = std::hypot(dx, dy);
        dir_from = "contact point -> car";
        if (!(hl > 1e-3f) || !std::isfinite(hl)) dx = 1.0f, dy = 0.0f, hl = 1.0f;
    }
    const vise::Vec3 f{dx / hl * cf.hulk_car_ns, dy / hl * cf.hulk_car_ns, cf.hulk_car_lift_ns};
    const vise::Vec3 before = velocity(c.h);
    const bool ok = apply_impulse(c.h, f, {0, 0, 0}, false, true);
    ++s.sec.hulk_flings;
    ++s.sec.car_applied;
    ++s.total_cars;
    RLOGD("HULK vehicle #%u: %u contacts -> APPLY_FORCE_TO_ENTITY type 1 (%.0f, %.0f, %.0f) N s (direction from %s)%s; "
          "velocity before (%.2f, %.2f, %.2f)",
          c.id, n, f.x, f.y, f.z, dir_from, ok ? "" : " CALL FAILED", before.x, before.y, before.z);
    if (ok) s.readbacks.push_back({c.h, kKindVehicle, c.id, before, {NAN, NAN, NAN}, 2});
    c.next_ok = now + static_cast<ULONGLONG>(cf.hulk_car_cooldown_ms);
}

void flush_cars(ULONGLONG now) {
    State& s = S();
    for (auto it = s.cars.begin(); it != s.cars.end();) {
        Car& c = it->second;
        if (c.n == 0) {
            if (now > c.next_ok + 5000) it = s.cars.erase(it);
            else ++it;
            continue;
        }
        if (now < c.next_ok) {
            ++it;
            continue;
        }
        const float mag = len3(c.sum);
        const uint32_t n = c.n;
        const SvVec3 sum = c.sum, pt = c.point;
        c.sum = {};
        c.n = 0;
        c.strongest = 0;
        if (s.hulk.load()) {  // 2026-12-09 nativebump: Hulk flings any touched car away from the skater
            hulk_fling(c, sum, n, now);
            ++it;
            continue;
        }
        if (!(mag >= s.cfg.car_min) || !std::isfinite(mag)) {
            ++s.sec.car_resting;
            ++it;
            continue;
        }
        if (!ent_bool(nh::DOES_ENTITY_EXIST, c.h, "DOES_ENTITY_EXIST")) {
            it = s.cars.erase(it);
            continue;
        }
        if (s.cfg.skip_mission && !dynamic::keep_claimed(c.h) &&
            ent_bool(nh::IS_ENTITY_A_MISSION_ENTITY, c.h, "IS_ENTITY_A_MISSION_ENTITY")) {
            ++s.sec.car_mission;
            c.next_ok = now + 2000;
            ++it;
            continue;
        }
        const float k = std::min(mag * s.cfg.car_strength, s.cfg.car_max) / mag;
        const vise::Vec3 f{sum.x * k, sum.y * k, sum.z * k};
        vise::Vec3 off{0, 0, 0};
        if (s.cfg.car_at_point) {
            const vise::Vec3 o = coords(c.h);
            if (finite3(o)) {
                off = {pt.x - o.x, pt.y - o.y, pt.z - o.z};
                if (len3(off) > 6.0f) off = {0, 0, 0};
            }
        }
        const vise::Vec3 before = velocity(c.h);
        const bool ok = apply_impulse(c.h, f, off, false, len3(f) >= 150.0f);
        ++s.sec.car_applied;
        ++s.total_cars;
        s.sec.car_sum += len3(f);
        s.sec.car_max = std::max(s.sec.car_max, len3(f));
        RLOGD("vehicle #%u: %u impulses summed |%.0f| N s (solve mass %.0f kg) -> APPLY_FORCE_TO_ENTITY type 1 (%.0f, %.0f, "
              "%.0f) |%.0f| N s at offset (%.2f, %.2f, %.2f)%s; velocity before (%.2f, %.2f, %.2f)",
              c.id, n, mag, c.mass, f.x, f.y, f.z, len3(f), off.x, off.y, off.z, ok ? "" : " CALL FAILED", before.x,
              before.y, before.z);
        if (ok) s.readbacks.push_back({c.h, kKindVehicle, c.id, before, {NAN, NAN, NAN}, 2});
        c.next_ok = now + static_cast<ULONGLONG>(s.cfg.car_cooldown_ms);
        ++it;
    }
}

}  // namespace

// ---- shared helpers ----

uint32_t ragdoll_type(const std::string& n) {
    if (n == "script") return kRagdollScript;
    if (n.size() > 2 && n[0] == '0' && (n[1] == 'x' || n[1] == 'X'))
        return static_cast<uint32_t>(std::strtoul(n.c_str(), nullptr, 16));
    return kRagdollRelax;
}

const char* ragdoll_type_name(uint32_t h) {
    return h == kRagdollRelax ? "relax" : h == kRagdollScript ? "script" : "custom";
}

bool request_ragdoll(const vise::NativeHandle& ped, uint32_t type, int32_t min_ms, int32_t max_ms, bool& ret) {
    RagdollParams prm;
    prm.type = type;
    prm.min_ms = min_ms;
    prm.max_ms = max_ms;
    prm.mode = type == kRagdollScript ? kScriptMode : 0u;
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_u64(reinterpret_cast<uint64_t>(&prm));
    ret = false;
    if (!nat(nh::REQUEST_RAGDOLL_FOR_PED, c, "_REQUEST_RAGDOLL_FOR_PED")) return false;
    ret = c.return_bool(0);
    return true;
}

bool is_ragdoll(const vise::NativeHandle& ped) { return ent_bool(nh::IS_PED_RAGDOLL, ped, "IS_PED_RAGDOLL"); }
bool getting_up(const vise::NativeHandle& ped) { return ent_bool(nh::IS_PED_GETTING_UP, ped, "IS_PED_GETTING_UP"); }

bool set_velocity(const vise::NativeHandle& h, const vise::Vec3& v) {
    if (!finite3(v)) return false;
    vise::NativeCall c;
    c.push_handle(h);
    c.push_vec3(v);
    return nat(nh::SET_ENTITY_VELOCITY, c, "SET_ENTITY_VELOCITY");
}

vise::Vec3 velocity(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_i32(-1);
    return nat(nh::GET_ENTITY_VELOCITY, c, "GET_ENTITY_VELOCITY") ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}

float speed(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(nh::GET_ENTITY_SPEED, c, "GET_ENTITY_SPEED") ? c.return_f32(0) : NAN;
}

// ---- module ----

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    Cfg& c = s.cfg;
    c.peds = ini_num(ini, "react_peds", 1) != 0;
    c.cars = ini_num(ini, "react_cars", 1) != 0;
    c.min_speed = std::clamp(static_cast<float>(ini_num(ini, "react_min_speed", 2.0)), 0.0f, 30.0f);
    c.cooldown_ms = std::clamp(static_cast<int>(ini_num(ini, "react_cooldown_ms", 1500)), 100, 30000);
    c.ped_type = ragdoll_type(ini_s(ini, "react_ped_ragdoll_type", "relax"));
    c.ped_ms = std::clamp(static_cast<int>(ini_num(ini, "react_ped_ragdoll_ms", 2500)), 200, 20000);
    c.ped_strength = std::clamp(static_cast<float>(ini_num(ini, "react_ped_strength", 0.7)), 0.0f, 5.0f);
    c.ped_lift = std::clamp(static_cast<float>(ini_num(ini, "react_ped_lift", 1.5)), 0.0f, 10.0f);
    c.ped_max_dv = std::clamp(static_cast<float>(ini_num(ini, "react_ped_max_dv", 8.0)), 0.0f, 30.0f);
    c.ped_force = ini_s(ini, "react_ped_push", "velocity") == "force";
    c.ped_wait_ticks = std::clamp(static_cast<int>(ini_num(ini, "react_ped_wait_ticks", 30)), 1, 600);
    c.skip_mission = ini_num(ini, "react_skip_mission", 1) != 0;
    c.car_strength = std::clamp(static_cast<float>(ini_num(ini, "react_car_strength", 1.0)), 0.0f, 20.0f);
    c.car_min = std::clamp(static_cast<float>(ini_num(ini, "react_car_min_ns", 30)), 0.0f, 10000.0f);
    c.car_max = std::clamp(static_cast<float>(ini_num(ini, "react_car_max_ns", 2000)), 1.0f, 100000.0f);
    c.car_cooldown_ms = std::clamp(static_cast<int>(ini_num(ini, "react_car_cooldown_ms", 200)), 0, 10000);
    c.car_at_point = ini_num(ini, "react_car_at_point", 0) != 0;
    RLOGI("config: peds %s (skater >= %.1f m/s, cooldown %d ms, ragdoll %s %d ms, push %s dv = skater xy velocity x %.2f "
          "(max %.1f m/s) + %.1f m/s up, wait %d ticks for the ragdoll), cars %s (Skate impulse x %.2f, min %.0f / max "
          "%.0f N s, every %d ms per vehicle, %s), mission entities %s",
          c.peds ? "ON" : "off (ini react_peds=0)", c.min_speed, c.cooldown_ms, ragdoll_type_name(c.ped_type), c.ped_ms,
          c.ped_force ? "APPLY_FORCE_TO_ENTITY" : "SET_ENTITY_VELOCITY", c.ped_strength, c.ped_max_dv, c.ped_lift,
          c.ped_wait_ticks, c.cars ? "ON" : "off (ini react_cars=0)", c.car_strength, c.car_min, c.car_max,
          c.car_cooldown_ms, c.car_at_point ? "at the contact point" : "at the origin", c.skip_mission ? "skipped" : "included");
    // 2026-12-09 nativebump
    c.bump = ini_num(ini, "react_bump", 1) != 0;
    c.bump_min = std::clamp(static_cast<float>(ini_num(ini, "react_bump_min_speed", 0.3)), 0.0f, 30.0f);
    c.bump_max = std::clamp(static_cast<float>(ini_num(ini, "react_bump_max_speed", 4.0)), c.bump_min, 40.0f);
    c.stumble_max = std::clamp(static_cast<float>(ini_num(ini, "react_stumble_max_speed", 8.0)), c.bump_max, 60.0f);
    c.tier_closing = ini_s(ini, "react_tier_speed", "closing") != "skater";  // 2026-12-09 nativebump2
    c.near_m = std::clamp(static_cast<float>(ini_num(ini, "react_bump_near_m", 0.7)), 0.0f, 3.0f);
    RLOGI("config (nativebump2): tier speed = %s, proximity bump %s (skater -> ped origin <= %.2f m horizontal, relative "
          "speed %.1f..%.1f m/s)",
          c.tier_closing ? "contact closing speed (|J| / 2m), skater speed when unknown" : "skater speed (ini)",
          c.near_m > 0 ? "ON" : "off", c.near_m, c.bump_min, c.bump_max);
    c.bump_cooldown_ms = std::clamp(static_cast<int>(ini_num(ini, "react_bump_cooldown_ms", 4000)), 100, 60000);
    c.flinch = ini_num(ini, "react_bump_flinch", 1) != 0;
    c.flinch_type = hash_or_name(ini_s(ini, "react_bump_flinch_type", "0x551FFE92"));
    c.flinch_arg = static_cast<float>(ini_num(ini, "react_bump_flinch_arg", -90.0));
    c.rumble = ini_num(ini, "react_rumble", 1) != 0;
    c.bump_speech = hash_or_name(ini_s(ini, "react_bump_speech", "BUMP"));
    c.bump_task = hash_or_name(ini_s(ini, "react_bump_task", "default_angry"));
    c.task_s = std::clamp(static_cast<float>(ini_num(ini, "react_task_s", 3.0)), -1.0f, 60.0f);
    c.task_i = static_cast<int>(ini_num(ini, "react_task_flags", 4));
    c.stumble_speech = hash_or_name(ini_s(ini, "react_stumble_speech", "GENERIC_SHOCKED_HIGH"));
    c.stumble_min_ms = std::clamp(static_cast<int>(ini_num(ini, "react_stumble_ragdoll_ms_min", 600)), 100, 10000);
    c.stumble_max_ms = std::clamp(static_cast<int>(ini_num(ini, "react_stumble_ragdoll_ms_max", 1400)), c.stumble_min_ms, 20000);
    c.stumble_strength = std::clamp(static_cast<float>(ini_num(ini, "react_stumble_strength", 0.3)), 0.0f, 5.0f);
    c.stumble_lift = std::clamp(static_cast<float>(ini_num(ini, "react_stumble_lift", 0.4)), 0.0f, 10.0f);
    c.getup = ini_num(ini, "react_getup_react", 1) != 0;
    c.getup_task = hash_or_name(ini_s(ini, "react_getup_task", "default_angry"));
    c.getup_speech = hash_or_name(ini_s(ini, "react_getup_speech", "GENERIC_CURSE_HIGH"));
    c.hulk_car_ns = std::clamp(static_cast<float>(ini_num(ini, "react_hulk_car_ns", 25000)), 0.0f, 500000.0f);
    c.hulk_car_lift_ns = std::clamp(static_cast<float>(ini_num(ini, "react_hulk_car_lift_ns", 8000)), 0.0f, 500000.0f);
    c.hulk_car_cooldown_ms = std::clamp(static_cast<int>(ini_num(ini, "react_hulk_car_cooldown_ms", 800)), 0, 10000);
    set_hulk(ini_num(ini, "react_hulk", 0) != 0);
    RLOGI("config (nativebump): tiers %s: bump %.1f..%.1f m/s (flinch %s 0x%08X %.0f, speech %s, TASK_REACT %s %.1f s "
          "flags %d, cooldown %d ms), stumble ..%.1f m/s (ragdoll script/trip_default %d..%d ms, dv x %.2f + %.1f up, "
          "speech %s), push above; get-up reaction %s (TASK_REACT %s, speech %s); Hulk %s (car fling %.0f N s + %.0f up, "
          "every %d ms)",
          c.bump ? "ON" : "off (ini react_bump=0: 0.9.0 push only)", c.bump_min, c.bump_max, c.flinch ? "on" : "off",
          c.flinch_type, c.flinch_arg, hash_label(c.bump_speech).c_str(), hash_label(c.bump_task).c_str(), c.task_s,
          c.task_i, c.bump_cooldown_ms, c.stumble_max, c.stumble_min_ms, c.stumble_max_ms, c.stumble_strength,
          c.stumble_lift, hash_label(c.stumble_speech).c_str(), c.getup ? "on" : "off", hash_label(c.getup_task).c_str(),
          hash_label(c.getup_speech).c_str(), s.hulk.load() ? "ON (ini react_hulk=1)" : "off", c.hulk_car_ns,
          c.hulk_car_lift_ns, c.hulk_car_cooldown_ms);
}

// 2026-12-09 nativebump: Hulk. The runtime (overlay patch 0053) reads SKATEV_HULK from the process environment each
// solve; SetEnvironmentVariableW is not a native, so this is safe from the menu thread.
void set_hulk(bool on) {
    State& s = S();
    const bool was = s.hulk.exchange(on);
    SetEnvironmentVariableW(L"SKATEV_HULK", on ? L"1" : L"0");
    if (was != on || on) RLOGI("Hulk %s: vehicle contacts fling cars (%.0f N s), no GTA bail handoff, SKATEV_HULK=%d for "
                               "the runtime (needs overlay patch 0053 to stop host-body wipeouts)",
                               on ? "ON" : "off", s.cfg.hulk_car_ns, on ? 1 : 0);
}
bool hulk_on() { return S().hulk.load(); }
void VISE_CALL menu_hulk_toggle(void*, int32_t enabled) { set_hulk(enabled != 0); }

void VISE_CALL menu_toggle(void*, int32_t enabled) { S().toggle = enabled != 0; }
bool configured() { return S().cfg.peds || S().cfg.cars; }
bool peds_on() { return S().cfg.peds && S().toggle.load(); }
bool cars_on() { return S().cfg.cars && S().toggle.load(); }

void set_skater(const SvVec3& v, const SvVec3& pos, bool riding) {
    State& s = S();
    s.riding = riding;
    s.skater_p = riding && std::isfinite(pos.x + pos.y + pos.z) ? pos : SvVec3{NAN, NAN, NAN};  // 2026-12-09 nativebump2
    s.skater_v = std::isfinite(v.x + v.y + v.z) ? v : SvVec3{};
}

void on_hit(uint32_t kind, const vise::NativeHandle& h, uint32_t id, const SvDynamicHit& hit, ULONGLONG now) {
    State& s = S();
    if (kind != kKindPed) {
        ++s.sec.car_hits;  // vehicles react through the impulses
        if (s.hulk.load() && cars_on()) {  // 2026-12-09 nativebump: Hulk also flings on a bare hit record
            Car& c = s.cars[{h.lo, h.hi}];
            c.h = h;
            c.id = id;
            ++c.n;
            c.point = hit.point;
        }
        return;
    }
    ++s.sec.ped_hits;
    if (!peds_on()) {
        ++s.sec.peds_off;
        return;
    }
    ped_contact(h, id, skater_dv(), len3(s.skater_v), NAN, 0.0f, 0.0f, now, "hit");  // 2026-12-09 nativebump: tiers
}

void on_impulse(uint32_t kind, const vise::NativeHandle& h, uint32_t id, const SvDynamicImpulse& m, ULONGLONG now) {
    State& s = S();
    if (!std::isfinite(m.impulse.x + m.impulse.y + m.impulse.z)) return;
    if (kind == kKindPed) {  // peds are not contact proxies here (PORT.md 13); handled like a hit if one comes
        ++s.sec.ped_impulses;
        if (!peds_on()) return;
        vise::Vec3 dv = skater_dv();
        if (m.mass_kg > 1.0f) {
            dv = {m.impulse.x / m.mass_kg * s.cfg.ped_strength, m.impulse.y / m.mass_kg * s.cfg.ped_strength,
                  m.impulse.z / m.mass_kg * s.cfg.ped_strength + s.cfg.ped_lift};
            const float l = len3(dv);
            if (l > s.cfg.ped_max_dv && l > 0) dv = {dv.x / l * s.cfg.ped_max_dv, dv.y / l * s.cfg.ped_max_dv, dv.z / l * s.cfg.ped_max_dv};
        }
        // 2026-12-09 nativebump2: launch mode (solve.rs) reports J = -2 x closing x mass along the contact normal
        const float jm = len3(m.impulse);
        const float closing = m.mass_kg > 1.0f && jm > 0.0f ? jm / (2.0f * m.mass_kg) : NAN;
        ped_contact(h, id, dv, len3(s.skater_v), closing, jm, m.mass_kg, now, "impulse");  // 2026-12-09 nativebump: tiers
        return;
    }
    ++s.sec.car_impulses;
    if (!cars_on()) {
        ++s.sec.car_off;
        return;
    }
    Car& c = s.cars[{h.lo, h.hi}];
    c.h = h;
    c.id = id;
    const float l = len3(m.impulse);
    if (len3(c.sum) < s.cfg.car_max * 4.0f) {  // between applications: sum, but don't pile up without bound
        c.sum = {c.sum.x + m.impulse.x, c.sum.y + m.impulse.y, c.sum.z + m.impulse.z};
        ++c.n;
    }
    if (l > c.strongest) c.strongest = l, c.point = m.point;
    c.mass = m.mass_kg;
}

void tick(ULONGLONG now) {
    State& s = S();
    // peds waiting for their ragdoll
    for (size_t i = 0; i < s.pending.size();) {
        PedPush& p = s.pending[i];
        bool done = false;
        if (!ent_bool(nh::DOES_ENTITY_EXIST, p.h, "DOES_ENTITY_EXIST")) {
            done = true;
        } else if (is_ragdoll(p.h)) {
            push_ped(p);
            done = true;
        } else if (++p.frames > s.cfg.ped_wait_ticks) {
            ++s.sec.never;
            RLOGD("ped #%u never entered its ragdoll in %d ticks (request returned %d): push dropped", p.id,
                  s.cfg.ped_wait_ticks, p.ret ? 1 : 0);
            if (p.followup) queue_followup(p.h, p.id, now);  // 2026-12-09 nativebump: still react when it stays up
            done = true;
        }
        if (done) s.pending.erase(s.pending.begin() + static_cast<std::ptrdiff_t>(i));
        else ++i;
    }
    if (!s.cars.empty()) flush_cars(now);
    // 2026-12-09 nativebump2: proximity bump. A slow skater touching a ped may produce no runtime impulse (launch mode
    // reports only the first closing contact of an encounter); a ped origin within react_bump_near_m of the skater at
    // a relative speed in the bump band gets the bump reaction (cooldown shared with the impulse path).
    if (s.cfg.bump && s.cfg.near_m > 0 && s.riding && peds_on() && std::isfinite(s.skater_p.x + s.skater_p.y + s.skater_p.z)) {
        dynamic::near_peds({s.skater_p.x, s.skater_p.y, s.skater_p.z}, s.cfg.near_m, s.near_list);
        for (const dynamic::NearPed& n : s.near_list) {
            const float rel = std::hypot(s.skater_v.x - n.vel.x, s.skater_v.y - n.vel.y);
            if (rel < s.cfg.bump_min || rel > s.cfg.bump_max) continue;
            const auto it = s.ped_cool.find({n.h.lo, n.h.hi});
            if (it != s.ped_cool.end() && now < it->second) continue;  // quiet: checked every tick
            if (already_busy(n.h)) continue;
            ++s.sec.near_bumps;
            RLOGD("ped #%u proximity: %.2f m from the skater, relative speed %.2f m/s (skater %.2f) -> bump", n.id,
                  n.dist, rel, len3(s.skater_v));
            react_tier(n.h, n.id, Tier::bump, rel, now, "proximity");
        }
    }
    // 2026-12-09 nativebump: get-up reactions (TASK_REACT + speech once the ped is up again; 10 s at most)
    for (size_t i = 0; i < s.followups.size();) {
        Followup& f = s.followups[i];
        bool done = false;
        ++f.ticks;
        if (!ent_bool(nh::DOES_ENTITY_EXIST, f.h, "DOES_ENTITY_EXIST")) {
            done = true;
        } else if (now - f.t0 > 10000) {
            RLOGD("ped #%u get-up reaction dropped: still down / getting up after 10 s", f.id);
            done = true;
        } else if (is_ragdoll(f.h) || getting_up(f.h)) {
            f.seen_ragdoll = true;
        } else if (f.seen_ragdoll || f.ticks > 20) {
            vise::NativeCall c;
            c.push_handle(f.h);
            c.push_bool(true);
            const bool dead = nat(nh::IS_PED_DEAD_OR_DYING, c, "IS_PED_DEAD_OR_DYING") && c.return_bool(0);
            if (!dead) {
                ++s.sec.getups;
                RLOGD("ped #%u back on its feet %llu ms after the hit (ragdoll seen %d)", f.id,
                      static_cast<unsigned long long>(now - f.t0), f.seen_ragdoll ? 1 : 0);
                react_native(f.h, f.id, s.cfg.getup_speech, s.cfg.getup_task, now, "get-up");
            }
            done = true;
        }
        if (done) s.followups.erase(s.followups.begin() + static_cast<std::ptrdiff_t>(i));
        else ++i;
    }
    // TASK_REACT readbacks: GET_SCRIPT_TASK_STATUS(ped, 162) on the 3rd tick, then every 15 ticks until it is not 0 / 1
    for (size_t i = 0; i < s.tasks.size();) {
        TaskWatch& w = s.tasks[i];
        bool done = false;
        ++w.ticks;
        if (w.ticks == 3 || (w.ticks > 3 && w.ticks % 15 == 0)) {
            if (!ent_bool(nh::DOES_ENTITY_EXIST, w.h, "DOES_ENTITY_EXIST")) {
                done = true;
            } else {
                const int st = task_status(w.h, kTaskReactId);
                const bool running = st == 0 || st == 1;
                if (w.ticks == 3) {
                    w.first = st;
                    RLOGD("ped #%u %s TASK_REACT %s: GET_SCRIPT_TASK_STATUS(162) = %d (%s)", w.id, w.what,
                          hash_label(w.reaction).c_str(), st, running ? "running" : "NOT running");
                }
                if (!running) {
                    if (w.ticks > 3)
                        RLOGD("ped #%u %s TASK_REACT %s ended after %llu ms (status %d)", w.id, w.what,
                              hash_label(w.reaction).c_str(), static_cast<unsigned long long>(now - w.t0), st);
                    done = true;
                } else if (now - w.t0 > 20000) {
                    RLOGD("ped #%u %s TASK_REACT still running after 20 s (status %d): readback stops", w.id, w.what, st);
                    done = true;
                }
            }
        }
        if (done) s.tasks.erase(s.tasks.begin() + static_cast<std::ptrdiff_t>(i));
        else ++i;
    }
    // speech readbacks ~10 ticks after the call
    for (size_t i = 0; i < s.speech.size();) {
        SpeechWatch& w = s.speech[i];
        if (--w.ticks > 0) {
            ++i;
            continue;
        }
        if (ent_bool(nh::DOES_ENTITY_EXIST, w.h, "DOES_ENTITY_EXIST")) {
            const bool playing = ent_bool(nh::IS_AMBIENT_SPEECH_PLAYING, w.h, "IS_AMBIENT_SPEECH_PLAYING");
            vise::NativeCall c;
            c.push_handle(w.h);
            const uint32_t ctx = nat(nh::GET_PLAYING_SPEECH_CONTEXT, c, "_GET_PLAYING_SPEECH_CONTEXT")
                                     ? static_cast<uint32_t>(c.return_u64(0))
                                     : 0u;
            RLOGD("ped #%u speech readback: asked %s (returned %d), IS_AMBIENT_SPEECH_PLAYING %d, playing context %s",
                  w.id, hash_label(w.ctx).c_str(), w.ret ? 1 : 0, playing ? 1 : 0, hash_label(ctx).c_str());
        }
        s.speech.erase(s.speech.begin() + static_cast<std::ptrdiff_t>(i));
    }
    // readbacks ("ran without a fault" is not "worked")
    for (size_t i = 0; i < s.readbacks.size();) {
        Readback& r = s.readbacks[i];
        if (--r.ticks > 0) {
            ++i;
            continue;
        }
        const vise::Vec3 v = velocity(r.h);
        if (r.kind == kKindPed)
            RLOGD("ped #%u readback: velocity (%.2f, %.2f, %.2f) |%.2f| m/s (asked |%.2f|), ragdoll %d", r.id, v.x, v.y,
                  v.z, len3(v), len3(r.want), is_ragdoll(r.h) ? 1 : 0);
        else
            RLOGD("vehicle #%u readback: velocity (%.2f, %.2f, %.2f), change (%.2f, %.2f, %.2f) |%.2f| m/s", r.id, v.x,
                  v.y, v.z, v.x - r.before.x, v.y - r.before.y, v.z - r.before.z,
                  len3(vise::Vec3{v.x - r.before.x, v.y - r.before.y, v.z - r.before.z}));
        s.readbacks.erase(s.readbacks.begin() + static_cast<std::ptrdiff_t>(i));
    }
    if (now >= s.next_sec) {
        s.next_sec = now + 1000;
        const Sec& c = s.sec;
        if (c.any())
            RLOGI("1 s: ped hit records %u (reacted %u, cooldown %u, skater too slow %u, toggle off %u; skipped: player %u, "
                  "in vehicle %u, dead %u, mission %u, gone %u), ragdoll requests %u (returned true %u, call failed %u), "
                  "already ragdolled %u, pushes %u, never ragdolled %u, ped impulses %u | vehicle hit records %u, impulses "
                  "%u (toggle off %u), applied %u (sum |%.0f| max |%.0f| N s), resting dropped %u, mission %u | totals: %llu "
                  "peds, %llu car pushes",
                  c.ped_hits, c.reacted, c.cooldown, c.slow, c.peds_off, c.skip_player, c.skip_vehicle, c.skip_dead,
                  c.skip_mission, c.skip_gone, c.requests, c.req_true, c.req_fail, c.already, c.pushes, c.never,
                  c.ped_impulses, c.car_hits, c.car_impulses, c.car_off, c.car_applied, c.car_sum, c.car_max,
                  c.car_resting, c.car_mission, static_cast<unsigned long long>(s.total_peds),
                  static_cast<unsigned long long>(s.total_cars));
        if (c.bumps || c.stumbles || c.getups || c.tasks || c.hulk_flings || c.contacts)  // 2026-12-09 nativebump
            RLOGI("1 s native: ped contacts %u, proximity bumps %u, bumps %u (flinch %u), stumbles %u, get-up reactions %u, TASK_REACT given %u, speech "
                  "returned 1: %u / 0 or failed: %u, Hulk car flings %u%s",
                  c.contacts, c.near_bumps, c.bumps, c.flinches, c.stumbles, c.getups, c.tasks, c.speech_true, c.speech_false, c.hulk_flings,
                  s.hulk.load() ? " (HULK on)" : "");
        s.sec = {};
        s.lines_this_sec = 0;
    }
}

}  // namespace react
