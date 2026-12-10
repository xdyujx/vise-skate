// vise-skate 2026-12-09 bone watch: see bonewatch.hpp. NOT run in game.

#include "bonewatch.hpp"

#include "pose.hpp"
#include "skeleton.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>
#include <TlHelp32.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace bonewatch {
namespace {

constexpr int kDr = 4;
constexpr int kSlots = 128;  // distinct instruction addresses per register

struct Hit {
    std::atomic<uint64_t> rip{0};
    std::atomic<uint32_t> count{0};
    std::atomic<uint32_t> tid{0};
    std::atomic<uint64_t> value{0};  // the 8 watched bytes right after the access
    std::atomic<uint64_t> caller[4];  // return addresses (unwound) at the first hit
    // bone A only (DR0 / DR1): the record's z and rotation (not watched) vs our post-pass snapshot at the access
    std::atomic<uint32_t> cmp{0}, ours{0};
    std::atomic<uint64_t> sum_um{0}, max_um{0}, sum_age_us{0};
    std::atomic<uint64_t> regs[4];  // rcx, rdx, rdi, rsi at the first hit (a copy's source / destination)
};

struct Table {
    Hit hit[kSlots];
    std::atomic<uint32_t> total{0}, dropped{0};
};

// handler state: plain globals, read by the VEH on any thread
Table g_tab[kDr];
std::atomic<uintptr_t> g_addr[kDr];
std::atomic<int> g_live{0};       // 1 while the registers are set (the handler records)
std::atomic<int> g_ever{0};       // 1 once armed: the handler then owns every DR0-3 single-step trap
std::atomic<uint32_t> g_reads{0};  // DR1 hits without DR0 (reads of bone A)
// buffer moves: the pose buffer (S+0) is reallocated about once a second (2026-12-09 run 1): the bone addresses are
// re-targeted to the new buffer (same offsets) by the trapping thread at once and by the worker on every thread
std::atomic<uintptr_t> g_S{0}, g_buf{0}, g_off0{0}, g_off2{0};
std::atomic<uint32_t> g_gen{0}, g_stale{0};
std::atomic<int> g_slot_a{-1};
std::atomic<int> g_mode{0};  // 0: skeleton S records; 1: the anim output frame's tracks (the frame moves with src)
LARGE_INTEGER g_qpf;

// bone A's object record (watch address - 0x10): quaternion at +0 and z at +0x18 are outside the watched 8 bytes
void compare_ours(Hit& e) {
    const uintptr_t a = g_addr[0].load(std::memory_order_relaxed);
    const uintptr_t buf = g_buf.load(std::memory_order_relaxed);
    if (!a || !buf) return;
    float sq[4], st[3];
    uint64_t sqpc = 0;
    if (!skel::full_snap_object(buf, g_slot_a.load(std::memory_order_relaxed), sq, st, sqpc)) return;
    float q[4], z = 0;
    std::memcpy(q, reinterpret_cast<const void*>(a - 0x10), 16);
    std::memcpy(&z, reinterpret_cast<const void*>(a + 0x08), 4);
    const float dz = std::fabs(z - st[2]);
    const float dot = std::fabs(q[0] * sq[0] + q[1] * sq[1] + q[2] * sq[2] + q[3] * sq[3]);
    if (!std::isfinite(dz) || !std::isfinite(dot)) return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const uint64_t age_us = g_qpf.QuadPart ? static_cast<uint64_t>(now.QuadPart - sqpc) * 1000000ull / g_qpf.QuadPart : 0;
    const uint64_t um = static_cast<uint64_t>(dz * 1e6f);
    e.cmp.fetch_add(1, std::memory_order_relaxed);
    if (dz < 0.001f && dot > 0.9999f) e.ours.fetch_add(1, std::memory_order_relaxed);
    e.sum_um.fetch_add(um, std::memory_order_relaxed);
    e.sum_age_us.fetch_add(age_us, std::memory_order_relaxed);
    uint64_t m = e.max_um.load(std::memory_order_relaxed);
    while (um > m && !e.max_um.compare_exchange_weak(m, um)) {
    }
}
struct Move {
    std::atomic<uint64_t> qpc{0}, from{0}, to{0}, rip{0};
};
Move g_moves[64];
std::atomic<uint32_t> g_nmoves{0};

void note_move(uintptr_t from, uintptr_t to, uint64_t rip) {
    const uint32_t k = g_nmoves.fetch_add(1);
    if (k < 64) {
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        g_moves[k].qpc.store(static_cast<uint64_t>(q.QuadPart)), g_moves[k].from.store(from);
        g_moves[k].to.store(to), g_moves[k].rip.store(rip);
    }
    g_addr[0].store(to + g_off0.load()), g_addr[1].store(to + g_off0.load()), g_addr[2].store(to + g_off2.load());
    g_gen.fetch_add(1);
}

// up to 4 callers of the trapping frame, unwound from a copy of its context (no allocation; SEH-guarded)
void unwind_callers(const CONTEXT* src, std::atomic<uint64_t>* out) {
    CONTEXT c = *src;
    __try {
        for (int i = 0; i < 4; ++i) {
            DWORD64 base = 0;
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
            if (!fn) {  // leaf: return address at [rsp]
                c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
                c.Rsp += 8;
            } else {
                PVOID hd = nullptr;
                DWORD64 est = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &hd, &est, nullptr);
            }
            if (!c.Rip) break;
            out[i].store(c.Rip, std::memory_order_relaxed);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}
PVOID g_veh = nullptr;

void record(int dr, uint64_t rip, const CONTEXT* ctx) {
    Table& t = g_tab[dr];
    t.total.fetch_add(1, std::memory_order_relaxed);
    const uint32_t h = static_cast<uint32_t>((rip >> 2) * 2654435761u) % kSlots;
    for (int k = 0; k < kSlots; ++k) {
        Hit& e = t.hit[(h + k) % kSlots];
        uint64_t cur = e.rip.load(std::memory_order_relaxed);
        if (cur == 0) {
            uint64_t zero = 0;
            if (e.rip.compare_exchange_strong(zero, rip)) cur = rip;
            else cur = zero;
        }
        if (cur == rip) {
            if (e.count.fetch_add(1, std::memory_order_relaxed) == 0) {
                e.regs[0].store(ctx->Rcx, std::memory_order_relaxed), e.regs[1].store(ctx->Rdx, std::memory_order_relaxed);
                e.regs[2].store(ctx->Rdi, std::memory_order_relaxed), e.regs[3].store(ctx->Rsi, std::memory_order_relaxed);
                unwind_callers(ctx, e.caller);
            }
            if (dr <= 1 && g_mode.load(std::memory_order_relaxed) == 0) compare_ours(e);
            e.tid.store(GetCurrentThreadId(), std::memory_order_relaxed);
            // the value only for the WRITE-only registers: reading a read/write-watched address here trips the
            // breakpoint again inside this handler, recursively (2026-12-09: frame mode's DR2 is read/write: two
            // crashes by stack overflow in the exception dispatcher)
            if (dr == 3 || (dr == 2 && g_mode.load(std::memory_order_relaxed) == 0)) {
                const uintptr_t a = g_addr[dr].load(std::memory_order_relaxed);
                uint64_t v = 0;
                if (a) std::memcpy(&v, reinterpret_cast<const void*>(a), 8);
                e.value.store(v, std::memory_order_relaxed);
            }
            return;
        }
    }
    t.dropped.fetch_add(1, std::memory_order_relaxed);
}

LONG CALLBACK veh(EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord) return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = ep->ContextRecord;
    const DWORD64 bits = c->Dr6 & 0xF;
    if (!bits || !g_ever.load(std::memory_order_relaxed)) return EXCEPTION_CONTINUE_SEARCH;
    if (g_live.load(std::memory_order_relaxed)) {
        const uint64_t rip = c->Rip;  // data breakpoints trap after the access: the next instruction
        if ((bits & 8) && g_mode.load(std::memory_order_relaxed) != 0) {
            record(3, rip, c);
        } else if (bits & 8) {
            record(3, rip, c);
            const uintptr_t S = g_S.load(std::memory_order_relaxed);
            const uintptr_t nb = S ? *reinterpret_cast<const volatile uintptr_t*>(S) : 0;
            uintptr_t ob = g_buf.load(std::memory_order_relaxed);
            if (nb && nb != ob && g_buf.compare_exchange_strong(ob, nb)) note_move(ob, nb, rip);
        }
        const uintptr_t a0 = g_addr[0].load(std::memory_order_relaxed);
        if (c->Dr0 != a0) {  // this thread still watches the old buffer: re-target, drop the stale hit
            if (bits & 7) g_stale.fetch_add(1, std::memory_order_relaxed);
            c->Dr0 = a0, c->Dr1 = a0, c->Dr2 = g_addr[2].load(std::memory_order_relaxed);
        } else {
            if (bits & 1) record(0, rip, c);
            if ((bits & 2) && !(bits & 1)) {
                record(1, rip, c);
                g_reads.fetch_add(1, std::memory_order_relaxed);
            }
            if (bits & 4) record(2, rip, c);
        }
    } else {
        c->Dr7 &= ~0xFFFF00FFull;  // a late trap after disarm: switch this thread's registers off
    }
    c->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

struct State {
    const vise_host_api_v1* host = nullptr;
    std::wstring ini;
    std::string bone = "GM_U01_C_Spine3_CF";
    uint32_t seconds = 5;
    std::atomic<int> request{0};  // 1 skeleton run, 2 anim frame run
    int mode = 0, bone_a = -1, bone_b = -1;
    uint32_t len_b = 8;
    // worker
    std::thread worker;
    std::atomic<int> phase{0};  // 0 idle, 1 running, 2 done (tick logs and joins)
    uint32_t threads = 0, set_ok = 0, skipped_busy = 0, failed = 0, cleared = 0;
    uintptr_t s_buf_before = 0, s_buf_after = 0, S = 0;
    int slot_a = -1, slot_h = -1;
    uint32_t len_a = 8;
    uint32_t rearms = 0;
};

State& St() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = St();
    if (!s.host) return;
    char buf[1600];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] bonewatch: ") + buf);
}

