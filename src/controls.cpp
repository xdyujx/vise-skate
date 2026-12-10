// vise-skate: GTA control suppression while skating. See controls.hpp and code/brain/world/skate/PORT.md section 10.

#include "controls.hpp"

#include "board.hpp"  // board::game_image(): the 1.0.2.1 image base (size + timestamp checked)
#include "controls_table.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <vector>

namespace controls {
namespace {

constexpr uint64_t DISABLE_CONTROL_ACTION = 0xF863094301664992ull;  // i32 pad, u32 action hash, b [vrf, scr]
constexpr int32_t kPad0 = 0;

// Kept enabled by default: the pause menu and every frontend / menu / cursor action (so pausing and the game's menus
// work while skating), and vehicle actions (skating stops in a vehicle, so they can't fire; saves ~130 calls a tick).
constexpr const char* kDefaultKeep =
    "INPUT_FRONTEND_,INPUT_GAME_MENU_,INPUT_CURSOR_,INPUT_CELLPHONE_CANCEL,INPUT_VEH_,INPUT_VEHICLE_";
// 2026-12-09: INPUT_CELLPHONE_* is no longer kept (only CANCEL, so an open phone can still be closed): d-pad up held for
// Skate's go-to-marker reached the phone (scan app shortcut) and left it stuck after skating stopped.

// Uncracked ids are disabled only in the on-foot block of the table (ids 0..153: every named id there is on-foot
// gameplay: camera, look, move, sprint, jump, weapons, wheels, phone, context). Elsewhere an unnamed id may be a
// frontend / pause variant, so it stays enabled.
constexpr size_t kOnFootEnd = 154;

struct State {
    const vise_host_api_v1* host = nullptr;
    bool enabled = true;
    std::string mode = "all";
    std::vector<uint32_t> set;
    std::vector<std::string> set_names;  // parallel to set: name or "0x........"
    std::vector<bool> menu_family;       // parallel to set: INPUT_GAME_MENU_* / INPUT_FRONTEND_* (0.5.0)
    std::vector<bool> look_family;       // parallel to set: INPUT_LOOK_* (2026-12-10 gun aim: GTA's camera turns)
    bool look_passthrough = false;
    std::vector<uint32_t> phone_set;     // 2026-12-09: INPUT_CELLPHONE_* (not CANCEL) + INPUT_PHONE, for the grace after stop
    std::vector<uint32_t> wheel_set;     // 2026-12-09 cardstyle2: the wheels (weapon / item / character / emote / radial)
    bool wheel_logged = false;
    bool menu_passthrough = false;
    uint64_t calls = 0, qpc_sum = 0;
    uint32_t ticks = 0;
    ULONGLONG next_cost_log = 0;
    ULONGLONG next_fail_log = 0;
    bool first = true;
    LARGE_INTEGER freq{};
};

State& S() {
    static State s;
    return s;
}

// ---- 0.7.0 pad binding probe ----
constexpr uint64_t IS_CONTROL_PRESSED = 0x6A8DA5B50C5DE432ull;  // i32 group, u32 action hash -> b [vrf]
constexpr size_t kActions = std::size(kActionTable);

struct Probe {
    bool on = false;
    bool skating = false;
    uint32_t budget = 600;
    ULONGLONG until = 0;
    int groups[2] = {0, 2};
    int ngroups = 2;
    size_t cursor = 0;               // over ngroups * kActions
    std::vector<uint8_t> cur, last;  // pressed per (group, action) for this sweep / the last logged sweep
    uint32_t raw = 0, raw_prev = 0;
    bool pending = true;  // log the sweep that completes next (start, raw change)
    uint32_t sweeps = 0, lines = 0, changes = 0;
    uint64_t calls = 0;
    ULONGLONG t0 = 0;
};

Probe& P() {
    static Probe p;
    return p;
}

// Digital view of the pad: 16 XInput buttons, then LT, RT, left stick L/R/U/D, right stick L/R/U/D.
uint32_t raw_bits(const SvPad& pad) {
    uint32_t b = pad.buttons;
    if (pad.left_trigger > 128) b |= 1u << 16;
    if (pad.right_trigger > 128) b |= 1u << 17;
    constexpr int kDead = 16000;
    if (pad.left_x < -kDead) b |= 1u << 18;
    if (pad.left_x > kDead) b |= 1u << 19;
    if (pad.left_y > kDead) b |= 1u << 20;
    if (pad.left_y < -kDead) b |= 1u << 21;
    if (pad.right_x < -kDead) b |= 1u << 22;
    if (pad.right_x > kDead) b |= 1u << 23;
    if (pad.right_y > kDead) b |= 1u << 24;
    if (pad.right_y < -kDead) b |= 1u << 25;
    return b;
}

std::string raw_text(uint32_t b) {
    static const char* const kNames[26] = {"Up",  "Down",  "Left",  "Right", "Start",  "Back",  "L3",    "R3",    "LB",
                                           "RB",  "?400",  "?800",  "A",     "B",      "X",     "Y",     "LT",    "RT",
                                           "LS-left", "LS-right", "LS-up", "LS-down", "RS-left", "RS-right", "RS-up",
                                           "RS-down"};
    std::string s;
    for (int i = 0; i < 26; ++i)
        if (b & (1u << i)) {
            if (!s.empty()) s += '+';
            s += kNames[i];
        }
    return s.empty() ? "(nothing)" : s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[1024];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] controls: ") + buf);
}

constexpr uint32_t joaat(const char* p) noexcept {
    uint32_t h = 0;
    for (; *p; ++p) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        h += static_cast<uint8_t>(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}
static_assert(joaat("INPUT_ENTER") == 0xCEFD9220u, "control hashes are joaat of INPUT_* names");

std::string ini_str(const std::wstring& ini, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[4096] = {};
    GetPrivateProfileStringW(L"skate", key, def, buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out.push_back(*p < 128 ? static_cast<char>(*p) : '?');
    return out;
}

std::vector<std::string> split(const std::string& v) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : v + ",") {
        if (c == ',') {
            while (!cur.empty() && (cur.back() == ' ' || cur.back() == '\t')) cur.pop_back();
            size_t b = 0;
            while (b < cur.size() && (cur[b] == ' ' || cur[b] == '\t')) ++b;
            if (b < cur.size()) out.push_back(cur.substr(b));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    return out;
}

bool kept(const char* name, const std::vector<std::string>& keep) {
    if (!name) return false;
    for (const auto& k : keep) {
        if (!k.empty() && k.back() == '_' ? std::strncmp(name, k.c_str(), k.size()) == 0 : k == name) return true;
    }
    return false;
}

bool seh_copy(void* dst, const void* src, size_t n) noexcept {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The embedded table is 1.0.2.1's; check it against the running image (guarded read of .rdata, u32 hashes only).
bool table_matches(const char*& why) {
    const uintptr_t base = board::game_image();
    if (!base) return why = "no 1.0.2.1 game image in the process", false;
    const uintptr_t a = base + kActionTableRva;
    MEMORY_BASIC_INFORMATION mbi{};
    constexpr size_t n = sizeof(uint32_t) * std::size(kActionTable);
    if (!VirtualQuery(reinterpret_cast<const void*>(a), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
        (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || a + n > reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize)
        return why = "action table not readable", false;
    static uint32_t live[std::size(kActionTable)];
    if (!seh_copy(live, reinterpret_cast<const void*>(a), n)) return why = "action table read faulted", false;
    for (size_t i = 0; i < std::size(kActionTable); ++i)
        if (live[i] != kActionTable[i].hash) return why = "action table differs from the embedded one", false;
    return true;
}

void add(uint32_t h, const std::string& name) {
    State& s = S();
    if (std::find(s.set.begin(), s.set.end(), h) != s.set.end()) return;
    s.set.push_back(h);
    s.set_names.push_back(name);
    s.menu_family.push_back(name.rfind("INPUT_GAME_MENU_", 0) == 0 || name.rfind("INPUT_FRONTEND_", 0) == 0);
    s.look_family.push_back(name.rfind("INPUT_LOOK_", 0) == 0 || name == "INPUT_AIM" || name == "INPUT_ATTACK" ||
                            name == "INPUT_RELOAD" || name == "INPUT_AIM_IN_AIR");  // 2026-12-10 native aim
}

std::string hex(uint32_t h) {
    char b[16];
    std::snprintf(b, sizeof(b), "0x%08X", h);
    return b;
}

void log_set() {
    State& s = S();
    logf(VISE_LOG_INFO, "final suppressed set (%s mode): %zu actions, DISABLE_CONTROL_ACTION(0, hash, 1) each tick while "
                        "skating", s.mode.c_str(), s.set.size());
    std::string line;
    size_t first = 0;
    for (size_t i = 0; i < s.set_names.size(); ++i) {
        if (!line.empty()) line += ' ';
        line += s.set_names[i];
        if (line.size() > 700 || i + 1 == s.set_names.size()) {
            logf(VISE_LOG_INFO, "set [%zu..%zu]: %s", first, i, line.c_str());
            line.clear();
            first = i + 1;
        }
    }
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    QueryPerformanceFrequency(&s.freq);
    s.enabled = ini_str(ini, L"suppress_controls", L"1") != "0";
    s.mode = ini_str(ini, L"controls_mode", L"all");
    {
        const long b = std::strtol(ini_str(ini, L"probe_budget", L"600").c_str(), nullptr, 10);
        P().budget = static_cast<uint32_t>(std::clamp(b, 50L, 4000L));
    }
    std::string keep_s = ini_str(ini, L"controls_keep", L"");
    if (keep_s.empty()) keep_s = kDefaultKeep;
    const std::vector<std::string> keep = split(keep_s);
    {  // 2026-12-09 phone actions (the grace after a stop: d-pad up may still be held)
        for (const ActionId& a : kActionTable)
            if (a.name && std::strncmp(a.name, "INPUT_CELLPHONE_", 16) == 0 && std::strcmp(a.name, "INPUT_CELLPHONE_CANCEL") != 0)
                s.phone_set.push_back(a.hash);
        s.phone_set.push_back(joaat("INPUT_PHONE"));
    }
    {  // 2026-12-09 cardstyle2: every action whose name has WHEEL, QUICK_SELECT or RADIAL_MENU, + next / prev weapon
        std::string names;
        for (const ActionId& a : kActionTable) {
            if (!a.name) continue;
            const std::string n = a.name;
            if (n.find("WHEEL") != std::string::npos || n.find("QUICK_SELECT") != std::string::npos ||
                n.find("RADIAL_MENU") != std::string::npos || n == "INPUT_SELECT_NEXT_WEAPON" ||
                n == "INPUT_SELECT_PREV_WEAPON") {
                s.wheel_set.push_back(a.hash);
                if (!names.empty()) names += ' ';
                names += n;
            }
        }
        logf(VISE_LOG_INFO, "wheel set (kept shut while the board is out, also during a bail handoff): %zu actions: %s",
             s.wheel_set.size(), names.c_str());
    }
    if (s.mode == "all") {
        const char* why = "";
        if (table_matches(why)) {
            size_t unnamed = 0, keep_n = 0;
            for (size_t i = 0; i < std::size(kActionTable); ++i) {
                const ActionId& a = kActionTable[i];
                if (!a.name && i >= kOnFootEnd) {
                    ++unnamed;
                    continue;
                }
                if (kept(a.name, keep)) {
                    ++keep_n;
                    continue;
                }
                add(a.hash, a.name ? std::string(a.name) : hex(a.hash));
            }
            logf(VISE_LOG_INFO, "game action table at image+0x%X matches the embedded 1.0.2.1 table (%zu ids): %zu kept "
                                "enabled by controls_keep, %zu uncracked ids outside the on-foot block left enabled",
                 kActionTableRva, std::size(kActionTable), keep_n, unnamed);
        } else {
            logf(VISE_LOG_WARN, "controls_mode=all unavailable (%s): falling back to the controls= list", why);
            s.mode = "list (fallback)";
        }
    }
    // The ini list is always added (list mode: it is the whole set). Look is always in: the right stick is Skate's.
    std::string list = ini_str(ini, L"controls", L"INPUT_MOVE_LR,INPUT_MOVE_UD,INPUT_SPRINT,INPUT_JUMP");
    list += ",INPUT_LOOK_LR,INPUT_LOOK_UD";
    for (const auto& n : split(list)) {
        const bool is_hex = n.size() > 2 && n[0] == '0' && (n[1] == 'x' || n[1] == 'X');
        const uint32_t h = is_hex ? static_cast<uint32_t>(std::strtoul(n.c_str(), nullptr, 16)) : joaat(n.c_str());
        bool in_table = false;
        for (const ActionId& a : kActionTable) in_table |= a.hash == h;
        if (!in_table) logf(VISE_LOG_WARN, "controls= entry %s (0x%08X) is not in the game's action table", n.c_str(), h);
        add(h, n);
    }
    if (!s.enabled) {
        logf(VISE_LOG_INFO, "off (suppress_controls=0)");
        return;
    }
    log_set();
}

// 2026-12-09: only the phone actions (tick; after skating stops, while d-pad up may still be held).
void suppress_phone() {
    State& s = S();
    if (!s.enabled || !s.host) return;
    vise::Host h(s.host);
    for (uint32_t a : s.phone_set) {
        vise::NativeCall c;
        c.push_i32(kPad0);
        c.push_u32(a);
        c.push_bool(true);
        h.invoke_native(DISABLE_CONTROL_ACTION, c);
    }
}

// 2026-12-09 cardstyle2: only the wheel actions (tick; while the board is out). Not tied to suppress_controls.
void suppress_wheel() {
    State& s = S();
    if (!s.host) return;
    vise::Host h(s.host);
    uint32_t failed = 0;
    for (uint32_t a : s.wheel_set) {
        vise::NativeCall c;
        c.push_i32(kPad0);
        c.push_u32(a);
        c.push_bool(true);
        if (h.invoke_native(DISABLE_CONTROL_ACTION, c) != VISE_OK) ++failed;
    }
    if (!s.wheel_logged) {
        s.wheel_logged = true;
        logf(VISE_LOG_INFO, "first wheel suppression: %zu actions, %u calls failed", s.wheel_set.size(), failed);
    }
}

void suppress() {
    State& s = S();
    if (!s.enabled || !s.host || s.set.empty()) return;
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    vise::Host h(s.host);
    uint32_t failed = 0;
    vise_status_t last = VISE_OK;
    for (size_t i = 0; i < s.set.size(); ++i) {
        if (s.menu_passthrough && s.menu_family[i]) continue;  // skate list menu open: let it be driven
        if (s.look_passthrough && s.look_family[i]) continue;  // 2026-12-10 gun aim: right stick turns GTA's camera
        const uint32_t a = s.set[i];
        vise::NativeCall c;
        c.push_i32(kPad0);
        c.push_u32(a);
        c.push_bool(true);
        const vise_status_t st = h.invoke_native(DISABLE_CONTROL_ACTION, c);
        if (st != VISE_OK) ++failed, last = st;
    }
    QueryPerformanceCounter(&t1);
    s.qpc_sum += static_cast<uint64_t>(t1.QuadPart - t0.QuadPart);
    s.calls += s.set.size();
    ++s.ticks;
    const ULONGLONG now = GetTickCount64();
    // 2026-12-09 audit: throttled (it logged every tick while the host refused the native).
    if (failed && now >= s.next_fail_log) {
        s.next_fail_log = now + 30000;
        logf(VISE_LOG_WARN, "%u of %zu DISABLE_CONTROL_ACTION calls failed (%s; repeats logged every 30 s)", failed,
             s.set.size(), vise_status_name(last));
    }
    if (s.first || now >= s.next_cost_log) {
        const double us = s.freq.QuadPart ? 1e6 * static_cast<double>(s.qpc_sum) / static_cast<double>(s.freq.QuadPart) : 0;
        logf(VISE_LOG_INFO, "%s: %zu actions disabled per tick, %.1f us per tick on average over %u ticks",
             s.first ? "first suppression" : "cost", s.set.size(), s.ticks ? us / s.ticks : 0.0, s.ticks);
        s.first = false;
        s.next_cost_log = now + 30000;
        s.qpc_sum = 0;
        s.ticks = 0;
    }
}

std::size_t count() { return S().set.size(); }

void set_menu_passthrough(bool on) {
    State& s = S();
    if (s.menu_passthrough == on) return;
    s.menu_passthrough = on;
    size_t n = 0;
    for (bool f : s.menu_family) n += f ? 1u : 0u;
    logf(VISE_LOG_INFO, "menu passthrough %s: %zu INPUT_GAME_MENU_* / INPUT_FRONTEND_* entries in the set %s", on ? "ON" : "off",
         n, on ? "left enabled while the skate menu is open" : "suppressed again");
}

void probe_start(bool skating) {
    Probe& p = P();
    p.on = true;
    p.skating = skating;
    p.t0 = GetTickCount64();
    p.until = p.t0 + 10000;
    p.groups[0] = 0;
    p.groups[1] = 2;
    p.ngroups = 2;
    p.cursor = 0;
    p.cur.assign(2 * kActions, 0);
    p.last.assign(2 * kActions, 0);
    p.pending = true;
    p.sweeps = p.lines = p.changes = 0;
    p.calls = 0;
    p.raw_prev = 0xFFFFFFFFu;  // the first tick counts as a change: logs the idle state
    logf(VISE_LOG_INFO, "probe: 10 s, PAD::IS_CONTROL_PRESSED over %zu actions x groups 0 and 2, %u calls per tick "
                        "(~%zu ticks a sweep). Hold each button (or chord) ~1 s, one at a time.%s",
         kActions, p.budget, (2 * kActions + p.budget - 1) / p.budget,
         skating ? " SKATING NOW: the suppressed actions read 0 (no IS_DISABLED_CONTROL_PRESSED in 1.0.2.1); run it on "
                   "foot for the bindings." : " On foot: nothing is disabled by us.");
}

void probe_tick(const SvPad& pad) {
    Probe& p = P();
    State& s = S();
    if (!p.on || !s.host) return;
    const ULONGLONG now = GetTickCount64();
    if (now >= p.until) {
        p.on = false;
        logf(VISE_LOG_INFO, "probe: done after %llu ms: %u full sweeps, %u raw changes, %u lines, %llu native calls; groups "
                            "used: %s", now - p.t0, p.sweeps, p.changes, p.lines, static_cast<unsigned long long>(p.calls),
             p.ngroups == 2 ? "0 and 2" : "0 only");
        return;
    }
    const uint32_t raw = raw_bits(pad);
    if (raw != p.raw_prev) {
        if (p.raw_prev != 0xFFFFFFFFu) ++p.changes;
        p.raw_prev = raw;
        p.raw = raw;
        p.pending = true;
        p.cursor = 0;  // the whole sweep must postdate the change
        std::fill(p.cur.begin(), p.cur.end(), uint8_t{0});
    }
    vise::Host h(s.host);
    const size_t total = static_cast<size_t>(p.ngroups) * kActions;
    for (uint32_t n = 0; n < p.budget && p.cursor < total; ++n, ++p.cursor) {
        const int gi = static_cast<int>(p.cursor / kActions);
        const size_t ai = p.cursor % kActions;
        vise::NativeCall c;
        c.push_i32(p.groups[gi]);
        c.push_u32(kActionTable[ai].hash);
        const vise_status_t st = h.invoke_native(IS_CONTROL_PRESSED, c);
        ++p.calls;
        if (st != VISE_OK) {
            if (gi == 1) {
                logf(VISE_LOG_WARN, "probe: IS_CONTROL_PRESSED(2, ...) -> %s: group 2 dropped", vise_status_name(st));
                p.ngroups = 1;
                break;
            }
            logf(VISE_LOG_WARN, "probe: IS_CONTROL_PRESSED(0, %s) -> %s: probe stopped", kActionTable[ai].name ?
                 kActionTable[ai].name : hex(kActionTable[ai].hash).c_str(), vise_status_name(st));
            p.on = false;
            return;
        }
        p.cur[p.cursor] = c.return_bool(0) ? 1 : 0;
    }
    if (p.cursor < static_cast<size_t>(p.ngroups) * kActions) return;
    // sweep complete
    ++p.sweeps;
    const bool changed = !std::equal(p.cur.begin(), p.cur.begin() + static_cast<std::ptrdiff_t>(p.ngroups * kActions),
                                     p.last.begin());
    if ((p.pending || changed) && p.lines < 300) {
        ++p.lines;
        std::string out;
        for (int gi = 0; gi < p.ngroups; ++gi) {
            std::string gs;
            size_t cnt = 0;
            for (size_t ai = 0; ai < kActions; ++ai) {
                if (!p.cur[static_cast<size_t>(gi) * kActions + ai]) continue;
                ++cnt;
                if (gs.size() < 900) {
                    if (!gs.empty()) gs += ' ';
                    gs += kActionTable[ai].name ? kActionTable[ai].name : hex(kActionTable[ai].hash);
                }
            }
            char head[32];
            std::snprintf(head, sizeof(head), "%sg%d (%zu): ", gi ? " | " : "", p.groups[gi], cnt);
            out += head;
            out += cnt ? gs : "-";
        }
        logf(VISE_LOG_INFO, "probe: raw %s -> %s%s", raw_text(p.raw).c_str(), out.c_str(),
             p.pending ? "" : " (actions changed without a raw change)");
    }
    p.pending = false;
    std::copy(p.cur.begin(), p.cur.end(), p.last.begin());
    p.cursor = 0;
    std::fill(p.cur.begin(), p.cur.end(), uint8_t{0});
}

}  // namespace controls

namespace controls {
// 2026-12-10 (user): gun aim; INPUT_LOOK_* (right stick turns GTA's camera) and INPUT_AIM / _ATTACK / _RELOAD /
// _AIM_IN_AIR (GTA's own aim and fire) left enabled. Tick only.
void set_look_passthrough(bool on) { S().look_passthrough = on; }
}  // namespace controls
