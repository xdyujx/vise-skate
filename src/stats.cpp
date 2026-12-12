// vise-skate: live stats record. See stats.hpp.

#include "stats.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

namespace stats {
namespace {

constexpr LONGLONG kCap = 16ll << 20;  // about 5 hours of records

Rec g_cur;
std::mutex g_mu;
std::condition_variable g_cv;
std::vector<Rec> g_q;
bool g_stop = false;
std::thread g_th;
HANDLE g_file = INVALID_HANDLE_VALUE;
std::atomic<unsigned long> g_error{0};

void worker() {
    std::vector<Rec> work;
    work.reserve(8);
    LONGLONG size = 0;
    bool failed = false;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(g_mu);
            g_cv.wait(lk, [] { return g_stop || !g_q.empty(); });
            if (g_stop) return;
            work.swap(g_q);  // the tick gets this vector's capacity back: no allocation on its side
        }
        for (const Rec& r : work) {
            const std::string line = to_json(r) + "\n";
            if (size + static_cast<LONGLONG>(line.size()) > kCap) {  // start again; the page sees the file shrink
                SetFilePointer(g_file, 0, nullptr, FILE_BEGIN);
                SetEndOfFile(g_file);
                size = 0;
            }
            DWORD n = 0;
            if (!WriteFile(g_file, line.data(), static_cast<DWORD>(line.size()), &n, nullptr) && !failed) {
                failed = true;  // the tick logs it (write_error): the first failure only
                g_error.store(GetLastError() ? GetLastError() : 1);
            }
            size += n;
        }
        work.clear();
    }
}

}  // namespace

std::string to_json(const Rec& r) {
    char b[2048];  // 2026-12-11: + props_all block
    int n = std::snprintf(b, sizeof(b),
                          "{\"t\":%.2f,\"riding\":%d,\"ticks\":%u,\"skip\":%u,\"dup\":%u,\"frame_avg\":%.2f,\"frame_max\":%.2f,"
                          "\"gap_avg\":%.2f,\"gap_max\":%.2f,\"tick_avg_us\":%.0f,\"tick_max_us\":%.0f,\"stats_us\":%.1f,"
                          "\"push\":{\"sent\":%u,\"same\":%u,\"deferred\":%u,\"gen\":%u,\"why\":\"%.24s\",\"tris\":%u,\"hf\":%u,"
                          "\"fine\":%u,\"baked\":%u,\"walls\":%u,\"rails\":%u}",
                          r.t, r.riding ? 1 : 0, r.ticks, r.skip, r.dup, r.frame_avg_ms, r.frame_max_ms, r.gap_avg_ms,
                          r.gap_max_ms, r.tick_avg_us, r.tick_max_us, r.stats_us, r.push_sent, r.push_same,
                          r.push_deferred, r.push_gen, r.push_why, r.push_tris, r.push_hf, r.push_fine, r.push_baked,
                          r.push_walls, r.push_rails);
    auto more = [&](const char* fmt, auto... a) {
        if (n > 0 && n < static_cast<int>(sizeof(b))) n += std::snprintf(b + n, sizeof(b) - n, fmt, a...);
    };
    if (r.have_sk) {
        const SvStats &s = r.sk, &p = r.sk_prev;
        const uint64_t steps = s.steps - p.steps;
        more(",\"sk\":{\"rt\":%.3f,\"steps\":%llu,\"step_avg\":%.2f,\"step_max\":%.2f,\"installs\":%llu,\"install_max\":%.2f,"
             "\"builds\":%llu,\"build_ms\":%.0f,\"walk_ms\":%.0f,\"area_tris\":%u,\"stream_tris\":%u,\"stream_rails\":%u,"
             "\"pieces\":%u,\"failed\":%u,\"stale\":%u,\"live_tris\":%u,\"host_tris\":%u,\"tile_tris\":%u,\"gen\":%u,"
             "\"world_tris\":%u}",
             s.log_time_s, static_cast<unsigned long long>(steps),
             steps ? (s.step_ms_total - p.step_ms_total) / static_cast<double>(steps) : 0.0, s.step_ms_max,
             static_cast<unsigned long long>(s.installs - p.installs), s.install_ms_max,
             static_cast<unsigned long long>(s.builds - p.builds), s.build_ms_last, s.walk_ms_last, s.area_tris,
             s.stream_tris, s.stream_rails, s.live_pieces, s.live_failed, s.live_stale, s.live_tris, s.host_tris,
             s.tile_tris, s.host_gen, s.host_world_tris);
    }
    if (r.have_rails)
        more(",\"rails\":{\"in_range\":%u,\"total\":%u,\"emitted\":%u,\"tris\":%u}", r.r_in_range, r.r_total, r.r_emitted,
             r.r_tris);
    if (r.have_dyn)
        more(",\"dyn\":{\"scans\":%u,\"veh\":%u,\"peds\":%u,\"tracked\":%u,\"bodies\":%.1f,\"props\":%.1f,\"listed\":%u,"
             "\"oscans\":%u,\"ofail\":%u,\"mreads\":%u,\"mlost\":%u,\"us_avg\":%.0f,\"us_max\":%.0f}",
             r.d_scans, r.d_veh, r.d_peds, r.d_tracked, r.d_bodies, r.d_props, r.d_listed, r.d_oscans, r.d_ofail,
             r.d_mreads, r.d_mlost, r.d_us_avg, r.d_us_max);
    if (r.pa_on)
        more(",\"props_all\":{\"seen\":%u,\"excluded\":%u,\"refused\":%u,\"loaded\":%u,\"unloaded\":%u,\"bodies\":%.1f,"
             "\"tris\":%.0f,\"scan_us\":%.0f}",
             r.pa_seen, r.pa_excluded, r.pa_refused, r.pa_new, r.pa_dropped, r.pa_bodies, r.pa_tris, r.pa_scan_us);
    more("}");
    return n > 0 && n < static_cast<int>(sizeof(b)) ? std::string(b, n) : std::string("{}");
}

bool init(const std::wstring& path) {
    // shared for reading and deleting: the page reads it while we write
    g_file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                         CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_file == INVALID_HANDLE_VALUE) return false;
    g_q.reserve(8);
    g_stop = false;
    g_th = std::thread(worker);
    return true;
}

Rec& cur() { return g_cur; }

unsigned long write_error() { return g_error.exchange(0); }

void submit() {
    if (g_th.joinable()) {
        {
            std::lock_guard<std::mutex> lk(g_mu);
            if (g_q.size() < 8) g_q.push_back(g_cur);  // a stuck writer drops records, never grows the queue
        }
        g_cv.notify_one();
    }
    g_cur = Rec{};
}

void shutdown() {
    if (g_th.joinable()) {
        {
            std::lock_guard<std::mutex> lk(g_mu);
            g_stop = true;
        }
        g_cv.notify_one();
        g_th.join();
    }
    if (g_file != INVALID_HANDLE_VALUE) CloseHandle(g_file);
    g_file = INVALID_HANDLE_VALUE;
}

}  // namespace stats