DWORD64 dr7_value(uint32_t len_a) {
    // RW: 01 write, 11 read/write; LEN: 00 1 B, 01 2 B, 11 4 B, 10 8 B
    const DWORD64 lenA = len_a == 8 ? 2 : (len_a == 4 ? 3 : 0);
    if (g_mode.load() != 0) {  // frame mode: DR2 read/write on bone B's rotation track (length St().len_b)
        const uint32_t lb = St().len_b;
        const DWORD64 lenB = lb == 8 ? 2 : (lb == 4 ? 3 : 0);
        DWORD64 v = 1ull << 0 | 1ull << 2 | 1ull << 4 | 1ull << 6;
        v |= (1ull | lenA << 2) << 16;
        v |= (3ull | lenA << 2) << 20;
        v |= (3ull | lenB << 2) << 24;
        v |= (1ull | 2ull << 2) << 28;
        return v;
    }
    DWORD64 v = 0;
    v |= 1ull << 0 | 1ull << 2 | 1ull << 4 | 1ull << 6;  // L0-L3
    v |= (1ull | lenA << 2) << 16;                        // DR0 write
    v |= (3ull | lenA << 2) << 20;                        // DR1 read/write
    v |= (1ull | 2ull << 2) << 24;                        // DR2 write, 8 B (head translation)
    v |= (1ull | 2ull << 2) << 28;                        // DR3 write, 8 B (S+0)
    return v;
}

