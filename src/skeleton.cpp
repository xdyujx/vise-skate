// vise-skate: GTA VI 1.0.2.1 ped skeleton reader / one-bone writer. See skeleton.hpp and
// code/brain/character/notes/ped-skeleton.md (2026-12-08) for the layout and its evidence.
//
// Static RE (Ghidra, game_scarlett_master.exe 1.0.2.1), summarised:
//   0x0526E340  CPed* ResolvePed(const scrGuid*)                      (VISE: kRvaPedResolve)
//   0x04BEA240  GET_PED_BONE_INDEX impl: ped->vt[0x288]() then ped->vt[0xA8]() = skeleton S, key lookup 0x000746E0
//   0x04E258A0  the default ped vt[0xA8] (fragment cache entry +0x100 -> +0x1A0, else drawable +0xF0 -> +0x10)
//   0x04FB4F10  bone position (GET_WORLD_POSITION_OF_ENTITY_BONE): S[0] pose buffer, S+0x1D8 slots, S[1] entity mtx
//   0x05026220  bone matrix (GET_PED_BONE_COORDS); 0x04DA5AE0 bone from bind (slot -1); 0x04DA4E20 object from local
#include "skeleton.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>
#include <TlHelp32.h>
#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>

namespace skel {
namespace {

constexpr uint32_t kTimestamp = 1794606036u;  // PE timestamp of 1.0.2.1
constexpr uint32_t kImageSize = 0x0B06D000u;

constexpr uintptr_t kResolveRva = 0x0526E340;   // CPed* (const scrGuid*)
constexpr uintptr_t kGetSkelRva = 0x04E258A0;   // default ped vtable +0xA8
constexpr uintptr_t kBoneIndexRva = 0x04BEA240; // fingerprint: proves slot 0xA8 = skeleton getter in this build
constexpr uintptr_t kBonePosRva = 0x04FB4F10;   // fingerprint: proves S+0x1D8 / S[0] use
constexpr uint32_t kGetSkelSlot = 0xA8;

// Prologues from the exe file. None of these ranges holds a gs:[0x58] load or an absolute pointer (larp rewrites
// those), so they compare equal under larp.
constexpr uint8_t kResolveSig[] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8};
constexpr uint8_t kGetSkelSig[] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xCE, 0xE8, 0x43, 0x00, 0x00, 0x00,
                                   0x48, 0x85, 0xC0, 0x74, 0x1E, 0x48, 0x8B, 0x88, 0x70, 0x01, 0x00, 0x00};
constexpr uint8_t kBoneIndexSig[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x85, 0xC9, 0x74, 0x48, 0x48,
                                     0x8B, 0x01, 0x89, 0xD6, 0x48, 0x89, 0xCF, 0xFF, 0x90, 0x88, 0x02, 0x00,
                                     0x00, 0x89, 0xC1, 0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0x84, 0xC9, 0x74, 0x34,
                                     0x48, 0x8B, 0x07, 0x48, 0x89, 0xF9, 0xFF, 0x90, 0xA8, 0x00, 0x00, 0x00};
constexpr uint8_t kBonePosSig[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x68, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x50, 0x41,
                                   0x83, 0xF8, 0xFF, 0x0F, 0x84, 0x4D, 0x01, 0x00, 0x00, 0x4C, 0x63, 0x89, 0xD8,
                                   0x01, 0x00, 0x00, 0x48, 0x8B, 0x01};

Status g_status;
uintptr_t g_base = 0;
int g_state = 0;  // 0 unchecked, 1 ready, -1 unusable
char g_fault[256] = {};

// ---- memory ------------------------------------------------------------------------------------------------------

bool region_ok(uintptr_t p, size_t n, bool write) noexcept {
    if (p < 0x10000 || n == 0 || p + n < p) return false;
    MEMORY_BASIC_INFORMATION mi{};
    for (uintptr_t q = p & ~uintptr_t(0xFFF); q < p + n;) {
        if (!VirtualQuery(reinterpret_cast<const void*>(q), &mi, sizeof(mi)) || mi.State != MEM_COMMIT ||
            (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
            return false;
        const DWORD rd = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                         PAGE_EXECUTE_WRITECOPY;
        const DWORD wr = PAGE_READWRITE | PAGE_EXECUTE_READWRITE;
        if (!(mi.Protect & (write ? wr : rd))) return false;
        const uintptr_t end = reinterpret_cast<uintptr_t>(mi.BaseAddress) + mi.RegionSize;
        if (end <= q) return false;
        q = end;
    }
    return true;
}

void describe_fault(const EXCEPTION_RECORD* er) noexcept {
    const uintptr_t at = reinterpret_cast<uintptr_t>(er->ExceptionAddress);
    char mod[MAX_PATH] = "?";
    uintptr_t rva = at;
    if (g_base && at >= g_base && at < g_base + kImageSize) {
        std::snprintf(mod, sizeof(mod), "game image (larp-image)");
        rva = at - g_base;
    } else {
        HMODULE m = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(at), &m) &&
            m) {
            GetModuleFileNameA(m, mod, sizeof(mod));
            rva = at - reinterpret_cast<uintptr_t>(m);
        }
    }
    const char* slash = std::strrchr(mod, '\\');
    std::snprintf(g_fault, sizeof(g_fault), "exception 0x%08lX at %s +0x%llX (access %llX)", er->ExceptionCode,
                  slash ? slash + 1 : mod, static_cast<unsigned long long>(rva),
                  er->NumberParameters >= 2 ? static_cast<unsigned long long>(er->ExceptionInformation[1]) : 0ull);
}

int filter(EXCEPTION_POINTERS* ep) noexcept {
    describe_fault(ep->ExceptionRecord);
    return EXCEPTION_EXECUTE_HANDLER;
}

void switch_off(const char* what) {
    g_status.off = true;
    g_status.why = std::string(what) + ": " + g_fault;
}

bool copy_guarded(void* dst, const void* src, size_t n) noexcept {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (filter(GetExceptionInformation())) {
        return false;
    }
}

bool store_guarded(void* dst, const void* src, size_t n) noexcept {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (filter(GetExceptionInformation())) {
        return false;
    }
}

bool same_bytes(uintptr_t at, const uint8_t* sig, size_t n) noexcept {
    uint8_t got[128] = {};  // 2026-12-09: was 64; the cloth job signature is 75 bytes (always "mismatch")
    if (n > sizeof(got) || !region_ok(at, n, false) || !copy_guarded(got, reinterpret_cast<const void*>(at), n))
        return false;
    return std::memcmp(got, sig, n) == 0;
}

uintptr_t find_image() noexcept {
    uintptr_t cursor = 0x10000;
    MEMORY_BASIC_INFORMATION mi{};
    while (VirtualQuery(reinterpret_cast<const void*>(cursor), &mi, sizeof(mi))) {
        const uintptr_t b = reinterpret_cast<uintptr_t>(mi.BaseAddress);
        const uintptr_t next = b + mi.RegionSize;
        if (mi.State == MEM_COMMIT && mi.AllocationBase == mi.BaseAddress &&
            !(mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && mi.RegionSize >= 0x1000) {
            IMAGE_DOS_HEADER dos{};
            if (copy_guarded(&dos, reinterpret_cast<const void*>(b), sizeof(dos)) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
                dos.e_lfanew > 0 && dos.e_lfanew < 0x800) {
                IMAGE_NT_HEADERS64 nt{};
                if (copy_guarded(&nt, reinterpret_cast<const void*>(b + static_cast<uintptr_t>(dos.e_lfanew)),
                                 sizeof(nt)) &&
                    nt.Signature == IMAGE_NT_SIGNATURE && nt.FileHeader.TimeDateStamp == kTimestamp &&
                    nt.OptionalHeader.SizeOfImage == kImageSize)
                    return b;
            }
        }
        if (next <= cursor) break;
        cursor = next;
    }
    return 0;
}

bool in_image_code(uintptr_t a) noexcept {
    if (!g_base || a < g_base || a >= g_base + kImageSize) return false;
    MEMORY_BASIC_INFORMATION mi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(a), &mi, sizeof(mi)) || mi.State != MEM_COMMIT) return false;
    return (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

// ---- engine calls (SEH, no C++ objects with destructors) ---------------------------------------------------------

using ResolveFn = uintptr_t(__fastcall*)(const void*);
using GetterFn = uintptr_t(__fastcall*)(uintptr_t);

bool call_resolve(uint64_t lo, uint64_t hi, uintptr_t* out) noexcept {
    alignas(16) uint64_t ref[2] = {lo, hi};
    __try {
        *out = reinterpret_cast<ResolveFn>(g_base + kResolveRva)(ref);
        return true;
    } __except (filter(GetExceptionInformation())) {
        return false;
    }
}

bool call_getter(uintptr_t fn, uintptr_t ped, uintptr_t* out) noexcept {
    __try {
        *out = reinterpret_cast<GetterFn>(fn)(ped);
        return true;
    } __except (filter(GetExceptionInformation())) {
        return false;
    }
}

template <class T>
bool rd(uintptr_t at, T& v) noexcept {
    return region_ok(at, sizeof(T), false) && copy_guarded(&v, reinterpret_cast<const void*>(at), sizeof(T));
}

bool finite_rec(const Rec& r) {
    for (int i = 0; i < 4; ++i)
        if (!std::isfinite(r.q[i]) || !std::isfinite(r.t[i]) || !std::isfinite(r.s[i])) return false;
    return true;
}

}  // namespace

const Status& status() { return g_status; }
std::string last_fault() { return g_fault; }

bool ready(std::string& why) {
    if (g_status.off) {
        why = "switched off: " + g_status.why;
        return false;
    }
    if (g_state == 1) return true;
    if (g_state == -1) {
        why = g_status.why;
        return false;
    }
    g_base = find_image();
    if (!g_base) {
        g_state = -1;
        g_status.why = "game image 1.0.2.1 not found (PE timestamp 1794606036 / size 0x0B06D000)";
        why = g_status.why;
        return false;
    }
    struct Sig { uintptr_t rva; const uint8_t* b; size_t n; const char* name; };
    const Sig sigs[] = {{kResolveRva, kResolveSig, sizeof(kResolveSig), "ped resolver 0x0526E340"},
                        {kGetSkelRva, kGetSkelSig, sizeof(kGetSkelSig), "skeleton getter 0x04E258A0"},
                        {kBoneIndexRva, kBoneIndexSig, sizeof(kBoneIndexSig), "GET_PED_BONE_INDEX impl 0x04BEA240"},
                        {kBonePosRva, kBonePosSig, sizeof(kBonePosSig), "bone position 0x04FB4F10"}};
    for (const Sig& s : sigs) {
        if (!same_bytes(g_base + s.rva, s.b, s.n)) {
            g_state = -1;
            g_status.why = std::string("signature mismatch: ") + s.name;
            why = g_status.why;
            return false;
        }
    }
    g_state = 1;
    return true;
}

bool parse_skel(Pose& p, std::string& why);

bool resolve(uint64_t lo, uint64_t hi, Pose& p, std::string& why) {
    p = Pose{};
    if (!ready(why)) return false;
    p.base = g_base;
    if (!lo) return why = "null ped handle", false;
    if (!call_resolve(lo, hi, &p.ped)) return switch_off("ped resolver faulted"), why = g_status.why, false;
    if (!p.ped) return why = "ped resolver returned null", false;
    uintptr_t vt = 0;
    if (!rd(p.ped, vt) || vt < g_base || vt >= g_base + kImageSize) return why = "ped vtable outside the image", false;
    if (!rd(vt + kGetSkelSlot, p.getter) || !in_image_code(p.getter))
        return why = "ped vtable +0xA8 is not image code", false;
    // The default getter is signature-checked in ready(); an override is still the function the game itself calls
    // through the same slot (0x04BEA240), so it is allowed but reported by the caller.
    if (!call_getter(p.getter, p.ped, &p.skel)) return switch_off("skeleton getter faulted"), why = g_status.why, false;
    if (!p.skel) return why = "ped has no skeleton (getter returned null)", false;
    return parse_skel(p, why);
}

// 0.8.0: S's header -> counts, parts, buffer (shared by resolve and the sibling plans). p.skel set by the caller.
bool parse_skel(Pose& p, std::string& why) {
    uint8_t s[0x1E0];
    if (!region_ok(p.skel, sizeof(s), false) || !copy_guarded(s, reinterpret_cast<const void*>(p.skel), sizeof(s)))
        return why = "skeleton object unreadable", false;
    std::memcpy(&p.buf, s + 0x00, 8);
    std::memcpy(&p.ent, s + 0x08, 8);
    int32_t parts = 0;
    std::memcpy(&parts, s + 0x14, 4);
    std::memcpy(&p.part0, s + 0x1D0, 4);
    std::memcpy(&p.total, s + 0x1D4, 4);
    std::memcpy(&p.slots, s + 0x1D8, 4);
    char b[200];
    if (parts < 1 || parts > static_cast<int32_t>(kMaxParts) || p.total == 0 || p.total > kMaxBones ||
        p.slots == 0 || p.slots > p.total || p.part0 == 0 || p.part0 > p.total) {
        std::snprintf(b, sizeof(b), "skeleton counts not sane: parts %d, part0 %u, total %u, slots %u", parts, p.part0,
                      p.total, p.slots);
        return why = b, false;
    }
    p.parts = static_cast<uint32_t>(parts);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < p.parts; ++i) {
        std::memcpy(&p.part[i], s + 0x18 + 8 * i, 8);
        uint16_t n = 0;
        if (!p.part[i] || !rd(p.part[i] + 0x6C, n)) return why = "skeleton data part unreadable", false;
        p.part_bones[i] = n;
        sum += n;
    }
    if (p.part_bones[0] != p.part0 || sum != p.total) {
        std::snprintf(b, sizeof(b), "part bone counts disagree: part0 %u vs S+0x1D0 %u, sum %u vs total %u",
                      p.part_bones[0], p.part0, sum, p.total);
        return why = b, false;
    }
    const size_t buf_len = (size_t(p.slots) * 2 + 1) * 0x30 + size_t(p.total) * 4;
    if (!region_ok(p.buf, buf_len, false)) return why = "pose buffer unreadable", false;
    if (!region_ok(p.ent, 0x40, false)) return why = "entity matrix unreadable", false;
    return true;
}

bool read_bytes(uintptr_t at, void* dst, size_t n) {
    return region_ok(at, n, false) && copy_guarded(dst, reinterpret_cast<const void*>(at), n);
}

bool read_rec(uintptr_t at, Rec& out) { return read_bytes(at, &out, sizeof(Rec)); }

bool write_quat(uintptr_t at, const float q[4]) {
    if (g_status.off || !region_ok(at, 16, true)) return false;
    if (!store_guarded(reinterpret_cast<void*>(at), q, 16)) {
        switch_off("pose write faulted");
        return false;
    }
    return true;
}

bool read_bones(const Pose& p, std::vector<Bone>& out, std::string& why) {
    out.assign(p.total, Bone{});
    std::vector<int16_t> slot(p.total), parent(p.total);
    if (!read_bytes(p.slot_table(), slot.data(), p.total * 2) || !read_bytes(p.parent_table(), parent.data(), p.total * 2))
        return why = "slot / parent tables unreadable", false;
    uint32_t base_index = 0;
    for (uint32_t part = 0; part < p.parts; ++part) {
        uintptr_t bones = 0;
        if (!rd(p.part[part] + 0x28, bones)) return why = "bone array pointer unreadable", false;
        std::vector<uint8_t> raw(size_t(p.part_bones[part]) * 0x50);
        if (!read_bytes(bones, raw.data(), raw.size())) return why = "bone records unreadable", false;
        for (uint32_t i = 0; i < p.part_bones[part]; ++i) {
            const uint8_t* r = raw.data() + size_t(i) * 0x50;
            Bone& b = out[base_index + i];
            b.index = static_cast<int>(base_index + i);
            b.part = part;
            std::memcpy(b.bq, r + 0x00, 16);
            std::memcpy(b.bt, r + 0x10, 12);
            std::memcpy(&b.id32, r + 0x1C, 4);
            std::memcpy(b.bs, r + 0x20, 12);
            std::memcpy(&b.parent_data, r + 0x46, 2);
            std::memcpy(&b.id16, r + 0x4A, 2);
            uintptr_t name = 0;
            std::memcpy(&name, r + 0x30, 8);
            if (name && region_ok(name, 1, false)) {
                char tmp[64] = {};
                // a name can sit at a page end: copy what is readable, byte range checked once per page
                const size_t room = std::min<size_t>(63, 0x1000 - (name & 0xFFF));
                size_t n = room;
                if (room < 63 && region_ok(name + room, 1, false)) n = 63;
                if (copy_guarded(tmp, reinterpret_cast<const void*>(name), n)) {
                    tmp[63] = 0;
                    for (size_t k = 0; k < 63 && tmp[k]; ++k)
                        if (static_cast<unsigned char>(tmp[k]) < 0x20 || static_cast<unsigned char>(tmp[k]) > 0x7E)
                            tmp[k] = '?';
                    std::memcpy(b.name, tmp, sizeof(b.name));
                }
            }
        }
        base_index += p.part_bones[part];
    }
    for (uint32_t i = 0; i < p.total; ++i) {
        Bone& b = out[i];
        b.slot = slot[i];
        b.parent = parent[i];
        if (b.slot >= 0 && static_cast<uint32_t>(b.slot) < p.slots) {
            b.live = read_rec(p.local_at(b.slot), b.local) && read_rec(p.object_at(b.slot), b.object) &&
                     finite_rec(b.local) && finite_rec(b.object);
        }
    }
    return true;
}

bool read_entity(const Pose& p, Entity& e) {
    float m[16];
    if (!read_bytes(p.ent, m, sizeof(m))) return false;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) e.r[r][c] = m[r * 4 + c];
    // Scale as 0x04FB4F10 builds it: shufps(row1, shufps(row2, row1, 0x33), 0x8F) = (r1.w, r1.w, r2.w) + 1. X and Y
    // both take ROW 1's w lane; row 0's w lane is not a scale (it read 0.858 and 0 in game). [us 2026-12-08] Using
    // row 0 w for X gave the 22-24 cm hand errors of the first probe; with this, all 7 bones agree to < 1 mm offline.
    e.scale[0] = e.scale[1] = m[7] + 1.0f;
    e.scale[2] = m[11] + 1.0f;
    std::memcpy(e.t_rem, m + 12, 12);
    std::memcpy(e.sector, reinterpret_cast<const uint8_t*>(m) + 0x3C, 4);
    e.t_world[0] = e.t_rem[0] + 32.0f * e.sector[0];
    e.t_world[1] = e.t_rem[1] + 32.0f * e.sector[1];
    e.t_world[2] = e.t_rem[2];
    return std::isfinite(e.t_world[0] + e.t_world[1] + e.t_world[2]);
}

void to_world(const Entity& e, const float p[3], float out[3]) {
    for (int c = 0; c < 3; ++c)
        out[c] = e.r[0][c] * p[0] * e.scale[0] + e.r[1][c] * p[1] * e.scale[1] + e.r[2][c] * p[2] * e.scale[2] +
                 e.t_world[c];
}

// ---- change-timing sampler ---------------------------------------------------------------------------------------

