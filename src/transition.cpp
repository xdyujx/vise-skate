// vise-skate: start / stop transition timing. See transition.hpp and PORT.md section 33 (2026-12-09 transition).

#include "transition.hpp"

#include "perf.hpp"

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

namespace transition {
namespace {

constexpr int kSteps = 40;     // named steps per tick
constexpr int kMarks = 16;     // marks per window
constexpr int kFirst = 12;     // per-tick totals logged for the first ticks

struct Step {
    const char* name = nullptr;
    int64_t t = 0;  // QPC ticks
};

struct TickRec {
    Step s[kSteps];
    int n = 0;
    double sec_ms[perf::kCount] = {};
    double total_ms = 0, gap_ms = 0;
    int index = 0;
    double at_ms = 0;  // tick start, ms since begin
};

struct Mark {
    const char* what = nullptr;
    int tick = 0;
    double at_ms = 0;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    bool on = true;
    int window = 120;
    double freq = 1.0;
    // window
    bool open = false;
    char kind[16] = {};
    int index = -1;          // tick index in the window
    int64_t begin_qpc = 0;
    int64_t tick_t0 = 0;     // this tick's start
    int64_t prev_end = 0;    // last tick's end (0 = none)
    double cur_gap_ms = 0;
    TickRec cur{};
    TickRec worst{};         // worst tick (by our tick time)
    double worst_gap = 0;
    int worst_gap_tick = -1;
    double gap_tick_ms = 0;  // our tick time of the tick after the worst gap
    double sum_ms = 0, sum_gap = 0;
    int ticks = 0;
    double first[kFirst] = {}, first_gap[kFirst] = {};
    Mark marks[kMarks];
    int nmarks = 0;
    uint32_t windows = 0;
} g;

double ms(int64_t d) { return static_cast<double>(d) * 1000.0 / g.freq; }

void log(const char* fmt, ...) {
    if (!g.host) return;
    char b[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    vise::Host(g.host).log(VISE_LOG_INFO, std::string("[skate] transition: ") + b);
}

// "name x.x ms, ..." of the biggest entries (perf sections + named steps of one tick), >= 0.05 ms, at most `max`.
std::string breakdown(const TickRec& t, int max) {
    struct E {
        const char* name;
        double v;
        bool sec;
    };
    E e[kSteps + perf::kCount];
    int n = 0;
    for (int i = 0; i < t.n; ++i) e[n++] = {t.s[i].name, ms(t.s[i].t), false};
    for (int i = 0; i < perf::kCount; ++i)
        if (t.sec_ms[i] >= 0.05) e[n++] = {perf::section_name(i), t.sec_ms[i], true};
    std::sort(e, e + n, [](const E& a, const E& b) { return a.v > b.v; });
    std::string s;
    int shown = 0;
    for (int i = 0; i < n && shown < max; ++i) {
        if (e[i].v < 0.05) break;
        // "[name]" = a perf.cpp section of the tick (it contains the named steps run inside it)
        char b[96];
        if (e[i].sec) std::snprintf(b, sizeof(b), "%s[%s] %.1f ms", s.empty() ? "" : ", ", e[i].name, e[i].v);
        else std::snprintf(b, sizeof(b), "%s%s %.1f ms", s.empty() ? "" : ", ", e[i].name, e[i].v);
        s += b;
        ++shown;
    }
    return s.empty() ? "none over 0.05 ms" : s;
}

void summarise(const char* why) {
    if (!g.open) return;
    g.open = false;
    const double span = ms(g.prev_end - g.begin_qpc);
    log("%s: worst tick %.1f ms at t%d +%.0f ms (steps: %s); worst gap before a tick %.1f ms before t%d (that tick "
        "%.1f ms); %d ticks over %.0f ms, our ticks avg %.2f ms, gaps avg %.1f ms%s%s",
        g.kind, g.worst.total_ms, g.worst.index, g.worst.at_ms, breakdown(g.worst, 10).c_str(), g.worst_gap,
        g.worst_gap_tick, g.gap_tick_ms, g.ticks, span, g.ticks ? g.sum_ms / g.ticks : 0.0,
        g.ticks > 1 ? g.sum_gap / (g.ticks - 1) : 0.0, why ? " | " : "", why ? why : "");
    std::string f, gp, mk;
    for (int i = 0; i < std::min(g.ticks, kFirst); ++i) {
        char b[32];
        std::snprintf(b, sizeof(b), "%s%.1f", i ? " " : "", g.first[i]);
        f += b;
        std::snprintf(b, sizeof(b), "%s%.1f", i ? " " : "", g.first_gap[i]);
        gp += b;
    }
    for (int i = 0; i < g.nmarks; ++i) {
        char b[96];
        std::snprintf(b, sizeof(b), "%s%s t%d +%.0f ms", i ? ", " : "", g.marks[i].what, g.marks[i].tick,
                      g.marks[i].at_ms);
        mk += b;
    }
    log("%s: first ticks ms [%s] | gaps before them ms [%s] (t0 gap = the frame before the chord) | marks: %s", g.kind,
        f.c_str(), gp.c_str(), mk.empty() ? "none" : mk.c_str());
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    g.host = host;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g.freq = static_cast<double>(f.QuadPart);
    g.on = GetPrivateProfileIntW(L"skate", L"transition_timing", 1, ini.c_str()) != 0;
    g.window = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"skate", L"transition_ticks", 120, ini.c_str())), 10, 2000);
    log("init: transition_timing %d, transition_ticks %d (one summary per start / stop: worst tick + its steps, worst "
        "gap between ticks, first %d ticks)",
        g.on ? 1 : 0, g.window, kFirst);
}