// set (arm) or clear the debug registers on every thread of the process but this one. One thread suspended at a
// time; between Suspend and Resume only Get/SetThreadContext (no heap use here).
void apply_all(const std::vector<DWORD>& tids, bool arm, DWORD64 dr7, const uintptr_t a[kDr], uint32_t& ok,
               uint32_t& busy, uint32_t& fail) {
    const DWORD self = GetCurrentThreadId();
    for (DWORD tid : tids) {
        if (tid == self) continue;
        HANDLE th = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, tid);
        if (!th) {
            ++fail;
            continue;
        }
        if (SuspendThread(th) == static_cast<DWORD>(-1)) {
            CloseHandle(th);
            ++fail;
            continue;
        }
        CONTEXT c;
        std::memset(&c, 0, sizeof(c));
        c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        bool done = false;
        if (GetThreadContext(th, &c)) {
            if (arm) {
                if ((c.Dr7 & 0xFF) && c.Dr3 != a[3]) {
                    ++busy;  // someone else's debug registers: leave this thread alone
                } else {
                    c.Dr0 = a[0], c.Dr1 = a[1], c.Dr2 = a[2], c.Dr3 = a[3], c.Dr6 = 0, c.Dr7 = dr7;
                    done = SetThreadContext(th, &c) != 0;
                    if (done) ++ok; else ++fail;
                }
            } else if ((c.Dr7 & 0xFF) && c.Dr3 == a[3]) {
                c.Dr0 = c.Dr1 = c.Dr2 = c.Dr3 = 0, c.Dr6 = 0, c.Dr7 = 0;
                if (SetThreadContext(th, &c)) ++ok; else ++fail;
            }
        } else {
            ++fail;
        }
        ResumeThread(th);
        CloseHandle(th);
    }
}