namespace {
constexpr int kEvents = 4096;
struct Timing {
    std::atomic<bool> running{false}, done{true};
    std::atomic<uintptr_t> at{0};
    std::atomic<uint32_t> at_gen{0};  // bumped on retarget: the thread takes a new baseline (no event)
    DWORD until = 0;
    LARGE_INTEGER freq{};
    std::atomic<int64_t> tick_qpc{0};
    std::atomic<int64_t> prev_tick_qpc{0};
    float ours[4] = {};
    std::atomic<uint32_t> ours_gen{0};
    int n = 0;
    int64_t phase_us[kEvents] = {};  // change time minus the latest tick start
    int64_t period_us[kEvents] = {}; // tick period at that moment
    bool to_ours[kEvents] = {};      // the record changed TO our value (our write)
    uint64_t polls = 0;
    int read_fail = 0;
} g_t;

bool read16(uintptr_t at, float q[4]) noexcept {
    __try {
        std::memcpy(q, reinterpret_cast<const void*>(at), 16);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

DWORD WINAPI timing_thread(void*) {
    float last[4] = {};
    uint32_t gen = g_t.at_gen.load();
    bool have = read16(g_t.at.load(), last);
    while (GetTickCount() < g_t.until && g_t.running.load()) {
        for (int spin = 0; spin < 64; ++spin) YieldProcessor();
        float q[4];
        if ((++g_t.polls & 15) == 0) SwitchToThread();  // keep a core free for the game
        if (const uint32_t ng = g_t.at_gen.load(); ng != gen) {  // record moved: new baseline, no event
            gen = ng;
            have = read16(g_t.at.load(), last);
            continue;
        }
        if (!read16(g_t.at.load(), q)) {
            if (++g_t.read_fail > 3) break;
            continue;
        }
        if (have && std::memcmp(q, last, 16) == 0) continue;
        if (have && g_t.n < kEvents) {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            const int64_t tq = g_t.tick_qpc.load(), pq = g_t.prev_tick_qpc.load();
            const int64_t f = g_t.freq.QuadPart ? g_t.freq.QuadPart : 1;
            g_t.phase_us[g_t.n] = tq ? (now.QuadPart - tq) * 1000000 / f : -1;
            g_t.period_us[g_t.n] = (tq && pq) ? (tq - pq) * 1000000 / f : -1;
            g_t.to_ours[g_t.n] = std::memcmp(q, g_t.ours, 16) == 0;
            ++g_t.n;
        }
        std::memcpy(last, q, 16);
        have = true;
        SwitchToThread();
    }
    g_t.running.store(false);
    g_t.done.store(true);
    return 0;
}
}  // namespace

void timing_start(uintptr_t at, const float ours[4], uint32_t ms) {
    if (g_t.running.load() || !g_t.done.load()) return;
    g_t.at.store(at);
    g_t.until = GetTickCount() + ms;
    QueryPerformanceFrequency(&g_t.freq);
    std::memcpy(g_t.ours, ours, 16);
    g_t.n = 0;
    g_t.polls = 0;
    g_t.read_fail = 0;
    g_t.done.store(false);
    g_t.running.store(true);
    HANDLE h = CreateThread(nullptr, 0, &timing_thread, nullptr, 0, nullptr);
    if (h) {
        CloseHandle(h);
    } else {
        g_t.running.store(false);
        g_t.done.store(true);
    }
}

void timing_note_tick() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    g_t.prev_tick_qpc.store(g_t.tick_qpc.load());
    g_t.tick_qpc.store(now.QuadPart);
}

void timing_set_ours(const float ours[4]) { std::memcpy(g_t.ours, ours, 16); }

void timing_retarget(uintptr_t at) {
    if (g_t.at.load() == at) return;
    g_t.at.store(at);
    g_t.at_gen.fetch_add(1);
}

bool timing_done() { return g_t.done.load(); }

std::string timing_summary() {
    const int n = g_t.n;
    if (n == 0) {
        char b[160];
        std::snprintf(b, sizeof(b), "no changes seen in %llu polls (read failures %d)",
                      static_cast<unsigned long long>(g_t.polls), g_t.read_fail);
        return b;
    }
    std::vector<int64_t> game, mine;
    for (int i = 0; i < n; ++i) (g_t.to_ours[i] ? mine : game).push_back(g_t.phase_us[i]);
    auto stats = [](std::vector<int64_t> v) {
        if (v.empty()) return std::string("-");
        std::sort(v.begin(), v.end());
        char b[96];
        std::snprintf(b, sizeof(b), "min %lld / median %lld / max %lld us", static_cast<long long>(v.front()),
                      static_cast<long long>(v[v.size() / 2]), static_cast<long long>(v.back()));
        return std::string(b);
    };
    int64_t period = -1;
    for (int i = n - 1; i >= 0 && period < 0; --i) period = g_t.period_us[i];
    char b[400];
    std::snprintf(b, sizeof(b),
                  "%d changes in %llu polls: %zu by the game (phase after tick start: %s), %zu to our value (%s); "
                  "tick period ~%lld us",
                  n, static_cast<unsigned long long>(g_t.polls), game.size(), stats(game).c_str(), mine.size(),
                  stats(mine).c_str(), static_cast<long long>(period));
    return b;
}

// ---- pose buffer address tracker ---------------------------------------------------------------------------------
// The pose buffer pointer (S+0) changed every 0.3-0.5 s in game (2026-12-08). This records every address seen, how
// long each stayed, and whether addresses come back (a ring of N buffers) or keep marching (a linear allocator).

namespace {
struct BufSeen {
    uintptr_t at;
    uint64_t first_ms, last_ms;
    uint32_t visits;
};
constexpr int kBufMax = 256;
struct BufTrack {
    BufSeen seen[kBufMax] = {};
    int n = 0;
    uintptr_t cur = 0;
    uint64_t since = 0, start = 0;
    uint32_t moves = 0, returns = 0, down = 0, up = 0, overflow = 0;
    std::vector<uint32_t> dwell;  // ms each address stayed current
    std::vector<int64_t> step;    // new - old address (bytes)
} g_bt;
}  // namespace

void buf_reset() { g_bt = BufTrack{}; }

bool buf_note(uintptr_t buf) {
    const uint64_t now = GetTickCount64();
    if (!g_bt.start) g_bt.start = now;
    if (buf == g_bt.cur) {
        for (int i = 0; i < g_bt.n; ++i)
            if (g_bt.seen[i].at == buf) g_bt.seen[i].last_ms = now;
        return false;
    }
    const bool moved = g_bt.cur != 0;
    if (moved) {
        ++g_bt.moves;
        g_bt.dwell.push_back(static_cast<uint32_t>(now - g_bt.since));
        g_bt.step.push_back(static_cast<int64_t>(buf) - static_cast<int64_t>(g_bt.cur));
        (buf < g_bt.cur ? g_bt.down : g_bt.up)++;
    }
    int found = -1;
    for (int i = 0; i < g_bt.n; ++i)
        if (g_bt.seen[i].at == buf) found = i;
    if (found >= 0) {
        ++g_bt.returns;
        ++g_bt.seen[found].visits;
        g_bt.seen[found].last_ms = now;
    } else if (g_bt.n < kBufMax) {
        g_bt.seen[g_bt.n++] = BufSeen{buf, now, now, 1};
    } else {
        ++g_bt.overflow;
    }
    g_bt.cur = buf;
    g_bt.since = now;
    return moved;
}

std::string buf_summary() {
    if (!g_bt.n) return "no buffer seen";
    auto med = [](auto v) {
        std::sort(v.begin(), v.end());
        return v.empty() ? decltype(v[0] + 0)(0) : v[v.size() / 2];
    };
    uintptr_t lo = g_bt.seen[0].at, hi = lo;
    for (int i = 0; i < g_bt.n; ++i) {
        lo = std::min(lo, g_bt.seen[i].at);
        hi = std::max(hi, g_bt.seen[i].at);
    }
    char b[700];
    int k = std::snprintf(
        b, sizeof(b),
        "%u moves in %.1f s over %d distinct addresses (%u returns to an earlier address = %s); moves down %u / up "
        "%u; dwell min/median/max %u/%u/%u ms; step median %lld bytes; span %p..%p (%llu KiB)",
        g_bt.moves, (GetTickCount64() - g_bt.start) / 1000.0, g_bt.n, g_bt.returns,
        g_bt.returns ? "a set of buffers is reused" : "every buffer new (allocator moves on)", g_bt.down, g_bt.up,
        g_bt.dwell.empty() ? 0u : *std::min_element(g_bt.dwell.begin(), g_bt.dwell.end()),
        g_bt.dwell.empty() ? 0u : med(g_bt.dwell),
        g_bt.dwell.empty() ? 0u : *std::max_element(g_bt.dwell.begin(), g_bt.dwell.end()),
        static_cast<long long>(g_bt.step.empty() ? 0 : med(g_bt.step)), reinterpret_cast<void*>(lo),
        reinterpret_cast<void*>(hi), static_cast<unsigned long long>((hi - lo) / 1024));
    if (k > 0 && k < static_cast<int>(sizeof(b)) - 120) {
        int shown = 0;
        k += std::snprintf(b + k, sizeof(b) - k, "; first:");
        for (int i = 0; i < g_bt.n && shown < 6 && k < static_cast<int>(sizeof(b)) - 24; ++i, ++shown)
            k += std::snprintf(b + k, sizeof(b) - k, " %llX", static_cast<unsigned long long>(g_bt.seen[i].at));
    }
    return b;
}

// ---- hardware write watch ("find pose writer") -------------------------------------------------------------------
// DR0-DR3 (write, 8 bytes) on: the bone's object record, its local record, the buffer's first record and S+0 (the
// buffer pointer). Armed thread by thread from a helper thread (suspend, set CONTEXT_DEBUG_REGISTERS, resume; one
// thread suspended at a time, nothing allocated or logged while one is). A first-in VEH takes only SINGLE_STEP
// exceptions whose DR6 bit names one of our slots, records the hit into a fixed ring (no allocation, no locks beyond
// the unwinder's), and continues. Threads that already carry debug registers are left alone. The tick drains the
// ring, re-arms on buffer moves and clears every thread at the end, on a fault and at unload.

namespace {
constexpr int kHitRing = 512;
constexpr int kFrames = 10;
constexpr int kAddrHist = 64;
constexpr uint64_t kDr7Ours = 0x55ull | (0x9999ull << 16);  // L0-L3; RW=01 (write) LEN=10 (8 bytes) on all four
constexpr uint64_t kDr7Mask = 0xFFull | (0xFFFFull << 16);

struct Hit {
    std::atomic<uint32_t> ready{0};
    uint32_t tid;
    uint8_t slot, nframes, nscan, unwind_stop;  // unwind_stop: 0 ok/end, 1 no unwind data, 2 fault
    uint64_t rip, rsp, addr;  // addr: the DR slot's address at the hit (0 if the context had no debug registers)
    int64_t qpc;
    uint64_t gpr[16];
    uint64_t frames[kFrames];
    uint64_t scan[kFrames];
};

struct Watch {
    std::atomic<bool> active{false};    // a watch is running (tick side)
    std::atomic<bool> armed{false};     // VEH should record (else it disarms the hitting thread)
    std::atomic<bool> faulted{false};
    std::atomic<uint32_t> claimed{0};   // ring slots claimed (also = hits seen, capped by max)
    std::atomic<uint32_t> dropped{0};
    std::atomic<uint32_t> foreign_veh{0};
    uint32_t max_hits = 200;
    int64_t deadline_qpc = 0;
    uintptr_t addr[4] = {};
    std::atomic<uintptr_t> hist[kAddrHist] = {};  // every address we ever armed (to recognise late hits)
    std::atomic<int> nhist{0};
    uintptr_t buf = 0, buf_len = 0, skel = 0, obj = 0, loc = 0;
    uint64_t text_lo = 0, text_hi = 0;
    int slot = -1;
    uint32_t rearms = 0, drained = 0;
    uint64_t t0 = 0, end_ms = 0;
    PVOID veh = nullptr;
    char fault[200] = {};
    // aggregation (tick thread only)
    struct Site {
        uint8_t slot;
        uint64_t rip, f1, f2;
        uint32_t count, tid;
        int64_t phase_min, phase_max;
        std::string detail;
    };
    std::vector<Site> sites;
    std::vector<uint32_t> tids;
    uint32_t per_slot[5] = {};
} g_w;
Hit g_hits[kHitRing];

const char* const kSlotName[5] = {"object record", "local record", "buffer first record", "S+0 buffer pointer",
                                  "unknown slot (context without DR6)"};

bool known_addr(uint64_t a) noexcept {
    const int n = std::min(g_w.nhist.load(), kAddrHist);
    for (int i = 0; i < n; ++i)
        if (g_w.hist[i].load() == a) return true;
    return false;
}

void hist_add(uintptr_t a) {
    if (!a || known_addr(a)) return;
    const int i = g_w.nhist.load();
    if (i >= kAddrHist) return;
    g_w.hist[i].store(a);
    g_w.nhist.store(i + 1);
}

bool call_before(uint64_t ret) noexcept {
    uint8_t b[8];
    __try {
        std::memcpy(b, reinterpret_cast<const void*>(ret - 8), 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    // b[7] = ret-1 ... b[0] = ret-8
    if (b[3] == 0xE8) return true;                                   // call rel32
    if (b[2] == 0xFF && (b[3] & 0x38) == 0x10) return true;          // call [mod rm + disp32] / [rip+x]
    if (b[6] == 0xFF && (b[7] & 0xF8) == 0xD0) return true;          // call reg
    if (b[5] >= 0x40 && b[5] <= 0x4F && b[6] == 0xFF && (b[7] & 0xF8) == 0xD0) return true;  // call r8-r15
    if (b[5] == 0xFF && (b[6] & 0xC0) == 0x40 && (b[6] & 0x38) == 0x10) return true;      // call [reg+disp8]
    if (b[4] == 0xFF && (b[5] & 0xC0) == 0x40 && (b[5] & 0x38) == 0x10) return true;      // call [reg+sib+disp8]
    if (b[1] == 0xFF && (b[2] & 0xC0) == 0x80 && (b[2] & 0x38) == 0x10) return true;      // call [reg+sib+disp32]
    return false;
}

void unwind(const CONTEXT* c, Hit& h) noexcept {
    CONTEXT ctx;
    std::memcpy(&ctx, c, sizeof(ctx));
    h.nframes = 0;
    h.unwind_stop = 0;
    __try {
        for (int n = 0; n < kFrames; ++n) {
            DWORD64 ib = 0;
            PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(ctx.Rip, &ib, nullptr);
            if (!f) {
                h.unwind_stop = 1;
                break;
            }
            PVOID hd = nullptr;
            DWORD64 ef = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, ib, ctx.Rip, f, &ctx, &hd, &ef, nullptr);
            if (!ctx.Rip) break;
            h.frames[h.nframes++] = ctx.Rip;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        h.unwind_stop = 2;
    }
}

void stack_scan(uint64_t rsp, Hit& h) noexcept {
    h.nscan = 0;
    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    if (rsp < lo || rsp >= hi) return;
    const uint64_t end = std::min<uint64_t>(hi, rsp + 0x1800);
    for (uint64_t p = rsp; p + 8 <= end && h.nscan < kFrames; p += 8) {
        uint64_t v = 0;
        __try {
            v = *reinterpret_cast<const uint64_t*>(p);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return;
        }
        if (v < g_w.text_lo + 8 || v >= g_w.text_hi) continue;
        if (call_before(v)) h.scan[h.nscan++] = v;
    }
}

LONG CALLBACK watch_veh(EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord || ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
        return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = ep->ContextRecord;
    const uint64_t dr6 = c->Dr6;
    const uint64_t dr[4] = {c->Dr0, c->Dr1, c->Dr2, c->Dr3};
    const bool have_drs = (c->ContextFlags & CONTEXT_DEBUG_REGISTERS & ~CONTEXT_AMD64) != 0;
    int slot = -1;
    for (int i = 0; i < 4 && slot < 0; ++i)
        if ((dr6 >> i) & 1) {
            // ours if the slot holds an address we armed, or (context without debug registers) while we have ever
            // armed anything; a single step that names no DR slot is someone else's
            if (known_addr(dr[i]) || (!have_drs && g_w.nhist.load() > 0)) slot = i;
        }
    // A context without DR6 (no CONTEXT_DEBUG_REGISTERS) and no trap flag while we have armed: a data breakpoint
    // with no slot information. Claim it rather than let an unhandled single step kill the thread.
    if (slot < 0 && !have_drs && (dr6 & 0xF) == 0 && !(c->EFlags & 0x100) && g_w.nhist.load() > 0) slot = 4;
    if (slot < 0) return EXCEPTION_CONTINUE_SEARCH;
    __try {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const bool record = g_w.armed.load() && now.QuadPart < g_w.deadline_qpc;
        bool stop_this_thread = !record;
        if (record) {
            const uint32_t i = g_w.claimed.fetch_add(1);
            if (i < g_w.max_hits && i < static_cast<uint32_t>(kHitRing)) {
                Hit& h = g_hits[i];
                h.tid = GetCurrentThreadId();
                h.slot = static_cast<uint8_t>(slot);
                h.rip = c->Rip;
                h.rsp = c->Rsp;
                h.addr = slot < 4 ? dr[slot] : 0;
                h.qpc = now.QuadPart;
                const uint64_t* r = &c->Rax;  // Rax..R15 are contiguous in CONTEXT
                for (int k = 0; k < 16; ++k) h.gpr[k] = r[k];
                unwind(c, h);
                stack_scan(c->Rsp, h);
                h.ready.store(1, std::memory_order_release);
            } else {
                g_w.dropped.fetch_add(1);
                stop_this_thread = true;
            }
        }
        if (stop_this_thread) {  // past the deadline / limit, or disarmed: clear this thread now
            c->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
            c->Dr7 &= ~kDr7Mask;
            c->Dr0 = c->Dr1 = c->Dr2 = c->Dr3 = 0;
            c->Dr6 = 0;
        } else if (have_drs) {
            c->Dr6 = 0;  // the context carries the debug registers: writing DR6 back keeps the others as they are
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_w.faulted.store(true);
        g_w.armed.store(false);
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

// arm / clear every thread of the process except the helper itself (run on the helper thread)
struct ArmJob {
    bool enable;
    uintptr_t addr[4];
    uint32_t threads, armed, cleared, foreign, failed;
};
ArmJob g_job;

DWORD WINAPI arm_thread(void*) {
    ArmJob& j = g_job;
    j.threads = j.armed = j.cleared = j.foreign = j.failed = 0;
    std::vector<DWORD> tids;
    tids.reserve(512);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return 1;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    const DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId();
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
        if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) tids.push_back(te.th32ThreadID);
    CloseHandle(snap);
    for (DWORD tid : tids) {
        ++j.threads;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, tid);
        if (!h) {
            ++j.failed;
            continue;
        }
        if (SuspendThread(h) == static_cast<DWORD>(-1)) {
            ++j.failed;
            CloseHandle(h);
            continue;
        }
        alignas(16) CONTEXT ctx;
        std::memset(&ctx, 0, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(h, &ctx)) {
            const bool ours = known_addr(ctx.Dr0) || known_addr(ctx.Dr1) || known_addr(ctx.Dr2) || known_addr(ctx.Dr3);
            if (j.enable) {
                if ((ctx.Dr7 & 0xFF) && !ours) {
                    ++j.foreign;  // someone else's debug registers: leave the thread alone
                } else {
                    ctx.Dr0 = j.addr[0];
                    ctx.Dr1 = j.addr[1];
                    ctx.Dr2 = j.addr[2];
                    ctx.Dr3 = j.addr[3];
                    ctx.Dr6 = 0;
                    ctx.Dr7 = (ctx.Dr7 & ~kDr7Mask) | kDr7Ours;
                    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                    if (SetThreadContext(h, &ctx)) ++j.armed;
                    else ++j.failed;
                }
            } else if (ours || (ctx.Dr7 & kDr7Mask) == kDr7Ours) {
                ctx.Dr0 = ctx.Dr1 = ctx.Dr2 = ctx.Dr3 = 0;
                ctx.Dr6 = 0;
                ctx.Dr7 &= ~kDr7Mask;
                ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                if (SetThreadContext(h, &ctx)) ++j.cleared;
                else ++j.failed;
            }
        } else {
            ++j.failed;
        }
        ResumeThread(h);
        CloseHandle(h);
    }
    return 0;
}

// runs the helper and waits; false if it did not finish in time
bool run_arm(bool enable, std::string& msg) {
    g_job.enable = enable;
    for (int i = 0; i < 4; ++i) g_job.addr[i] = g_w.addr[i];
    HANDLE h = CreateThread(nullptr, 0, &arm_thread, nullptr, 0, nullptr);
    if (!h) return msg = "CreateThread failed", false;
    const DWORD w = WaitForSingleObject(h, 5000);
    DWORD code = 1;
    GetExitCodeThread(h, &code);
    CloseHandle(h);
    char b[200];
    if (w != WAIT_OBJECT_0) {
        std::snprintf(b, sizeof(b), "%s helper did not finish in 5 s", enable ? "arm" : "clear");
        return msg = b, false;
    }
    if (code != 0) return msg = "thread snapshot failed", false;
    if (enable)
        std::snprintf(b, sizeof(b), "%u threads: %u armed, %u left alone (their own debug registers), %u failed",
                      g_job.threads, g_job.armed, g_job.foreign, g_job.failed);
    else
        std::snprintf(b, sizeof(b), "%u threads: %u cleared, %u failed", g_job.threads, g_job.cleared, g_job.failed);
    msg = b;
    return true;
}

std::string where(uint64_t a) {
    char b[160];
    if (g_base && a >= g_base && a < g_base + kImageSize) {
        std::snprintf(b, sizeof(b), "image+0x%08llX", static_cast<unsigned long long>(a - g_base));
        return b;
    }
    HMODULE m = nullptr;
    char mod[MAX_PATH] = {};
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(a), &m) &&
        m && GetModuleFileNameA(m, mod, sizeof(mod))) {
        const char* s = std::strrchr(mod, '\\');
        std::snprintf(b, sizeof(b), "%s+0x%llX", s ? s + 1 : mod,
                      static_cast<unsigned long long>(a - reinterpret_cast<uintptr_t>(m)));
        return b;
    }
    std::snprintf(b, sizeof(b), "%llX", static_cast<unsigned long long>(a));
    return b;
}

std::string thread_info(uint32_t tid) {
    using GetDescFn = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    using NtQitFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    static const auto get_desc =
        reinterpret_cast<GetDescFn>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription"));
    static const auto ntqit =
        reinterpret_cast<NtQitFn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread"));
    std::string out = "tid " + std::to_string(tid);
    HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!h) h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid);
    if (!h) return out;
    if (get_desc) {
        PWSTR w = nullptr;
        if (SUCCEEDED(get_desc(h, &w)) && w) {
            char n[96] = {};
            WideCharToMultiByte(CP_UTF8, 0, w, -1, n, sizeof(n) - 1, nullptr, nullptr);
            if (n[0]) out += std::string(" '") + n + "'";
            LocalFree(w);
        }
    }
    if (ntqit) {
        uint64_t start = 0;
        if (ntqit(h, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof(start), nullptr) == 0 && start)
            out += " start " + where(start);
    }
    CloseHandle(h);
    return out;
}

const char* const kGprName[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                                  "r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15"};

std::string describe_hit(const Hit& h) {
    std::string s;
    char b[400];
    const int64_t f = g_t.freq.QuadPart ? g_t.freq.QuadPart : 1;
    const int64_t tq = g_t.tick_qpc.load();
    const bool stale = h.slot < 4 && h.addr && h.addr != g_w.addr[h.slot];
    std::snprintf(b, sizeof(b), "%s%s at %s (%s, %+.2f ms after the tick start)", kSlotName[std::min<int>(h.slot, 4)],
                  stale ? " [STALE: old buffer address, memory reused before the re-arm]" : "",
                  where(h.rip).c_str(), thread_info(h.tid).c_str(),
                  tq ? static_cast<double>(h.qpc - tq) * 1000.0 / static_cast<double>(f) : 0.0);
    s += b;
    std::string regs;
    for (int k = 0; k < 16; ++k) {
        const uint64_t v = h.gpr[k];
        if (v >= g_w.buf && v < g_w.buf + g_w.buf_len) {
            std::snprintf(b, sizeof(b), " %s=buf+0x%llX", kGprName[k], static_cast<unsigned long long>(v - g_w.buf));
            regs += b;
        } else if (v >= g_w.skel && v < g_w.skel + 0x1E0) {
            std::snprintf(b, sizeof(b), " %s=S+0x%llX", kGprName[k], static_cast<unsigned long long>(v - g_w.skel));
            regs += b;
        }
    }
    s += "; regs:" + (regs.empty() ? std::string(" none in buffer/S") : regs);
    s += "; unwind:";
    for (int k = 0; k < h.nframes; ++k) s += " " + where(h.frames[k]);
    if (h.unwind_stop == 1) s += " (stop: no unwind data)";
    if (h.unwind_stop == 2) s += " (stop: fault)";
    s += "; stack scan (call-preceded):";
    for (int k = 0; k < h.nscan; ++k) s += " " + where(h.scan[k]);
    return s;
}

void drain() {
    const uint32_t n = std::min<uint32_t>(std::min<uint32_t>(g_w.claimed.load(), g_w.max_hits), kHitRing);
    const int64_t f = g_t.freq.QuadPart ? g_t.freq.QuadPart : 1;
    for (; g_w.drained < n; ++g_w.drained) {
        const Hit& h = g_hits[g_w.drained];
        if (!h.ready.load(std::memory_order_acquire)) break;  // still being written: next tick
        ++g_w.per_slot[std::min<int>(h.slot, 4)];
        if (std::find(g_w.tids.begin(), g_w.tids.end(), h.tid) == g_w.tids.end()) g_w.tids.push_back(h.tid);
        const int64_t tq = g_t.tick_qpc.load();
        const int64_t ph = tq ? (h.qpc - tq) * 1000000 / f : 0;
        const uint64_t f1 = h.nframes > 0 ? h.frames[0] : (h.nscan > 0 ? h.scan[0] : 0);
        const uint64_t f2 = h.nframes > 1 ? h.frames[1] : (h.nscan > 1 ? h.scan[1] : 0);
        bool merged = false;
        for (auto& s : g_w.sites)
            if (s.slot == h.slot && s.rip == h.rip && s.f1 == f1 && s.f2 == f2) {
                ++s.count;
                s.phase_min = std::min(s.phase_min, ph);
                s.phase_max = std::max(s.phase_max, ph);
                merged = true;
                break;
            }
        if (!merged && g_w.sites.size() < 40)
            g_w.sites.push_back({h.slot, h.rip, f1, f2, 1, h.tid, ph, ph, describe_hit(h)});
    }
}

void text_range() {
    if (g_w.text_hi) return;
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!read_bytes(g_base, &dos, sizeof(dos)) || !read_bytes(g_base + static_cast<uintptr_t>(dos.e_lfanew), &nt, sizeof(nt)))
        return;
    const uintptr_t sec = g_base + static_cast<uintptr_t>(dos.e_lfanew) + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                          nt.FileHeader.SizeOfOptionalHeader;
    uint64_t lo = ~0ull, hi = 0;
    for (int i = 0; i < nt.FileHeader.NumberOfSections && i < 64; ++i) {
        IMAGE_SECTION_HEADER sh{};
        if (!read_bytes(sec + sizeof(sh) * static_cast<uintptr_t>(i), &sh, sizeof(sh))) break;
        if (!(sh.Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        lo = std::min<uint64_t>(lo, g_base + sh.VirtualAddress);
        hi = std::max<uint64_t>(hi, g_base + sh.VirtualAddress + sh.Misc.VirtualSize);
    }
    if (hi) {
        g_w.text_lo = lo;
        g_w.text_hi = hi;
    } else {  // no section table readable: the whole image
        g_w.text_lo = g_base;
        g_w.text_hi = g_base + kImageSize;
    }
}

void set_targets(const Pose& p, int slot) {
    g_w.buf = p.buf;
    g_w.buf_len = (uintptr_t(p.slots) * 2 + 1) * 0x30 + uintptr_t(p.total) * 4;
    g_w.skel = p.skel;
    g_w.obj = p.object_at(slot);
    g_w.loc = p.local_at(slot);
    g_w.addr[0] = g_w.obj;
    g_w.addr[1] = g_w.loc;
    g_w.addr[2] = p.buf;
    g_w.addr[3] = p.skel;  // S+0x00: the buffer pointer
    for (uintptr_t a : g_w.addr) hist_add(a);
}

void finish(const char* why, std::vector<std::string>& lines) {
    g_w.armed.store(false);
    std::string msg;
    const bool ok = run_arm(false, msg);
    g_w.active.store(false);
    drain();
    char b[400];
    std::snprintf(b, sizeof(b),
                  "pose writer watch: end (%s) after %.2f s: clear %s (%s); %u hits recorded (object %u, local %u, "
                  "buffer start %u, S+0 %u, unknown %u), %u over the limit, %u re-arms, %zu threads hit",
                  why, (GetTickCount64() - g_w.t0) / 1000.0, ok ? "done" : "FAILED", msg.c_str(), g_w.drained,
                  g_w.per_slot[0], g_w.per_slot[1], g_w.per_slot[2], g_w.per_slot[3], g_w.per_slot[4],
                  g_w.dropped.load(), g_w.rearms, g_w.tids.size());
    lines.emplace_back(b);
    if (!ok) {
        switch_off("pose writer watch: could not clear the debug registers");
        lines.emplace_back("pose writer watch: WARNING debug registers may still be set on some threads; skeleton "
                           "access is off; restart the game before more tests");
    }
    int i = 0;
    for (const auto& s : g_w.sites) {
        std::snprintf(b, sizeof(b), "pose writer watch: site %d: x%u, phase %+.2f..%+.2f ms: ", ++i, s.count,
                      s.phase_min / 1000.0, s.phase_max / 1000.0);
        lines.emplace_back(b + s.detail);
    }
    if (g_w.sites.empty())
        lines.emplace_back("pose writer watch: no write hit any watched address (the writer may run on a thread "
                           "started after arming, or writes through a different mapping)");
    lines.emplace_back("pose writer watch: buffers: " + buf_summary());
}
}  // namespace

bool watch_active() { return g_w.active.load(); }

bool watch_start(const Pose& p, int slot, uint32_t max_hits, uint32_t ms, std::string& msg) {
    if (g_status.off) return msg = "skeleton access is off: " + g_status.why, false;
    if (g_w.active.load()) return msg = "already running", false;
    if (slot < 0 || static_cast<uint32_t>(slot) >= p.slots) return msg = "bad slot", false;
    text_range();
    if (!g_w.veh) g_w.veh = AddVectoredExceptionHandler(1, &watch_veh);
    if (!g_w.veh) return msg = "AddVectoredExceptionHandler failed", false;
    for (auto& h : g_hits) h.ready.store(0);
    g_w.claimed.store(0);
    g_w.dropped.store(0);
    g_w.faulted.store(false);
    g_w.max_hits = std::clamp<uint32_t>(max_hits, 1, kHitRing);
    g_w.drained = 0;
    g_w.rearms = 0;
    g_w.sites.clear();
    g_w.tids.clear();
    std::memset(g_w.per_slot, 0, sizeof(g_w.per_slot));
    g_w.slot = slot;
    set_targets(p, slot);
    buf_reset();
    buf_note(p.buf);
    if (!g_t.freq.QuadPart) QueryPerformanceFrequency(&g_t.freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    g_w.deadline_qpc = now.QuadPart + g_t.freq.QuadPart * static_cast<int64_t>(ms) / 1000;
    g_w.t0 = GetTickCount64();
    g_w.end_ms = g_w.t0 + ms;
    g_w.armed.store(true);
    g_w.active.store(true);
    std::string arm;
    if (!run_arm(true, arm)) {
        std::vector<std::string> ignore;
        finish("arming failed", ignore);
        return msg = "arming failed: " + arm, false;
    }
    char b[400];
    std::snprintf(b, sizeof(b),
                  "armed DR0 object record %p, DR1 local record %p, DR2 buffer start %p, DR3 S+0 %p (write, 8 bytes); "
                  "%s; image code %s..%s; limit %u hits / %u ms",
                  reinterpret_cast<void*>(g_w.addr[0]), reinterpret_cast<void*>(g_w.addr[1]),
                  reinterpret_cast<void*>(g_w.addr[2]), reinterpret_cast<void*>(g_w.addr[3]), arm.c_str(),
                  where(g_w.text_lo).c_str(), where(g_w.text_hi).c_str(), g_w.max_hits, ms);
    msg = b;
    return true;
}

void watch_tick(const Pose* p, std::vector<std::string>& lines) {
    if (!g_w.active.load()) return;
    if (g_w.faulted.load()) {
        finish("fault inside the exception handler", lines);
        switch_off("pose writer watch faulted");
        return;
    }
    drain();
    if (!p) return finish("skeleton lost", lines);
    if (GetTickCount64() >= g_w.end_ms) return finish("time", lines);
    if (g_w.claimed.load() >= g_w.max_hits) return finish("hit limit", lines);
    if (buf_note(p->buf) || p->skel != g_w.skel) {
        char b[300];
        if (g_w.rearms >= 16) return finish("buffer moved 16 times", lines);
        ++g_w.rearms;
        const uintptr_t old = g_w.buf;
        set_targets(*p, g_w.slot);
        std::string msg;
        const bool ok = run_arm(true, msg);
        std::snprintf(b, sizeof(b), "pose writer watch: buffer %p -> %p after %u hits; re-armed (%s)%s",
                      reinterpret_cast<void*>(old), reinterpret_cast<void*>(p->buf), g_w.claimed.load(), msg.c_str(),
                      ok ? "" : " FAILED");
        lines.emplace_back(b);
        if (!ok) return finish("re-arm failed", lines);
    }
}

void watch_stop(const char* why, std::vector<std::string>& lines) {
    if (g_w.active.load()) finish(why, lines);
}

void watch_shutdown() {
    if (g_w.nhist.load() > 0) {
        g_w.armed.store(false);
        std::string msg;
        run_arm(false, msg);
        g_w.active.store(false);
    }
    // the VEH stays registered only while this module is loaded
    if (g_w.veh) {
        RemoveVectoredExceptionHandler(g_w.veh);
        g_w.veh = nullptr;
    }
}


// ---- stage B: post-writer pose hook ------------------------------------------------------------------------------
// The per-frame pose writer (found with the hardware watch, 2026-12-08): 0x04DA5740(S, anim output, index table)
// writes every animated bone's local (non-temporal stores at +0x04DA592D) and object record (+0x04DA591B) of S's
// current pose buffer. It runs on a job worker (job body 0x048AB3F0: rcx = job, [job+0x30] = S, call at 0x048AB436).
// We detour its entry: call the original, then, for the player's S only, write the published pose into the same
// buffer (resolved from S+0 on every call: the buffer moves every 0.5-0.9 s by memcpy). No natives here.
//
// Patch: 8 bytes at the entry (four 2-byte pushes, instruction aligned, 8-aligned) become `E9 rel32` to a stub
// within +-2 GB plus 3 x INT3 (never reached), written with one atomic 8-byte store. The stub jumps (absolute) to
// the detour; the trampoline replays the 8 bytes and jumps back to entry+8. Neither range holds a gs:[0x58] load, a
// RIP-relative operand or an absolute pointer, so larp's rewrites cannot touch them (checked by the signature).

void cap_learn(uintptr_t src) noexcept;  // 2026-12-09 capture hook (defined below, used by pre_writer)
void sim_note_writer() noexcept;    // 2026-12-09 cloth job hook (defined below, used by pre_writer)

namespace {
constexpr uintptr_t kWriterRva = 0x04DA5740;
constexpr uint8_t kWriterSig[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81,
                                  0xEC, 0x28, 0x01, 0x00, 0x00, 0xC5, 0x78, 0x29, 0x9C, 0x24, 0x10, 0x01, 0x00, 0x00,
                                  0xC5, 0x78, 0x29, 0x94, 0x24, 0x00, 0x01, 0x00, 0x00, 0xC5, 0x78, 0x29, 0x8C, 0x24};
constexpr uintptr_t kJobCallRva = 0x048AB42D;  // job body: mov rcx,rbx; mov rdx,rsi; mov r8,rdi; call 0x04DA5740
constexpr uint8_t kJobCallSig[] = {0x48, 0x89, 0xD9, 0x48, 0x89, 0xF2, 0x49, 0x89, 0xF8, 0xE8, 0x05, 0xA3, 0x4F, 0x00};
constexpr uint64_t kStaleMs = 400;
// 0.7.2: the writer's per-bone frame decode 0x04DA5A80(out, frame, u16 idx[3], bone record): rotation = 16 aligned
// bytes at frame + (idx[1] & 0x7FFF) * 4, translation at idx[0], scale at idx[2]; an all-ones lane = take the bind
// value from the bone record. Checked so the injection's layout assumption is this build's.
constexpr uintptr_t kFrameDecodeRva = 0x04DA5A80;
constexpr uint8_t kFrameDecodeSig[] = {0x41, 0x0F, 0xB7, 0x40, 0x02, 0xC5, 0xE1, 0x76, 0xDB, 0x25, 0xFF,
                                       0x7F, 0x00, 0x00, 0xC5, 0xF9, 0x6F, 0x04, 0x82, 0x41, 0x0F, 0xB7,
                                       0x00, 0x25, 0xFF, 0x7F, 0x00, 0x00, 0xC5, 0xF9, 0x6F, 0x0C, 0x82};
constexpr uint32_t kMaxFrameFloats = 0x8000 + 4;

using WriterFn = void(__fastcall*)(uintptr_t, void*, void*);

#pragma warning(push)
#pragma warning(disable : 4324)  // 0.8.0: cache-line padding is the point (alignas below)
struct Hook {
    bool installed = false;
    uintptr_t target = 0;
    uint8_t* stub = nullptr;
    uint64_t orig8 = 0;
    WriterFn tramp = nullptr;
    std::atomic<uintptr_t> skel{0};
    std::atomic<bool> off{false};
    std::atomic<uint32_t> reading{0};
    std::atomic<uint64_t> calls{0}, matches{0}, applied{0}, moves{0}, stale{0}, empty{0}, mismatch{0}, busy{0};
    std::atomic<uintptr_t> last_buf{0};
    float last_q[4] = {};
    char fault[220] = {};
    // triple buffer: latest = index | 4 (fresh)
    PoseFrame frames[3];
    std::atomic<uint32_t> latest{0};
    uint32_t back = 1, front = 2;
    // 0.7.2 pose_mode=output (anim output injection); the fields below the atomics are used under `reading`
    std::atomic<bool> output{false};
    bool decode_ok = false;  // 0x04DA5A80 signature matched at install
    std::atomic<uint64_t> injected{0}, inj_bones{0}, inj_refused{0}, inj_failed{0};
    std::atomic<uint64_t> inj_partial{0}, inj_cat[kInjCats] = {};  // 0.8.0: per channel categories (InjCat)
    char inj_why[160] = {};
    std::atomic<uintptr_t> player_src{0}, player_idx{0};
    uintptr_t tab_idx = 0;
    uint32_t tab_total = 0, tab_age = 0, tab_floats = 0;
    bool tab_ok = false;
    // 0.8.0 (2026-12-08, PORT.md section 21): pass-through switch (A/B: the hook only calls the original) and QPC
    // timing. Counters live on their own cache lines so the anim workers of other peds do not bounce the player's.
    alignas(64) std::atomic<bool> pass{false};
    alignas(64) std::atomic<uint64_t> t_pre{0}, t_post{0}, t_orig{0}, t_max{0}, n_timed{0};
    alignas(64) std::atomic<uint64_t> l_sum{0}, l_max{0}, l_n{0};  // 2026-12-09 lean: ours per player call (QPC)
    alignas(64) std::atomic<uint64_t> t_other{0}, n_other{0}, other_seq{0};
    alignas(64) std::atomic<uint64_t> vq_calls{0};
    alignas(64) std::atomic<uint64_t> t_sib{0};  // sibling plans applied (all their calls)
    std::atomic<uint64_t> post_done{0}, post_skipped{0}, reanchored{0};  // 0.8.0b post pass entries, re-anchored bones  // VirtualQuery walks done inside the hook (range cache misses)
} g_h;
#pragma warning(pop)

// 0.8.0: validated address ranges for the hook. 0.7.2 called VirtualQuery (region_ok) 2-3 times per player writer
// call on the anim worker; VirtualQuery takes the process address-space lock, which the game's streaming
// (VirtualAlloc / VirtualFree / VirtualProtect) holds exclusively: the anim job could wait on it. Now a range is walked
// once and cached; the walk runs again only when the pointer leaves the cached range or every kRangeTtl calls (the
// writes stay under SEH: a fault switches posing off as before). Used only under `reading` (one thread at a time).
struct RangeCache {
    uintptr_t lo = 0, hi = 0;
    uint32_t age = 0;
};
constexpr uint32_t kRangeTtl = 240;  // ~4 s at 60 fps
RangeCache g_rc_buf, g_rc_src, g_rc_diag;

bool range_ok(RangeCache& rc, uintptr_t p, size_t n, bool write) noexcept {
    if (p < 0x10000 || n == 0 || p + n < p) return false;
    if (rc.hi && p >= rc.lo && p + n <= rc.hi && ++rc.age < kRangeTtl) return true;
    g_h.vq_calls.fetch_add(1, std::memory_order_relaxed);
    rc = RangeCache{};
    if (!region_ok(p, n, write)) return false;
    // cache the whole committed run that holds [p, p + n) (same protection class), so later frames inside it are free
    MEMORY_BASIC_INFORMATION mi{};
    uintptr_t lo = p & ~uintptr_t(0xFFF), hi = p + n;
    if (VirtualQuery(reinterpret_cast<const void*>(p), &mi, sizeof(mi))) {
        lo = reinterpret_cast<uintptr_t>(mi.BaseAddress);
        const uintptr_t end = lo + mi.RegionSize;
        if (end > hi) hi = end;
    }
    rc.lo = lo;
    rc.hi = hi;
    rc.age = 0;
    return true;
}

inline uint64_t qpc_now() noexcept {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<uint64_t>(t.QuadPart);
}
inline void atomic_max(std::atomic<uint64_t>& a, uint64_t v) noexcept {
    uint64_t cur = a.load(std::memory_order_relaxed);
    while (v > cur && !a.compare_exchange_weak(cur, v, std::memory_order_relaxed)) {
    }
}

// index-table check: per bone, 1 = its rotation and translation tracks are read by no other bone (safe to write);
// per frame float, how many 16-byte track reads cover it
uint8_t g_priv[kMaxBones];
uint8_t g_fcount[kMaxFrameFloats];
// 0.8.0 (2026-12-08, PORT.md section 21): per channel. g_chan[b] = rotation code | translation code << 4 (InjCat:
// 0 writable, 1 offset misaligned, 2 shared with another plain track, 3 shared only with bit-15 tracks, 4 the channel's
// own offset has bit 15, 5 rotation and translation overlap); g_fc_hi counts the floats read by bit-15 offsets only.
uint8_t g_chan[kMaxBones];
uint8_t g_fc_hi[kMaxFrameFloats];
std::atomic<int> g_bit15_mode{1};       // 0 "frame" (0.7.2: bit-15 offsets index this frame too), 1 "other" (default)
std::atomic<bool> g_over_bind{true};    // write over a bind marker / non-finite value in a private slot

// diagnostics (armed by the tick at a ride start; hook side under `reading`, siblings under sib_lock)
struct Diag {
    std::atomic<int> rw{0};  // 0 off, 1 want a snapshot after our write, 2 snapshot taken, 3 compared
    std::atomic<bool> sib_on{false};
    std::atomic<int> sib_lock{0};
    uint64_t arm_ms = 0, sib_end = 0;
    uint8_t cat[kMaxBones] = {};
    uint32_t ncat = 0;
    Rec snap_loc[kMaxBones], snap_obj[kMaxBones];
    uint32_t snap_slots = 0;
    uintptr_t snap_buf = 0, last_src = 0;
    uint64_t snap_ms = 0;
    HookDiag res;
} g_d;

inline void q_mul(const float* a, const float* b, float* o) {
    const float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    const float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    const float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    const float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    o[0] = x, o[1] = y, o[2] = z, o[3] = w;
}
inline void q_norm(float* q) {
    const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (n > 1e-8f)
        for (int i = 0; i < 4; ++i) q[i] /= n;
}
inline void q_rot(const float* q, const float* v, float* o) {  // q * v * conj(q)
    const float p[4] = {v[0], v[1], v[2], 0.0f}, c[4] = {-q[0], -q[1], -q[2], q[3]};
    float t[4], r[4];
    q_mul(q, p, t);
    q_mul(t, c, r);
    o[0] = r[0], o[1] = r[1], o[2] = r[2];
}

// object = parent object * local (the game's composition, measured exact in game): q = qp*ql, t = tp + qp(sp.tl),
// s = sp.sl
inline void compose(const Rec& P, const Rec& L, Rec& O) {
    q_mul(P.q, L.q, O.q);
    q_norm(O.q);
    const float st[3] = {L.t[0] * P.s[0], L.t[1] * P.s[1], L.t[2] * P.s[2]};
    float r[3];
    q_rot(P.q, st, r);
    for (int i = 0; i < 3; ++i) {
        O.t[i] = P.t[i] + r[i];
        O.s[i] = P.s[i] * L.s[i];
    }
}

// Applies one frame to S's current buffer. Runs on the game's worker thread right after the writer.
// 0.8.0b (2026-12-08, animation-pipeline.md to-do 2): in output mode the writer already composed every fully injected
// bone (its local was in the frame) and every follower below it, so the post pass only redoes entries that were not
// fully injected and everything below them (dirty propagation by slot generation). inj_full = nullptr: all entries.
uint8_t g_inj_full[kMaxBones];
uint32_t g_dirty_gen[kMaxBones];
uint32_t g_dirty_cur = 0;
bool g_inj_valid = false;   // the last pre_writer injected the frame identified by g_inj_made
uint64_t g_inj_made = 0;

bool apply_frame(uintptr_t S, const PoseFrame& f, const uint8_t* inj_full = nullptr) {
    uintptr_t buf = 0;
    uint32_t total = 0, slots = 0;
    std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
    std::memcpy(&total, reinterpret_cast<const void*>(S + 0x1D4), 4);
    std::memcpy(&slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
    if (slots != f.slots || total != f.total) {
        g_h.mismatch.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const size_t len = (size_t(slots) * 2 + 1) * 0x30;
    if (!range_ok(g_rc_buf, buf, len, true)) {
        g_h.mismatch.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (buf != g_h.last_buf.exchange(buf, std::memory_order_relaxed)) g_h.moves.fetch_add(1, std::memory_order_relaxed);
    Rec* loc = reinterpret_cast<Rec*>(buf);
    Rec* root = reinterpret_cast<Rec*>(buf + uintptr_t(slots) * 0x30);
    Rec* obj = reinterpret_cast<Rec*>(buf + (uintptr_t(slots) + 1) * 0x30);
    const uint32_t gen = ++g_dirty_cur;
    uint64_t done = 0, skipped = 0;
    for (uint32_t i = 0; i < f.n; ++i) {
        const PoseEntry& e = f.e[i];
        if (e.slot < 0 || static_cast<uint32_t>(e.slot) >= slots || e.parent_slot >= static_cast<int32_t>(slots))
            continue;
        if (inj_full) {
            const bool parent_dirty = e.parent_slot >= 0 && g_dirty_gen[e.parent_slot] == gen;
            if (!parent_dirty && (inj_full[i] || e.mode == kPoseFollow)) {
                ++skipped;
                continue;
            }
        }
        g_dirty_gen[e.slot] = gen;
        ++done;
        const Rec& P = e.parent_slot < 0 ? *root : obj[e.parent_slot];
        Rec& L = loc[e.slot];
        Rec& O = obj[e.slot];
        if (e.mode == kPoseSetObject || e.mode == kPoseGameRot) {
            // our model-space rotation + position; local derived against the parent as it is now; game's local scale
            float pc[4] = {-P.q[0], -P.q[1], -P.q[2], P.q[3]};
            Rec o = O, l = L;
            std::memcpy(o.q, e.q, 16);
            if (e.mode == kPoseGameRot) {  // 2026-12-10 gun aim: toward the game's object rotation (O, the writer's)
                const float w = e.lt[0];
                const float dot = e.q[0] * O.q[0] + e.q[1] * O.q[1] + e.q[2] * O.q[2] + e.q[3] * O.q[3];
                const float sgn = dot < 0.0f ? -1.0f : 1.0f;
                for (int k = 0; k < 4; ++k) o.q[k] = e.q[k] * (1.0f - w) + O.q[k] * sgn * w;
            }
            q_norm(o.q);
            for (int k = 0; k < 3; ++k) o.t[k] = e.t[k];
            for (int k = 0; k < 3; ++k) o.s[k] = P.s[k] * l.s[k];
            q_mul(pc, o.q, l.q);
            q_norm(l.q);
            const float d[3] = {o.t[0] - P.t[0], o.t[1] - P.t[1], o.t[2] - P.t[2]};
            float r[3];
            q_rot(pc, d, r);
            for (int k = 0; k < 3; ++k) l.t[k] = P.s[k] != 0.0f ? r[k] / P.s[k] : r[k];
            L = l;
            O = o;
        } else if (e.mode == kPoseSetLocal) {
            Rec l = L;
            std::memcpy(l.q, e.q, 16);
            q_norm(l.q);
            for (int k = 0; k < 3; ++k) l.t[k] = e.t[k];
            L = l;
            compose(P, l, O);
        } else if (e.mode == kPoseRotateLocal) {
            Rec l = L;
            float q[4];
            q_mul(l.q, e.q, q);
            q_norm(q);
            std::memcpy(l.q, q, 16);
            L = l;
            compose(P, l, O);
        } else if (e.mode == kPoseFollowLook) {  // 2026-12-10 gun aim: head / neck look at the aim
            Rec l = L;
            compose(P, l, O);
            float fw[3];
            q_rot(O.q, e.q, fw);  // the bone's forward, model space
            const float* d = e.t;
            const float c = std::clamp(fw[0] * d[0] + fw[1] * d[1] + fw[2] * d[2], -1.0f, 1.0f);
            float ax[3] = {fw[1] * d[2] - fw[2] * d[1], fw[2] * d[0] - fw[0] * d[2], fw[0] * d[1] - fw[1] * d[0]};
            const float al = std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
            const float ang = std::min(std::acos(c) * e.lt[0], e.lt[1]);
            if (al > 1e-5f && ang > 1e-4f && std::isfinite(ang)) {
                const float s = std::sin(ang * 0.5f) / al;
                const float dq[4] = {ax[0] * s, ax[1] * s, ax[2] * s, std::cos(ang * 0.5f)};
                float nq[4];
                q_mul(dq, O.q, nq);
                q_norm(nq);
                std::memcpy(O.q, nq, 16);
                const float pc[4] = {-P.q[0], -P.q[1], -P.q[2], P.q[3]};
                q_mul(pc, O.q, l.q);
                q_norm(l.q);
                L = l;
            }
        } else {  // follow
            const Rec l = L;
            compose(P, l, O);
        }
        if (i == 0) std::memcpy(g_h.last_q, L.q, 16);
    }
    g_h.post_done.fetch_add(done, std::memory_order_relaxed);
    g_h.post_skipped.fetch_add(skipped, std::memory_order_relaxed);
    return true;
}

// ---- 0.8.0b garment / helper re-anchoring (animation-pipeline.md to-do 3) ----
// For each planned bone (GM_ by default): obj = SkateAnchor * inverse(GameAnchor) * GameObj, i.e. our anchor's object
// (SKEL_Pelvis / SKEL_Spine*, after our apply) times the game's anchor-relative transform, composed from the GAME's
// locals of the path below the anchor as they are in the frame before our injection (bit 15 or an all-ones lane =
// the bone record's bind value, as the writer does). Scale is taken as 1 along the path (the records hold 1).
std::atomic<ReanchorPlan*> g_ra{nullptr};
struct RelRec {
    float q[4], t[3];
};
RelRec g_rel[kMaxBones];
bool g_rel_ok = false;
const ReanchorPlan* g_rel_plan = nullptr;

inline bool lane_set(float v) {
    uint32_t u;
    std::memcpy(&u, &v, 4);
    return u == 0xFFFFFFFFu;
}

// pre_writer, under `reading`, before inject: the game's anchor-relative transforms
void reanchor_read(uintptr_t src, uintptr_t idx, uint32_t total) {
    g_rel_ok = false;
    const ReanchorPlan* pl = g_ra.load(std::memory_order_acquire);
    if (!pl || pl->b.empty() || total != pl->total) return;
    // 0.8.8 (PORT.md section 29): pose_reanchor_source=bind: the path from bind locals only (no frame / table read)
    const bool bind_only = pl->use_bind;
    if (!bind_only && (!g_h.tab_ok || total != g_h.tab_total)) return;
    if (!bind_only && ((src & 15) != 0 || !range_ok(g_rc_src, src, size_t(g_h.tab_floats) * 4, false))) return;
    const uint32_t maxf = bind_only ? 0u : g_h.tab_floats;
    for (size_t gi = 0; gi < pl->b.size(); ++gi) {
        const ReanchorBone& rb = pl->b[gi];
        float q[4] = {0, 0, 0, 1}, t[3] = {0, 0, 0};
        for (uint32_t k = 0; k < rb.path_len; ++k) {
            const ReanchorPath& ph = pl->path[rb.path_off + k];
            uint16_t x[3] = {0x8000u, 0x8000u, 0x8000u};  // bind_only: as if no track (bind locals)
            if (!bind_only) std::memcpy(x, reinterpret_cast<const void*>(idx + uintptr_t(ph.bone) * 12), 6);
            float lq[4], lt[3];
            std::memcpy(lq, ph.bq, 16);
            std::memcpy(lt, ph.bt, 12);
            if (!(x[1] & 0x8000u) && (x[1] & 0x7FFFu) + 4u <= maxf) {
                const float* fq = reinterpret_cast<const float*>(src + uintptr_t(x[1] & 0x7FFFu) * 4);
                if (!lane_set(fq[0]) && !lane_set(fq[1]) && !lane_set(fq[2]) && !lane_set(fq[3])) std::memcpy(lq, fq, 16);
            }
            if (!(x[0] & 0x8000u) && (x[0] & 0x7FFFu) + 3u <= maxf) {
                const float* ft = reinterpret_cast<const float*>(src + uintptr_t(x[0] & 0x7FFFu) * 4);
                if (!lane_set(ft[0]) && !lane_set(ft[1]) && !lane_set(ft[2])) std::memcpy(lt, ft, 12);
            }
            float r[3], nq[4];
            q_rot(q, lt, r);
            for (int c = 0; c < 3; ++c) t[c] += r[c];
            q_mul(q, lq, nq);
            std::memcpy(q, nq, 16);
        }
        q_norm(q);
        std::memcpy(g_rel[gi].q, q, 16);
        std::memcpy(g_rel[gi].t, t, 12);
    }
    g_rel_plan = pl;
    g_rel_ok = true;
}

// post_writer, under `reading`, after apply_frame: write the re-anchored objects (and the matching locals)
void reanchor_apply(uintptr_t S) {
    const ReanchorPlan* pl = g_ra.load(std::memory_order_acquire);
    if (!g_rel_ok || !pl || pl != g_rel_plan || pl->skel != S) return;
    uintptr_t buf = 0;
    uint32_t slots = 0;
    std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
    std::memcpy(&slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
    if (slots != pl->slots) return;
    Rec* loc = reinterpret_cast<Rec*>(buf);
    Rec* root = reinterpret_cast<Rec*>(buf + uintptr_t(slots) * 0x30);
    Rec* obj = reinterpret_cast<Rec*>(buf + (uintptr_t(slots) + 1) * 0x30);
    for (size_t gi = 0; gi < pl->b.size(); ++gi) {
        const ReanchorBone& rb = pl->b[gi];
        const Rec& A = obj[rb.anchor_slot];
        const Rec& P = rb.parent_slot < 0 ? *root : obj[rb.parent_slot];
        Rec o = obj[rb.slot], l = loc[rb.slot];
        q_mul(A.q, g_rel[gi].q, o.q);
        q_norm(o.q);
        float r[3];
        q_rot(A.q, g_rel[gi].t, r);
        for (int k = 0; k < 3; ++k) o.t[k] = A.t[k] + r[k] * A.s[k];
        float pc[4] = {-P.q[0], -P.q[1], -P.q[2], P.q[3]};
        q_mul(pc, o.q, l.q);
        q_norm(l.q);
        const float d[3] = {o.t[0] - P.t[0], o.t[1] - P.t[1], o.t[2] - P.t[2]};
        q_rot(pc, d, r);
        for (int k = 0; k < 3; ++k) l.t[k] = P.s[k] != 0.0f ? r[k] / P.s[k] : r[k];
        loc[rb.slot] = l;
        obj[rb.slot] = o;
    }
    g_h.reanchored.fetch_add(pl->b.size(), std::memory_order_relaxed);
}

int hook_filter(EXCEPTION_POINTERS* ep) noexcept {
    const uintptr_t at = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    char mod[MAX_PATH] = "?";
    uintptr_t rva = at;
    HMODULE m = nullptr;
    if (g_base && at >= g_base && at < g_base + kImageSize) {
        std::snprintf(mod, sizeof(mod), "image");
        rva = at - g_base;
    } else if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  reinterpret_cast<LPCSTR>(at), &m) &&
               m) {
        GetModuleFileNameA(m, mod, sizeof(mod));
        rva = at - reinterpret_cast<uintptr_t>(m);
    }
    const char* s = std::strrchr(mod, '\\');
    std::snprintf(g_h.fault, sizeof(g_h.fault), "exception 0x%08lX at %s+0x%llX (access %llX) in the pose hook",
                  ep->ExceptionRecord->ExceptionCode, s ? s + 1 : mod, static_cast<unsigned long long>(rva),
                  ep->ExceptionRecord->NumberParameters >= 2
                      ? static_cast<unsigned long long>(ep->ExceptionRecord->ExceptionInformation[1])
                      : 0ull);
    return EXCEPTION_EXECUTE_HANDLER;
}

// ---- 0.8.0 (2026-12-08, PORT.md section 21): sibling skeletons (clothes / hair / hat) ----
// The 0.7.2 clothes diag: nothing rewrites the player's S after us, but ~27 other skeletons (799/799, 560/70, 313/63,
// 125/125, 106/106, ...) are posed by the same job from the player's anim output and never read S, and the anim output
// injection only reaches part of the bones. So each of those skeletons gets the player's posed records copied in after
// its own writer call (plan made on the tick, see skeleton.hpp sib_tick).
struct SibEntry {
    int16_t slot, parent_slot, pslot;
    uint8_t mode;  // 0 follow, 1 copy the player's local, 2 copy the player's object record
};
struct SibPlan {
    uintptr_t S = 0, part0 = 0;
    uint32_t slots = 0, total = 0;
    uint32_t n_local = 0, n_object = 0, n_follow = 0;
    std::vector<SibEntry> e;
    std::atomic<uint64_t> seen_ms{0}, applied{0};
    // 2026-12-09 garments: a skeleton linked to the player's entity (same entity matrix pointer S+8) found by the
    // writer hook, the render palette hook or the tick's scan; applied under g_link_apply (not g_sib_on)
    bool linked = false;
    std::atomic<uint64_t> by_writer{0}, by_palette{0}, by_post{0};
};
constexpr int kMaxSibs = 32, kMaxCands = 32;
std::atomic<SibPlan*> g_sib[kMaxSibs];
std::atomic<uint64_t> g_sib_mask{0};  // bit sib_bit(S) set = a plan may exist for S
std::atomic<uintptr_t> g_cand[kMaxCands];
// 0.8.0b (2026-12-08, animation-pipeline.md section 4 / to-do 1): OFF by default. The 0.7.2 "siblings" were other
// entities whose per-update frame reused the player's freed frame address (1-2 hits vs 26 player calls); garments are
// parts of the player's own S. A candidate becomes a plan only if it was posed from the player's frame on >= 80 % of the
// player's writer calls over a 2 s window (at least 20 calls); the rest are logged as rejected.
std::atomic<bool> g_sib_on{false};
std::atomic<uint32_t> g_cand_hits[32];
std::vector<SibPlan*> g_sib_old;  // dropped plans: freed only after the hook is gone (tick / shutdown)
std::atomic<uint64_t> g_sib_calls{0}, g_sib_bones{0}, g_sib_skipped{0}, g_sib_torn{0};
inline uint64_t sib_bit(uintptr_t S) { return 1ull << (((S >> 4) ^ (S >> 12)) & 63); }

// ---- 2026-12-09 garments (notes/2026-12-09-garments.md, PORT.md section 46) ----
// Other skeleton objects of the PLAYER's entity: any skeleton S' != S whose entity matrix pointer (S'+8) is the
// player's (S+8). The 0.7.2 / 0.8.0 sibling search matched only "posed from the player's anim output frame" and found
// other entities; a per-drawable / per-component skeleton of the player (frame-consumer component skeletons
// comp+0x60 posed by 0x048B4960 -> 0x04DA4C60 -> 0x04DA4D50 -> 0x04DA5670 -> 0x04DA5740 with the batch's final frame,
// the fragment cache's second skeleton cache+0x110 skinned into the render set +0x1D8 by 0x00079D80, or anything else
// that keeps its own pose buffer) would carry the same entity matrix pointer. Sources: kLinkWriter (a writer call),
// kLinkPalette (the render palette builder 0x04E332B0 was asked for it), kLinkScan (the tick found it in memory reachable
// from the ped), kLinkShared (only shares a skeleton-data part pointer with the player: logged, never planned).
enum : uint32_t { kLinkWriter = 1, kLinkPalette = 2, kLinkScan = 4, kLinkShared = 8 };
constexpr int kMaxLinks = 16;
std::atomic<bool> g_link_on{false};      // detection (writer + palette hooks) and the tick's plans
std::atomic<bool> g_link_apply{false};   // write our pose into linked skeletons
std::atomic<bool> g_link_post{false};    // ... also from the player's own post-writer pass (not only at their writer
                                         // call / right before their palette build)
std::atomic<uintptr_t> g_pl_ent{0};      // player's S+8 (entity matrix pointer), published by the tick
std::atomic<uintptr_t> g_pl_part[kMaxParts];
std::atomic<uint32_t> g_pl_nparts{0};
struct LinkCand {
    std::atomic<uintptr_t> S{0};
    std::atomic<uint32_t> src{0};
    std::atomic<uint64_t> writer{0}, palette{0}, shared{0};
    std::atomic<uintptr_t> ret{0};  // last caller (image RVA)
};
LinkCand g_link[kMaxLinks];
std::atomic<uint64_t> g_link_overflow{0};

LinkCand* link_slot(uintptr_t S) noexcept {
    for (auto& c : g_link)
        if (c.S.load(std::memory_order_relaxed) == S) return &c;
    for (auto& c : g_link) {
        uintptr_t z = 0;
        if (c.S.compare_exchange_strong(z, S, std::memory_order_relaxed)) return &c;
    }
    g_link_overflow.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
}

// hook side (writer / palette), for a skeleton that is not the player's: same entity matrix, or a shared data part
// (a pure read of S'+0x08 / S'+0x18: the caller is about to read them itself)
uint32_t link_classify(uintptr_t S) noexcept {
    __try {
        const uintptr_t ent = g_pl_ent.load(std::memory_order_relaxed);
        if (!ent || !S) return 0;
        uintptr_t e = 0, p0 = 0;
        std::memcpy(&e, reinterpret_cast<const void*>(S + 0x08), 8);
        if (e == ent) return 1;
        std::memcpy(&p0, reinterpret_cast<const void*>(S + 0x18), 8);
        const uint32_t n = g_pl_nparts.load(std::memory_order_relaxed);
        for (uint32_t i = 1; i < n && i < kMaxParts; ++i)  // part 0 (the body) is shared by every ped of the model
            if (p0 && p0 == g_pl_part[i].load(std::memory_order_relaxed)) return 2;
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
void link_note(uintptr_t S, uint32_t src, uintptr_t ret) noexcept {
    LinkCand* c = link_slot(S);
    if (!c) return;
    c->src.fetch_or(src, std::memory_order_relaxed);
    if (src & kLinkWriter) c->writer.fetch_add(1, std::memory_order_relaxed);
    if (src & kLinkPalette) c->palette.fetch_add(1, std::memory_order_relaxed);
    if (src & kLinkShared) c->shared.fetch_add(1, std::memory_order_relaxed);
    c->ret.store(ret, std::memory_order_relaxed);
}

// player's records after our apply: two buffers, each with a sequence (odd while written) and a per-slot generation
struct Snap {
    std::atomic<uint32_t> seq{0};
    uint32_t gen = 0;
    uint64_t made_ms = 0;
    uint32_t sgen[kMaxBones] = {};
    Rec L[kMaxBones], O[kMaxBones];
};
Snap g_snap[2];
std::atomic<int> g_snap_latest{-1};
uint32_t g_snap_gen = 0;

// 2026-12-09 frag sync (bone watch run 2): the fragment-instance skeleton sync 0x04E2B9F0 (via the one-bone composer
// 0x04DA4E20) rewrites S's object records with the GAME's pose on another thread (~14 Hz), after our post-writer
// pass: shirt (GM_U01_C_Spine3_CF) and head both. Our fix: a full copy of every local + object record of S right after
// our pass (all K slots), written back into S right after each 0x04E2B9F0 call for the player's fragment instance.
struct FullSnap {
    std::atomic<uint32_t> seq{0};
    uintptr_t S = 0, buf = 0;
    uint32_t slots = 0;
    uint64_t made_ms = 0, qpc = 0;
    Rec L[kMaxBones], O[kMaxBones];
    Rec R{};  // garments2: the root record (parent of the free roots; the render copy's recompose uses it)
};
FullSnap g_fs[2];
std::atomic<int> g_fs_latest{-1};
std::atomic<bool> g_frag_on{false};  // ini garm_frag_hook (the hook installs at the first ride)

void full_snap_take(uintptr_t S) {
    uintptr_t buf = 0;
    uint32_t slots = 0;
    std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
    std::memcpy(&slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
    if (buf < 0x10000 || !slots || slots > kMaxBones) return;
    const int w = g_fs_latest.load(std::memory_order_relaxed) == 0 ? 1 : 0;
    FullSnap& sn = g_fs[w];
    sn.seq.fetch_add(1, std::memory_order_acq_rel);  // odd: being written
    std::memcpy(sn.L, reinterpret_cast<const void*>(buf), size_t(slots) * sizeof(Rec));
    std::memcpy(sn.O, reinterpret_cast<const void*>(buf + (uintptr_t(slots) + 1) * 0x30), size_t(slots) * sizeof(Rec));
    std::memcpy(&sn.R, reinterpret_cast<const void*>(buf + uintptr_t(slots) * 0x30), sizeof(Rec));
    sn.S = S, sn.buf = buf, sn.slots = slots;
    sn.made_ms = GetTickCount64();
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    sn.qpc = static_cast<uint64_t>(q.QuadPart);
    sn.seq.fetch_add(1, std::memory_order_release);  // even: complete
    g_fs_latest.store(w, std::memory_order_release);
}

// ---- 2026-12-09 garments2: the player's render copy (set B, 0x035B6940) and the per-part A/B probe ----
// (skeleton.hpp "garments2" and notes/2026-12-09-garments.md section 7). The copy is a stack skeleton made by 0x040A8FF0
// from S: same entity matrix pointer (+8), same parts (+0x18...), same counts; its pose buffer is on the stack too. It
// is posed by the writer (through our detour) from the game's frame, then 0x04DA4DB0 recomposes its objects from its
// locals, then 0x003B1680 palettes it. We copy our full post-pass snapshot (locals + objects) in right after the
// writer: the recompose then gives our objects again (locals consistent, root identity in both).
std::atomic<bool> g_clone_on{false};
#pragma warning(push)
#pragma warning(disable : 4324)  // cache-line padding is the point (alignas below)
struct CloneState {
    std::atomic<bool> off{false};
    alignas(64) std::atomic<uint64_t> matched{0}, stack{0}, heap{0}, applied{0}, stale{0}, layout{0};
    std::atomic<uint64_t> before_um{0}, after_um{0};
    std::atomic<int> before_slot{-1};
    std::atomic<uint64_t> chain_ms{0};
    uintptr_t chain[6] = {};
    std::atomic<uint32_t> nchain{0};
    char fault[200] = {};
} g_cl;
#pragma warning(pop)

// probe: slot -> part map built by the tick for one S (published by storing S last)
struct ProbeMap {
    std::atomic<uintptr_t> S{0};
    uint32_t slots = 0;
    uint8_t part[kMaxBones] = {};  // 0xFF = no bone in this slot
    uint8_t root[kMaxBones] = {};  // 1 = the bone's parent is in another part (or none)
};
ProbeMap g_pm;
std::atomic<int> g_probe_part{-1}, g_probe_target{0};
std::atomic<float> g_probe_cm{30.0f};
std::atomic<uint64_t> g_probe_s{0}, g_probe_copy{0};
std::atomic<uint32_t> g_probe_slots{0};

// records of one pose buffer (loc / obj: K records each); the map must be the player's S (same record layout in the
// copy). Hook threads, under SEH of the caller.
void probe_apply(Rec* loc, Rec* obj, uint32_t slots, bool copy) noexcept {
    const int part = g_probe_part.load(std::memory_order_relaxed);
    if (part < 0 || g_probe_target.load(std::memory_order_relaxed) != (copy ? 1 : 0)) return;
    if (!g_pm.S.load(std::memory_order_acquire) || g_pm.slots != slots) return;
    const float dz = g_probe_cm.load(std::memory_order_relaxed) * 0.01f;
    uint32_t n = 0;
    for (uint32_t sl = 0; sl < slots && sl < kMaxBones; ++sl) {
        const uint8_t pp = g_pm.part[sl];
        if (pp == 0xFF || (part != 99 && pp != part)) continue;
        if (!copy) obj[sl].t[2] += dz;               // what the palette reads (model space, z up)
        if (g_pm.root[sl]) loc[sl].t[2] += dz;       // what a recompose from locals reads (parent space)
        ++n;
    }
    g_probe_slots.store(n, std::memory_order_relaxed);
    (copy ? g_probe_copy : g_probe_s).fetch_add(1, std::memory_order_relaxed);
}

// S after our pass (post_writer / frag re-apply), probe target 0
void probe_apply_S(uintptr_t S) noexcept {
    if (g_probe_part.load(std::memory_order_relaxed) < 0 || g_probe_target.load(std::memory_order_relaxed) != 0) return;
    if (g_pm.S.load(std::memory_order_acquire) != S) return;
    uintptr_t buf = 0;
    uint32_t slots = 0;
    std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
    std::memcpy(&slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
    if (buf < 0x10000 || slots != g_pm.slots) return;
    probe_apply(reinterpret_cast<Rec*>(buf), reinterpret_cast<Rec*>(buf + (uintptr_t(slots) + 1) * 0x30), slots, false);
}

int clone_filter(EXCEPTION_POINTERS* ep) noexcept {
    const uintptr_t at = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    const bool img = g_base && at >= g_base && at < g_base + kImageSize;
    std::snprintf(g_cl.fault, sizeof(g_cl.fault), "exception 0x%08lX at %s+0x%llX (access %llX)",
                  ep->ExceptionRecord->ExceptionCode, img ? "image" : "abs",
                  static_cast<unsigned long long>(img ? at - g_base : at),
                  ep->ExceptionRecord->NumberParameters >= 2
                      ? static_cast<unsigned long long>(ep->ExceptionRecord->ExceptionInformation[1])
                      : 0ull);
    return EXCEPTION_EXECUTE_HANDLER;
}

// writer detour, a call for a skeleton that is not the player's S: a copy of the player? Two guarded 8-byte reads
// (the writer is about to read the same header itself).
bool clone_match(uintptr_t S) noexcept {
    if (!S || !g_clone_on.load(std::memory_order_relaxed) || g_cl.off.load(std::memory_order_relaxed)) return false;
    const uintptr_t ent = g_pl_ent.load(std::memory_order_relaxed);
    const uintptr_t p0 = g_pl_part[0].load(std::memory_order_relaxed);
    if (!ent || !p0) return false;
    __try {
        uintptr_t e = 0, q0 = 0;
        std::memcpy(&e, reinterpret_cast<const void*>(S + 0x08), 8);
        if (e != ent) return false;
        std::memcpy(&q0, reinterpret_cast<const void*>(S + 0x18), 8);
        return q0 == p0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// after the game's writer posed the copy: our snapshot in (all K locals + objects), measured before and read back after
void clone_after(uintptr_t S) noexcept {
    g_cl.matched.fetch_add(1, std::memory_order_relaxed);
    // which caller (once a second; RtlCaptureStackBackTrace walks the game's unwind data)
    const uint64_t now = GetTickCount64();
    uint64_t last = g_cl.chain_ms.load(std::memory_order_relaxed);
    if (now - last >= 1000 && g_cl.chain_ms.compare_exchange_strong(last, now, std::memory_order_relaxed)) {
        void* fr[8] = {};
        const USHORT n = RtlCaptureStackBackTrace(1, 7, fr, nullptr);
        uint32_t k = 0;
        for (USHORT i = 0; i < n && k < 6; ++i) {
            uintptr_t a = reinterpret_cast<uintptr_t>(fr[i]);
            if (g_base && a >= g_base && a < g_base + kImageSize) a -= g_base;
            g_cl.chain[k++] = a;
        }
        g_cl.nchain.store(k, std::memory_order_relaxed);
    }
    __try {
        const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
        const uintptr_t lo = reinterpret_cast<uintptr_t>(tib->StackLimit), hi = reinterpret_cast<uintptr_t>(tib->StackBase);
        const bool on_stack = S >= lo && S < hi;
        (on_stack ? g_cl.stack : g_cl.heap).fetch_add(1, std::memory_order_relaxed);
        uintptr_t buf = 0;
        uint32_t total = 0, slots = 0;
        std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
        std::memcpy(&total, reinterpret_cast<const void*>(S + 0x1D4), 4);
        std::memcpy(&slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
        const int w = g_fs_latest.load(std::memory_order_acquire);
        if (w < 0) {
            g_cl.stale.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        FullSnap& sn = g_fs[w];
        const uint32_t seq = sn.seq.load(std::memory_order_acquire);
        uint32_t ptotal = 0;
        std::memcpy(&ptotal, reinterpret_cast<const void*>(sn.S + 0x1D4), 4);
        if (buf < 0x10000 || !slots || slots != sn.slots || total != ptotal) {
            g_cl.layout.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if ((seq & 1) || GetTickCount64() - sn.made_ms > 200) {
            g_cl.stale.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        Rec* loc = reinterpret_cast<Rec*>(buf);
        Rec* obj = reinterpret_cast<Rec*>(buf + (uintptr_t(slots) + 1) * 0x30);
        float worst = 0;
        int worst_sl = -1;
        for (uint32_t sl = 0; sl < slots; ++sl) {
            const float dx = obj[sl].t[0] - sn.O[sl].t[0], dy = obj[sl].t[1] - sn.O[sl].t[1], dz = obj[sl].t[2] - sn.O[sl].t[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 > worst) worst = d2, worst_sl = static_cast<int>(sl);
        }
        std::memcpy(loc, sn.L, size_t(slots) * sizeof(Rec));
        std::memcpy(reinterpret_cast<void*>(buf + uintptr_t(slots) * 0x30), &sn.R, sizeof(Rec));  // root as in S
        std::memcpy(obj, sn.O, size_t(slots) * sizeof(Rec));
        if (sn.seq.load(std::memory_order_acquire) != seq) {  // torn: the snapshot was rewritten meanwhile
            g_cl.stale.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        float after = 0;
        for (uint32_t sl = 0; sl < slots; ++sl) {  // readback
            const float dx = obj[sl].t[0] - sn.O[sl].t[0], dy = obj[sl].t[1] - sn.O[sl].t[1], dz = obj[sl].t[2] - sn.O[sl].t[2];
            after = std::max(after, dx * dx + dy * dy + dz * dz);
        }
        worst = std::sqrt(worst);
        after = std::sqrt(after);
        if (std::isfinite(worst) && static_cast<uint64_t>(worst * 1e6f) > g_cl.before_um.load(std::memory_order_relaxed)) {
            atomic_max(g_cl.before_um, static_cast<uint64_t>(worst * 1e6f));
            g_cl.before_slot.store(worst_sl, std::memory_order_relaxed);
        }
        if (std::isfinite(after)) atomic_max(g_cl.after_um, static_cast<uint64_t>(after * 1e6f));
        probe_apply(loc, obj, slots, true);
        g_cl.applied.fetch_add(1, std::memory_order_relaxed);
    } __except (clone_filter(GetExceptionInformation())) {
        g_cl.off.store(true);
    }
}

// post_writer, under `reading`, after apply_frame(S, f) succeeded: copy the records our frame touched
void snap_take(uintptr_t S, const PoseFrame& f) {
    uintptr_t buf = 0;
    std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
    const int w = g_snap_latest.load(std::memory_order_relaxed) == 0 ? 1 : 0;
    Snap& sn = g_snap[w];
    sn.seq.fetch_add(1, std::memory_order_acq_rel);  // odd: being written
    const uint32_t gen = ++g_snap_gen;
    const Rec* loc = reinterpret_cast<const Rec*>(buf);
    const Rec* obj = reinterpret_cast<const Rec*>(buf + (uintptr_t(f.slots) + 1) * 0x30);
    for (uint32_t i = 0; i < f.n; ++i) {
        const int sl = f.e[i].slot;
        if (sl < 0 || static_cast<uint32_t>(sl) >= f.slots) continue;
        sn.L[sl] = loc[sl];
        sn.O[sl] = obj[sl];
        sn.sgen[sl] = gen;
    }
    sn.gen = gen;
    sn.made_ms = GetTickCount64();
    sn.seq.fetch_add(1, std::memory_order_release);  // even: complete
    g_snap_latest.store(w, std::memory_order_release);
}

// hook, non-player call whose anim output is the player's: remember S for the tick (no plan yet)
void sib_note(uintptr_t S) noexcept {
    for (int i = 0; i < kMaxCands; ++i)
        if (g_cand[i].load(std::memory_order_relaxed) == S) {
            g_cand_hits[i].fetch_add(1, std::memory_order_relaxed);
            return;
        }
    for (int i = 0; i < kMaxCands; ++i) {
        uintptr_t z = 0;
        if (g_cand[i].compare_exchange_strong(z, S, std::memory_order_relaxed)) {
            g_cand_hits[i].store(1, std::memory_order_relaxed);
            return;
        }
    }
}

// hook, after the original writer of sibling S: our records into S
void sib_apply_seh(uintptr_t S, SibPlan& pl) noexcept {
    __try {
        uintptr_t buf = 0, part0 = 0, ent = 0;
        uint32_t total = 0, slots = 0;
        std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
        std::memcpy(&ent, reinterpret_cast<const void*>(S + 0x08), 8);
        std::memcpy(&part0, reinterpret_cast<const void*>(S + 0x18), 8);
        std::memcpy(&total, reinterpret_cast<const void*>(S + 0x1D4), 4);
        std::memcpy(&slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
        // 2026-12-09 garments: a linked plan is written only while S still belongs to the player's entity (a freed /
        // reused skeleton fails this); its "seen" time is kept by the hooks' sightings and the tick's check, not here
        if (pl.linked) {
            if (ent != g_pl_ent.load(std::memory_order_relaxed)) {
                g_sib_skipped.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        } else {
            pl.seen_ms.store(GetTickCount64(), std::memory_order_relaxed);
        }
        if (pl.e.empty()) return;
        const int w = g_snap_latest.load(std::memory_order_acquire);
        if (slots != pl.slots || total != pl.total || part0 != pl.part0 || buf < 0x10000 || w < 0) {
            g_sib_skipped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const Snap& sn = g_snap[w];
        const uint32_t seq = sn.seq.load(std::memory_order_acquire);
        if ((seq & 1) || GetTickCount64() - sn.made_ms > kStaleMs) {
            g_sib_skipped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        const uint32_t gen = sn.gen;
        Rec* loc = reinterpret_cast<Rec*>(buf);
        Rec* root = reinterpret_cast<Rec*>(buf + uintptr_t(slots) * 0x30);
        Rec* obj = reinterpret_cast<Rec*>(buf + (uintptr_t(slots) + 1) * 0x30);
        uint64_t wrote = 0;
        for (const SibEntry& e : pl.e) {
            const Rec& P = e.parent_slot < 0 ? *root : obj[e.parent_slot];
            Rec& L = loc[e.slot];
            Rec& O = obj[e.slot];
            const bool have = e.mode != 0 && sn.sgen[e.pslot] == gen;
            if (have && e.mode == 1) {
                Rec l = L;
                std::memcpy(l.q, sn.L[e.pslot].q, 16);
                for (int k = 0; k < 3; ++k) l.t[k] = sn.L[e.pslot].t[k];
                L = l;
                compose(P, l, O);
                ++wrote;
            } else if (have && e.mode == 2) {
                const Rec& so = sn.O[e.pslot];
                float pc[4] = {-P.q[0], -P.q[1], -P.q[2], P.q[3]};
                Rec o = O, l = L;
                std::memcpy(o.q, so.q, 16);
                for (int k = 0; k < 3; ++k) o.t[k] = so.t[k];
                q_mul(pc, o.q, l.q);
                q_norm(l.q);
                const float d[3] = {o.t[0] - P.t[0], o.t[1] - P.t[1], o.t[2] - P.t[2]};
                float r[3];
                q_rot(pc, d, r);
                for (int k = 0; k < 3; ++k) l.t[k] = P.s[k] != 0.0f ? r[k] / P.s[k] : r[k];
                L = l;
                O = o;
                ++wrote;
            } else {
                const Rec l = L;
                compose(P, l, O);
            }
        }
        if (sn.seq.load(std::memory_order_acquire) != seq) g_sib_torn.fetch_add(1, std::memory_order_relaxed);
        g_sib_calls.fetch_add(1, std::memory_order_relaxed);
        g_sib_bones.fetch_add(wrote, std::memory_order_relaxed);
        pl.applied.fetch_add(1, std::memory_order_relaxed);
    } __except (hook_filter(GetExceptionInformation())) {
        if (pl.linked) g_link_apply.store(false);  // 2026-12-09 garments: only the linked writes go off
        else g_h.off.store(true);
    }
}

inline SibPlan* plan_for(uintptr_t S) noexcept {
    for (auto& a : g_sib) {
        SibPlan* pl = a.load(std::memory_order_acquire);
        if (pl && pl->S == S) return pl;
    }
    return nullptr;
}
inline bool plan_allowed(const SibPlan& pl) noexcept {
    return pl.linked ? g_link_apply.load(std::memory_order_relaxed) : g_sib_on.load(std::memory_order_relaxed);
}
inline void sib_after(uintptr_t S) noexcept {
    if (SibPlan* pl = plan_for(S); pl && plan_allowed(*pl)) {
        if (pl->linked) pl->by_writer.fetch_add(1, std::memory_order_relaxed);
        sib_apply_seh(S, *pl);
    }
}
// 2026-12-09 garments: the player's post-writer pass also writes every linked skeleton (for buffers that are not
// posed by the writer, or are posed before the player's writer call in the frame)
inline void link_post_apply() noexcept {
    if (!g_link_apply.load(std::memory_order_relaxed) || !g_link_post.load(std::memory_order_relaxed)) return;
    for (auto& a : g_sib) {
        SibPlan* pl = a.load(std::memory_order_acquire);
        if (!pl || !pl->linked || pl->e.empty()) continue;
        pl->by_post.fetch_add(1, std::memory_order_relaxed);
        sib_apply_seh(pl->S, *pl);
    }
}

void take_front() {
    if (g_h.latest.load(std::memory_order_acquire) & 4)
        g_h.front = g_h.latest.exchange(g_h.front, std::memory_order_acq_rel) & 3;
}

inline uint32_t diag_cat(uint32_t slot) { return slot < g_d.ncat && g_d.cat[slot] < kCats ? g_d.cat[slot] : 4u; }

inline bool rec_differs(const Rec& a, const Rec& b) {
    for (int k = 0; k < 4; ++k)
        if (std::fabs(a.q[k] - b.q[k]) > 1e-4f) return true;
    for (int k = 0; k < 3; ++k)
        if (std::fabs(a.t[k] - b.t[k]) > 1e-4f) return true;
    return false;
}

// "Rewrite" check, second half: at the player's next writer call (before the original runs), compare S's current
// records with what we left after our write one frame earlier. Anything that changed was rewritten by someone else
// in between (a later job of the frame, a fixup, ragdoll sync...). Runs under `reading`.
void diag_compare(uintptr_t S) {
    if (g_d.rw.load(std::memory_order_acquire) != 2) return;
    uintptr_t buf = 0;
    uint32_t slots = 0;
    std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
    std::memcpy(&slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
    HookDiag& r = g_d.res;
    r.slots = slots;
    r.buf_moved = buf != g_d.snap_buf;
    r.ms_between = static_cast<uint32_t>(GetTickCount64() - g_d.snap_ms);
    for (auto& row : r.first_changed)
        for (int16_t& v : row) v = -1;
    if (slots != g_d.snap_slots || !range_ok(g_rc_diag, buf, (size_t(slots) * 2 + 1) * 0x30, false)) {
        g_d.rw.store(3, std::memory_order_release);
        return;
    }
    const Rec* loc = reinterpret_cast<const Rec*>(buf);
    const Rec* obj = reinterpret_cast<const Rec*>(buf + (uintptr_t(slots) + 1) * 0x30);
    const uint32_t n = std::min<uint32_t>(slots, kMaxBones);
    uint32_t seen[kCats] = {};
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t c = diag_cat(i);
        ++r.total[c];
        const bool dl = rec_differs(loc[i], g_d.snap_loc[i]);
        const bool dobj = rec_differs(obj[i], g_d.snap_obj[i]);
        r.changed_local[c] += dl ? 1u : 0u;
        r.changed_object[c] += dobj ? 1u : 0u;
        if (dobj) {
            const float* a = obj[i].t;
            const float* b = g_d.snap_obj[i].t;
            const float dt = std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) +
                                       (a[2] - b[2]) * (a[2] - b[2]));
            float dot = 0.0f;
            for (int k = 0; k < 4; ++k) dot += obj[i].q[k] * g_d.snap_obj[i].q[k];
            dot = std::min(1.0f, std::fabs(dot));
            const float deg = 2.0f * std::acos(dot) * 57.29578f;
            if (std::isfinite(dt)) r.max_obj_dt[c] = std::max(r.max_obj_dt[c], dt);
            if (std::isfinite(deg)) r.max_obj_deg[c] = std::max(r.max_obj_deg[c], deg);
        }
        if ((dl || dobj) && seen[c] < 6) r.first_changed[c][seen[c]++] = static_cast<int16_t>(i);
    }
    r.rewrite_done = true;
    g_d.rw.store(3, std::memory_order_release);
}

void diag_snapshot(uintptr_t S) {
    if (g_d.rw.load(std::memory_order_acquire) != 1) return;
    uintptr_t buf = 0;
    uint32_t slots = 0;
    std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
    std::memcpy(&slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
    if (slots == 0 || slots > kMaxBones || !range_ok(g_rc_diag, buf, (size_t(slots) * 2 + 1) * 0x30, false)) return;
    std::memcpy(g_d.snap_loc, reinterpret_cast<const void*>(buf), size_t(slots) * sizeof(Rec));
    std::memcpy(g_d.snap_obj, reinterpret_cast<const void*>(buf + (uintptr_t(slots) + 1) * 0x30),
                size_t(slots) * sizeof(Rec));
    g_d.snap_slots = slots;
    g_d.snap_buf = buf;
    g_d.snap_ms = GetTickCount64();
    g_d.rw.store(2, std::memory_order_release);
}

// Index table check (cached per table pointer / bone count, re-checked every 600 calls). The table holds 12 bytes
// per bone (u16 translation, rotation, scale offsets in floats; 0x7FFF mask), its byte size at table - 8
// (FUN_14516d840: bones = [table object + 0x18] / 12, entries at + 0x20). A bone is "private" when no other track
// read covers its rotation (4 floats) or translation (3 floats) and the two do not overlap: only those are written.
void refresh_table(uintptr_t idx, uint32_t total) {
    if (idx == g_h.tab_idx && total == g_h.tab_total && ++g_h.tab_age < 600) return;
    g_h.tab_idx = idx;
    g_h.tab_total = total;
    g_h.tab_age = 0;
    g_h.tab_ok = false;
    g_h.tab_floats = 0;
    HookDiag& r = g_d.res;
    r.tab_ok = false;
    r.tab_bones = total;
    if (total == 0 || total > kMaxBones || !region_ok(idx - 8, 8 + size_t(total) * 12, false)) {
        std::snprintf(g_h.inj_why, sizeof(g_h.inj_why), "index table %p unreadable for %u bones",
                      reinterpret_cast<void*>(idx), total);
        return;
    }
    uint32_t bytes = 0;
    std::memcpy(&bytes, reinterpret_cast<const void*>(idx - 8), 4);
    r.tab_bytes = bytes;
    if (bytes < total * 12u) {
        std::snprintf(g_h.inj_why, sizeof(g_h.inj_why), "index table size %u B < %u bones x 12", bytes, total);
        return;
    }
    std::memset(g_fcount, 0, sizeof(g_fcount));
    std::memset(g_fc_hi, 0, sizeof(g_fc_hi));
    uint32_t maxf = 0, high = 0, priv = 0;
    for (uint32_t b = 0; b < total; ++b) {
        uint16_t e[3];
        std::memcpy(e, reinterpret_cast<const void*>(idx + uintptr_t(b) * 12), 6);
        for (int k = 0; k < 3; ++k) {
            const uint32_t o = e[k] & 0x7FFFu;
            const bool hi = (e[k] & 0x8000u) != 0;
            high += hi ? 1u : 0u;
            for (uint32_t f = o; f < o + 4; ++f) {
                if (hi) {
                    if (g_fc_hi[f] < 255) ++g_fc_hi[f];
                } else if (g_fcount[f] < 255) {
                    ++g_fcount[f];
                }
            }
            if (!hi || g_bit15_mode.load(std::memory_order_relaxed) == 0) maxf = std::max(maxf, o + 4);
        }
    }
    // 0.8.0: per channel codes (see g_chan)
    const bool hi_frame = g_bit15_mode.load(std::memory_order_relaxed) == 0;
    uint32_t codes[2][kInjCats] = {};
    for (uint32_t b = 0; b < total; ++b) {
        uint16_t e[3];
        std::memcpy(e, reinterpret_cast<const void*>(idx + uintptr_t(b) * 12), 6);
        uint8_t c[2] = {0, 0};
        const uint32_t ot = e[0] & 0x7FFFu, orot = e[1] & 0x7FFFu;
        const uint32_t off[2] = {orot, ot}, nfl[2] = {4, 3};
        const bool hi[2] = {(e[1] & 0x8000u) != 0, (e[0] & 0x8000u) != 0};
        for (int ch = 0; ch < 2; ++ch) {
            if (hi[ch] && !hi_frame) c[ch] = kInjBit15;
            else if (off[ch] % 4 != 0) c[ch] = kInjMisaligned;
            else if (ot < orot + 4 && orot < ot + 3) c[ch] = kInjOverlap;
            else {
                for (uint32_t f = off[ch]; f < off[ch] + nfl[ch]; ++f) {
                    const uint32_t plain = g_fcount[f] - (hi[ch] ? 0u : 1u), his = g_fc_hi[f] - (hi[ch] ? 1u : 0u);
                    if (plain > 0) c[ch] = kInjShared;
                    else if (his > 0 && hi_frame && c[ch] == 0) c[ch] = kInjSharedBit15;
                }
            }
            ++codes[ch][c[ch]];
        }
        g_chan[b] = static_cast<uint8_t>(c[0] | (c[1] << 4));
    }
    std::memcpy(r.chan_codes, codes, sizeof(codes));
    for (uint32_t b = 0; b < total; ++b) {
        uint16_t e[3];
        std::memcpy(e, reinterpret_cast<const void*>(idx + uintptr_t(b) * 12), 6);
        const uint32_t ot = e[0] & 0x7FFFu, orot = e[1] & 0x7FFFu;
        bool ok = (ot % 4) == 0 && (orot % 4) == 0 && ot != orot;
        for (uint32_t f = orot; ok && f < orot + 4; ++f) ok = g_fcount[f] == 1;
        for (uint32_t f = ot; ok && f < ot + 3; ++f) ok = g_fcount[f] == 1;
        g_priv[b] = ok ? 1 : 0;
        priv += ok ? 1u : 0u;
    }
    r.frame_floats = maxf;
    r.private_bones = priv;
    r.high_bit = high;
    g_h.tab_floats = maxf;
    g_h.tab_ok = true;
    r.tab_ok = true;
}

// pose_mode=output: our posed bones' locals go into the anim output frame before the writer reads it. Only private
// tracks, only inside the span the table addresses, only over a value that already looks like a local (a unit
// quaternion, a finite translation under 50 m): never over the all-ones "bind" marker or anything else.
// limit_bytes (2026-12-09 cloth job, garments result 13): the frame's real size; 0 = unchecked (the writer's own src).
// With a limit, the whole injection is refused when the table addresses floats past the frame, and every track write
// is checked against it again (clipped counts the refused channels). Returns false when nothing was attempted.
bool inject(uintptr_t S, uintptr_t src, uintptr_t idx, const PoseFrame& f, uint32_t limit_bytes = 0,
            uint32_t* clipped = nullptr) {
    uint32_t total = 0;
    std::memcpy(&total, reinterpret_cast<const void*>(S + 0x1D4), 4);
    if (total != f.total) {
        g_h.inj_failed.fetch_add(1, std::memory_order_relaxed);
        std::snprintf(g_h.inj_why, sizeof(g_h.inj_why), "bone count %u != frame %u", total, f.total);
        return false;
    }
    if (!g_h.decode_ok) {
        g_h.inj_failed.fetch_add(1, std::memory_order_relaxed);
        std::snprintf(g_h.inj_why, sizeof(g_h.inj_why), "frame decode 0x04DA5A80 signature mismatch");
        return false;
    }
    refresh_table(idx, total);
    if (!g_h.tab_ok) {
        g_h.inj_failed.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (limit_bytes && size_t(g_h.tab_floats) * 4 > limit_bytes) return false;  // the table addresses past this frame
    if ((src & 15) != 0 || !range_ok(g_rc_src, src, size_t(g_h.tab_floats) * 4, true)) {
        g_h.inj_failed.fetch_add(1, std::memory_order_relaxed);
        std::snprintf(g_h.inj_why, sizeof(g_h.inj_why), "anim output %p (%u floats) not writable / not aligned",
                      reinterpret_cast<void*>(src), g_h.tab_floats);
        return false;
    }
    // 0.8.0: per channel (rotation, translation): a bone is written where its own channel has a private slot in this
    // frame; a bind marker / non-finite value in a private slot is overwritten (pose_inject_over_bind); refusals are
    // counted per category (InjCat) for the clothes diag.
    uint64_t wrote = 0, refused = 0, partial = 0;
    uint64_t cat[kInjCats] = {};
    const bool over_bind = g_over_bind.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < f.n; ++i) {
        const PoseEntry& e = f.e[i];
        g_inj_full[i] = 0;
        if (!e.inject) continue;
        if (e.bone < 0 || static_cast<uint32_t>(e.bone) >= total) {
            cat[kInjMisaligned] += 2;
            ++refused;
            continue;
        }
        uint16_t x[3];
        std::memcpy(x, reinterpret_cast<const void*>(idx + uintptr_t(e.bone) * 12), 6);
        const uint8_t code[2] = {static_cast<uint8_t>(g_chan[e.bone] & 15), static_cast<uint8_t>(g_chan[e.bone] >> 4)};
        int done = 0;
        const bool rot_in = !limit_bytes || (size_t(x[1] & 0x7FFFu) + 4) * 4 <= limit_bytes;
        const bool tr_in = !limit_bytes || (size_t(x[0] & 0x7FFFu) + 3) * 4 <= limit_bytes;
        if (clipped) *clipped += (code[0] == kInjOk && !rot_in ? 1u : 0u) + (code[1] == kInjOk && !tr_in ? 1u : 0u);
        if (code[0] != kInjOk || !rot_in) {
            ++cat[code[0] != kInjOk ? code[0] : kInjMisaligned];
        } else {
            float* tq = reinterpret_cast<float*>(src + uintptr_t(x[1] & 0x7FFFu) * 4);
            const float qq = tq[0] * tq[0] + tq[1] * tq[1] + tq[2] * tq[2] + tq[3] * tq[3];
            const bool bind = !std::isfinite(qq) || qq > 3.0f;
            if (bind && !over_bind) ++cat[kInjBind];
            else if (!bind && (qq < 0.8f || qq > 1.2f)) ++cat[kInjValue];
            else {
                if (bind) ++cat[kInjBind];  // counted, and written
                for (int k = 0; k < 4; ++k) tq[k] = e.lq[k];
                ++cat[kInjOk];
                ++done;
            }
        }
        if (code[1] != kInjOk || !tr_in) {
            ++cat[code[1] != kInjOk ? code[1] : kInjMisaligned];
        } else {
            float* tt = reinterpret_cast<float*>(src + uintptr_t(x[0] & 0x7FFFu) * 4);
            const float tl = tt[0] * tt[0] + tt[1] * tt[1] + tt[2] * tt[2];
            const bool bind = !std::isfinite(tl);
            if (bind && !over_bind) ++cat[kInjBind];
            else if (!bind && tl > 2500.0f) ++cat[kInjValue];
            else {
                if (bind) ++cat[kInjBind];
                for (int k = 0; k < 3; ++k) tt[k] = e.lt[k];
                ++cat[kInjOk];
                ++done;
            }
        }
        if (done == 2) ++wrote, g_inj_full[i] = 1;
        else if (done == 1) ++partial;
        else ++refused;
    }
    g_inj_valid = true;
    g_inj_made = f.made_ms;
    if (wrote || partial) g_h.injected.fetch_add(1, std::memory_order_relaxed);
    g_h.inj_bones.fetch_add(wrote, std::memory_order_relaxed);
    g_h.inj_partial.fetch_add(partial, std::memory_order_relaxed);
    g_h.inj_refused.fetch_add(refused, std::memory_order_relaxed);
    for (int k = 0; k < kInjCats; ++k)
        if (cat[k]) g_h.inj_cat[k].fetch_add(cat[k], std::memory_order_relaxed);
    return true;
}

// ---- 2026-12-09 anim-inject (skeleton.hpp AnimStamp / HookPlace, PORT.md section 45) ----
// Both use a sequence lock: one writer (stamp: the hook under `reading`; place: the tick), readers retry-free (a torn
// read is dropped: the stamp is read again next tick, the placement is skipped for this call).
struct StampShared {
    std::atomic<uint32_t> seq{0};
    AnimStamp v;
} g_stamp;
struct PlaceShared {
    std::atomic<uint32_t> seq{0};
    HookPlace v;
} g_place;
RangeCache g_rc_ent;

bool place_read(HookPlace& out) noexcept {
    const uint32_t a = g_place.seq.load(std::memory_order_acquire);
    if (a & 1u) return false;
    std::memcpy(&out, &g_place.v, sizeof(out));
    std::atomic_thread_fence(std::memory_order_acquire);
    return g_place.seq.load(std::memory_order_relaxed) == a;
}

// pre_writer, under `reading`, before anything else touches the frame: stamp and (optional) hook placement
void anim_place_stamp(uintptr_t S) {
    uintptr_t ent = 0;
    std::memcpy(&ent, reinterpret_cast<const void*>(S + 8), 8);
    if (!range_ok(g_rc_ent, ent, 0x40, true)) return;
    float m[16];
    std::memcpy(m, reinterpret_cast<const void*>(ent), sizeof(m));
    int16_t sec[2];
    std::memcpy(sec, reinterpret_cast<const uint8_t*>(m) + 0x3C, 4);
    const float before[3] = {m[12] + 32.0f * sec[0], m[13] + 32.0f * sec[1], m[14]};
    float after[3] = {before[0], before[1], before[2]};
    AnimStamp& st = g_stamp.v;
    HookPlace hp;
    bool wrote = false, skipped = false, idle = false;
    float moved = 0;
    const uint64_t tnow = qpc_now();
    if (place_read(hp) && hp.on) {
        if (hp.min_elapsed_qpc && tnow >= hp.pub_qpc && tnow - hp.pub_qpc < hp.min_elapsed_qpc) {
            idle = true;
        } else if (hp.ent != ent || !std::isfinite(before[0] + before[1] + before[2])) {
            skipped = true;
        } else {
            float p[3];
            for (int k = 0; k < 3; ++k) p[k] = hp.base[k] + hp.vel[k] * hp.lead_s;
            const float dx = p[0] - before[0], dy = p[1] - before[1], dz = p[2] - before[2];
            moved = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (!std::isfinite(moved) || moved > hp.max_m) {
                skipped = true;
            } else {
                // translation lanes only; the sector words (+0x3C) and every w lane stay as the game wrote them
                const float rem[3] = {p[0] - 32.0f * sec[0], p[1] - 32.0f * sec[1], p[2]};
                std::memcpy(reinterpret_cast<void*>(ent + 0x30), rem, 12);
                std::memcpy(after, p, sizeof(after));
                wrote = true;
            }
        }
    }
    g_stamp.seq.fetch_add(1, std::memory_order_acq_rel);  // odd: being written
    std::atomic_thread_fence(std::memory_order_release);
    ++st.calls;
    st.qpc = tnow;
    std::memcpy(st.before, before, sizeof(before));
    std::memcpy(st.after, after, sizeof(after));
    if (wrote) {
        ++st.hp_writes;
        st.hp_move_sum += moved;
        st.hp_move_max = std::max(st.hp_move_max, moved);
    }
    if (skipped) ++st.hp_skips;
    if (idle) ++st.hp_idle;
    g_stamp.seq.fetch_add(1, std::memory_order_release);
}

// Before the original writer, player's S only: the rewrite check's second half, the table check while a diag runs,
// and (pose_mode=output) the injection into the anim output.
void pre_writer(uintptr_t S, uintptr_t src, uintptr_t idx, uintptr_t ret) noexcept {
    __try {
        if (g_d.sib_on.load(std::memory_order_relaxed)) {
            ++g_d.res.player_calls;
            g_d.res.player_ret = ret;
            if (src != g_d.last_src) ++g_d.res.src_changes;
            g_d.last_src = src;
        }
        g_h.player_src.store(src, std::memory_order_relaxed);
        g_h.player_idx.store(idx, std::memory_order_relaxed);
        sim_note_writer();  // 2026-12-09 simulated layers: when the player's writer last ran (order vs the cloth job)
        cap_learn(src);  // 2026-12-09 capture hook: the player's director, from the capture record with this frame
        if (g_h.reading.exchange(1, std::memory_order_acquire)) {
            g_h.busy.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        anim_place_stamp(S);  // 2026-12-09 anim-inject: stamp + optional hook placement (before the frame is read)
        take_front();
        diag_compare(S);
        const bool out = g_h.output.load(std::memory_order_relaxed);
        if (!out && g_d.rw.load(std::memory_order_relaxed) != 0) {  // table facts for the diag in after_writer mode
            uint32_t total = 0;
            std::memcpy(&total, reinterpret_cast<const void*>(S + 0x1D4), 4);
            refresh_table(idx, total);
        }
        const PoseFrame& f = g_h.frames[g_h.front];
        g_inj_valid = false;
        if (f.skel == S && f.n != 0 && GetTickCount64() - f.made_ms <= kStaleMs) {
            if (g_ra.load(std::memory_order_relaxed)) {  // 0.8.0b: the game's anchor-relative garment transforms
                uint32_t total = 0;
                std::memcpy(&total, reinterpret_cast<const void*>(S + 0x1D4), 4);
                refresh_table(idx, total);
                reanchor_read(src, idx, total);
            } else {
                g_rel_ok = false;
            }
            if (out) inject(S, src, idx, f);
        }
        g_h.reading.store(0, std::memory_order_release);
    } __except (hook_filter(GetExceptionInformation())) {
        g_h.off.store(true);
        g_h.reading.store(0);
    }
}

void post_writer(uintptr_t S) noexcept {
    __try {
        if (g_h.reading.exchange(1, std::memory_order_acquire)) {  // another worker is applying: skip this call
            g_h.busy.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        take_front();
        const PoseFrame& f = g_h.frames[g_h.front];
        if (f.skel != S || f.n == 0) {
            g_h.empty.fetch_add(1, std::memory_order_relaxed);
        } else if (GetTickCount64() - f.made_ms > kStaleMs) {
            g_h.stale.fetch_add(1, std::memory_order_relaxed);
        } else if (apply_frame(S, f, g_inj_valid && g_inj_made == f.made_ms && g_h.output.load() ? g_inj_full : nullptr)) {
            g_h.applied.fetch_add(1, std::memory_order_relaxed);
            reanchor_apply(S);  // 0.8.0b
            if (g_sib_on.load(std::memory_order_relaxed) || g_link_on.load(std::memory_order_relaxed)) {
                snap_take(S, f);    // 0.8.0: for the sibling skeletons (2026-12-09: and the linked ones)
                link_post_apply();  // 2026-12-09 garments
            }
            if (g_frag_on.load(std::memory_order_relaxed) || g_clone_on.load(std::memory_order_relaxed))
                full_snap_take(S);  // 2026-12-09 frag sync; garments2: the render copy's source
            diag_snapshot(S);
            probe_apply_S(S);  // garments2 A/B probe (target S), after every snapshot of our pass
        }
        g_h.reading.store(0, std::memory_order_release);
    } __except (hook_filter(GetExceptionInformation())) {
        g_h.off.store(true);
        g_h.reading.store(0);
    }
}

// Sibling check: another skeleton posed from the player's anim output (or through the player's index table) is
// a second consumer of the same frame (a clothing / attachment skeleton), which the after-writer pass never sees.
void note_sibling(uintptr_t S, uintptr_t src, uintptr_t idx, uintptr_t ret) noexcept {
    __try {
        if (GetTickCount64() > g_d.sib_end) {
            g_d.sib_on.store(false);
            g_d.res.sib_done = true;
            return;
        }
        const bool same_src = src && src == g_h.player_src.load(std::memory_order_relaxed);
        const bool same_idx = idx && idx == g_h.player_idx.load(std::memory_order_relaxed);
        if (!same_src && !same_idx) return;
        if (g_d.sib_lock.exchange(1, std::memory_order_acquire)) return;
        HookDiag& r = g_d.res;
        uint32_t k = 0;
        while (k < r.nsib && (r.sib[k].skel != S || r.sib[k].ret != ret)) ++k;
        if (k == r.nsib) {
            if (r.nsib < 8) {
                ++r.nsib;
                r.sib[k] = HookDiag::Sib{};
                r.sib[k].skel = S;
                r.sib[k].ret = ret;
                if (S && region_ok(S + 0x1D4, 8, false)) {
                    std::memcpy(&r.sib[k].total, reinterpret_cast<const void*>(S + 0x1D4), 4);
                    std::memcpy(&r.sib[k].slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
                }
            } else {
                ++r.sib_overflow;
                k = 8;
            }
        }
        if (k < 8) {
            ++r.sib[k].calls;
            r.sib[k].same_src += same_src ? 1u : 0u;
            r.sib[k].same_idx += same_idx ? 1u : 0u;
        }
        g_d.sib_lock.store(0, std::memory_order_release);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_d.sib_on.store(false);
        g_d.sib_lock.store(0);
    }
}

void __fastcall writer_detour(uintptr_t S, void* src, void* idx) {
    // caller's return address as an image RVA (absolute when outside the image)
    uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (g_base && ret >= g_base && ret < g_base + kImageSize) ret -= g_base;
    // 0.8.0: the ~6000 other writer calls a second cost a thread-local count (flushed every 64), one compare against
    // the player's S, one against the player's anim output (sibling detection) and one mask test (sibling plans); no
    // shared atomic RMW per call (0.7.2 did a fetch_add on a shared counter for every call of every ped).
    static thread_local uint32_t tl_calls = 0;
    if ((++tl_calls & 63) == 0) g_h.calls.fetch_add(64, std::memory_order_relaxed);
    if (!S || S != g_h.skel.load(std::memory_order_relaxed)) {
        if (g_d.sib_on.load(std::memory_order_relaxed))
            note_sibling(S, reinterpret_cast<uintptr_t>(src), reinterpret_cast<uintptr_t>(idx), ret);
        const bool sib = S && (g_sib_mask.load(std::memory_order_relaxed) & sib_bit(S)) != 0;
        if (!sib && S && reinterpret_cast<uintptr_t>(src) == g_h.player_src.load(std::memory_order_relaxed) &&
            g_sib_on.load(std::memory_order_relaxed))
            sib_note(S);
        if (g_link_on.load(std::memory_order_relaxed)) {  // 2026-12-09 garments: a skeleton of the player's entity?
            if (const uint32_t lc = link_classify(S)) link_note(S, lc == 1 ? kLinkWriter : kLinkShared, ret);
        }
        const bool copy = clone_match(S);  // garments2: the player's render copy (0x035B6940)?
        if ((tl_calls & 255) == 1) {  // every 256th call of a thread is timed: the per-writer baseline
            const uint64_t a = qpc_now();
            g_h.tramp(S, src, idx);
            g_h.t_other.fetch_add(qpc_now() - a, std::memory_order_relaxed);
            g_h.n_other.fetch_add(1, std::memory_order_relaxed);
        } else {
            g_h.tramp(S, src, idx);
        }
        if (copy) clone_after(S);
        if (sib && !g_h.off.load(std::memory_order_relaxed) &&
            (g_sib_on.load(std::memory_order_relaxed) || g_link_apply.load(std::memory_order_relaxed))) {
            const uint64_t a = qpc_now();
            sib_after(S);
            g_h.t_sib.fetch_add(qpc_now() - a, std::memory_order_relaxed);
        }
        return;
    }
    g_h.matches.fetch_add(1, std::memory_order_relaxed);
    if (g_h.pass.load(std::memory_order_relaxed)) {  // 0.8.0 A/B: pass-through (only the original runs)
        const uint64_t a = qpc_now();
        g_h.tramp(S, src, idx);
        g_h.t_orig.fetch_add(qpc_now() - a, std::memory_order_relaxed);
        g_h.n_timed.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const bool on = !g_h.off.load(std::memory_order_relaxed);
    const uint64_t t0 = qpc_now();
    if (on) pre_writer(S, reinterpret_cast<uintptr_t>(src), reinterpret_cast<uintptr_t>(idx), ret);
    const uint64_t t1 = qpc_now();
    g_h.tramp(S, src, idx);
    const uint64_t t2 = qpc_now();
    if (on && !g_h.off.load(std::memory_order_relaxed)) post_writer(S);
    const uint64_t t3 = qpc_now();
    g_h.t_pre.fetch_add(t1 - t0, std::memory_order_relaxed);
    g_h.t_orig.fetch_add(t2 - t1, std::memory_order_relaxed);
    g_h.t_post.fetch_add(t3 - t2, std::memory_order_relaxed);
    atomic_max(g_h.t_max, (t1 - t0) + (t3 - t2));
    g_h.n_timed.fetch_add(1, std::memory_order_relaxed);
    g_h.l_sum.fetch_add((t1 - t0) + (t3 - t2), std::memory_order_relaxed);  // lean summary (own counters)
    atomic_max(g_h.l_max, (t1 - t0) + (t3 - t2));
    g_h.l_n.fetch_add(1, std::memory_order_relaxed);
}

// ---- 2026-12-09 garments: the render palette builder 0x04E332B0 (pass-through detour + linked-skeleton write) ----
// [ghidra] 0x00079D80 (called per render entity by 0x01648F60, 0x04EEABD0, 0x04F13A50, 0x053E2300) builds an entity's
// skinning matrix set: S = entity->vt[0xA8]() (or the fragment cache's second skeleton cache+0x110 for the set at
// render object +0x1D8), then 0x04E332B0(S, out, ...) -> 0x04E333F0 reads S's CURRENT pose buffer (object records;
// bones past part 0 relative to a reference bone S+0x198 with their part's inverse binds; bones flagged in the bitset
// after the parent table collapse to their nearest unflagged ancestor) into 3x4 matrices. This is the last CPU read of
// a skeleton before skinning. The detour only counts / compares, and (link apply) writes our pose into a LINKED
// skeleton right before its palette is built. Args: rcx S, rdx out, r8d, r9 remap, then u16, u8, u8 on the stack.
using PalFn = void(__fastcall*)(uintptr_t, void*, uint32_t, void*, uint32_t, uint32_t, uint32_t);
constexpr uintptr_t kPalRva = 0x04E332B0;
// 41 57 41 56 41 55 41 54 56 57 55 53 48 83 EC 58 | 0F B7 AC 24 C0 00 00 00 (movzx ebp, word [rsp+0xC0]) |
// 44 89 C7 | 44 8B 81 D4 01 00 00 (mov r8d, [rcx+0x1D4]) | 44 0F B6 A4 24 C8 00 00 00: no RIP operand, no gs:[0x58]
constexpr uint8_t kPalSig[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83,
                               0xEC, 0x58, 0x0F, 0xB7, 0xAC, 0x24, 0xC0, 0x00, 0x00, 0x00, 0x44, 0x89, 0xC7, 0x44,
                               0x8B, 0x81, 0xD4, 0x01, 0x00, 0x00, 0x44, 0x0F, 0xB6, 0xA4, 0x24, 0xC8, 0x00, 0x00, 0x00};
constexpr int kMaxWatch = 8;
#pragma warning(push)
#pragma warning(disable : 4324)  // cache-line padding is the point (alignas below)
struct PalHook {
    bool installed = false;
    uintptr_t target = 0;
    uint8_t* stub = nullptr;
    uint64_t orig8 = 0;
    PalFn tramp = nullptr;
    std::atomic<bool> off{false};
    alignas(64) std::atomic<uint64_t> calls{0};
    alignas(64) std::atomic<uint64_t> player{0}, linked{0}, shared{0}, applied{0}, checked{0}, held{0};
    std::atomic<uint64_t> max_um{0};  // largest watched-bone distance S vs our snapshot at a player palette build (um)
    std::atomic<int16_t> watch[kMaxWatch];
    std::atomic<uint32_t> nwatch{0};
    std::atomic<int> check_lock{0};
    char fault[200] = {};
} g_pal;
#pragma warning(pop)

int pal_filter(EXCEPTION_POINTERS* ep) noexcept {
    const uintptr_t at = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    std::snprintf(g_pal.fault, sizeof(g_pal.fault), "exception 0x%08lX at %s+0x%llX", ep->ExceptionRecord->ExceptionCode,
                  g_base && at >= g_base && at < g_base + kImageSize ? "image" : "abs",
                  static_cast<unsigned long long>(g_base && at >= g_base && at < g_base + kImageSize ? at - g_base : at));
    return EXCEPTION_EXECUTE_HANDLER;
}

// player's palette build: do S's watched records hold our latest post-writer snapshot?
void pal_check_player(uintptr_t S) noexcept {
    if (g_pal.check_lock.exchange(1, std::memory_order_acquire)) return;
    __try {
        const int w = g_snap_latest.load(std::memory_order_acquire);
        uintptr_t buf = 0;
        uint32_t slots = 0;
        std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
        std::memcpy(&slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
        const uint32_t nw = std::min<uint32_t>(g_pal.nwatch.load(std::memory_order_relaxed), kMaxWatch);
        if (w >= 0 && buf >= 0x10000 && nw) {
            const Snap& sn = g_snap[w];
            const uint32_t seq = sn.seq.load(std::memory_order_acquire);
            if (!(seq & 1)) {
                const Rec* obj = reinterpret_cast<const Rec*>(buf + (uintptr_t(slots) + 1) * 0x30);
                float worst = 0;
                bool any = false;
                for (uint32_t k = 0; k < nw; ++k) {
                    const int sl = g_pal.watch[k].load(std::memory_order_relaxed);
                    if (sl < 0 || static_cast<uint32_t>(sl) >= slots || sn.sgen[sl] != sn.gen) continue;
                    const float dx = obj[sl].t[0] - sn.O[sl].t[0], dy = obj[sl].t[1] - sn.O[sl].t[1],
                                dz = obj[sl].t[2] - sn.O[sl].t[2];
                    worst = std::max(worst, std::sqrt(dx * dx + dy * dy + dz * dz));
                    any = true;
                }
                if (any && sn.seq.load(std::memory_order_acquire) == seq && std::isfinite(worst)) {
                    g_pal.checked.fetch_add(1, std::memory_order_relaxed);
                    if (worst < 0.001f) g_pal.held.fetch_add(1, std::memory_order_relaxed);
                    atomic_max(g_pal.max_um, static_cast<uint64_t>(worst * 1e6f));
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_pal.check_lock.store(0, std::memory_order_release);
}

// 2026-12-09 garments (ini garm_pal_reapply, default 0): right before the player's palette is built, copy our latest
// post-writer snapshot (locals + objects of every record our frame wrote) back into S: the last CPU write that lands
// before skinning, in case anything between the writer and the render reads (IK / physics / fragment sync) rewrote S.
std::atomic<bool> g_pal_reapply{false};
std::atomic<uint64_t> g_pal_reapplied{0};
void pal_reapply_player(uintptr_t S) noexcept {
    if (g_pal.check_lock.exchange(1, std::memory_order_acquire)) return;
    __try {
        const int w = g_snap_latest.load(std::memory_order_acquire);
        uintptr_t buf = 0;
        uint32_t slots = 0;
        std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
        std::memcpy(&slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
        if (w >= 0 && buf >= 0x10000 && slots && slots <= kMaxBones) {
            const Snap& sn = g_snap[w];
            const uint32_t seq = sn.seq.load(std::memory_order_acquire);
            if (!(seq & 1) && GetTickCount64() - sn.made_ms <= kStaleMs) {
                Rec* loc = reinterpret_cast<Rec*>(buf);
                Rec* obj = reinterpret_cast<Rec*>(buf + (uintptr_t(slots) + 1) * 0x30);
                for (uint32_t sl = 0; sl < slots; ++sl) {
                    if (sn.sgen[sl] != sn.gen) continue;
                    loc[sl] = sn.L[sl];
                    obj[sl] = sn.O[sl];
                }
                g_pal_reapplied.fetch_add(1, std::memory_order_relaxed);
            }
        }
    } __except (pal_filter(GetExceptionInformation())) {
        g_pal_reapply.store(false);
    }
    g_pal.check_lock.store(0, std::memory_order_release);
}

void pal_linked_apply(uintptr_t S) noexcept {
    SibPlan* pl = plan_for(S);
    if (!pl || !pl->linked || !g_link_apply.load(std::memory_order_relaxed)) return;
    pl->by_palette.fetch_add(1, std::memory_order_relaxed);
    sib_apply_seh(S, *pl);
    g_pal.applied.fetch_add(1, std::memory_order_relaxed);
}

void __fastcall pal_detour(uintptr_t S, void* out, uint32_t a3, void* remap, uint32_t a5, uint32_t a6, uint32_t a7) {
    static thread_local uint32_t tl = 0;
    if ((++tl & 63) == 0) g_pal.calls.fetch_add(64, std::memory_order_relaxed);
    if (S && !g_pal.off.load(std::memory_order_relaxed) && g_link_on.load(std::memory_order_relaxed)) {
        if (S == g_h.skel.load(std::memory_order_relaxed)) {
            g_pal.player.fetch_add(1, std::memory_order_relaxed);
            pal_check_player(S);  // before the re-apply: did S still hold our pose at render time?
            if (g_pal_reapply.load(std::memory_order_relaxed)) pal_reapply_player(S);
        } else if (const uint32_t lc = link_classify(S)) {
            uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
            if (g_base && ret >= g_base && ret < g_base + kImageSize) ret -= g_base;
            link_note(S, lc == 1 ? kLinkPalette : kLinkShared, ret);
            if (lc == 1) {
                g_pal.linked.fetch_add(1, std::memory_order_relaxed);
                pal_linked_apply(S);
            } else {
                g_pal.shared.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    g_pal.tramp(S, out, a3, remap, a5, a6, a7);
}

uint8_t* alloc_near(uintptr_t target) {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const uintptr_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
    const uintptr_t lo = target > 0x7FF00000 ? target - 0x7FF00000 : 0x10000;
    const uintptr_t hi = target + 0x7FF00000;
    MEMORY_BASIC_INFORMATION mi{};
    for (uintptr_t a = (target & ~(gran - 1)); a > lo; a -= gran) {  // downwards first (below the image)
        if (!VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof(mi))) break;
        if (mi.State == MEM_FREE) {
            if (void* p = VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_RESERVE | MEM_COMMIT,
                                       PAGE_EXECUTE_READWRITE))
                return static_cast<uint8_t*>(p);
        } else if (mi.AllocationBase) {
            const uintptr_t ab = reinterpret_cast<uintptr_t>(mi.AllocationBase) & ~(gran - 1);
            if (ab < a) a = ab + gran;  // skip the rest of this allocation
        }
    }
    for (uintptr_t a = (target & ~(gran - 1)) + gran; a < hi; a += gran) {
        if (!VirtualQuery(reinterpret_cast<void*>(a), &mi, sizeof(mi))) break;
        if (mi.State == MEM_FREE) {
            if (void* p = VirtualAlloc(reinterpret_cast<void*>(a), 0x1000, MEM_RESERVE | MEM_COMMIT,
                                       PAGE_EXECUTE_READWRITE))
                return static_cast<uint8_t*>(p);
        }
    }
    return nullptr;
}

bool store8(uintptr_t at, uint64_t v) noexcept {
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), 8, PAGE_EXECUTE_READWRITE, &old)) return false;
    bool ok = true;
    __try {
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(at), static_cast<LONG64>(v));
    } __except (filter(GetExceptionInformation())) {
        ok = false;
    }
    DWORD tmp = 0;
    VirtualProtect(reinterpret_cast<void*>(at), 8, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), 8);
    return ok;
}

void put_abs_jmp(uint8_t* at, uintptr_t to) {  // FF 25 00000000 <abs64>
    at[0] = 0xFF;
    at[1] = 0x25;
    std::memset(at + 2, 0, 4);
    std::memcpy(at + 6, &to, 8);
}
}  // namespace

bool hook_install(std::string& msg) {
    if (g_h.installed) return msg = "already installed", true;
    std::string why;
    if (!ready(why)) return msg = why, false;
    const uintptr_t t = g_base + kWriterRva;
    if (!same_bytes(t, kWriterSig, sizeof(kWriterSig)))
        return msg = "signature mismatch at the pose writer 0x04DA5740 (other build, or patched)", false;
    if (!same_bytes(g_base + kJobCallRva, kJobCallSig, sizeof(kJobCallSig)))
        return msg = "signature mismatch at the anim job's call 0x048AB436", false;
    if (t & 7) return msg = "pose writer entry not 8-aligned", false;
    g_h.decode_ok = same_bytes(g_base + kFrameDecodeRva, kFrameDecodeSig, sizeof(kFrameDecodeSig));
    uint8_t* stub = g_h.stub ? g_h.stub : alloc_near(t);
    if (!stub) return msg = "no free page within 2 GB of the image for the stub", false;
    g_h.stub = stub;
    // stub+0x00: jmp [abs] -> writer_detour; stub+0x20: trampoline = original 8 bytes, jmp [abs] -> entry+8
    put_abs_jmp(stub, reinterpret_cast<uintptr_t>(&writer_detour));
    std::memcpy(stub + 0x20, kWriterSig, 8);
    put_abs_jmp(stub + 0x28, t + 8);
    FlushInstructionCache(GetCurrentProcess(), stub, 0x40);
    g_h.tramp = reinterpret_cast<WriterFn>(stub + 0x20);
    std::memcpy(&g_h.orig8, kWriterSig, 8);
    const int64_t rel = static_cast<int64_t>(reinterpret_cast<uintptr_t>(stub)) - static_cast<int64_t>(t + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) return msg = "stub out of rel32 range", false;
    uint8_t patch[8] = {0xE9, 0, 0, 0, 0, 0xCC, 0xCC, 0xCC};
    const int32_t r32 = static_cast<int32_t>(rel);
    std::memcpy(patch + 1, &r32, 4);
    uint64_t v = 0;
    std::memcpy(&v, patch, 8);
    g_h.target = t;
    if (!store8(t, v)) {
        switch_off("pose hook patch faulted");
        return msg = "patch write failed: " + g_status.why, false;
    }
    uint8_t now[8] = {};
    read_bytes(t, now, 8);
    char b[300];
    std::snprintf(b, sizeof(b),
                  "detour at image+0x%08llX: %02X %02X %02X %02X %02X %02X %02X %02X -> %02X %02X %02X %02X %02X %02X "
                  "%02X %02X (jmp stub %p, trampoline %p -> image+0x%08llX); job call image+0x%08llX checked",
                  static_cast<unsigned long long>(kWriterRva), kWriterSig[0], kWriterSig[1], kWriterSig[2],
                  kWriterSig[3], kWriterSig[4], kWriterSig[5], kWriterSig[6], kWriterSig[7], now[0], now[1], now[2],
                  now[3], now[4], now[5], now[6], now[7], static_cast<void*>(stub), static_cast<void*>(stub + 0x20),
                  static_cast<unsigned long long>(kWriterRva + 8), static_cast<unsigned long long>(kJobCallRva));
    msg = b;
    msg += g_h.decode_ok ? "; frame decode 0x04DA5A80 checked (pose_mode=output possible)"
                         : "; frame decode 0x04DA5A80 MISMATCH (pose_mode=output disabled)";
    g_h.installed = std::memcmp(now, patch, 8) == 0;
    if (!g_h.installed) msg += " READBACK MISMATCH";
    return g_h.installed;
}

void hook_uninstall() {
    if (!g_h.installed) return;
    g_h.skel.store(0);
    store8(g_h.target, g_h.orig8);
    g_h.installed = false;  // the stub stays allocated: a worker may still be inside the trampoline
}

bool hook_installed() { return g_h.installed; }
void hook_set_target(uintptr_t skel) { g_h.skel.store(skel); }
uintptr_t hook_target() { return g_h.skel.load(); }

PoseFrame& hook_back_frame() { return g_h.frames[g_h.back]; }

void hook_publish() {
    g_h.frames[g_h.back].made_ms = GetTickCount64();
    g_h.back = g_h.latest.exchange(g_h.back | 4, std::memory_order_acq_rel) & 3;
}

void hook_clear() {
    PoseFrame& f = hook_back_frame();
    f.skel = 0;
    f.n = 0;
    hook_publish();
}

// ---- 2026-12-09 anim-inject (skeleton.hpp) ----
bool anim_stamp(AnimStamp& out) {
    const uint32_t a = g_stamp.seq.load(std::memory_order_acquire);
    if (a & 1u) return false;
    std::memcpy(&out, &g_stamp.v, sizeof(out));
    std::atomic_thread_fence(std::memory_order_acquire);
    return g_stamp.seq.load(std::memory_order_relaxed) == a && out.calls != 0;
}

void hook_place_set(const HookPlace& hp) {
    g_place.seq.fetch_add(1, std::memory_order_acq_rel);
    std::atomic_thread_fence(std::memory_order_release);
    std::memcpy(&g_place.v, &hp, sizeof(hp));
    g_place.seq.fetch_add(1, std::memory_order_release);
}

bool read_entity_at(uintptr_t ent, Entity& e) {
    Pose p;
    p.ent = ent;
    return ent >= 0x10000 && read_entity(p, e);
}

bool write_entity_at(uintptr_t ent, const float (*rows)[3], const float t_world[3], float max_move_m, std::string& why) {
    if (g_status.off) return why = "skeleton access is off", false;
    if (ent < 0x10000 || !region_ok(ent, 0x40, true)) return why = "entity matrix not writable", false;
    float m[16];
    if (!copy_guarded(m, reinterpret_cast<const void*>(ent), sizeof(m))) return why = "entity matrix unreadable", false;
    int16_t sec[2];
    std::memcpy(sec, reinterpret_cast<const uint8_t*>(m) + 0x3C, 4);
    const float cur[3] = {m[12] + 32.0f * sec[0], m[13] + 32.0f * sec[1], m[14]};
    const float rem[3] = {t_world[0] - 32.0f * sec[0], t_world[1] - 32.0f * sec[1], t_world[2]};
    const float dx = t_world[0] - cur[0], dy = t_world[1] - cur[1], dz = t_world[2] - cur[2];
    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
    char b[160];
    if (!std::isfinite(d) || d > max_move_m) {
        std::snprintf(b, sizeof(b), "move %.2f m > %.2f m", d, max_move_m);
        return why = b, false;
    }
    if (std::fabs(rem[0]) > 96.0f || std::fabs(rem[1]) > 96.0f) {
        std::snprintf(b, sizeof(b), "remainder (%.1f, %.1f) too far from sector (%d, %d)", rem[0], rem[1], sec[0], sec[1]);
        return why = b, false;
    }
    float out[16];
    std::memcpy(out, m, sizeof(out));
    if (rows)
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) out[r * 4 + c] = rows[r][c];
    std::memcpy(out + 12, rem, 12);
    // row by row, 12 bytes each: the w lanes (scale, sector) are never written
    for (int r = 0; r < 4; ++r) {
        if (r < 3 && !rows) continue;
        if (!store_guarded(reinterpret_cast<void*>(ent + uintptr_t(r) * 16), out + r * 4, 12))
            return why = "entity matrix write faulted", false;
    }
    return true;
}

bool dof_coverage(DofCoverage& out) {
    out = DofCoverage{};
    const uint32_t total = g_h.tab_total;
    if (!g_h.tab_ok || total == 0 || total > kMaxBones) return false;
    out.bones = total;
    for (uint32_t b = 0; b < total; ++b) {
        const uint8_t c = g_chan[b];
        ++out.rot[std::min<uint32_t>(c & 15u, kInjCats - 1)];
        ++out.trans[std::min<uint32_t>(c >> 4, kInjCats - 1)];
    }
    out.ok = true;
    return true;
}

void hook_stats(HookStats& s) {
    s.calls = g_h.calls.load();
    s.matches = g_h.matches.load();
    s.applied = g_h.applied.load();
    s.moves = g_h.moves.load();
    s.stale = g_h.stale.load();
    s.empty = g_h.empty.load();
    s.mismatch = g_h.mismatch.load();
    s.busy = g_h.busy.load();
    s.off = g_h.off.load();
    s.installed = g_h.installed;
    std::memcpy(s.last_q, g_h.last_q, 16);
    s.fault = g_h.fault;
    s.injected = g_h.injected.load();
    s.inj_bones = g_h.inj_bones.load();
    s.inj_refused = g_h.inj_refused.load();
    s.inj_partial = g_h.inj_partial.load();
    s.post_done = g_h.post_done.load();
    s.post_skipped = g_h.post_skipped.load();
    s.reanchored = g_h.reanchored.load();
    for (int k = 0; k < kInjCats; ++k) s.inj_cat[k] = g_h.inj_cat[k].load();
    for (auto& a : g_sib)
        if (a.load()) ++s.sib_plans;
    s.sib_calls = g_sib_calls.load();
    s.sib_bones = g_sib_bones.load();
    s.sib_skipped = g_sib_skipped.load();
    s.sib_torn = g_sib_torn.load();
    s.inj_failed = g_h.inj_failed.load();
    s.inj_why = g_h.inj_why;
}


// ---- 0.8.0 injection categories / sibling plans (tick side) ----
const char* inj_cat_name(int c) {
    static const char* const n[kInjCats] = {"written",           "misaligned / out of range", "shared (plain track)",
                                            "shared (bit-15 only)", "own offset bit 15",      "rot/trans overlap",
                                            "bind marker",       "implausible value"};
    return c >= 0 && c < kInjCats ? n[c] : "?";
}

void inj_config(int bit15_mode, bool over_bind) {
    (void)bit15_mode;  // 0.8.0b: bit 15 = "no track in this frame" (offset -> the shared sentinel): never written
    g_bit15_mode.store(1);
    g_over_bind.store(over_bind);
    g_h.tab_idx = 0;  // re-check the table with the new mode (hook side re-reads on the next call)
}

void sib_set_enabled(bool on) { g_sib_on.store(on); }

void reanchor_set(ReanchorPlan* plan) {
    static std::vector<ReanchorPlan*> old;  // the hook may still read a replaced plan: kept until unload
    ReanchorPlan* prev = g_ra.exchange(plan);
    if (prev) old.push_back(prev);
}

uint32_t inj_codes(const PoseFrame& f, InjCode* out, uint32_t max) {
    if (!g_h.tab_ok || g_h.tab_total != f.total) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < f.n && n < max; ++i) {
        const PoseEntry& e = f.e[i];
        if (!e.inject || e.bone < 0 || static_cast<uint32_t>(e.bone) >= f.total) continue;
        const uint8_t c = g_chan[e.bone];
        if (c == 0) continue;
        out[n++] = InjCode{e.bone, static_cast<uint8_t>(c & 15), static_cast<uint8_t>(c >> 4)};
    }
    return n;
}

namespace {
// player's bones by id16 (shared by the sibling and the linked plans; re-read when S changes)
uintptr_t g_pb_skel = 0;
uint32_t g_pb_total = 0;
std::vector<Bone> g_pb;
std::vector<int> g_by16;
bool player_bones(const Pose& player, std::vector<std::string>& log) {
    if (g_pb_skel == player.skel && g_pb_total == player.total && !g_pb.empty()) return true;
    std::string why;
    g_pb.clear();
    if (!read_bones(player, g_pb, why)) {
        log.emplace_back("plans: player's bones unreadable: " + why);
        g_pb_skel = 0;
        return false;
    }
    g_pb_skel = player.skel;
    g_pb_total = player.total;
    g_by16.assign(65536, -1);
    for (const Bone& b : g_pb)
        if (b.slot >= 0 && b.id16) g_by16[b.id16] = b.index;
    return true;
}
void sib_rebuild_mask() {
    uint64_t m = 0;
    for (auto& a : g_sib)
        if (SibPlan* pl = a.load()) m |= sib_bit(pl->S);
    g_sib_mask.store(m);
}
}  // namespace

void make_plan(const Pose& player, uintptr_t S, bool linked, std::vector<std::string>& log);

void sib_tick(const Pose& player, std::vector<std::string>& log) {
    const uint64_t now = GetTickCount64();
    // drop plans not posed for 3 s (clothes changed / despawned)
    bool changed = false;
    for (auto& a : g_sib) {
        SibPlan* pl = a.load();
        if (!pl) continue;
        const uint64_t seen = pl->seen_ms.load();
        if (seen && now - seen > 3000) {
            a.store(nullptr);
            g_sib_old.push_back(pl);  // the hook may still hold it: never freed while the plugin is loaded
            changed = true;
            char b[160];
            std::snprintf(b, sizeof(b), "sibling %p dropped (not posed for 3 s; applied %llu times)",
                          reinterpret_cast<void*>(pl->S), static_cast<unsigned long long>(pl->applied.load()));
            log.emplace_back(b);
        }
    }
    if (changed) sib_rebuild_mask();
    if (!g_sib_on.load() || !player.skel) return;
    if (!player_bones(player, log)) return;
    // 0.8.0b: candidates are judged over a 2 s window against the player's writer calls
    static uint64_t win_start = 0, win_matches = 0;
    static uint32_t reject_logs = 0;
    if (!win_start) {
        win_start = now;
        win_matches = g_h.matches.load();
        return;
    }
    if (now - win_start < 2000) return;
    const uint64_t mt = g_h.matches.load(), pcalls = mt - win_matches;
    win_start = now;
    win_matches = mt;
    uintptr_t S = 0;
    for (int i = 0; i < kMaxCands; ++i) {
        const uintptr_t c = g_cand[i].exchange(0);
        const uint32_t hits = g_cand_hits[i].exchange(0);
        if (!c || c == player.skel) continue;
        if (pcalls >= 20 && hits * 5ull >= pcalls * 4ull && !S) {
            S = c;
            continue;
        }
        if (reject_logs < 20) {
            ++reject_logs;
            char rb[160];
            std::snprintf(rb, sizeof(rb), "sibling candidate %p rejected: posed from the player's frame on %u of %llu "
                          "player calls (needs >= 80 %%)", reinterpret_cast<void*>(c), hits,
                          static_cast<unsigned long long>(pcalls));
            log.emplace_back(rb);
        }
    }
    if (!S) return;
    make_plan(player, S, false, log);
}

// 2026-12-09 garments: plan for skeleton S (bones mapped to the player's by id16), registered for the hooks.
void make_plan(const Pose& player, uintptr_t S, bool linked, std::vector<std::string>& log) {
    const uint64_t now = GetTickCount64();
    const std::vector<Bone>& pb = g_pb;
    const std::vector<int>& by16 = g_by16;
    for (auto& a : g_sib)
        if (SibPlan* pl = a.load(); pl && pl->S == S) return;
    int free_slot = -1;
    for (int i = 0; i < kMaxSibs; ++i)
        if (!g_sib[i].load()) {
            free_slot = i;
            break;
        }
    if (free_slot < 0) return;
    Pose q{};
    q.base = player.base;
    q.skel = S;
    std::string why;
    std::vector<Bone> sb;
    auto* pl = new SibPlan();
    pl->S = S;
    pl->linked = linked;
    pl->seen_ms.store(now);
    char b[320];
    if (!parse_skel(q, why) || !read_bones(q, sb, why)) {
        std::snprintf(b, sizeof(b), "%s %p: not usable (%s): kept as an empty plan", linked ? "linked" : "sibling",
                      reinterpret_cast<void*>(S), why.c_str());
        log.emplace_back(b);
    } else {
        pl->part0 = q.part[0];
        pl->slots = q.slots;
        pl->total = q.total;
        // roots agree (same model space) -> object copies allowed for bones whose parents differ
        Rec pr{}, sr{};
        const bool roots = read_rec(player.root_at(), pr) && read_rec(q.root_at(), sr) &&
                           std::fabs(pr.q[0] - sr.q[0]) + std::fabs(pr.q[1] - sr.q[1]) + std::fabs(pr.q[2] - sr.q[2]) +
                                   std::fabs(pr.q[3] - sr.q[3]) < 1e-3f &&
                           std::fabs(pr.t[0] - sr.t[0]) + std::fabs(pr.t[1] - sr.t[1]) + std::fabs(pr.t[2] - sr.t[2]) <
                               0.01f;
        const int nb = static_cast<int>(sb.size());
        std::vector<int> map(nb, -1), depth(nb, 0), pslot_of(nb, -1);
        uint32_t by_id = 0;
        for (int i = 0; i < nb; ++i) {
            const Bone& x = sb[i];
            if (x.slot < 0 || !x.id16) continue;
            const int m = by16[x.id16];
            if (m >= 0 && m < static_cast<int>(pb.size())) map[i] = m, ++by_id;
        }
        auto anim_parent_slot = [&](int i) {
            int p = sb[i].parent;
            for (int guard = 0; p >= 0 && p < nb && guard < 64; ++guard) {
                if (sb[p].slot >= 0) return static_cast<int>(sb[p].slot);
                p = sb[p].parent;
            }
            return -1;
        };
        for (int i = 0; i < nb; ++i) {
            int d = 0;
            for (int p = sb[i].parent; p >= 0 && p < nb && d < 256; p = sb[p].parent) ++d;
            depth[i] = d;
        }
        std::vector<int> order(nb);
        for (int i = 0; i < nb; ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](int a, int c) { return depth[a] < depth[c]; });
        std::vector<uint8_t> in(nb, 0);
        for (int i : order) {
            const Bone& x = sb[i];
            if (x.slot < 0 || static_cast<uint32_t>(x.slot) >= q.slots) continue;
            SibEntry e{x.slot, static_cast<int16_t>(anim_parent_slot(i)), -1, 0};
            const int m = map[i];
            bool include = false;
            if (m >= 0 && pb[m].slot >= 0) {
                const int sp = x.parent, pp = pb[m].parent;
                const bool consistent = (sp < 0 && pp < 0) || (sp >= 0 && sp < nb && map[sp] == pp);
                if (consistent) e.mode = 1, ++pl->n_local, include = true;
                else if (roots) e.mode = 2, ++pl->n_object, include = true;
                e.pslot = pb[m].slot;
            }
            if (!include && x.parent >= 0 && x.parent < nb && in[x.parent]) {
                e.mode = 0;
                e.pslot = -1;
                ++pl->n_follow;
                include = true;
            }
            if (!include) continue;
            if (e.mode == 0) e.pslot = 0;
            in[i] = 1;
            pl->e.push_back(e);
        }
        if (pl->n_local + pl->n_object == 0) pl->e.clear();
        std::snprintf(b, sizeof(b),
                      "%s %p: %u bones / %u slots, %u mapped by id16: copy local %u, copy object %u, follow %u "
                      "(roots %s)%s",
                      linked ? "linked" : "sibling", reinterpret_cast<void*>(S), q.total, q.slots, by_id, pl->n_local,
                      pl->n_object, pl->n_follow, roots ? "agree" : "differ: no object copies",
                      pl->e.empty() ? ": nothing to pose" : "");
        log.emplace_back(b);
    }
    g_sib[free_slot].store(pl);
    g_sib_mask.fetch_or(sib_bit(S));
}

uint32_t sib_list(SibInfo* out, uint32_t max) {
    uint32_t n = 0;
    for (auto& a : g_sib) {
        SibPlan* pl = a.load();
        if (!pl || n >= max) continue;
        SibInfo& o = out[n++];
        o.skel = pl->S;
        o.total = pl->total;
        o.slots = pl->slots;
        o.mapped_local = pl->n_local;
        o.mapped_object = pl->n_object;
        o.follow = pl->n_follow;
        o.applied = pl->applied.load();
    }
    return n;
}

void hook_set_passthrough(bool on) { g_h.pass.store(on); }
bool hook_passthrough() { return g_h.pass.load(); }

void hook_perf(HookPerf& p) {
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    const double us = f.QuadPart ? 1e6 / static_cast<double>(f.QuadPart) : 0.0;
    p.calls = g_h.calls.load();
    p.matches = g_h.matches.load();
    p.timed = g_h.n_timed.exchange(0);
    p.pre_us = static_cast<double>(g_h.t_pre.exchange(0)) * us;
    p.post_us = static_cast<double>(g_h.t_post.exchange(0)) * us;
    p.orig_us = static_cast<double>(g_h.t_orig.exchange(0)) * us;
    p.max_ours_us = static_cast<double>(g_h.t_max.exchange(0)) * us;
    p.other_n = g_h.n_other.exchange(0);
    p.other_us = static_cast<double>(g_h.t_other.exchange(0)) * us;
    p.vq_calls = g_h.vq_calls.exchange(0);
    p.sib_us = static_cast<double>(g_h.t_sib.exchange(0)) * us;
    p.busy = g_h.busy.load();
    p.pass = g_h.pass.load();
    p.output = g_h.output.load();
    p.target = g_h.skel.load() != 0;
}

// 0.8.0: re-read S's header (buffer pointer, counts) without the engine calls; false = re-resolve.
bool reread(Pose& p) {
    if (g_status.off || !p.skel) return false;
    uint8_t s[0x1E0];
    if (!copy_guarded(s, reinterpret_cast<const void*>(p.skel), sizeof(s))) return false;
    uint32_t total = 0, slots = 0;
    std::memcpy(&p.buf, s + 0x00, 8);
    std::memcpy(&p.ent, s + 0x08, 8);
    std::memcpy(&total, s + 0x1D4, 4);
    std::memcpy(&slots, s + 0x1D8, 4);
    return total == p.total && slots == p.slots && p.buf >= 0x10000 && p.ent >= 0x10000;
}

void hook_set_output_mode(bool on) { g_h.output.store(on); }
bool hook_output_mode() { return g_h.output.load(); }

void hook_diag_arm(const uint8_t* cat, uint32_t n, uint32_t window_ms) {
    // the hook side only touches g_d while rw is 1/2 or sib_on: stop both first
    g_d.sib_on.store(false);
    g_d.rw.store(0);
    for (int spin = 0; spin < 1000 && (g_d.sib_lock.load() || g_h.reading.load()); ++spin) YieldProcessor();
    g_d.ncat = std::min<uint32_t>(n, kMaxBones);
    if (cat && g_d.ncat) std::memcpy(g_d.cat, cat, g_d.ncat);
    g_d.res = HookDiag{};
    g_d.last_src = 0;
    g_d.arm_ms = GetTickCount64();
    g_d.sib_end = g_d.arm_ms + window_ms;
    g_h.tab_age = 1000;  // re-check the index table so its facts land in this diag
    g_d.rw.store(1, std::memory_order_release);
    g_d.sib_on.store(true, std::memory_order_release);
}

bool hook_diag_take(HookDiag& out) {
    if (g_d.arm_ms == 0) return false;
    const uint64_t now = GetTickCount64();
    if (now <= g_d.sib_end) return false;
    const int rw = g_d.rw.load(std::memory_order_acquire);
    if (rw != 3 && rw != 0 && now < g_d.sib_end + 3000) return false;  // give the rewrite check a little longer
    g_d.sib_on.store(false);
    g_d.rw.store(0);
    for (int spin = 0; spin < 1000 && (g_d.sib_lock.load() || g_h.reading.load()); ++spin) YieldProcessor();
    out = g_d.res;
    out.sib_done = true;
    g_d.arm_ms = 0;
    return true;
}


// ---- 2026-12-09 garments: public side ----
namespace {
std::vector<uintptr_t> g_link_tried;  // tick only
}  // namespace

void link_config(const LinkConfig& c) {
    g_link_on.store(c.on);
    g_link_apply.store(c.on && c.apply);
    g_link_post.store(c.on && c.apply && c.post);
}
LinkConfig link_config_now() {
    return LinkConfig{g_link_on.load(), g_link_apply.load(), g_link_post.load()};
}

void link_set_player(const Pose& p) {
    g_pl_ent.store(p.ent);
    const uint32_t n = std::min<uint32_t>(p.parts, kMaxParts);
    for (uint32_t i = 0; i < kMaxParts; ++i) g_pl_part[i].store(i < n ? p.part[i] : 0);
    g_pl_nparts.store(n);
}

void link_watch(const int16_t* slots, uint32_t n) {
    n = std::min<uint32_t>(n, kMaxWatch);
    for (uint32_t i = 0; i < n; ++i) g_pal.watch[i].store(slots[i]);
    g_pal.nwatch.store(n);
}

void link_note_scan(uintptr_t S) { link_note(S, kLinkScan, 0); }

void pal_set_reapply(bool on) { g_pal_reapply.store(on); }
bool pal_reapply_on() { return g_pal_reapply.load(); }
uint64_t pal_reapplied() { return g_pal_reapplied.load(); }

bool pose_of(uintptr_t S, Pose& p, std::string& why) {
    p = Pose{};
    p.base = g_base;
    p.skel = S;
    if (!S) return why = "null", false;
    return parse_skel(p, why);
}

bool snap_object(int slot, Rec& out) {
    const int w = g_snap_latest.load(std::memory_order_acquire);
    if (w < 0 || slot < 0 || static_cast<uint32_t>(slot) >= kMaxBones) return false;
    const Snap& sn = g_snap[w];
    for (int tries = 0; tries < 3; ++tries) {
        const uint32_t seq = sn.seq.load(std::memory_order_acquire);
        if (seq & 1) continue;
        if (sn.sgen[slot] != sn.gen) return false;
        out = sn.O[slot];
        if (sn.seq.load(std::memory_order_acquire) == seq) return true;
    }
    return false;
}

bool skeleton_of_entity(uintptr_t S, uintptr_t ent, uint32_t* total, uint32_t* slots) {
    if (!S || !ent) return false;
    uint8_t h[0x1E0];
    if (!read_bytes(S, h, sizeof(h))) return false;
    uintptr_t buf = 0, e = 0;
    int32_t parts = 0;
    uint32_t t = 0, k = 0, p0 = 0;
    std::memcpy(&buf, h, 8);
    std::memcpy(&e, h + 8, 8);
    std::memcpy(&parts, h + 0x14, 4);
    std::memcpy(&p0, h + 0x1D0, 4);
    std::memcpy(&t, h + 0x1D4, 4);
    std::memcpy(&k, h + 0x1D8, 4);
    if (e != ent || parts < 1 || parts > static_cast<int32_t>(kMaxParts) || !t || t > kMaxBones || !k || k > t || !p0 ||
        p0 > t || buf < 0x10000)
        return false;
    if (total) *total = t;
    if (slots) *slots = k;
    return true;
}

uint32_t link_candidates(LinkCandInfo* out, uint32_t max) {
    uint32_t n = 0;
    for (auto& c : g_link) {
        const uintptr_t S = c.S.load();
        if (!S || n >= max) continue;
        LinkCandInfo& o = out[n++];
        o.skel = S;
        o.src = c.src.load();
        o.writer = c.writer.load();
        o.palette = c.palette.load();
        o.shared = c.shared.load();
        o.ret = c.ret.load();
    }
    return n;
}

void link_tick(const Pose& player, std::vector<std::string>& log) {
    if (!g_link_on.load() || !player.skel) return;
    if (!player_bones(player, log)) return;
    const uint64_t now = GetTickCount64();
    // keep linked plans alive while their skeleton still belongs to the player's entity (the 3 s drop in sib_tick
    // removes the others)
    for (auto& a : g_sib) {
        SibPlan* pl = a.load();
        if (!pl || !pl->linked) continue;
        uint32_t t = 0, k = 0;
        if (skeleton_of_entity(pl->S, player.ent, &t, &k) && t == pl->total && k == pl->slots) pl->seen_ms.store(now);
    }
    for (auto& c : g_link) {
        const uintptr_t S = c.S.load();
        if (!S || S == player.skel) continue;
        const uint32_t src = c.src.load();
        if (!(src & (kLinkWriter | kLinkPalette | kLinkScan))) continue;  // shared-part only: logged, not planned
        if (!skeleton_of_entity(S, player.ent, nullptr, nullptr)) continue;
        // one plan attempt per skeleton per ride (an unusable one would otherwise be dropped and re-made every 3 s)
        if (std::find(g_link_tried.begin(), g_link_tried.end(), S) != g_link_tried.end()) continue;
        g_link_tried.push_back(S);
        make_plan(player, S, true, log);
    }
}

void link_forget() {  // ride end / new skeleton: the candidate list starts over (plans drop by themselves)
    for (auto& c : g_link) {
        c.S.store(0);
        c.src.store(0);
        c.writer.store(0);
        c.palette.store(0);
        c.shared.store(0);
        c.ret.store(0);
    }
    g_link_overflow.store(0);
    g_link_tried.clear();
}

uint32_t plan_list(PlanInfo* out, uint32_t max) {
    uint32_t n = 0;
    for (auto& a : g_sib) {
        SibPlan* pl = a.load();
        if (!pl || n >= max) continue;
        PlanInfo& o = out[n++];
        o.skel = pl->S;
        o.linked = pl->linked;
        o.total = pl->total;
        o.slots = pl->slots;
        o.mapped_local = pl->n_local;
        o.mapped_object = pl->n_object;
        o.follow = pl->n_follow;
        o.applied = pl->applied.load();
        o.by_writer = pl->by_writer.load();
        o.by_palette = pl->by_palette.load();
        o.by_post = pl->by_post.load();
    }
    return n;
}

bool pal_hook_install(std::string& msg) {
    if (g_pal.installed) return msg = "already installed", true;
    std::string why;
    if (!ready(why)) return msg = why, false;
    const uintptr_t t = g_base + kPalRva;
    if (!same_bytes(t, kPalSig, sizeof(kPalSig)))
        return msg = "signature mismatch at the palette builder 0x04E332B0 (other build, or patched)", false;
    if (t & 7) return msg = "palette builder entry not 8-aligned", false;
    uint8_t* stub = g_pal.stub ? g_pal.stub : alloc_near(t);
    if (!stub) return msg = "no free page within 2 GB of the image for the palette stub", false;
    g_pal.stub = stub;
    put_abs_jmp(stub, reinterpret_cast<uintptr_t>(&pal_detour));
    std::memcpy(stub + 0x20, kPalSig, 8);  // 41 57 41 56 41 55 41 54: four 2-byte pushes, instruction aligned
    put_abs_jmp(stub + 0x28, t + 8);
    FlushInstructionCache(GetCurrentProcess(), stub, 0x40);
    g_pal.tramp = reinterpret_cast<PalFn>(stub + 0x20);
    std::memcpy(&g_pal.orig8, kPalSig, 8);
    const int64_t rel = static_cast<int64_t>(reinterpret_cast<uintptr_t>(stub)) - static_cast<int64_t>(t + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) return msg = "palette stub out of rel32 range", false;
    uint8_t patch[8] = {0xE9, 0, 0, 0, 0, 0xCC, 0xCC, 0xCC};
    const int32_t r32 = static_cast<int32_t>(rel);
    std::memcpy(patch + 1, &r32, 4);
    uint64_t v = 0;
    std::memcpy(&v, patch, 8);
    g_pal.target = t;
    if (!store8(t, v)) return msg = "palette patch write failed", false;
    uint8_t now[8] = {};
    read_bytes(t, now, 8);
    g_pal.installed = std::memcmp(now, patch, 8) == 0;
    char b[200];
    std::snprintf(b, sizeof(b), "palette builder detour at image+0x%08llX (stub %p)%s",
                  static_cast<unsigned long long>(kPalRva), static_cast<void*>(stub),
                  g_pal.installed ? "" : " READBACK MISMATCH");
    msg = b;
    return g_pal.installed;
}

void pal_hook_uninstall() {
    if (!g_pal.installed) return;
    store8(g_pal.target, g_pal.orig8);
    g_pal.installed = false;  // stub stays allocated (a render thread may be inside the trampoline)
}

bool pal_hook_installed() { return g_pal.installed; }

// ---- 2026-12-09 frag sync hook (0x04E2B9F0) -------------------------------------------------------------------------
// rcx = fragment instance (+0x170 = its cache; +0x100 / +0x1A0 read at entry), then rdx, r8, r9d and three stack args
// (u8 [rsp+0x28], u8 [rsp+0x30], ptr [rsp+0x38] at entry; callers 0x04E2A370 / 0x013CF4E6 pass no vector args).
// 55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 98 00 00 00 | 48 8D AC 24 80 00 00 00 | 4C 8B A9 70 01 00 00 |
// 4D 85 ED | 0F 84 5C 04 00 00 | 49 8B 85 00 01 00 00 | 44 89 CE | 4D 89 C4 | 48 83 B8 A0 01 00 00 00: no RIP operand
// (the jcc is relative to its own code), no gs:[0x58]. The first 9 bytes (five pushes) go to the trampoline.
using FragFn = uint64_t(__fastcall*)(uintptr_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
constexpr uintptr_t kFragRva = 0x04E2B9F0;
constexpr uint8_t kFragSig[] = {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC,
                                0x98, 0x00, 0x00, 0x00, 0x48, 0x8D, 0xAC, 0x24, 0x80, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xA9,
                                0x70, 0x01, 0x00, 0x00, 0x4D, 0x85, 0xED, 0x0F, 0x84, 0x5C, 0x04, 0x00, 0x00, 0x49, 0x8B,
                                0x85, 0x00, 0x01, 0x00, 0x00, 0x44, 0x89, 0xCE, 0x4D, 0x89, 0xC4, 0x48, 0x83, 0xB8, 0xA0,
                                0x01, 0x00, 0x00, 0x00};
#pragma warning(push)
#pragma warning(disable : 4324)
struct FragHook {
    bool installed = false;
    uintptr_t target = 0;
    uint8_t* stub = nullptr;
    uint64_t orig8 = 0;
    FragFn tramp = nullptr;
    std::atomic<bool> off{false}, reapply{true};
    std::atomic<uintptr_t> player_fi{0};
    alignas(64) std::atomic<uint64_t> calls{0};
    alignas(64) std::atomic<uint64_t> player{0}, restored{0}, stale{0}, changed{0}, max_um{0};
    char fault[200] = {};
} g_frag;
#pragma warning(pop)

int frag_filter(EXCEPTION_POINTERS* ep) noexcept {
    const uintptr_t at = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    std::snprintf(g_frag.fault, sizeof(g_frag.fault), "exception 0x%08lX at %s+0x%llX", ep->ExceptionRecord->ExceptionCode,
                  g_base && at >= g_base && at < g_base + kImageSize ? "image" : "abs",
                  static_cast<unsigned long long>(g_base && at >= g_base && at < g_base + kImageSize ? at - g_base : at));
    return EXCEPTION_EXECUTE_HANDLER;
}

// after the game's sync of the player's fragment instance: measure how far it moved S's objects from our pass, then
// (reapply on) write the full snapshot back. Only for the snapshot's own skeleton and buffer (the buffer moves ~1 Hz).
void frag_after_player() noexcept {
    __try {
        const int w = g_fs_latest.load(std::memory_order_acquire);
        const uintptr_t S = g_h.skel.load(std::memory_order_relaxed);
        if (w < 0 || !S) return;
        FullSnap& sn = g_fs[w];
        const uint32_t seq = sn.seq.load(std::memory_order_acquire);
        uintptr_t buf = 0;
        uint32_t slots = 0;
        std::memcpy(&buf, reinterpret_cast<const void*>(S), 8);
        std::memcpy(&slots, reinterpret_cast<const void*>(S + 0x1D8), 4);
        if ((seq & 1) || sn.S != S || sn.buf != buf || sn.slots != slots || GetTickCount64() - sn.made_ms > 150) {
            g_frag.stale.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        Rec* loc = reinterpret_cast<Rec*>(buf);
        Rec* obj = reinterpret_cast<Rec*>(buf + (uintptr_t(slots) + 1) * 0x30);
        float worst = 0;
        for (uint32_t sl = 0; sl < slots; ++sl) {
            const float dx = obj[sl].t[0] - sn.O[sl].t[0], dy = obj[sl].t[1] - sn.O[sl].t[1], dz = obj[sl].t[2] - sn.O[sl].t[2];
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (d2 > worst) worst = d2;
        }
        worst = std::sqrt(worst);
        if (std::isfinite(worst)) {
            if (worst > 0.001f) g_frag.changed.fetch_add(1, std::memory_order_relaxed);
            atomic_max(g_frag.max_um, static_cast<uint64_t>(worst * 1e6f));
        }
        if (!g_frag.reapply.load(std::memory_order_relaxed)) return;
        std::memcpy(loc, sn.L, size_t(slots) * sizeof(Rec));
        std::memcpy(obj, sn.O, size_t(slots) * sizeof(Rec));
        if (sn.seq.load(std::memory_order_acquire) != seq) {  // overwritten meanwhile: the next sync fixes it up
            g_frag.stale.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        g_frag.restored.fetch_add(1, std::memory_order_relaxed);
        probe_apply_S(S);  // garments2 A/B probe stays on S after our copy-back
    } __except (frag_filter(GetExceptionInformation())) {
        g_frag.off.store(true);
    }
}

uint64_t __fastcall frag_detour(uintptr_t fi, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7,
                                uint64_t a8) {
    const uint64_t r = g_frag.tramp(fi, a2, a3, a4, a5, a6, a7, a8);
    static thread_local uint32_t tl = 0;
    if ((++tl & 63) == 0) g_frag.calls.fetch_add(64, std::memory_order_relaxed);
    if (fi && fi == g_frag.player_fi.load(std::memory_order_relaxed) && !g_frag.off.load(std::memory_order_relaxed) &&
        g_frag_on.load(std::memory_order_relaxed)) {
        g_frag.player.fetch_add(1, std::memory_order_relaxed);
        frag_after_player();
    }
    return r;
}

bool frag_hook_install(std::string& msg) {
    if (g_frag.installed) return msg = "already installed", true;
    std::string why;
    if (!ready(why)) return msg = why, false;
    const uintptr_t t = g_base + kFragRva;
    if (!same_bytes(t, kFragSig, sizeof(kFragSig)))
        return msg = "signature mismatch at the fragment sync 0x04E2B9F0 (other build, or patched)", false;
    if (t & 7) return msg = "fragment sync entry not 8-aligned", false;
    uint8_t* stub = g_frag.stub ? g_frag.stub : alloc_near(t);
    if (!stub) return msg = "no free page within 2 GB of the image for the fragment sync stub", false;
    g_frag.stub = stub;
    put_abs_jmp(stub, reinterpret_cast<uintptr_t>(&frag_detour));
    std::memcpy(stub + 0x20, kFragSig, 9);  // push rbp, r15, r14, r13, r12
    put_abs_jmp(stub + 0x29, t + 9);
    FlushInstructionCache(GetCurrentProcess(), stub, 0x40);
    g_frag.tramp = reinterpret_cast<FragFn>(stub + 0x20);
    std::memcpy(&g_frag.orig8, kFragSig, 8);
    const int64_t rel = static_cast<int64_t>(reinterpret_cast<uintptr_t>(stub)) - static_cast<int64_t>(t + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) return msg = "fragment sync stub out of rel32 range", false;
    uint8_t patch[8] = {0xE9, 0, 0, 0, 0, 0xCC, 0xCC, 0xCC};  // byte 8 (0x54) stays: the trampoline returns past it
    const int32_t r32 = static_cast<int32_t>(rel);
    std::memcpy(patch + 1, &r32, 4);
    uint64_t v = 0;
    std::memcpy(&v, patch, 8);
    g_frag.target = t;
    if (!store8(t, v)) return msg = "fragment sync patch write failed", false;
    uint8_t now[8] = {};
    read_bytes(t, now, 8);
    g_frag.installed = std::memcmp(now, patch, 8) == 0;
    char b[200];
    std::snprintf(b, sizeof(b), "fragment sync detour at image+0x%08llX (stub %p)%s",
                  static_cast<unsigned long long>(kFragRva), static_cast<void*>(stub),
                  g_frag.installed ? "" : " READBACK MISMATCH");
    msg = b;
    return g_frag.installed;
}

void frag_hook_uninstall() {
    if (!g_frag.installed) return;
    store8(g_frag.target, g_frag.orig8);
    g_frag.installed = false;  // stub stays allocated (a thread may be inside the trampoline)
}

void frag_config(bool on, bool reapply) {
    g_frag_on.store(on);
    g_frag.reapply.store(reapply);
}
bool frag_reapply_on() { return g_frag.reapply.load(); }

bool frame_track(int bone, uintptr_t& rot, uintptr_t& trans, uintptr_t& src) noexcept {
    src = g_h.player_src.load(std::memory_order_relaxed);
    const uintptr_t idx = g_h.player_idx.load(std::memory_order_relaxed);
    if (!src || !idx || bone < 0) return false;
    __try {
        uint16_t x[3];
        std::memcpy(x, reinterpret_cast<const void*>(idx + uintptr_t(bone) * 12), 6);
        trans = src + uintptr_t(x[0] & 0x7FFFu) * 4;
        rot = src + uintptr_t(x[1] & 0x7FFFu) * 4;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool full_snap_object(uintptr_t buf, int slot, float q[4], float t[3], uint64_t& qpc) noexcept {
    const int w = g_fs_latest.load(std::memory_order_acquire);
    if (w < 0 || slot < 0) return false;
    const FullSnap& sn = g_fs[w];
    const uint32_t seq = sn.seq.load(std::memory_order_acquire);
    if ((seq & 1) || sn.buf != buf || static_cast<uint32_t>(slot) >= sn.slots) return false;
    std::memcpy(q, sn.O[slot].q, 16);
    std::memcpy(t, sn.O[slot].t, 12);
    qpc = sn.qpc;
    return sn.seq.load(std::memory_order_acquire) == seq;
}
void frag_set_player(uintptr_t fi) { g_frag.player_fi.store(fi); }

// ---- 2026-12-09 frame-dictionary capture hook (job body 0x0435EC20) --------------------------------------------------
// [ghidra] emitted by 0x048AA5A0 from the anim finalize 0x048AA100 (dir+0xD3 bits 0 and 2) BEFORE the pose job; the
// job record (rcx) holds +0x28 the frame (slot index relocated to a pointer, as the pose job's +0x28 = the writer's
// src), +0x30 the anim director (builder+0x20), +0x38 the target component, +0x40 a u32, +0x48 the timing block. The
// body copies the frame into the frame dictionary (0x052B2460, key 0x27919167): a copy made before our pre-writer
// injection, the prime suspect for clothes / hat / hair that keep GTA's pose (notes/2026-12-09-garments.md result 8).
// The hook injects the player's pose into that frame before the copy. The player's director is learned in pre_writer:
// a capture record whose frame equals the player's writer src. Entry: 41 57 41 56 41 54 56 57 53 (6 pushes, 9 bytes,
// to the trampoline) 48 83 EC 78 ... no RIP operand and no gs:[0x58] in the 43 signature bytes.
using CapFn = uint64_t(__fastcall*)(uintptr_t);
constexpr uintptr_t kCapRva = 0x0435EC20;
constexpr uint8_t kCapSig[] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x78, 0xC5, 0xF8,
                               0x29, 0x74, 0x24, 0x60, 0x48, 0x8B, 0x41, 0x48, 0xC5, 0xFA, 0x10, 0x71, 0x40, 0x48, 0x8B,
                               0x59, 0x28, 0x48, 0x8B, 0x71, 0x30, 0x48, 0x8B, 0x79, 0x38, 0x45, 0x31, 0xFF};
constexpr uint32_t kCapRing = 256;
#pragma warning(push)
#pragma warning(disable : 4324)
struct CapHook {
    bool installed = false;
    uintptr_t target = 0;
    uint8_t* stub = nullptr;
    uint64_t orig8 = 0;
    CapFn tramp = nullptr;
    std::atomic<bool> on{false}, inject{true}, off{false};
    std::atomic<uintptr_t> player_dir{0}, cand_dir{0};
    std::atomic<uint32_t> cand_run{0};
    std::atomic<uint64_t> ring_f[kCapRing] = {}, ring_d[kCapRing] = {};
    alignas(64) std::atomic<uint32_t> ring_n{0};
    alignas(64) std::atomic<uint64_t> calls{0}, player{0}, injected{0}, busy{0}, stale{0}, learned{0}, unmatched{0},
        dir_changes{0};
    char fault[200] = {};
} g_cap;
#pragma warning(pop)

int cap_filter(EXCEPTION_POINTERS* ep) noexcept {
    const uintptr_t at = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    const bool img = g_base && at >= g_base && at < g_base + kImageSize;
    std::snprintf(g_cap.fault, sizeof(g_cap.fault), "exception 0x%08lX at %s+0x%llX", ep->ExceptionRecord->ExceptionCode,
                  img ? "image" : "abs", static_cast<unsigned long long>(img ? at - g_base : at));
    return EXCEPTION_EXECUTE_HANDLER;
}

// our pose into the capture's frame (the same per-channel rules as the pre-writer injection)
void cap_inject(uintptr_t F) noexcept {
    if (g_h.reading.exchange(1, std::memory_order_acquire)) {
        g_cap.busy.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    __try {
        const uintptr_t S = g_h.skel.load(std::memory_order_relaxed);
        const uintptr_t idx = g_h.player_idx.load(std::memory_order_relaxed);
        take_front();
        const PoseFrame& f = g_h.frames[g_h.front];
        if (!S || !idx || f.skel != S || f.n == 0 || GetTickCount64() - f.made_ms > kStaleMs) {
            g_cap.stale.fetch_add(1, std::memory_order_relaxed);
        } else {
            inject(S, F, idx, f);
            g_cap.injected.fetch_add(1, std::memory_order_relaxed);
        }
        g_h.reading.store(0, std::memory_order_release);
    } __except (cap_filter(GetExceptionInformation())) {
        g_cap.off.store(true);
        g_h.reading.store(0);
    }
}

uint64_t __fastcall cap_detour(uintptr_t rec) {
    if (g_cap.on.load(std::memory_order_relaxed) && !g_cap.off.load(std::memory_order_relaxed)) {
        uintptr_t F = 0, dir = 0;
        __try {
            std::memcpy(&F, reinterpret_cast<const void*>(rec + 0x28), 8);
            std::memcpy(&dir, reinterpret_cast<const void*>(rec + 0x30), 8);
        } __except (cap_filter(GetExceptionInformation())) {
            g_cap.off.store(true);
            F = dir = 0;
        }
        g_cap.calls.fetch_add(1, std::memory_order_relaxed);
        if (F && dir) {
            const uint32_t k = g_cap.ring_n.fetch_add(1, std::memory_order_relaxed) % kCapRing;
            g_cap.ring_d[k].store(dir, std::memory_order_relaxed);
            g_cap.ring_f[k].store(F, std::memory_order_release);
            if (dir == g_cap.player_dir.load(std::memory_order_relaxed)) {
                g_cap.player.fetch_add(1, std::memory_order_relaxed);
                if (g_cap.inject.load(std::memory_order_relaxed) && (F & 15) == 0) cap_inject(F);
            }
        }
    }
    return g_cap.tramp(rec);
}

// pre_writer, player only: which capture record had the player's frame -> the player's director
void cap_learn(uintptr_t src) noexcept {
    if (!g_cap.installed || !g_cap.on.load(std::memory_order_relaxed) || !src) return;
    const uint32_t n = g_cap.ring_n.load(std::memory_order_relaxed);
    const uint32_t m = n < kCapRing ? n : kCapRing;
    for (uint32_t i = 0; i < m; ++i) {
        const uint32_t k = (n - 1 - i) % kCapRing;
        if (g_cap.ring_f[k].load(std::memory_order_acquire) != src) continue;
        const uintptr_t dir = g_cap.ring_d[k].load(std::memory_order_relaxed);
        if (!dir) continue;
        // 2026-12-09 crash fix: frames are reused scratch, so one address match can be another ped's old capture
        // (12:14 crash: 14 director changes in 15 matches, our pose written into other peds' frames). A director is
        // trusted only after kCapStable consecutive matches; any other match drops it.
        constexpr uint32_t kCapStable = 8;
        if (g_cap.cand_dir.exchange(dir, std::memory_order_relaxed) == dir) {
            if (g_cap.cand_run.fetch_add(1, std::memory_order_relaxed) + 1 >= kCapStable &&
                g_cap.player_dir.exchange(dir, std::memory_order_relaxed) != dir)
                g_cap.dir_changes.fetch_add(1);
        } else {
            g_cap.cand_run.store(1, std::memory_order_relaxed);
            if (g_cap.player_dir.exchange(0, std::memory_order_relaxed) != 0) g_cap.dir_changes.fetch_add(1);
        }
        g_cap.learned.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    g_cap.unmatched.fetch_add(1, std::memory_order_relaxed);
    g_cap.cand_run.store(0, std::memory_order_relaxed);
    g_cap.player_dir.store(0, std::memory_order_relaxed);
}

bool cap_hook_install(std::string& msg) {
    if (g_cap.installed) return msg = "already installed", true;
    std::string why;
    if (!ready(why)) return msg = why, false;
    const uintptr_t t = g_base + kCapRva;
    if (!same_bytes(t, kCapSig, sizeof(kCapSig)))
        return msg = "signature mismatch at the capture job 0x0435EC20 (other build, or patched)", false;
    if (t & 7) return msg = "capture job entry not 8-aligned", false;
    uint8_t* stub = g_cap.stub ? g_cap.stub : alloc_near(t);
    if (!stub) return msg = "no free page within 2 GB of the image for the capture stub", false;
    g_cap.stub = stub;
    put_abs_jmp(stub, reinterpret_cast<uintptr_t>(&cap_detour));
    std::memcpy(stub + 0x20, kCapSig, 9);  // push r15, r14, r12, rsi, rdi, rbx
    put_abs_jmp(stub + 0x29, t + 9);
    FlushInstructionCache(GetCurrentProcess(), stub, 0x40);
    g_cap.tramp = reinterpret_cast<CapFn>(stub + 0x20);
    std::memcpy(&g_cap.orig8, kCapSig, 8);
    const int64_t rel = static_cast<int64_t>(reinterpret_cast<uintptr_t>(stub)) - static_cast<int64_t>(t + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) return msg = "capture stub out of rel32 range", false;
    uint8_t patch[8] = {0xE9, 0, 0, 0, 0, 0xCC, 0xCC, 0xCC};  // byte 8 (0x53) stays: the trampoline returns past it
    const int32_t r32 = static_cast<int32_t>(rel);
    std::memcpy(patch + 1, &r32, 4);
    uint64_t v = 0;
    std::memcpy(&v, patch, 8);
    g_cap.target = t;
    if (!store8(t, v)) return msg = "capture job patch write failed", false;
    uint8_t now[8] = {};
    read_bytes(t, now, 8);
    g_cap.installed = std::memcmp(now, patch, 8) == 0;
    char b[200];
    std::snprintf(b, sizeof(b), "frame-dictionary capture detour at image+0x%08llX (stub %p)%s",
                  static_cast<unsigned long long>(kCapRva), static_cast<void*>(stub),
                  g_cap.installed ? "" : " READBACK MISMATCH");
    msg = b;
    return g_cap.installed;
}

void cap_hook_uninstall() {
    if (!g_cap.installed) return;
    store8(g_cap.target, g_cap.orig8);
    g_cap.installed = false;  // stub stays allocated (a worker may be inside the trampoline)
}

void cap_config(bool on, bool inject_on) {
    g_cap.on.store(on);
    g_cap.inject.store(inject_on);
}

void cap_stats(CapStats& o) {
    o.installed = g_cap.installed;
    o.off = g_cap.off.load();
    o.player_dir = g_cap.player_dir.load();
    o.calls = g_cap.calls.exchange(0);
    o.player = g_cap.player.exchange(0);
    o.injected = g_cap.injected.exchange(0);
    o.busy = g_cap.busy.exchange(0);
    o.stale = g_cap.stale.exchange(0);
    o.learned = g_cap.learned.exchange(0);
    o.unmatched = g_cap.unmatched.exchange(0);
    o.dir_changes = g_cap.dir_changes.exchange(0);
    o.fault = g_cap.fault[0] ? g_cap.fault : nullptr;
}

// ---- 2026-12-09 simulated layers: the secondary-motion / CPU cloth job (job body 0x048B0590) ------------------------
// [ghidra] notes/2026-12-09-garments.md section 8. Added by the secmo component's vtable slot +0x40 (0x048B64A0, vtable
// image+0x6678BB8) through 0x04F833B0 into the player's anim batch chain; the record (rcx) holds +0x28 the anim frame
// (the builder's current frame slot, relocated to a pointer like the pose job's +0x28 = the writer's src), +0x30
// builder+0x30, +0x38 the anim director, +0x40 the secmo component, +0x58 director+0xB0. The body builds a frame accessor
// over +0x28 (0x05002FC0 -> 0x0521D420) and runs 0x042A5940: 0x0429D220 (entity motion from the matrix at comp+0x60)
// and 0x042A5CF0 (cloth step 0x04293450 / 0x04299990 on the items' particle containers item+0x80; pins and collision
// from the frame / director components). The render pass then uploads the particles (0x0518B610 -> 0x02B9C1C0 ->
// 0x04299DD0) to the GPU secmo buffer. The skeleton S is never read here: that is why lifting S moved the rigid parts
// but not the hair / simulated fabric (result 10). Player match: the director's skeleton component (byte index
// [image+0xAB7F600] into dir+0x98's map, the pose job's +0x30 = *(component+0x60)) must hold the player's S: no frame
// address is used to identify anyone. Entry: 41 57 41 56 41 55 41 54 (4 pushes, 8 bytes, to the trampoline); the 75
// signature bytes have rel32 calls only (no RIP data operand, no gs:[0x58]). Returns 1 always (freeze returns 1).
using SimFn = uint64_t(__fastcall*)(uintptr_t);
constexpr uintptr_t kSimRva = 0x048B0590;
constexpr uintptr_t kSkelCompIdxRva = 0x0AB7F600;  // u8: the skeleton component's type index (movzx at 0x048AA641)
constexpr uint8_t kSimSig[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0xB8, 0x38, 0x84, 0x00, 0x00, 0xE8, 0x9A,
    0x6B, 0xD9, 0x00, 0x48, 0x29, 0xC4, 0xC5, 0xF8, 0x29, 0xB4, 0x24, 0x20, 0x84, 0x00, 0x00, 0x48, 0x8B, 0x71, 0x38,
    0x48, 0x8B, 0x51, 0x28, 0x4C, 0x8B, 0x41, 0x30, 0x48, 0x8D, 0x7C, 0x24, 0x50, 0x49, 0x89, 0xCE, 0x48, 0x89, 0xF9,
    0x49, 0x89, 0xF1, 0xE8, 0xEF, 0x29, 0x75, 0x00, 0x48, 0x83, 0xBF, 0x88, 0x00, 0x00, 0x00, 0x00, 0x75, 0x22};
constexpr uint32_t kSimSaved = 32;
#pragma warning(push)
#pragma warning(disable : 4324)
struct SimHook {
    bool installed = false;
    uintptr_t target = 0;
    uint8_t* stub = nullptr;
    uint64_t orig8 = 0;
    SimFn tramp = nullptr;
    std::atomic<bool> on{false}, feed{true}, freeze{false}, weight0{false}, off{false};
    std::atomic<uintptr_t> player_dir{0};
    std::atomic<int64_t> writer_qpc{0};
    // weight0: original item+0x1B8 bytes, restored when weight0 goes off (only the job thread writes these)
    std::atomic<uintptr_t> saved_at[kSimSaved] = {};
    uint8_t saved_v[kSimSaved] = {};
    alignas(64) std::atomic<uint64_t> calls{0}, player{0}, injected{0}, stale{0}, busy{0}, frozen{0}, same_src{0},
        zeroed{0}, zero_read{0}, restored{0}, items{0}, after_writer{0}, before_writer{0}, faults{0}, skipped{0}, bad{0},
        inj_src{0}, sk_layout{0}, sk_lag{0}, sk_table{0}, clipped{0};
    std::atomic<uintptr_t> layout_a{0}, b_layout{0};
    std::atomic<uint64_t> frame_bytes{0}, tab_bytes{0}, b_bytes{0}, b_tracks{0}, b_mapped_r{0}, b_mapped_t{0};
    alignas(64) std::atomic<uint64_t> injected_b{0}, b_channels{0}, sk_map{0}, maps_built{0}, b_room{0}, b_val_q{0},
        b_val_t{0};
    // 2026-12-09 result 17: why a B job wrote nothing. no_overlap = none of our posed bones has a B track (jobs);
    // per channel: mapped but not posed by us (no_pose), all-ones marker left alone (nan), unset pose entry (unset)
    alignas(64) std::atomic<uint64_t> b_no_overlap{0}, b_no_pose{0}, b_nan{0}, b_unset{0}, b_cand{0};
    std::atomic<int> b_lo{-1}, b_hi{-1};  // lowest / highest bone index with a B track (last map built)
    // lean: our cost per path (QPC ticks): 0 other peds' jobs, 1 player layout A, 2 player layout B, 3 player other
    alignas(64) std::atomic<uint64_t> p_sum[4] = {}, p_max[4] = {}, p_n[4] = {};
    std::atomic<uint32_t> b_src{0}, dumps_left{0};
    std::atomic<int> s_bone[2] = {-1, -1};
    std::atomic<uint64_t> next_dump_ms{0};
    std::atomic<bool> dump_ready{false}, dump_every{false};
    alignas(64) std::atomic<uint64_t> t_sum{0}, t_max{0}, t_n{0};  // lean: player cloth-job path (QPC ticks)
    float a_r[2][4] = {}, a_t[2][3] = {};
    char dump[900] = {};
    std::atomic<const char*> bad_field{nullptr};
    std::atomic<uintptr_t> bad_value{0};
    std::atomic<int64_t> dt_min{INT64_MAX}, dt_max{INT64_MIN};
    char fault[200] = {};
} g_sim;
#pragma warning(pop)

// 2026-12-09 14:05 in game (garments note result 12): the first build read *(job+0x40)+0x40 as the item owner; job+0x40
// already IS the owner (0x048B64A0 passes *(component+0x40) to 0x04F833B0), so it faulted (non-canonical read) and the
// whole hook switched off. Now: every pointer is range-checked before use, a fault skips that job only (counted, the
// first bad field is logged), and the hook switches off only after kSimMaxFaults faults.
constexpr uint32_t kSimMaxFaults = 8;

int sim_filter(EXCEPTION_POINTERS* ep) noexcept {
    const uintptr_t at = reinterpret_cast<uintptr_t>(ep->ExceptionRecord->ExceptionAddress);
    const bool img = g_base && at >= g_base && at < g_base + kImageSize;
    const ULONG_PTR rd = ep->ExceptionRecord->NumberParameters >= 2 ? ep->ExceptionRecord->ExceptionInformation[1] : 0;
    std::snprintf(g_sim.fault, sizeof(g_sim.fault), "exception 0x%08lX at %s+0x%llX (data 0x%llX)",
                  ep->ExceptionRecord->ExceptionCode, img ? "image" : "abs",
                  static_cast<unsigned long long>(img ? at - g_base : at), static_cast<unsigned long long>(rd));
    return EXCEPTION_EXECUTE_HANDLER;
}

void sim_fault() noexcept {
    if (g_sim.faults.fetch_add(1, std::memory_order_relaxed) + 1 >= kSimMaxFaults) g_sim.off.store(true);
}

// a user-mode heap / image pointer: not 0, not a -1 sentinel, canonical, aligned to al
bool sim_ptr(uintptr_t v, uintptr_t al = 8) noexcept {
    return v >= 0x10000 && v < 0x00007FFFFFFF0000ull && (v & (al - 1)) == 0;
}

// the first bad field seen (name + value, sticky), for the log
void sim_bad(const char* field, uintptr_t v) noexcept {
    g_sim.bad.fetch_add(1, std::memory_order_relaxed);
    if (g_sim.bad_field.load(std::memory_order_relaxed)) return;
    g_sim.bad_value.store(v, std::memory_order_relaxed);
    g_sim.bad_field.store(field, std::memory_order_release);
}

// the director's skeleton S (the pose job's +0x30), or 0
uintptr_t sim_dir_skel(uintptr_t dir) noexcept {
    uintptr_t comps = 0, comp = 0, S = 0;
    uint8_t ti = 0, k = 0xFF;
    std::memcpy(&comps, reinterpret_cast<const void*>(dir + 0x98), 8);
    if (!sim_ptr(comps)) {
        sim_bad("dir+0x98 (components)", comps);
        return 0;
    }
    std::memcpy(&ti, reinterpret_cast<const void*>(g_base + kSkelCompIdxRva), 1);
    std::memcpy(&k, reinterpret_cast<const void*>(comps + 0xC0 + ti), 1);
    if (k == 0xFF) return 0;
    std::memcpy(&comp, reinterpret_cast<const void*>(comps + 0x10 + static_cast<uintptr_t>(k) * 8), 8);
    if (!comp) return 0;
    if (!sim_ptr(comp)) {
        sim_bad("skeleton component", comp);
        return 0;
    }
    std::memcpy(&S, reinterpret_cast<const void*>(comp + 0x60), 8);
    return sim_ptr(S) ? S : 0;
}

// weight0 (fallback): the items' secondary-motion weight byte (item+0x1B8, uploaded as byte/255 by 0x02B9C1C0 into
// the secmo record's per-sub weight) to 0 for the player's items with a particle container; originals kept for undo.
// owner = the job's +0x40 (the secmo object; items at owner+0x98 = {?, count +4, ptr +8}, 0x1D0 each; 0x04DAA200).
void sim_weights(uintptr_t owner, bool zero) noexcept {
    uintptr_t ptr = 0;
    int32_t n = 0;
    std::memcpy(&n, reinterpret_cast<const void*>(owner + 0x98 + 4), 4);
    std::memcpy(&ptr, reinterpret_cast<const void*>(owner + 0x98 + 8), 8);
    if (n <= 0) return;
    if (n > 64) {
        sim_bad("item count", static_cast<uintptr_t>(static_cast<uint32_t>(n)));
        return;
    }
    if (!sim_ptr(ptr)) {
        sim_bad("item array", ptr);
        return;
    }
    g_sim.items.store(static_cast<uint64_t>(n), std::memory_order_relaxed);
    for (int32_t i = 0; i < n; ++i) {
        const uintptr_t it = ptr + static_cast<uintptr_t>(i) * 0x1D0;
        uintptr_t p = 0;
        std::memcpy(&p, reinterpret_cast<const void*>(it + 0x80), 8);
        if (!sim_ptr(p)) continue;
        uint8_t* w = reinterpret_cast<uint8_t*>(it + 0x1B8);
        uint32_t slot = kSimSaved;
        for (uint32_t j = 0; j < kSimSaved; ++j)
            if (g_sim.saved_at[j].load(std::memory_order_relaxed) == it + 0x1B8) {
                slot = j;
                break;
            }
        if (zero) {
            if (slot == kSimSaved && *w != 0) {
                for (uint32_t j = 0; j < kSimSaved; ++j)
                    if (!g_sim.saved_at[j].load(std::memory_order_relaxed)) {
                        g_sim.saved_v[j] = *w;
                        g_sim.saved_at[j].store(it + 0x1B8, std::memory_order_relaxed);
                        slot = j;
                        break;
                    }
            }
            if (*w != 0) {
                *w = 0;
                g_sim.zeroed.fetch_add(1, std::memory_order_relaxed);
            }
            if (*reinterpret_cast<volatile uint8_t*>(w) == 0) g_sim.zero_read.fetch_add(1, std::memory_order_relaxed);
        } else if (slot != kSimSaved) {
            if (*w == 0) *w = g_sim.saved_v[slot];
            g_sim.saved_at[slot].store(0, std::memory_order_relaxed);
            g_sim.restored.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

// feed: our pose into the frame the cloth job reads.
// 2026-12-09 result 13: frames live in the batch scratch right before the job records (0x048AA100), one frame =
// [layout+0x34] bytes (0x055D4450 stride; job+0x30 = the frame layout), so every write is bounds-checked against it.
// 2026-12-09 result 14 (cloth slips: about half of the player's cloth jobs read a second, compact layout of 3632 B
// that the writer's index table does not describe). [ghidra] A frame layout L (0x04E62960 / 0x00047E70): *(L+0) =
// tracks, 12 bytes each {u32 bone id, u32 track type, ..., u16 float offset at +10}, sorted by type; u32 count at
// L+0x30, u32 frame bytes at L+0x34; types 0xF791A95F translation, 0x98E1750C rotation, 0x7AAA9F60 scale. The writer's
// index table (12 bytes per bone: u16 translation, rotation, scale offsets; bit 15 = no track) is built for the
// director's own layout dir+8 (0x04E29FA0; 0x05089470 caches it at *(dir+0x88), table = that + 0x20). So: layout A =
// dir+8 of the director whose table is the player's writer table; any other layout B gets its own bone -> offset map
// (B track (type, id) -> A track with the same (type, id) -> A offset -> bone through the inverted writer table),
// cached per layout pointer, and is fed with the same value rules and bounds checks.
// 2026-12-09 result 15: every layout-B job was refused with 0 channels written. The log showed layout B = dir+8 of the
// cloth job's own director (00000001101E4A68 -> B ...A70): the player has a second director on the same S whose own
// layout is the compact one, and 0x05089470 has already built that director's own index table for it (*(dir+0x88)
// + 0x20, same 12-byte format, bit 15 = no track). The map now comes from that engine-built table (fallback: the
// track match through layout A). Write rules for B: no "offset % 4" rule (the compact layout packs its tracks, so a
// rotation need not start on a 4-float boundary: the likely cause of the refusals) but every channel must fit before
// the next track's offset in B's sorted track offsets (rotation 4 floats, translation 3) and inside the frame; the value
// rules stay. Refusals are counted per reason and a few raw B frames are dumped (rate-limited) next to the same bones in
// the last A frame and our pose.
constexpr uint32_t kSimMaxLagMs = 40;
constexpr uint32_t kTrT = 0xF791A95Fu, kTrR = 0x98E1750Cu;
constexpr uint32_t kSimMaps = 4, kSimMaxTracks = 0x8000;
struct SimMap {
    uintptr_t layout = 0, A = 0, idx = 0, etab = 0;
    uint32_t n = 0, bytes = 0, total = 0, mapped_r = 0, mapped_t = 0, src = 0;  // src 1 engine table, 2 track match
    uint64_t used = 0;
    uint16_t r[kMaxBones], t[kMaxBones];
    uint8_t fit[kMaxBones];  // bit 0 rotation fits before the next track, bit 1 translation
    int16_t sample[2] = {-1, -1};
};
SimMap g_maps[kSimMaps];
uint64_t g_map_clock = 0;
uint16_t g_inv_r[kMaxFrameFloats], g_inv_t[kMaxFrameFloats];  // A float offset -> bone + 1 (0 = none)
uint16_t g_offs[kSimMaxTracks];
struct IdBone {
    uint32_t id;
    uint16_t bone;
};
IdBone g_ida_r[kSimMaxTracks], g_ida_t[kSimMaxTracks];

bool sim_layout(uintptr_t L, uintptr_t& arr, uint32_t& n, uint32_t& bytes) {
    std::memcpy(&arr, reinterpret_cast<const void*>(L), 8);
    std::memcpy(&n, reinterpret_cast<const void*>(L + 0x30), 4);
    std::memcpy(&bytes, reinterpret_cast<const void*>(L + 0x34), 4);
    return sim_ptr(arr, 4) && n > 0 && n <= kSimMaxTracks && bytes >= 64 && bytes <= 4 * (kMaxFrameFloats - 4) &&
           region_ok(arr, size_t(n) * 12, false);
}

const IdBone* sim_find(const IdBone* a, uint32_t n, uint32_t id) {
    const IdBone* p = std::lower_bound(a, a + n, id, [](const IdBone& x, uint32_t v) { return x.id < v; });
    return p != a + n && p->id == id ? p : nullptr;
}

// B's map from the engine's own table for B (etab) or, without one, by track match through layout A
bool sim_map_fill(SimMap& m, uintptr_t arrB, uint32_t nB, uintptr_t A, uintptr_t idx, uintptr_t etab, uint32_t total) {
    std::memset(m.r, 0xFF, sizeof(m.r));
    std::memset(m.t, 0xFF, sizeof(m.t));
    m.mapped_r = m.mapped_t = 0;
    if (etab) {
        for (uint32_t b = 0; b < total; ++b) {
            uint16_t e[3];
            std::memcpy(e, reinterpret_cast<const void*>(etab + uintptr_t(b) * 12), 6);
            if (!(e[0] & 0x8000u)) m.t[b] = e[0], ++m.mapped_t;
            if (!(e[1] & 0x8000u)) m.r[b] = e[1], ++m.mapped_r;
        }
        m.src = 1;
        return true;
    }
    uintptr_t arrA = 0;
    uint32_t nA = 0, bytesA = 0;
    if (!sim_layout(A, arrA, nA, bytesA) || !region_ok(idx, size_t(total) * 12, false)) return false;
    std::memset(g_inv_r, 0, sizeof(g_inv_r));
    std::memset(g_inv_t, 0, sizeof(g_inv_t));
    for (uint32_t b = 0; b < total; ++b) {
        uint16_t e[3];
        std::memcpy(e, reinterpret_cast<const void*>(idx + uintptr_t(b) * 12), 6);
        if (!(e[0] & 0x8000u) && e[0] < kMaxFrameFloats) g_inv_t[e[0]] = static_cast<uint16_t>(b + 1);
        if (!(e[1] & 0x8000u) && e[1] < kMaxFrameFloats) g_inv_r[e[1]] = static_cast<uint16_t>(b + 1);
    }
    uint32_t nr = 0, nt = 0;
    for (uint32_t i = 0; i < nA; ++i) {
        uint32_t id = 0, ty = 0;
        uint16_t off = 0;
        const uintptr_t at = arrA + uintptr_t(i) * 12;
        std::memcpy(&id, reinterpret_cast<const void*>(at), 4);
        std::memcpy(&ty, reinterpret_cast<const void*>(at + 4), 4);
        std::memcpy(&off, reinterpret_cast<const void*>(at + 10), 2);
        if (off >= kMaxFrameFloats) continue;
        if (ty == kTrR && g_inv_r[off]) g_ida_r[nr++] = {id, static_cast<uint16_t>(g_inv_r[off] - 1)};
        else if (ty == kTrT && g_inv_t[off]) g_ida_t[nt++] = {id, static_cast<uint16_t>(g_inv_t[off] - 1)};
    }
    auto by_id = [](const IdBone& x, const IdBone& y) { return x.id < y.id; };
    std::sort(g_ida_r, g_ida_r + nr, by_id);
    std::sort(g_ida_t, g_ida_t + nt, by_id);
    for (uint32_t i = 0; i < nB; ++i) {
        uint32_t id = 0, ty = 0;
        uint16_t off = 0;
        const uintptr_t at = arrB + uintptr_t(i) * 12;
        std::memcpy(&id, reinterpret_cast<const void*>(at), 4);
        std::memcpy(&ty, reinterpret_cast<const void*>(at + 4), 4);
        std::memcpy(&off, reinterpret_cast<const void*>(at + 10), 2);
        const IdBone* p = ty == kTrR ? sim_find(g_ida_r, nr, id) : ty == kTrT ? sim_find(g_ida_t, nt, id) : nullptr;
        if (!p) continue;
        uint16_t* slot = ty == kTrR ? &m.r[p->bone] : &m.t[p->bone];
        if (*slot == 0xFFFF) ++(ty == kTrR ? m.mapped_r : m.mapped_t);
        *slot = off;
    }
    m.src = 2;
    return true;
}

// the map of layout B (built under g_h.reading, in a guarded caller); nullptr = cannot be built
const SimMap* sim_map_for(uintptr_t B, uintptr_t A, uintptr_t idx, uintptr_t etab, uint32_t total) {
    uintptr_t arrB = 0;
    uint32_t nB = 0, bytesB = 0;
    if (!sim_layout(B, arrB, nB, bytesB)) return nullptr;
    if (total == 0 || total > kMaxBones) return nullptr;
    if (etab) {  // the engine table must cover every bone (its byte size sits 8 bytes before it, as the writer's)
        uint32_t tb = 0;
        if (!region_ok(etab - 8, 8 + size_t(total) * 12, false)) etab = 0;
        else if (std::memcpy(&tb, reinterpret_cast<const void*>(etab - 8), 4), tb < total * 12u) etab = 0;
    }
    ++g_map_clock;
    for (SimMap& m : g_maps)
        if (m.layout == B && m.A == A && m.idx == idx && m.etab == etab && m.total == total && m.n == nB &&
            m.bytes == bytesB) {
            m.used = g_map_clock;
            return &m;
        }
    SimMap* m = &g_maps[0];
    for (SimMap& c : g_maps)
        if (c.used < m->used) m = &c;
    m->layout = 0;
    if (!sim_map_fill(*m, arrB, nB, A, idx, etab, total)) return nullptr;
    // room per track: B's track offsets sorted; a channel fits when the next track starts at least 4 (rotation) or 3
    // (translation) floats later and the channel ends inside the frame
    for (uint32_t i = 0; i < nB; ++i) std::memcpy(&g_offs[i], reinterpret_cast<const void*>(arrB + uintptr_t(i) * 12 + 10), 2);
    std::sort(g_offs, g_offs + nB);
    const uint32_t nu = static_cast<uint32_t>(std::unique(g_offs, g_offs + nB) - g_offs);
    const uint32_t end = bytesB / 4;
    auto room = [&](uint32_t off) -> uint32_t {
        const uint16_t* p = std::upper_bound(g_offs, g_offs + nu, static_cast<uint16_t>(off));
        const uint32_t next = p != g_offs + nu ? *p : end;
        return next > off ? next - off : 0;
    };
    m->sample[0] = m->sample[1] = -1;
    uint32_t ns = 0;
    int lo = -1, hi = -1;
    for (uint32_t b = 0; b < total; ++b)
        if (m->r[b] != 0xFFFF || m->t[b] != 0xFFFF) {
            if (lo < 0) lo = static_cast<int>(b);
            hi = static_cast<int>(b);
        }
    g_sim.b_lo.store(lo, std::memory_order_relaxed);
    g_sim.b_hi.store(hi, std::memory_order_relaxed);
    for (uint32_t b = 0; b < total; ++b) {
        uint8_t fit = 0;
        if (m->r[b] != 0xFFFF && m->r[b] + 4u <= end && room(m->r[b]) >= 4) fit |= 1;
        if (m->t[b] != 0xFFFF && m->t[b] + 3u <= end && room(m->t[b]) >= 3) fit |= 2;
        m->fit[b] = fit;
        if (fit == 3 && ns < 2) m->sample[ns++] = static_cast<int16_t>(b);
    }
    m->layout = B;
    m->A = A;
    m->idx = idx;
    m->etab = etab;
    m->total = total;
    m->n = nB;
    m->bytes = bytesB;
    m->used = g_map_clock;
    g_sim.maps_built.fetch_add(1, std::memory_order_relaxed);
    g_sim.b_layout.store(B, std::memory_order_relaxed);
    g_sim.b_tracks.store(nB, std::memory_order_relaxed);
    g_sim.b_mapped_r.store(m->mapped_r, std::memory_order_relaxed);
    g_sim.b_mapped_t.store(m->mapped_t, std::memory_order_relaxed);
    g_sim.b_src.store(m->src, std::memory_order_relaxed);
    g_sim.s_bone[0].store(m->sample[0], std::memory_order_relaxed);
    g_sim.s_bone[1].store(m->sample[1], std::memory_order_relaxed);
    g_sim.dumps_left.store(3, std::memory_order_relaxed);
    return m;
}

void sim_fmt4(char*& p, const char* end, const float* v, int n) {
    for (int k = 0; k < n && p < end; ++k) {
        uint32_t u = 0;
        std::memcpy(&u, &v[k], 4);
        p += std::snprintf(p, static_cast<size_t>(end - p), "%s%.4g(%08X)", k ? " " : "", v[k], u);
    }
}

// a few raw B channels next to the same bones in the last A frame and our pose (rate-limited, read before writing)
void sim_dump(uintptr_t F, const SimMap& m, const PoseFrame& f) {
    const uint64_t now = GetTickCount64();
    if (g_sim.dump_ready.load(std::memory_order_acquire)) return;
    if (g_sim.dumps_left.load(std::memory_order_relaxed) == 0) {
        if (!g_sim.dump_every.load(std::memory_order_relaxed)) return;  // lean: 3 per map build, then garm_sim_dump=1
        if (now < g_sim.next_dump_ms.load(std::memory_order_relaxed)) return;
    } else {
        g_sim.dumps_left.fetch_sub(1, std::memory_order_relaxed);
    }
    g_sim.next_dump_ms.store(now + 10000, std::memory_order_relaxed);
    // result 17: sample the bones we pose that B carries (the A values follow from the next A job); else the map's
    int smp[2] = {m.sample[0], m.sample[1]};
    {
        int ns = 0;
        for (uint32_t i = 0; i < f.n && ns < 2; ++i) {
            const int b = f.e[i].bone;
            if (f.e[i].inject && b >= 0 && static_cast<uint32_t>(b) < m.total && m.fit[b] == 3) smp[ns++] = b;
        }
        if (ns) {
            if (ns == 1) smp[1] = -1;
            g_sim.s_bone[0].store(smp[0], std::memory_order_relaxed);
            g_sim.s_bone[1].store(smp[1], std::memory_order_relaxed);
        }
    }
    char* p = g_sim.dump;
    const char* end = g_sim.dump + sizeof(g_sim.dump) - 1;
    p += std::snprintf(p, static_cast<size_t>(end - p), "B frame %p (%u B, map %s, B bones %d..%d):",
                       reinterpret_cast<void*>(F), m.bytes, m.src == 1 ? "engine table" : "track match",
                       g_sim.b_lo.load(std::memory_order_relaxed), g_sim.b_hi.load(std::memory_order_relaxed));
    for (int s = 0; s < 2 && p < end; ++s) {
        const int b = smp[s];
        if (b < 0) continue;
        float rb[4] = {}, tb[3] = {}, ra[4] = {}, ta[3] = {}, oq[4] = {}, ot[3] = {};
        std::memcpy(rb, reinterpret_cast<const void*>(F + uintptr_t(m.r[b]) * 4), 16);
        std::memcpy(tb, reinterpret_cast<const void*>(F + uintptr_t(m.t[b]) * 4), 12);
        std::memcpy(ra, g_sim.a_r[s], 16);
        std::memcpy(ta, g_sim.a_t[s], 12);
        for (uint32_t i = 0; i < f.n; ++i)
            if (f.e[i].bone == b) {
                std::memcpy(oq, f.e[i].lq, 16);
                std::memcpy(ot, f.e[i].lt, 12);
                break;
            }
        p += std::snprintf(p, static_cast<size_t>(end - p), " | bone %d: B r@%u ", b, m.r[b]);
        sim_fmt4(p, end, rb, 4);
        if (p < end) p += std::snprintf(p, static_cast<size_t>(end - p), " t@%u ", m.t[b]);
        sim_fmt4(p, end, tb, 3);
        if (p < end) p += std::snprintf(p, static_cast<size_t>(end - p), "; A r ");
        sim_fmt4(p, end, ra, 4);
        if (p < end) p += std::snprintf(p, static_cast<size_t>(end - p), " t ");
        sim_fmt4(p, end, ta, 3);
        if (p < end) p += std::snprintf(p, static_cast<size_t>(end - p), "; ours r ");
        sim_fmt4(p, end, oq, 4);
        if (p < end) p += std::snprintf(p, static_cast<size_t>(end - p), " t ");
        sim_fmt4(p, end, ot, 3);
    }
    *p = 0;
    g_sim.dump_ready.store(true, std::memory_order_release);
}

// our locals into a layout-B frame through its map: the value rules of inject(), every channel inside its own track
// 2026-12-09 result 17 (simlayers6): only bones our pose sets are written (every other B track keeps GTA's value); an
// all-ones "not set" marker is never overwritten in B (pose_inject_over_bind applies to layout A only); an entry with
// an exact identity rotation and a zero translation is treated as unset and skipped. cand = our posed bones B carries.
uint32_t sim_inject_mapped(uintptr_t F, const SimMap& m, const PoseFrame& f, uint32_t& clipped, uint32_t& cand) {
    uint32_t wrote = 0, no_pose = 0, nan = 0, unset = 0;
    cand = 0;
    for (uint32_t i = 0; i < f.n; ++i) {
        const PoseEntry& e = f.e[i];
        if (e.bone < 0 || static_cast<uint32_t>(e.bone) >= m.total) continue;
        const uint32_t r = m.r[e.bone], t = m.t[e.bone];
        if (r == 0xFFFF && t == 0xFFFF) continue;
        if (!e.inject) {
            ++no_pose;
            continue;
        }
        if (e.lq[0] == 0.0f && e.lq[1] == 0.0f && e.lq[2] == 0.0f && e.lq[3] == 1.0f && e.lt[0] == 0.0f &&
            e.lt[1] == 0.0f && e.lt[2] == 0.0f) {
            ++unset;
            continue;
        }
        ++cand;
        const uint8_t fit = m.fit[e.bone];
        if (r != 0xFFFF) {
            if (!(fit & 1)) {
                ++clipped;
                g_sim.b_room.fetch_add(1, std::memory_order_relaxed);
            } else {
                float* q = reinterpret_cast<float*>(F + uintptr_t(r) * 4);
                const float qq = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
                if (!std::isfinite(qq) || qq > 3.0f) {
                    ++nan;
                } else if (qq >= 0.8f && qq <= 1.2f) {
                    for (int k = 0; k < 4; ++k) q[k] = e.lq[k];
                    ++wrote;
                } else {
                    g_sim.b_val_q.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
        if (t != 0xFFFF) {
            if (!(fit & 2)) {
                ++clipped;
                g_sim.b_room.fetch_add(1, std::memory_order_relaxed);
            } else {
                float* v = reinterpret_cast<float*>(F + uintptr_t(t) * 4);
                const float tl = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
                if (!std::isfinite(tl)) {
                    ++nan;
                } else if (tl <= 2500.0f) {
                    for (int k = 0; k < 3; ++k) v[k] = e.lt[k];
                    ++wrote;
                } else {
                    g_sim.b_val_t.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
    }
    if (no_pose) g_sim.b_no_pose.fetch_add(no_pose, std::memory_order_relaxed);
    if (nan) g_sim.b_nan.fetch_add(nan, std::memory_order_relaxed);
    if (unset) g_sim.b_unset.fetch_add(unset, std::memory_order_relaxed);
    if (cand) g_sim.b_cand.fetch_add(cand, std::memory_order_relaxed);
    return wrote;
}

thread_local int tl_sim_path = 0;  // lean: the path of the current job (see g_sim.p_sum)

void sim_inject(uintptr_t F, uintptr_t fd, uintptr_t dir, bool is_src, int64_t lag_qpc, int64_t qpf) noexcept {
    const uintptr_t idx = g_h.player_idx.load(std::memory_order_relaxed);
    uint32_t fsize = 0;
    uintptr_t table = 0;
    if (!sim_ptr(fd)) {
        g_sim.sk_layout.fetch_add(1, std::memory_order_relaxed);
        sim_bad("job+0x30 (frame layout)", fd);
        return;
    }
    __try {
        std::memcpy(&fsize, reinterpret_cast<const void*>(fd + 0x34), 4);
        std::memcpy(&table, reinterpret_cast<const void*>(dir + 0x88), 8);  // 0x05089470's cached table object
    } __except (sim_filter(GetExceptionInformation())) {
        sim_fault();
        return;
    }
    if (fsize < 64 || fsize > 0x100000) {
        g_sim.sk_layout.fetch_add(1, std::memory_order_relaxed);
        sim_bad("frame size [job+0x30]+0x34", fsize);
        return;
    }
    // layout A: this director's own layout when its cached table is the player's writer table
    if (idx && sim_ptr(table) && table + 0x20 == idx) g_sim.layout_a.store(dir + 8, std::memory_order_relaxed);
    const uintptr_t A = g_sim.layout_a.load(std::memory_order_relaxed);
    if (!A) {
        g_sim.sk_layout.fetch_add(1, std::memory_order_relaxed);  // the writer table's layout is not known yet
        return;
    }
    // 2026-12-09 lean (garments result 16): no lag gate any more. A cloth step left unfed because the writer ran
    // more than kSimMaxLagMs earlier solved against GTA's standing pose for that step: the "lag 1-4" a second of the
    // simlayers3/4 logs, a likely source of the ~1 Hz reset. Our pose is at most kStaleMs old (checked below), always
    // closer than GTA's: feed it and only count the late ones.
    if (lag_qpc < 0 || lag_qpc * 1000 > static_cast<int64_t>(kSimMaxLagMs) * qpf)
        g_sim.sk_lag.fetch_add(1, std::memory_order_relaxed);
    if (g_h.reading.exchange(1, std::memory_order_acquire)) {
        g_sim.busy.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    __try {
        const uintptr_t S = g_h.skel.load(std::memory_order_relaxed);
        take_front();
        const PoseFrame& f = g_h.frames[g_h.front];
        if (!S || !idx || f.skel != S || f.n == 0 || GetTickCount64() - f.made_ms > kStaleMs) {
            g_sim.stale.fetch_add(1, std::memory_order_relaxed);
        } else if (fd == A) {
            tl_sim_path = 1;
            g_sim.frame_bytes.store(fsize, std::memory_order_relaxed);
            for (int k = 0; k < 2; ++k) {  // the dump's A values: GTA's, read before our write
                const int b = g_sim.s_bone[k].load(std::memory_order_relaxed);
                if (b < 0 || static_cast<uint32_t>(b) >= f.total) continue;
                uint16_t e[3];
                std::memcpy(e, reinterpret_cast<const void*>(idx + uintptr_t(b) * 12), 6);
                if (!(e[1] & 0x8000u) && (size_t(e[1]) + 4) * 4 <= fsize)
                    std::memcpy(g_sim.a_r[k], reinterpret_cast<const void*>(F + uintptr_t(e[1]) * 4), 16);
                if (!(e[0] & 0x8000u) && (size_t(e[0]) + 3) * 4 <= fsize)
                    std::memcpy(g_sim.a_t[k], reinterpret_cast<const void*>(F + uintptr_t(e[0]) * 4), 12);
            }
            uint32_t clipped = 0;
            const bool ok = inject(S, F, idx, f, fsize, &clipped);
            g_sim.tab_bytes.store(uint64_t(g_h.tab_floats) * 4, std::memory_order_relaxed);
            if (ok) {
                g_sim.injected.fetch_add(1, std::memory_order_relaxed);
                if (is_src) g_sim.inj_src.fetch_add(1, std::memory_order_relaxed);
            } else {
                g_sim.sk_table.fetch_add(1, std::memory_order_relaxed);
                g_sim.tab_bytes.store(uint64_t(g_h.tab_floats) * 4, std::memory_order_relaxed);
            }
            if (clipped) g_sim.clipped.fetch_add(clipped, std::memory_order_relaxed);
        } else {
            tl_sim_path = 2;
            g_sim.b_bytes.store(fsize, std::memory_order_relaxed);
            const uintptr_t etab = fd == dir + 8 && sim_ptr(table) ? table + 0x20 : 0;  // B's own engine table
            const SimMap* m = sim_map_for(fd, A, idx, etab, f.total);
            if (!m) {
                g_sim.sk_map.fetch_add(1, std::memory_order_relaxed);
            } else {
                sim_dump(F, *m, f);
                uint32_t clipped = 0, cand = 0;
                const uint32_t w = sim_inject_mapped(F, *m, f, clipped, cand);
                if (w) g_sim.injected_b.fetch_add(1, std::memory_order_relaxed);
                else g_sim.sk_map.fetch_add(1, std::memory_order_relaxed);
                if (!cand) g_sim.b_no_overlap.fetch_add(1, std::memory_order_relaxed);  // result 17: the job reason
                g_sim.b_channels.fetch_add(w, std::memory_order_relaxed);
                if (clipped) g_sim.clipped.fetch_add(clipped, std::memory_order_relaxed);
            }
        }
        g_h.reading.store(0, std::memory_order_release);
    } __except (sim_filter(GetExceptionInformation())) {
        sim_fault();
        g_h.reading.store(0);
    }
}

// the job record's fields, guarded; false = a fault
bool sim_read_rec(uintptr_t rec, uintptr_t& F, uintptr_t& fd, uintptr_t& dir, uintptr_t& owner, uintptr_t& Sd) noexcept {
    __try {
        std::memcpy(&F, reinterpret_cast<const void*>(rec + 0x28), 8);
        std::memcpy(&fd, reinterpret_cast<const void*>(rec + 0x30), 8);
        std::memcpy(&dir, reinterpret_cast<const void*>(rec + 0x38), 8);
        std::memcpy(&owner, reinterpret_cast<const void*>(rec + 0x40), 8);
        if (sim_ptr(dir)) Sd = sim_dir_skel(dir);
        else if (dir) sim_bad("job+0x38 (director)", dir);
    } __except (sim_filter(GetExceptionInformation())) {
        sim_fault();
        return false;
    }
    return true;
}

bool sim_try_weights(uintptr_t owner, bool zero) noexcept {
    __try {
        sim_weights(owner, zero);
    } __except (sim_filter(GetExceptionInformation())) {
        sim_fault();
        return false;
    }
    return true;
}

// the player's part of the detour; false = a fault (this job is skipped by the hook; the game's job still runs)
bool sim_player(uintptr_t rec, bool& freeze_now) noexcept {
    freeze_now = false;
    uintptr_t F = 0, fd = 0, dir = 0, owner = 0, Sd = 0;
    if (!sim_read_rec(rec, F, fd, dir, owner, Sd)) return false;
    const uintptr_t S = g_h.skel.load(std::memory_order_relaxed);
    if (!Sd || !S || Sd != S) return true;
    tl_sim_path = 3;
    g_sim.player.fetch_add(1, std::memory_order_relaxed);
    g_sim.player_dir.store(dir, std::memory_order_relaxed);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const int64_t wq = g_sim.writer_qpc.load(std::memory_order_relaxed);
    const int64_t lag = wq ? now.QuadPart - wq : -1;
    if (wq) {
        const int64_t dt = now.QuadPart - wq;  // > 0: the player's last writer ran before this cloth job
        if (dt < g_sim.dt_min.load(std::memory_order_relaxed)) g_sim.dt_min.store(dt, std::memory_order_relaxed);
        if (dt > g_sim.dt_max.load(std::memory_order_relaxed)) g_sim.dt_max.store(dt, std::memory_order_relaxed);
    }
    const bool is_src = F && F == g_h.player_src.load(std::memory_order_relaxed);
    if (is_src) g_sim.same_src.fetch_add(1, std::memory_order_relaxed);
    if (sim_ptr(owner)) {
        if (!sim_try_weights(owner, g_sim.weight0.load(std::memory_order_relaxed))) return false;
    } else {
        sim_bad("job+0x40 (secmo owner)", owner);
    }
    if (g_sim.freeze.load(std::memory_order_relaxed)) {
        freeze_now = true;
        return true;
    }
    if (g_sim.feed.load(std::memory_order_relaxed)) {
        if (sim_ptr(F, 16)) {
            LARGE_INTEGER fq;
            QueryPerformanceFrequency(&fq);
            sim_inject(F, fd, dir, is_src, lag, fq.QuadPart);
        }
        else sim_bad("job+0x28 (frame)", F);
    }
    return true;
}

uint64_t __fastcall sim_detour(uintptr_t rec) {
    if (g_sim.on.load(std::memory_order_relaxed) && !g_sim.off.load(std::memory_order_relaxed)) {
        g_sim.calls.fetch_add(1, std::memory_order_relaxed);
        bool freeze_now = false;
        const uint64_t q0 = qpc_now();
        tl_sim_path = 0;
        struct Timer {  // lean: our part of the job (player match, feed), every call, per path (result 17)
            uint64_t q0;
            ~Timer() {
                const uint64_t d = qpc_now() - q0;
                g_sim.t_sum.fetch_add(d, std::memory_order_relaxed);
                g_sim.t_n.fetch_add(1, std::memory_order_relaxed);
                uint64_t m = g_sim.t_max.load(std::memory_order_relaxed);
                while (d > m && !g_sim.t_max.compare_exchange_weak(m, d, std::memory_order_relaxed)) {
                }
                const int k = tl_sim_path & 3;
                g_sim.p_sum[k].fetch_add(d, std::memory_order_relaxed);
                g_sim.p_n[k].fetch_add(1, std::memory_order_relaxed);
                m = g_sim.p_max[k].load(std::memory_order_relaxed);
                while (d > m && !g_sim.p_max[k].compare_exchange_weak(m, d, std::memory_order_relaxed)) {
                }
            }
        } timer{q0};
        if (!sim_ptr(rec)) {
            sim_bad("job record", rec);
        } else if (!sim_player(rec, freeze_now)) {
            g_sim.skipped.fetch_add(1, std::memory_order_relaxed);
        } else if (freeze_now) {
            g_sim.frozen.fetch_add(1, std::memory_order_relaxed);
            return 1;  // A/B: no cloth step for the player this frame (the job's body always returns 1)
        }
    }
    return g_sim.tramp(rec);
}

bool sim_hook_install(std::string& msg) {
    if (g_sim.installed) return msg = "already installed", true;
    std::string why;
    if (!ready(why)) return msg = why, false;
    const uintptr_t t = g_base + kSimRva;
    if (!same_bytes(t, kSimSig, sizeof(kSimSig)))
        return msg = "signature mismatch at the cloth job 0x048B0590 (other build, or patched)", false;
    if (t & 7) return msg = "cloth job entry not 8-aligned", false;
    uint8_t* stub = g_sim.stub ? g_sim.stub : alloc_near(t);
    if (!stub) return msg = "no free page within 2 GB of the image for the cloth stub", false;
    g_sim.stub = stub;
    put_abs_jmp(stub, reinterpret_cast<uintptr_t>(&sim_detour));
    std::memcpy(stub + 0x20, kSimSig, 8);  // push r15, r14, r13, r12
    put_abs_jmp(stub + 0x28, t + 8);
    FlushInstructionCache(GetCurrentProcess(), stub, 0x40);
    g_sim.tramp = reinterpret_cast<SimFn>(stub + 0x20);
    std::memcpy(&g_sim.orig8, kSimSig, 8);
    const int64_t rel = static_cast<int64_t>(reinterpret_cast<uintptr_t>(stub)) - static_cast<int64_t>(t + 5);
    if (rel < INT32_MIN || rel > INT32_MAX) return msg = "cloth stub out of rel32 range", false;
    uint8_t patch[8] = {0xE9, 0, 0, 0, 0, 0xCC, 0xCC, 0xCC};
    const int32_t r32 = static_cast<int32_t>(rel);
    std::memcpy(patch + 1, &r32, 4);
    uint64_t v = 0;
    std::memcpy(&v, patch, 8);
    g_sim.target = t;
    if (!store8(t, v)) return msg = "cloth job patch write failed", false;
    uint8_t now[8] = {};
    read_bytes(t, now, 8);
    g_sim.installed = std::memcmp(now, patch, 8) == 0;
    char b[200];
    std::snprintf(b, sizeof(b), "cloth job detour at image+0x%08llX (stub %p)%s", static_cast<unsigned long long>(kSimRva),
                  static_cast<void*>(stub), g_sim.installed ? "" : " READBACK MISMATCH");
    msg = b;
    return g_sim.installed;
}

void sim_note_writer() noexcept {
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    g_sim.writer_qpc.store(q.QuadPart, std::memory_order_relaxed);
}

// weight0 undo from the tick (ride end): the saved weight bytes back where they still read 0; SEH (the items may be gone)
uint32_t sim_restore() noexcept {
    uint32_t n = 0;
    for (uint32_t j = 0; j < kSimSaved; ++j) {
        const uintptr_t at = g_sim.saved_at[j].exchange(0, std::memory_order_relaxed);
        if (!at) continue;
        __try {
            uint8_t* w = reinterpret_cast<uint8_t*>(at);
            if (*w == 0) *w = g_sim.saved_v[j];
            ++n;
        } __except (sim_filter(GetExceptionInformation())) {
        }
    }
    return n;
}

void sim_set_dump_every(bool on) { g_sim.dump_every.store(on); }

void lean_perf(LeanPerf& o) {
    LARGE_INTEGER fq;
    QueryPerformanceFrequency(&fq);
    const double us = 1e6 / static_cast<double>(fq.QuadPart);
    o.cloth_n = g_sim.t_n.exchange(0);
    o.cloth_avg_us = o.cloth_n ? static_cast<double>(g_sim.t_sum.exchange(0)) * us / static_cast<double>(o.cloth_n) : 0;
    o.cloth_max_us = static_cast<double>(g_sim.t_max.exchange(0)) * us;
    for (int k = 0; k < 4; ++k) {
        o.path_n[k] = g_sim.p_n[k].exchange(0);
        o.path_avg_us[k] =
            o.path_n[k] ? static_cast<double>(g_sim.p_sum[k].exchange(0)) * us / static_cast<double>(o.path_n[k]) : 0;
        o.path_max_us[k] = static_cast<double>(g_sim.p_max[k].exchange(0)) * us;
    }
    o.writer_n = g_h.l_n.exchange(0);
    o.writer_avg_us = o.writer_n ? static_cast<double>(g_h.l_sum.exchange(0)) * us / static_cast<double>(o.writer_n) : 0;
    o.writer_max_us = static_cast<double>(g_h.l_max.exchange(0)) * us;
}

bool sim_take_dump(std::string& out) {
    if (!g_sim.dump_ready.load(std::memory_order_acquire)) return false;
    out = g_sim.dump;
    g_sim.dump_ready.store(false, std::memory_order_release);
    return true;
}

void sim_hook_uninstall() {
    if (!g_sim.installed) return;
    store8(g_sim.target, g_sim.orig8);
    g_sim.installed = false;  // stub stays allocated (a worker may be inside the trampoline)
}

void sim_config(bool on, bool feed, bool freeze, bool weight0) {
    g_sim.on.store(on);
    g_sim.feed.store(feed);
    g_sim.freeze.store(freeze);
    g_sim.weight0.store(weight0 && on);
}

void sim_stats(SimStats& o) {
    o.installed = g_sim.installed;
    o.off = g_sim.off.load();
    o.player_dir = g_sim.player_dir.load();
    o.calls = g_sim.calls.exchange(0);
    o.player = g_sim.player.exchange(0);
    o.injected = g_sim.injected.exchange(0);
    o.stale = g_sim.stale.exchange(0);
    o.busy = g_sim.busy.exchange(0);
    o.frozen = g_sim.frozen.exchange(0);
    o.same_src = g_sim.same_src.exchange(0);
    o.zeroed = g_sim.zeroed.exchange(0);
    o.zero_read = g_sim.zero_read.exchange(0);
    o.restored = g_sim.restored.exchange(0);
    o.items = g_sim.items.load();
    o.faults = g_sim.faults.load();
    o.inj_src = g_sim.inj_src.exchange(0);
    o.sk_layout = g_sim.sk_layout.exchange(0);
    o.sk_lag = g_sim.sk_lag.exchange(0);
    o.sk_table = g_sim.sk_table.exchange(0);
    o.clipped = g_sim.clipped.exchange(0);
    o.frame_bytes = g_sim.frame_bytes.load();
    o.tab_bytes = g_sim.tab_bytes.load();
    o.layout_a = g_sim.layout_a.load();
    o.b_layout = g_sim.b_layout.load();
    o.b_bytes = g_sim.b_bytes.load();
    o.b_tracks = g_sim.b_tracks.load();
    o.b_mapped_r = g_sim.b_mapped_r.load();
    o.b_mapped_t = g_sim.b_mapped_t.load();
    o.injected_b = g_sim.injected_b.exchange(0);
    o.b_channels = g_sim.b_channels.exchange(0);
    o.sk_map = g_sim.sk_map.exchange(0);
    o.maps_built = g_sim.maps_built.load();
    o.b_src = g_sim.b_src.load();
    o.b_room = g_sim.b_room.exchange(0);
    o.b_val_q = g_sim.b_val_q.exchange(0);
    o.b_val_t = g_sim.b_val_t.exchange(0);
    o.b_no_overlap = g_sim.b_no_overlap.exchange(0);
    o.b_no_pose = g_sim.b_no_pose.exchange(0);
    o.b_nan = g_sim.b_nan.exchange(0);
    o.b_unset = g_sim.b_unset.exchange(0);
    o.b_cand = g_sim.b_cand.exchange(0);
    o.b_lo = g_sim.b_lo.load();
    o.b_hi = g_sim.b_hi.load();
    o.skipped = g_sim.skipped.exchange(0);
    o.bad = g_sim.bad.exchange(0);
    o.bad_field = g_sim.bad_field.load(std::memory_order_acquire);
    o.bad_value = g_sim.bad_value.load();
    LARGE_INTEGER fq;
    QueryPerformanceFrequency(&fq);
    const int64_t mn = g_sim.dt_min.exchange(INT64_MAX), mx = g_sim.dt_max.exchange(INT64_MIN);
    o.dt_min_us = mn == INT64_MAX ? -1.0 : static_cast<double>(mn) * 1e6 / static_cast<double>(fq.QuadPart);
    o.dt_max_us = mx == INT64_MIN ? -1.0 : static_cast<double>(mx) * 1e6 / static_cast<double>(fq.QuadPart);
    o.fault = g_sim.fault[0] ? g_sim.fault : nullptr;
}

void frag_stats(FragStats& o) {
    o.installed = g_frag.installed;
    o.off = g_frag.off.load();
    o.calls = g_frag.calls.load();
    o.player = g_frag.player.exchange(0);
    o.restored = g_frag.restored.exchange(0);
    o.stale = g_frag.stale.exchange(0);
    o.changed = g_frag.changed.exchange(0);
    o.max_cm = static_cast<float>(g_frag.max_um.exchange(0)) * 1e-4f;
    o.fault = g_frag.fault;
}

void pal_stats(PalStats& o) {
    o.installed = g_pal.installed;
    o.calls = g_pal.calls.load();
    o.player = g_pal.player.exchange(0);
    o.linked = g_pal.linked.exchange(0);
    o.shared = g_pal.shared.exchange(0);
    o.applied = g_pal.applied.exchange(0);
    o.checked = g_pal.checked.exchange(0);
    o.held = g_pal.held.exchange(0);
    o.max_cm = static_cast<float>(g_pal.max_um.exchange(0)) * 1e-4f;
    o.fault = g_pal.fault;
}

// 0x04E258F0 (the first call of the default skeleton getter 0x04E258A0): CPed -> fragment instance (ECS component
// +0x18 for type 2/3 entities, else ped+0x38 when ped+0xB0 & 0x10). 56 48 83 EC 20 0F B6 41 30 48 89 CE 24 FE 3C 02
// 75 1D 8B 8E 9C 00 00 00 (no RIP operand; the callee 0x04E25990 reads its tables RIP-relative).
uintptr_t frag_inst(uintptr_t ped) {
    static int ok = 0;
    constexpr uintptr_t kRva = 0x04E258F0;
    static const uint8_t sig[] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xB6, 0x41, 0x30, 0x48, 0x89, 0xCE,
                                  0x24, 0xFE, 0x3C, 0x02, 0x75, 0x1D, 0x8B, 0x8E, 0x9C, 0x00, 0x00, 0x00};
    std::string why;
    if (!ped || !ready(why)) return 0;
    if (ok == 0) ok = same_bytes(g_base + kRva, sig, sizeof(sig)) ? 1 : -1;
    if (ok < 0) return 0;
    uintptr_t r = 0;
    if (!call_getter(g_base + kRva, ped, &r)) {
        ok = -1;
        return 0;
    }
    return r;
}

// ---- 2026-12-09 garments2: public side (render copy fix, render-player gate, A/B probe) ----
void clone_config(bool on) { g_clone_on.store(on); }
bool clone_on() { return g_clone_on.load(); }

void clone_stats(CloneStats& o) {
    o.on = g_clone_on.load();
    o.off = g_cl.off.load();
    o.matched = g_cl.matched.exchange(0);
    o.stack = g_cl.stack.exchange(0);
    o.heap = g_cl.heap.exchange(0);
    o.applied = g_cl.applied.exchange(0);
    o.stale = g_cl.stale.exchange(0);
    o.layout = g_cl.layout.exchange(0);
    o.before_cm = static_cast<float>(g_cl.before_um.exchange(0)) * 1e-4f;
    o.after_cm = static_cast<float>(g_cl.after_um.exchange(0)) * 1e-4f;
    o.before_slot = g_cl.before_slot.exchange(-1);
    o.nchain = std::min<uint32_t>(g_cl.nchain.load(), 6);
    for (uint32_t i = 0; i < o.nchain; ++i) o.chain[i] = g_cl.chain[i];
    o.fault = g_cl.fault[0] ? g_cl.fault : nullptr;
}

// [ghidra] 0x0527F5C0 gate(entity, a, b, c): cmp [rip -> image+0xA02DFD0], rcx; ...; lea rdx, [rip -> image+0x98C15A0];
// returns byte [rdx + a + 2b + 8c + 4]. 0x035B3B30 calls gate(entity, 0, 0, 0) before the render copy 0x035B6940.
bool render_gate(uintptr_t ped, RenderGate& g) {
    g = RenderGate{};
    std::string why;
    if (!ready(why)) return false;
    constexpr uintptr_t kGateRva = 0x0527F5C0, kPlayerRva = 0x0A02DFD0, kFlagsRva = 0x098C15A0;
    uint8_t c[0x1A] = {};
    if (!read_bytes(g_base + kGateRva, c, sizeof(c))) return false;
    int32_t d1 = 0, d2 = 0;
    std::memcpy(&d1, c + 3, 4);
    std::memcpy(&d2, c + 0x16, 4);
    g.code_ok = c[0] == 0x48 && c[1] == 0x39 && c[2] == 0x0D && kGateRva + 7 + static_cast<int64_t>(d1) == kPlayerRva &&
                c[0x13] == 0x48 && c[0x14] == 0x8D && c[0x15] == 0x15 &&
                kGateRva + 0x1A + static_cast<int64_t>(d2) == kFlagsRva;
    if (!g.code_ok) return true;
    uintptr_t rp = 0;
    uint8_t fl = 0, p31 = 0;
    g.read_ok = read_bytes(g_base + kPlayerRva, &rp, 8) && read_bytes(g_base + kFlagsRva + 4, &fl, 1) &&
                (!ped || read_bytes(ped + 0x31, &p31, 1));
    g.render_player = rp;
    g.flag = fl;
    g.ped31 = p31;
    return true;
}

void probe_config(int part, int target, float cm) {
    g_probe_part.store(part);
    g_probe_target.store(target ? 1 : 0);
    g_probe_cm.store(cm);
}
int probe_part() { return g_probe_part.load(); }
int probe_target() { return g_probe_target.load(); }
float probe_cm() { return g_probe_cm.load(); }

// tick: slot -> part (global bone ranges by part) and part roots (parent in another part / none), for p.skel
void probe_map(const Pose& p) {
    if (!p.skel || !p.buf || !p.slots || p.slots > kMaxBones || p.total > kMaxBones) return;
    if (g_pm.S.load() == p.skel && g_pm.slots == p.slots) return;
    g_pm.S.store(0, std::memory_order_release);  // hooks stop using the map while it is rebuilt
    std::vector<int16_t> slot(p.total), parent(p.total);
    if (!read_bytes(p.slot_table(), slot.data(), size_t(p.total) * 2) ||
        !read_bytes(p.parent_table(), parent.data(), size_t(p.total) * 2))
        return;
    std::vector<uint8_t> bpart(p.total, 0xFF);
    uint32_t g = 0;
    for (uint32_t i = 0; i < p.parts && i < kMaxParts; ++i)
        for (uint32_t k = 0; k < p.part_bones[i] && g < p.total; ++k) bpart[g++] = static_cast<uint8_t>(i);
    std::memset(g_pm.part, 0xFF, sizeof(g_pm.part));
    std::memset(g_pm.root, 0, sizeof(g_pm.root));
    for (uint32_t b = 0; b < p.total; ++b) {
        const int sl = slot[b];
        if (sl < 0 || static_cast<uint32_t>(sl) >= p.slots) continue;
        g_pm.part[sl] = bpart[b];
        const int par = parent[b];
        g_pm.root[sl] = (par < 0 || static_cast<uint32_t>(par) >= p.total || bpart[par] != bpart[b]) ? 1 : 0;
    }
    g_pm.slots = p.slots;
    g_pm.S.store(p.skel, std::memory_order_release);
}

void probe_stats(ProbeStats& o) {
    o.s = g_probe_s.exchange(0);
    o.copy = g_probe_copy.exchange(0);
    o.slots = g_probe_slots.load();
}

}  // namespace skel