bool on() { return g.on; }

int64_t now() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void begin(const char* kind) {
    if (!g.on) return;
    if (g.open) summarise("cut short by the next transition");
    g.open = true;
    std::snprintf(g.kind, sizeof(g.kind), "%s", kind ? kind : "?");
    g.index = 0;
    g.begin_qpc = g.tick_t0 ? g.tick_t0 : now();
    g.worst = TickRec{};
    g.worst_gap = 0;
    g.worst_gap_tick = -1;
    g.gap_tick_ms = 0;
    g.sum_ms = g.sum_gap = 0;
    g.ticks = 0;
    g.nmarks = 0;
    ++g.windows;
    // the current tick (already running) becomes t0: its steps so far are kept
    g.cur.index = 0;
    g.cur.at_ms = 0;
    g.cur.gap_ms = g.cur_gap_ms;
}

bool busy() { return g.open; }
int tick_index() { return g.open ? g.index : -1; }

void tick_begin() {
    if (!g.on) return;
    g.tick_t0 = now();
    g.cur_gap_ms = g.prev_end ? ms(g.tick_t0 - g.prev_end) : 0.0;
    g.cur.n = 0;
    g.cur.gap_ms = g.cur_gap_ms;
    if (g.open) {
        ++g.index;
        g.cur.index = g.index;
        g.cur.at_ms = ms(g.tick_t0 - g.begin_qpc);
    }
}

void tick_end() {
    if (!g.on) return;
    const int64_t end = now();
    g.prev_end = end;
    if (!g.open) return;
    TickRec& c = g.cur;
    c.total_ms = ms(end - g.tick_t0);
    perf::tick_sections_ms(c.sec_ms);
    if (g.ticks < kFirst) {
        g.first[g.ticks] = c.total_ms;
        g.first_gap[g.ticks] = c.gap_ms;
    }
    g.sum_ms += c.total_ms;
    if (g.ticks > 0) {  // the opening tick's gap is from before the chord
        g.sum_gap += c.gap_ms;
        if (c.gap_ms > g.worst_gap) {
            g.worst_gap = c.gap_ms;
            g.worst_gap_tick = c.index;
            g.gap_tick_ms = c.total_ms;
        }
    }
    ++g.ticks;
    if (c.total_ms > g.worst.total_ms) g.worst = c;
    if (g.ticks >= g.window) summarise(nullptr);
}

void add(const char* name, int64_t t0) {
    if (!g.open || !name) return;
    const int64_t d = now() - t0;
    TickRec& c = g.cur;
    for (int i = 0; i < c.n; ++i)
        if (c.s[i].name == name) {
            c.s[i].t += d;
            return;
        }
    if (c.n < kSteps) c.s[c.n++] = Step{name, d};
}

void mark(const char* what) {
    if (!g.open || g.nmarks >= kMarks) return;
    g.marks[g.nmarks++] = Mark{what, g.index, ms(now() - g.begin_qpc)};
}

}  // namespace transition