std::vector<DWORD> thread_ids() {
    std::vector<DWORD> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    THREADENTRY32 te;
    te.dwSize = sizeof(te);
    const DWORD pid = GetCurrentProcessId();
    if (Thread32First(snap, &te))
        do {
            if (te.th32OwnerProcessID == pid) out.push_back(te.th32ThreadID);
            te.dwSize = sizeof(te);
        } while (Thread32Next(snap, &te));
    CloseHandle(snap);
    return out;
}

void run_worker(uintptr_t a0, uintptr_t a2, uintptr_t a3, uintptr_t buf, uint32_t len_a, uint32_t seconds) {
    State& s = St();
    uintptr_t a[kDr] = {a0, a0, a2, a3};
    for (int i = 0; i < kDr; ++i) {
        g_addr[i].store(a[i]);
        for (Hit& h : g_tab[i].hit) {
            h.rip.store(0), h.count.store(0), h.tid.store(0), h.value.store(0);
            for (auto& x : h.caller) x.store(0);
            for (auto& x : h.regs) x.store(0);
            h.cmp.store(0), h.ours.store(0), h.sum_um.store(0), h.max_um.store(0), h.sum_age_us.store(0);
        }
        g_tab[i].total.store(0), g_tab[i].dropped.store(0);
    }
    g_reads.store(0), g_stale.store(0), g_nmoves.store(0), g_gen.store(0);
    g_S.store(a3), g_buf.store(buf), g_off0.store(a0 - buf), g_off2.store(a2 - buf);
    QueryPerformanceFrequency(&g_qpf);
    std::vector<DWORD> tids = thread_ids();
    s.threads = static_cast<uint32_t>(tids.size());
    uint32_t ok = 0, busy = 0, fail = 0;
    g_ever.store(1);
    g_live.store(1);
    apply_all(tids, true, dr7_value(len_a), a, ok, busy, fail);
    s.set_ok = ok, s.skipped_busy = busy, s.failed = fail;
    // follow buffer moves: re-arm every thread when the handler saw one, or when S+0 changed without a trap
    const ULONGLONG end = GetTickCount64() + seconds * 1000ull;
    uint32_t gen = 0;
    s.rearms = 0;
    while (GetTickCount64() < end) {
        Sleep(1);
        if (g_mode.load() != 0) {  // frame mode: follow the anim output frame (the pose hook's latest src)
            uintptr_t ra = 0, ta = 0, rb = 0, tb = 0, src = 0, src2 = 0;
            if (skel::frame_track(s.bone_a, ra, ta, src) && skel::frame_track(s.bone_b, rb, tb, src2) && src == src2 &&
                (ra != g_addr[0].load() || rb != g_addr[2].load())) {
                const uint32_t k = g_nmoves.fetch_add(1);
                if (k < 64) {
                    LARGE_INTEGER q;
                    QueryPerformanceCounter(&q);
                    g_moves[k].qpc.store(static_cast<uint64_t>(q.QuadPart)), g_moves[k].from.store(g_buf.load());
                    g_moves[k].to.store(src), g_moves[k].rip.store(0);
                }
                g_buf.store(src);
                g_addr[0].store(ra), g_addr[1].store(ra), g_addr[2].store(rb);
                g_gen.fetch_add(1);
            }
        } else {
            const uintptr_t nb = *reinterpret_cast<const volatile uintptr_t*>(a3);
            uintptr_t ob = g_buf.load();
            if (nb && nb != ob && g_buf.compare_exchange_strong(ob, nb)) note_move(ob, nb, 0);  // 0 = worker poll
        }
        // frame mode re-arms at most every 200 ms (the frame can move every frame; each re-arm suspends every thread)
        static ULONGLONG last_rearm = 0;
        if (g_gen.load() != gen && (g_mode.load() == 0 || GetTickCount64() - last_rearm >= 200)) {
            last_rearm = GetTickCount64();
            gen = g_gen.load();
            a[0] = a[1] = g_addr[0].load(), a[2] = g_addr[2].load();
            tids = thread_ids();
            uint32_t o2 = 0, b2 = 0, f2 = 0;
            apply_all(tids, true, dr7_value(len_a), a, o2, b2, f2);
            ++s.rearms;
        }
    }
    g_live.store(0);
    uint32_t cok = 0, cb = 0, cf = 0;
    apply_all(tids, false, 0, a, cok, cb, cf);
    s.cleared = cok;
    s.phase.store(2);
}

