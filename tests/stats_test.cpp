// 2026-12-11: standalone check of stats.cpp: the record's JSON parses and holds the values, the writer puts one line
// per submit in the file, and what submit() costs the calling (tick) thread. No VISE, no game.
#include "../src/stats.hpp"
#include "../src/mini_json.hpp"

#include <Windows.h>

#include <algorithm>
#include <cstdio>
#include <fstream>

static int g_fail = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                                \
        }                                                            \
    } while (0)

int main() {
    stats::Rec r;
    r.t = 12.5, r.riding = true, r.ticks = 60, r.skip = 2, r.tick_max_us = 900;
    r.push_sent = 1, r.push_why = "rails", r.push_tris = 1052;
    r.have_sk = true;
    r.sk.steps = 220, r.sk_prev.steps = 100, r.sk.step_ms_total = 1200, r.sk_prev.step_ms_total = 600;
    r.sk.log_time_s = 34.5, r.sk.stream_rails = 1612;
    r.have_dyn = true, r.d_mreads = 7;
    const std::string k = stats::to_json(r);
    mini_json::Value v;
    std::string e;
    CHECK(mini_json::Parser(k).parse(v, e));
    CHECK(k.find("\"t\":12.50") != std::string::npos && k.find("\"skip\":2") != std::string::npos);
    CHECK(k.find("\"steps\":120,\"step_avg\":5.00") != std::string::npos);  // differences of the two snapshots
    CHECK(k.find("\"rt\":34.500") != std::string::npos && k.find("\"stream_rails\":1612") != std::string::npos);
    CHECK(k.find("\"mreads\":7") != std::string::npos && k.find("\"rails\":{") == std::string::npos);
    CHECK(k.find("props_all") == std::string::npos);
    {  // 2026-12-11 bnd_props_all block, everything filled: still valid JSON (fits the buffer)
        stats::Rec f = r;
        f.have_rails = true, f.pa_on = true, f.pa_seen = 4000000000u, f.pa_tris = 123456789.0;
        const std::string j = stats::to_json(f);
        mini_json::Value fv;
        CHECK(mini_json::Parser(j).parse(fv, e) && j.find("\"props_all\":{\"seen\":4000000000") != std::string::npos);
    }

    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring path = std::wstring(tmp) + L"vise-skate-stats-test.jsonl";
    CHECK(stats::init(path));
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    double sum = 0, mx = 0;
    const int n = 2000;
    for (int i = 0; i < n; ++i) {
        stats::cur() = r;
        QueryPerformanceCounter(&a);
        stats::submit();
        QueryPerformanceCounter(&b);
        const double us = static_cast<double>(b.QuadPart - a.QuadPart) * 1e6 / static_cast<double>(f.QuadPart);
        sum += us, mx = (std::max)(mx, us);  // Windows.h's max macro
        if (i % 8 == 7) Sleep(1);  // let the writer drain (the queue holds 8)
    }
    stats::shutdown();
    std::ifstream in(path);
    int lines = 0;
    for (std::string line; std::getline(in, line);) lines += line == k;
    in.close();
    DeleteFileW(path.c_str());
    std::printf("submit: %.2f us avg, %.1f us max over %d calls; %d lines written\n", sum / n, mx, n, lines);
    CHECK(lines > n * 9 / 10);  // a full queue drops records by design; nearly all must arrive
    std::printf(g_fail ? "stats_test: %d FAILED\n" : "stats_test: ok\n", g_fail);
    return g_fail ? 1 : 0;
}