std::string where(uint64_t rip) {
    HMODULE m = nullptr;
    char b[400];
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(rip), &m) && m) {
        char path[MAX_PATH] = {};
        GetModuleFileNameA(m, path, MAX_PATH);
        const char* name = std::strrchr(path, '\\');
        name = name ? name + 1 : path;
        std::snprintf(b, sizeof(b), "%s+0x%08llX", name,
                      static_cast<unsigned long long>(rip - reinterpret_cast<uint64_t>(m)));
    } else {
        std::snprintf(b, sizeof(b), "0x%016llX (no module)", static_cast<unsigned long long>(rip));
    }
    return b;
}

void log_table(int dr, const char* what) {
    Table& t = g_tab[dr];
    struct Row {
        uint64_t rip;
        uint32_t count, tid;
        uint64_t value;
        uint64_t caller[4];
        uint32_t cmp, ours;
        uint64_t sum_um, max_um, sum_age_us;
        uint64_t regs[4];
    };
    std::vector<Row> rows;
    for (Hit& h : t.hit) {
        const uint64_t r = h.rip.load();
        if (r) rows.push_back({r, h.count.load(), h.tid.load(), h.value.load(),
                               {h.caller[0].load(), h.caller[1].load(), h.caller[2].load(), h.caller[3].load()},
                               h.cmp.load(), h.ours.load(), h.sum_um.load(), h.max_um.load(), h.sum_age_us.load(),
                               {h.regs[0].load(), h.regs[1].load(), h.regs[2].load(), h.regs[3].load()}});
    }
    std::sort(rows.begin(), rows.end(), [](const Row& x, const Row& y) { return x.count > y.count; });
    logf(VISE_LOG_INFO, "%s: %u hits, %zu instructions%s", what, t.total.load(), rows.size(),
         t.dropped.load() ? " (some dropped: table full)" : "");
    for (size_t i = 0; i < rows.size() && i < 24; ++i) {
        float f[2];
        std::memcpy(f, &rows[i].value, 8);
        if (dr >= 2)
            logf(VISE_LOG_INFO, "  %-44s x%-6u thread %-6u (instruction after the access) last value %016llX (%.4f, %.4f)",
                 where(rows[i].rip).c_str(), rows[i].count, rows[i].tid,
                 static_cast<unsigned long long>(rows[i].value), f[0], f[1]);
        else
            logf(VISE_LOG_INFO, "  %-44s x%-6u thread %-6u (instruction after the access)", where(rows[i].rip).c_str(),
                 rows[i].count, rows[i].tid);
        std::string cs;
        for (int k = 0; k < 4 && rows[i].caller[k]; ++k) cs += (k ? " <- " : "") + where(rows[i].caller[k]);
        if (!cs.empty()) logf(VISE_LOG_INFO, "      called from %s", cs.c_str());
        logf(VISE_LOG_INFO, "      first hit: rcx %016llX rdx %016llX rdi %016llX rsi %016llX (watched %p)",
             static_cast<unsigned long long>(rows[i].regs[0]), static_cast<unsigned long long>(rows[i].regs[1]),
             static_cast<unsigned long long>(rows[i].regs[2]), static_cast<unsigned long long>(rows[i].regs[3]),
             reinterpret_cast<void*>(g_addr[dr].load()));
        if (rows[i].cmp)
            logf(VISE_LOG_INFO, "      vs our pass: %u of %u accesses saw OUR pose (z < 1 mm, rotation same); z off by mean %.1f cm, "
                 "max %.1f cm; our pass %.2f ms earlier on average", rows[i].ours, rows[i].cmp,
                 double(rows[i].sum_um) / rows[i].cmp * 1e-4, double(rows[i].max_um) * 1e-4,
                 double(rows[i].sum_age_us) / rows[i].cmp * 1e-3);
        else if (dr <= 1 && g_mode.load() == 0)
            logf(VISE_LOG_INFO, "      vs our pass: not compared (no snapshot for this buffer: garm_frag_hook off, or not skating)");
    }
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini_path) {
    State& s = St();
    s.host = host;
    s.ini = ini_path;
    wchar_t b[256];
    GetPrivateProfileStringW(L"skate", L"bonewatch_bone", L"GM_U01_C_Spine3_CF", b, 256, ini_path.c_str());
    s.bone.clear();
    for (const wchar_t* p = b; *p; ++p) s.bone.push_back(static_cast<char>(*p));
    s.seconds = static_cast<uint32_t>(std::clamp(
        static_cast<int>(GetPrivateProfileIntW(L"skate", L"bonewatch_seconds", 5, ini_path.c_str())), 1, 30));
    logf(VISE_LOG_INFO, "init: bonewatch_bone %s, bonewatch_seconds %u; off until the debug row (one run per switch-on; "
         "NOT run in game)", s.bone.c_str(), s.seconds);
}

void VISE_CALL menu_toggle(void*, int32_t on) {
    if (on) St().request.store(1);
}
void VISE_CALL menu_toggle_frame(void*, int32_t on) {
    if (on) St().request.store(2);
}

bool armed_or_pending() { return St().request.load() || St().phase.load() == 1; }

void tick(bool skating) {
    State& s = St();
    if (!s.host) return;
    if (s.phase.load() == 2) {
        if (s.worker.joinable()) s.worker.join();
        skel::Pose p;
        if (pose::player_pose(p)) s.s_buf_after = p.buf;
        logf(VISE_LOG_INFO,
             "done: %u threads, registers set on %u (%u skipped: already using debug registers, %u failed), cleared on "
             "%u | S %p pose buffer before %p after %p | bone A %s slot %d (watched %u B), SKEL_Head slot %d",
             s.threads, s.set_ok, s.skipped_busy, s.failed, s.cleared, reinterpret_cast<void*>(s.S),
             reinterpret_cast<void*>(s.s_buf_before), reinterpret_cast<void*>(s.s_buf_after), s.bone.c_str(), s.slot_a,
             s.len_a, s.slot_h);
        if (s.mode == 0) {
            log_table(0, ("WRITES of " + s.bone + " object translation").c_str());
            logf(VISE_LOG_INFO, "reads of %s: %u (DR1 hits without a write)", s.bone.c_str(), g_reads.load());
            log_table(1, ("READS of " + s.bone + " object translation").c_str());
            log_table(2, "WRITES of SKEL_Head object translation");
            log_table(3, "WRITES of S+0x00 (pose buffer pointer)");
        } else {
            logf(VISE_LOG_INFO, "ANIM FRAME run: tracks of %s (garment, not injected) and SKEL_Spine3 (injected by us)",
                 s.bone.c_str());
            log_table(0, ("FRAME WRITES of " + s.bone + " rotation track").c_str());
            logf(VISE_LOG_INFO, "frame reads of %s: %u (DR1 hits without a write)", s.bone.c_str(), g_reads.load());
            log_table(1, ("FRAME READS of " + s.bone + " rotation track").c_str());
            log_table(2, "FRAME READS + WRITES of SKEL_Spine3 rotation track");
            log_table(3, "WRITES of S+0x00 (pose buffer pointer)");
        }
        LARGE_INTEGER fq;
        QueryPerformanceFrequency(&fq);
        const uint32_t nm = std::min<uint32_t>(g_nmoves.load(), 64);
        logf(VISE_LOG_INFO, "%s moves: %u (re-armed %u times; %u hits dropped from threads still on an old address)",
             s.mode ? "anim frame" : "pose buffer",
             g_nmoves.load(), s.rearms, g_stale.load());
        if (s.mode && g_nmoves.load() > 60) logf(VISE_LOG_INFO, "  (the frame moves every frame: watch coverage is partial)");
        for (uint32_t k = 0; k < nm; ++k) {
            const double ms = k ? double(g_moves[k].qpc.load() - g_moves[0].qpc.load()) * 1000.0 / double(fq.QuadPart) : 0.0;
            const std::string by = g_moves[k].rip.load() ? where(g_moves[k].rip.load()) : std::string("worker poll");
            logf(VISE_LOG_INFO, "  move %u at +%.1f ms: %p -> %p (delta %+lld B) seen by %s", k, ms,
                 reinterpret_cast<void*>(g_moves[k].from.load()), reinterpret_cast<void*>(g_moves[k].to.load()),
                 static_cast<long long>(g_moves[k].to.load() - g_moves[k].from.load()), by.c_str());
        }
        s.phase.store(0);
        return;
    }
    if (!s.request.load() || s.phase.load() != 0) return;
    if (!skating) return;  // wait for a ride
    if (s.worker.joinable()) {  // 2026-12-09 (frame-mode crash): never re-assign a running worker (std::terminate)
        s.request.store(0);
        logf(VISE_LOG_WARN, "not armed: the previous run is still ending");
        return;
    }
    const int req = s.request.exchange(0);
    s.mode = req == 2 ? 1 : 0;
    g_mode.store(s.mode);
    skel::Pose p;
    int ia = -1, sa = -1, anc = -1, ih = -1, sh = -1;
    float q[4], t[3];
    bool ht = false;
    if (!pose::player_pose(p) || !p.buf || !pose::garm_bone(s.bone.c_str(), ia, sa, anc, q, t, ht) || sa < 0 ||
        !pose::garm_bone("SKEL_Head", ih, sh, anc, q, t, ht) || sh < 0) {
        logf(VISE_LOG_WARN, "not armed: the player's skeleton or bone %s / SKEL_Head not resolved (slots %d / %d)",
             s.bone.c_str(), sa, sh);
        return;
    }
    uintptr_t a0 = p.object_at(sa) + 0x10, a2 = p.object_at(sh) + 0x10, a3 = p.skel, buf0 = p.buf;
    if (s.mode == 1) {
        int is = -1, ss = -1;
        uintptr_t ta = 0, tb = 0, src = 0, src2 = 0;
        const bool sp = pose::garm_bone("SKEL_Spine3", is, ss, anc, q, t, ht);
        const bool fa = sp && skel::frame_track(ia, a0, ta, src);
        const bool fb = fa && skel::frame_track(is, a2, tb, src2);
        if (!sp || !fa || !fb || src != src2) {
            static ULONGLONG first_try = 0;
            const ULONGLONG now = GetTickCount64();
            if (!first_try) first_try = now;
            if (now - first_try < 3000) {  // retry on the next ticks (the frame pointer changes between writer calls)
                s.request.store(2);
                return;
            }
            first_try = 0;
            logf(VISE_LOG_WARN, "not armed after 3 s: SKEL_Spine3 %s (index %d), %s track %s, SKEL_Spine3 track %s, frame "
                 "%p vs %p (bone A index %d)", sp ? "found" : "NOT FOUND", is, s.bone.c_str(), fa ? "ok" : "FAILED",
                 fb ? "ok" : "FAILED", reinterpret_cast<void*>(src), reinterpret_cast<void*>(src2), ia);
            return;
        }
        s.bone_a = ia, s.bone_b = is, buf0 = src;
        s.len_b = (a2 & 7) == 0 ? 8 : ((a2 & 3) == 0 ? 4 : 1);
        logf(VISE_LOG_INFO, "anim frame %p: %s rotation track %p (translation %p), SKEL_Spine3 rotation track %p",
             reinterpret_cast<void*>(src), s.bone.c_str(), reinterpret_cast<void*>(a0), reinterpret_cast<void*>(ta),
             reinterpret_cast<void*>(a2));
    }
    s.len_a = (a0 & 7) == 0 ? 8 : ((a0 & 3) == 0 ? 4 : 1);
    if ((s.mode == 0 && (a2 & 7)) || (a3 & 7)) {
        logf(VISE_LOG_WARN, "not armed: unaligned addresses (head %p, S %p)", reinterpret_cast<void*>(a2),
             reinterpret_cast<void*>(a3));
        return;
    }
    if (!g_veh) g_veh = AddVectoredExceptionHandler(1, &veh);
    if (!g_veh) {
        logf(VISE_LOG_WARN, "not armed: AddVectoredExceptionHandler failed");
        return;
    }
    s.S = p.skel, s.s_buf_before = p.buf, s.slot_a = sa, s.slot_h = sh;
    g_slot_a.store(sa);
    logf(VISE_LOG_INFO, "arming for %u s: %s object translation %p (%u B, slot %d), SKEL_Head %p, S+0 %p (buffer %p); "
         "crouch on the board now", s.seconds, s.bone.c_str(), reinterpret_cast<void*>(a0), s.len_a, sa,
         reinterpret_cast<void*>(a2), reinterpret_cast<void*>(a3), reinterpret_cast<void*>(p.buf));
    s.phase.store(1);
    s.worker = std::thread(run_worker, a0, a2, a3, buf0, s.len_a, s.seconds);
}

void shutdown() {
    State& s = St();
    if (s.worker.joinable()) s.worker.join();  // the worker clears the registers before it ends
    if (g_veh) {
        RemoveVectoredExceptionHandler(g_veh);
        g_veh = nullptr;
    }
}

}  // namespace bonewatch
