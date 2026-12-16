// vise-skate: world cache tiles (2026-12-09 worldcache). See world_cache.hpp and PORT.md section 44.
#include "world_cache.hpp"

#include "world_bake.hpp"
#include "world_cache_core.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace wcache {
namespace {

using wcache_core::Tile;
constexpr float kCell = wcache_core::kCell;

struct Cfg {
    bool on = true;
    std::wstring dir;          // ...\plugins\skate\<wcache_dir>\tiles
    float radius = 96.0f;      // tiles read within this plan distance (m)
    float push_radius = 64.0f; // tiles pushed within this plan distance
    uint32_t max_tris = 400000;
    uint64_t cache_max = 1024ull << 20;  // wcache_cache_max_mb, memory of the loaded tiles (bytes)
    float walk_nz = 0.5f;      // walkable: unit normal z at least this
    float below = 4.0f, above = 2.0f;  // coverage band around the player's height
    bool wins = true;          // the cache wins over user bakes where it covers
    bool tiles_mode = false;   // live_static_bounds=tiles (the tiles are the only static floor)
    int log = 1;               // 0 off, 1 a line per second while in use, 2 + every tile
};

struct Done {
    int cx = 0, cy = 0;
    bool present = false, bad = false;
    std::shared_ptr<Tile> tile;
    double us = 0;
    size_t bytes = 0;
    std::string err;
};

// Heap-allocated and never freed: the worker may still wait on it while the DLL's statics are destroyed at exit.
struct Worker {
    std::mutex mx;
    std::condition_variable cv;
    std::vector<std::pair<int, int>> want;  // nearest first
    std::vector<Done> done;
    std::wstring dir;
    float walk_nz = 0.5f;
    LARGE_INTEGER freq{};
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    std::atomic<bool> on{true};
    bool last_on = true;
    Worker* w = nullptr;
    uint32_t files = 0;
    // 0 requested, 1 loaded, 2 no file / bad, 3 dropped for wcache_cache_max_mb
    std::map<std::pair<int, int>, uint8_t> cells;
    std::map<std::pair<int, int>, std::shared_ptr<Tile>> tiles;
    std::vector<std::shared_ptr<Tile>> pushed;  // tiles in the push set, nearest first
    uint64_t pushed_tris = 0;
    float px = 0, py = 0, pz = 0;
    bool have_pos = false;
    float push_x = 0, push_y = 0;  // where the push set was last recomputed
    bool push_have = false;
    // stats
    uint32_t loads = 0, absent = 0, bad = 0, unloads = 0, capped = 0;
    uint32_t evicted = 0;    // tiles dropped for wcache_cache_max_mb
    uint64_t cache_mem = 0;  // memory of the loaded tiles after the last tick (estimate, bytes)
    double read_us = 0, read_us_max = 0;
    uint64_t replaced = 0, replaced_s = 0, user_dropped_s = 0, prebake_skipped = 0;
    ULONGLONG next_log = 0;
    bool changed_s = false;
} g;

void logf(int lvl, const char* fmt, ...) {
    if (!g.host) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(g.host).log(static_cast<vise_log_level_t>(lvl), std::string("[skate] wcache: ") + buf);
}
#define WLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define WLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

std::wstring wide(const char* s) {
    std::wstring w;
    for (; *s; ++s) w.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*s)));
    return w;
}
std::string narrow(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) s.push_back(c < 128 ? static_cast<char>(c) : '?');
    return s;
}
double ini_num(const std::wstring& path, const char* key, double def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", wide(key).c_str(), L"", buf, 64, path.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double d = std::wcstod(buf, &end);
    return end == buf ? def : d;
}
std::wstring ini_wstr(const std::wstring& path, const char* key, const wchar_t* def) {
    wchar_t buf[MAX_PATH] = {};
    GetPrivateProfileStringW(L"skate", wide(key).c_str(), def, buf, MAX_PATH, path.c_str());
    return buf;
}

int cell_of(float v) { return static_cast<int>(std::floor(v / kCell)); }

float plan_dist(int cx, int cy, float px, float py) {
    const float lx = cx * kCell, hx = lx + kCell, ly = cy * kCell, hy = ly + kCell;
    const float dx = px < lx ? lx - px : (px > hx ? px - hx : 0.0f), dy = py < ly ? ly - py : (py > hy ? py - hy : 0.0f);
    return std::hypot(dx, dy);
}

// What a loaded tile holds in memory (estimate for wcache_cache_max_mb).
uint64_t tile_mem(const Tile& t) {
    return sizeof(Tile) + t.tris.capacity() * sizeof(SvHostTri) + t.mat.capacity() + t.mats.capacity() * sizeof(uint64_t) +
           t.sq_off.capacity() * sizeof(uint32_t) + t.sq_z.capacity() * sizeof(float);
}

void read_tile(const std::wstring& dir, float walk_nz, Done& d, const LARGE_INTEGER& freq) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    wchar_t name[64];
    std::swprintf(name, 64, L"\\%d_%d.skwc", d.cx, d.cy);
    const std::wstring path = dir + name;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        d.present = false;
        return;
    }
    d.present = true;
    LARGE_INTEGER sz{};
    std::vector<uint8_t> buf;
    bool ok = GetFileSizeEx(h, &sz) != 0 && sz.QuadPart > 0 && sz.QuadPart < (512ll << 20);
    if (ok) {
        buf.resize(static_cast<size_t>(sz.QuadPart));
        DWORD got = 0;
        ok = ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr) != 0 && got == buf.size();
    }
    CloseHandle(h);
    d.bytes = buf.size();
    if (!ok) {
        d.bad = true, d.err = "read failed / size not sane";
    } else {
        auto t = std::make_shared<Tile>();
        std::string why;
        if (!wcache_core::parse(buf.data(), buf.size(), d.cx, d.cy, *t, why)) {
            d.bad = true, d.err = why;
        } else {
            wcache_core::build_surfaces(*t, walk_nz);
            t->hash = wcache_core::hash_mix(wcache_core::hash_tris(t->tris.data(), t->tris.size(), 1469598103934665603ull),
                                            (static_cast<uint64_t>(static_cast<uint32_t>(d.cx)) << 32) |
                                                static_cast<uint32_t>(d.cy));  // perf: push signature
            d.tile = std::move(t);
        }
    }
    QueryPerformanceCounter(&t1);
    d.us = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(freq.QuadPart);
}

void worker_main(Worker* w) {
    for (;;) {
        std::pair<int, int> job;
        {
            std::unique_lock<std::mutex> lk(w->mx);
            w->cv.wait(lk, [&] { return !w->want.empty(); });
            job = w->want.front();
            w->want.erase(w->want.begin());
        }
        Done d;
        d.cx = job.first, d.cy = job.second;
        try {
            read_tile(w->dir, w->walk_nz, d, w->freq);
        } catch (...) {  // bad_alloc on a corrupt / huge tile: report it, keep the worker alive
            d.present = true, d.bad = true, d.err = "exception while reading";
            d.tile.reset();
        }
        std::lock_guard<std::mutex> lk(w->mx);
        w->done.push_back(std::move(d));
    }
}

// The pushed tiles: within push_radius, nearest first, until max_tris. A pushed tile stays until push_radius + half a
// tile: riding across a tile line (the skate park sits on x = -960) swapped a whole tile in and out of the set, and
// each swap rebuilt the runtime's area with 60-130k changed triangles (2026-12-11 park builds 1-2 s).
void rebuild_push_set() {
    std::vector<std::pair<float, std::shared_ptr<Tile>>> v;
    for (const auto& [k, t] : g.tiles) {
        const float d = plan_dist(k.first, k.second, g.px, g.py);
        const bool was = std::find(g.pushed.begin(), g.pushed.end(), t) != g.pushed.end();
        if (d <= g.cfg.push_radius + (was ? kCell * 0.5f : 0.0f)) v.push_back({d, t});
    }
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    g.pushed.clear();
    g.pushed_tris = 0;
    g.capped = 0;
    for (auto& [d, t] : v) {
        // tiles within 24 m of the player are always pushed (the runtime's floor needs the cells around
        // the skater; nothing would ask for a capped one again)
        if (g.pushed_tris + t->tris.size() > g.cfg.max_tris && !g.pushed.empty() && d > 24.0f) {
            ++g.capped;
            continue;
        }
        g.pushed_tris += t->tris.size();
        g.pushed.push_back(t);
    }
}

const Tile* tile_at(float x, float y) {
    const auto it = g.tiles.find({cell_of(x), cell_of(y)});
    return it == g.tiles.end() ? nullptr : it->second.get();
}

// Covered squares of the pushed tiles at the current height (for the log).
uint32_t covered_squares() {
    uint32_t n = 0;
    for (const auto& t : g.pushed)
        for (int iy = 0; iy < wcache_core::kSq; ++iy)
            for (int ix = 0; ix < wcache_core::kSq; ++ix)
                n += wcache_core::covers(*t, t->cx * kCell + ix + 0.5f, t->cy * kCell + iy + 0.5f, g.pz, g.cfg.below,
                                         g.cfg.above)
                         ? 1u
                         : 0u;
    return n;
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini_path, const std::wstring& skate_dir) {
    g.host = host;
    Cfg& c = g.cfg;
    c.on = ini_num(ini_path, "wcache", 1.0) != 0.0;
    std::wstring d = ini_wstr(ini_path, "wcache_dir", L"worldcache");
    if (d.size() < 2 || d[1] != L':') d = skate_dir + L"\\" + d;
    c.dir = d + L"\\tiles";
    // tiles mode: the runtime looks up cells without a tile here (world.rs tile_missing: water is not a hole)
    SetEnvironmentVariableW(L"SKATEV_TILES_DIR", c.dir.c_str());
    c.radius = static_cast<float>(std::clamp(ini_num(ini_path, "wcache_radius", 96.0), 16.0, 512.0));
    c.push_radius = static_cast<float>(std::clamp(ini_num(ini_path, "wcache_push_radius", 64.0), 0.0, static_cast<double>(c.radius)));
    c.max_tris = static_cast<uint32_t>(std::clamp(ini_num(ini_path, "wcache_max_tris", 400000.0), 1000.0, 900000.0));
    c.cache_max = static_cast<uint64_t>(std::clamp(ini_num(ini_path, "wcache_cache_max_mb", 1024.0), 64.0, 16384.0)) << 20;
    {  // tiles mode: the tiles are the only static floor, so every neighbour cell (up to 64 * sqrt 2 =
       // 90.5 m away) stays pushed and the set is recomputed every few metres, not only on cell crossings
        std::wstring m = ini_wstr(ini_path, "live_static_bounds", L"on");
        for (auto& ch : m) ch = static_cast<wchar_t>(towlower(ch));
        c.tiles_mode = m == L"tiles";
        if (c.tiles_mode) {
            c.push_radius = std::max(c.push_radius, 96.0f);
            c.radius = std::max(c.radius, c.push_radius + 32.0f);
        }
    }
    c.walk_nz = static_cast<float>(std::clamp(ini_num(ini_path, "wcache_walk_nz", 0.5), 0.05, 1.0));
    c.below = static_cast<float>(std::clamp(ini_num(ini_path, "wcache_band_below", 4.0), 0.0, 100.0));
    c.above = static_cast<float>(std::clamp(ini_num(ini_path, "wcache_band_above", 2.0), 0.0, 100.0));
    c.wins = ini_num(ini_path, "wcache_wins", 1.0) != 0.0;
    c.log = static_cast<int>(std::clamp(ini_num(ini_path, "wcache_log", 1.0), 0.0, 2.0));
    g.on.store(c.on);
    g.last_on = c.on;
    if (!c.on) {
        WLOGI("init: OFF (ini wcache=0): the probe sampler alone builds the static world");
        return;
    }
    g.files = 0;
    WIN32_FIND_DATAW fd{};
    if (HANDLE h = FindFirstFileW((c.dir + L"\\*.skwc").c_str(), &fd); h != INVALID_HANDLE_VALUE) {
        do ++g.files;
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!g.w) {
        g.w = new Worker();
        g.w->dir = c.dir;
        g.w->walk_nz = c.walk_nz;
        QueryPerformanceFrequency(&g.w->freq);
        std::thread(worker_main, g.w).detach();
    }
    WLOGI("init: ON, %u tiles in %s (read radius %.0f m, push radius %.0f m, at most %u triangles, walkable nz >= %.2f, "
          "coverage band -%.1f / +%.1f m around the player, cache %s user bakes, loaded tiles at most %llu MB; generator "
          "code/tools/re/gen_skate_world_cache.py; tiles read by a worker thread)",
          g.files, narrow(c.dir).c_str(), c.radius, c.push_radius, c.max_tris, c.walk_nz, c.below, c.above,
          c.wins ? "wins over" : "ranks below", static_cast<unsigned long long>(c.cache_max >> 20));
    if (c.tiles_mode)
        WLOGI("init: live_static_bounds=tiles: push radius at least 96 m (all 8 neighbour cells), push set recomputed "
              "every 8 m, tiles within 24 m never capped");
    if (!g.files)
        WLOGW("init: no tile files: copy the generator output (code/data/skate/worldcache\\tiles) to %s (PORT.md "
              "section 44); the probe sampler works alone meanwhile",
              narrow(c.dir).c_str());
}

bool enabled() { return g.on.load(); }
void set_enabled(bool on) { g.on.store(on); }
bool active() { return g.on.load() && !g.pushed.empty(); }

bool tick(float px, float py, float pz, bool in_use) {
    if (!g.w) return false;
    bool changed = false;
    const bool on = g.on.load();
    if (on != g.last_on) {
        g.last_on = on;
        WLOGI("%s (menu)", on ? "ON" : "OFF: the probe sampler alone builds the static world");
        changed = true;
        if (!on) g.pushed.clear(), g.pushed_tris = 0;
    }
    if (!std::isfinite(px + py + pz)) return changed;
    const bool moved_cell = !g.have_pos || cell_of(px) != cell_of(g.px) || cell_of(py) != cell_of(g.py);
    g.px = px, g.py = py, g.pz = pz, g.have_pos = true;
    if (!on) return changed;
    // 1. tiles the worker finished
    std::vector<Done> done;
    {
        std::lock_guard<std::mutex> lk(g.w->mx);
        done.swap(g.w->done);
    }
    for (Done& d : done) {
        auto it = g.cells.find({d.cx, d.cy});
        if (it == g.cells.end() || it->second != 0) continue;  // dropped meanwhile
        g.read_us += d.us;
        g.read_us_max = std::max(g.read_us_max, d.us);
        if (!d.present || d.bad || !d.tile) {
            it->second = 2;
            if (d.bad) {
                ++g.bad;
                WLOGW("tile %d_%d SKIPPED: %s (%zu bytes)", d.cx, d.cy, d.err.c_str(), d.bytes);
            } else {
                ++g.absent;
            }
            continue;
        }
        it->second = 1;
        ++g.loads;
        if (g.cfg.log >= 2)
            WLOGI("tile %d_%d loaded: %zu triangles (%u walkable), z %.1f..%.1f, %u prop squares, %zu materials, %zu bytes, "
                  "%.0f us on the worker",
                  d.cx, d.cy, d.tile->tris.size(), d.tile->walkable, d.tile->zmin, d.tile->zmax, d.tile->prop_squares,
                  d.tile->mats.size(), d.bytes, d.us);
        g.tiles[{d.cx, d.cy}] = std::move(d.tile);
        changed = true;
    }
    // 2. wanted tiles (nearest first); 3. tiles past radius + one cell are dropped
    if (moved_cell || !done.empty() || g.cells.empty()) {
        const float R = g.cfg.radius;
        std::vector<std::pair<float, std::pair<int, int>>> req;
        for (int cx = cell_of(px - R); cx <= cell_of(px + R); ++cx)
            for (int cy = cell_of(py - R); cy <= cell_of(py + R); ++cy) {
                const float d = plan_dist(cx, cy, px, py);
                if (d > R) continue;
                auto [it, fresh] = g.cells.emplace(std::make_pair(cx, cy), static_cast<uint8_t>(0));
                if (!fresh && it->second == 3 && d <= g.cfg.push_radius) it->second = 0, fresh = true;  // evicted, needed again
                if (fresh) req.push_back({d, {cx, cy}});
            }
        if (!req.empty()) {
            std::sort(req.begin(), req.end());
            std::lock_guard<std::mutex> lk(g.w->mx);
            for (const auto& q : req) g.w->want.push_back(q.second);
            g.w->cv.notify_one();
        }
        uint32_t gone = 0;
        for (auto it = g.cells.begin(); it != g.cells.end();) {
            if (plan_dist(it->first.first, it->first.second, px, py) > R + kCell) {
                if (g.tiles.erase(it->first)) ++gone;
                it = g.cells.erase(it);  // a pending request comes back and is ignored
            } else {
                ++it;
            }
        }
        if (gone) {
            g.unloads += gone;
            changed = true;
            if (g.cfg.log >= 2) WLOGI("%u tiles unloaded (beyond %.0f m)", gone, R + kCell);
        }
    }
    // memory cap (wcache_cache_max_mb): over it, the farthest tiles outside the push radius go first (cell
    // state 3: not read again until it is within the push radius or leaves the read radius). Pushed tiles stay.
    {
        uint64_t mem = 0;
        for (const auto& kv : g.tiles) mem += tile_mem(*kv.second);
        if (mem > g.cfg.cache_max) {
            std::vector<std::pair<float, std::pair<int, int>>> drop;
            for (const auto& kv : g.tiles) {
                const float d = plan_dist(kv.first.first, kv.first.second, px, py);
                if (d > g.cfg.push_radius && std::find(g.pushed.begin(), g.pushed.end(), kv.second) == g.pushed.end())
                    drop.push_back({d, kv.first});
            }
            std::sort(drop.begin(), drop.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            uint32_t n = 0;
            for (const auto& f : drop) {
                if (mem <= g.cfg.cache_max) break;
                auto it = g.tiles.find(f.second);
                mem -= tile_mem(*it->second);
                g.tiles.erase(it);
                g.cells[f.second] = 3;
                ++n;
            }
            if (n) {
                g.evicted += n;
                changed = true;
                WLOGI("%u tiles dropped for wcache_cache_max_mb (%llu MB): loaded tiles now %llu MB", n,
                      static_cast<unsigned long long>(g.cfg.cache_max >> 20), static_cast<unsigned long long>(mem >> 20));
            }
        }
        g.cache_mem = mem;
    }
    // the pushed set follows the player tile by tile (a set change asks for a push)
    const bool moved_push = !g.push_have || std::hypot(px - g.push_x, py - g.push_y) >= 8.0f;
    if (changed || moved_cell || (g.cfg.tiles_mode && moved_push)) {
        g.push_x = px, g.push_y = py, g.push_have = true;
        std::vector<const Tile*> before;
        for (const auto& t : g.pushed) before.push_back(t.get());
        rebuild_push_set();
        std::vector<const Tile*> after;
        for (const auto& t : g.pushed) after.push_back(t.get());
        changed = before != after;
    }
    g.changed_s = g.changed_s || changed;
    const ULONGLONG now = GetTickCount64();
    // a line per second while the set changes; every 10 s while it is in use and steady
    if (g.cfg.log >= 1 && now >= g.next_log &&
        (g.changed_s || (in_use && !g.pushed.empty() && now >= g.next_log + 9000))) {
        g.next_log = now + 1000;
        size_t pending = 0;
        {
            std::lock_guard<std::mutex> lk(g.w->mx);
            pending = g.w->want.size();
        }
        WLOGI("[1 s] tiles %zu loaded (%zu pending, %u absent, %u bad), %zu pushed = %llu triangles (%u tiles over "
              "wcache_max_tris), %u of %zu squares covered at z %.1f; live triangles replaced %llu, user-bake triangles "
              "dropped %llu, prebake-covered cache triangles left out %llu; reads %u (avg %.1f ms, max %.1f ms)",
              g.tiles.size(), pending, g.absent, g.bad, g.pushed.size(), static_cast<unsigned long long>(g.pushed_tris),
              g.capped, covered_squares(), g.pushed.size() * size_t(wcache_core::kSq * wcache_core::kSq), g.pz,
              static_cast<unsigned long long>(g.replaced_s), static_cast<unsigned long long>(g.user_dropped_s),
              static_cast<unsigned long long>(g.prebake_skipped), g.loads,
              g.loads ? g.read_us / g.loads / 1000.0 : 0.0, g.read_us_max / 1000.0);
        g.changed_s = false;
    }
    return changed;
}

bool covered(float x, float y) {
    if (!g.on.load() || g.pushed.empty()) return false;
    const Tile* t = tile_at(x, y);
    if (!t) return false;
    // only the pushed tiles stand in for sampling
    bool in = false;
    for (const auto& p : g.pushed)
        if (p.get() == t) {
            in = true;
            break;
        }
    return in && wcache_core::covers(*t, x, y, g.pz, g.cfg.below, g.cfg.above);
}

// 2026-12-09 dynobj2: map rails' approach check (world_rails rails_map_approach). Script thread only (tiles are swapped
// in by the tick). -1 = no tile loaded there (unknown), 0 = no walkable surface below z_top in that 1 m square,
// 1 = found (`z` = the highest one at or below z_top).
int surface_below(float x, float y, float z_top, float& z) {
    const Tile* t = tile_at(x, y);
    if (!t) return -1;
    return wcache_core::surface_below(*t, x, y, z_top, z) ? 1 : 0;
}

void note_replaced(uint32_t n) {
    g.replaced += n;
    g.replaced_s = n;  // the last push's count
}

uint32_t filter_baked(std::vector<SvHostTri>& v, size_t from, std::vector<uint8_t>& kinds) {
    if (!g.cfg.wins || !active()) return 0;
    size_t w = from;
    uint32_t n = 0;
    for (size_t i = from; i < v.size(); ++i) {
        const uint8_t k = i < kinds.size() ? kinds[i] : 0;
        const bool user = k == 5 || k == 8 || k == 13 || k == 14;
        const SvHostTri& t = v[i];
        if (user && covered((t.a.x + t.b.x + t.c.x) / 3.0f, (t.a.y + t.b.y + t.c.y) / 3.0f)) {
            ++n;
            continue;
        }
        if (i < kinds.size()) kinds[w] = kinds[i];
        v[w++] = t;
    }
    v.resize(w);
    if (kinds.size() > w) kinds.resize(w);
    g.user_dropped_s = n;
    return n;
}

uint32_t append(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds) {
    if (!active()) return 0;
    const size_t before = out.size();
    uint64_t skipped = 0;
    for (const auto& t : g.pushed) {
        // a prebake layer (the exact park mesh with its props) wins; with wcache_wins=0 any baked cover does
        const int src = bake::cell_sources(t->cx, t->cy);
        const bool check = (src & 2) != 0 || (!g.cfg.wins && (src & 1) != 0);
        if (!check) {
            out.insert(out.end(), t->tris.begin(), t->tris.end());
            continue;
        }
        for (const SvHostTri& tr : t->tris) {
            const float x = (tr.a.x + tr.b.x + tr.c.x) / 3.0f, y = (tr.a.y + tr.b.y + tr.c.y) / 3.0f;
            if (bake::covered_layer(x, y, true) || (!g.cfg.wins && bake::covered_layer(x, y, false))) {
                ++skipped;
                continue;
            }
            out.push_back(tr);
        }
    }
    g.prebake_skipped = skipped;
    const uint32_t n = static_cast<uint32_t>(out.size() - before);
    if (kinds) kinds->resize(out.size(), 21);
    return n;
}

static_assert(kCellM == wcache_core::kCell, "wcache::kCellM");

uint32_t snapshot(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds, Snap& snap) {
    snap.clear();
    if (!active()) return 0;
    const size_t before = out.size();
    uint64_t skipped = 0;
    for (const auto& t : g.pushed) {
        const int src = bake::cell_sources(t->cx, t->cy);
        const bool check = (src & 2) != 0 || (!g.cfg.wins && (src & 1) != 0);
        if (!check) {  // whole tile: listed only, its triangles go in off the script thread (insert)
            snap.keep.push_back(t);
            snap.tiles.push_back({t->cx, t->cy, &t->tris, t->hash});
            snap.tris += t->tris.size();
            continue;
        }
        for (const SvHostTri& tr : t->tris) {  // cut by a bake layer: as append(), now (rare: the prebake park)
            const float x = (tr.a.x + tr.b.x + tr.c.x) / 3.0f, y = (tr.a.y + tr.b.y + tr.c.y) / 3.0f;
            if (bake::covered_layer(x, y, true) || (!g.cfg.wins && bake::covered_layer(x, y, false))) {
                ++skipped;
                continue;
            }
            out.push_back(tr);
        }
    }
    g.prebake_skipped = skipped;
    if (kinds) kinds->resize(out.size(), 21);
    return static_cast<uint32_t>(out.size() - before + snap.tris);
}

void insert(const Snap& snap, std::vector<SvHostTri>& v, std::vector<uint8_t>& kinds, size_t at) {
    if (snap.tiles.empty()) return;
    at = std::min(at, v.size());
    kinds.resize(v.size(), 0);
    std::vector<SvHostTri> tail(v.begin() + static_cast<std::ptrdiff_t>(at), v.end());
    std::vector<uint8_t> tail_k(kinds.begin() + static_cast<std::ptrdiff_t>(at), kinds.end());
    v.resize(at);
    kinds.resize(at);
    v.reserve(at + snap.tris + tail.size());
    for (const SnapTile& t : snap.tiles) v.insert(v.end(), t.tris->begin(), t.tris->end());
    kinds.resize(v.size(), 21);
    v.insert(v.end(), tail.begin(), tail.end());
    kinds.insert(kinds.end(), tail_k.begin(), tail_k.end());
}

void log_stats(const char* why) {
    if (!g.w) {
        WLOGI("stats (%s): off", why);
        return;
    }
    WLOGI("stats (%s): %s, %zu tiles loaded (%llu MB of %llu), %zu pushed (%llu triangles), %u loads, %u absent, %u bad, "
          "%u unloads, %u dropped for the memory cap, %llu live triangles replaced in all, reads avg %.1f ms max %.1f ms",
          why, g.on.load() ? "on" : "off", g.tiles.size(), static_cast<unsigned long long>(g.cache_mem >> 20),
          static_cast<unsigned long long>(g.cfg.cache_max >> 20), g.pushed.size(), static_cast<unsigned long long>(g.pushed_tris),
          g.loads, g.absent, g.bad, g.unloads, g.evicted, static_cast<unsigned long long>(g.replaced),
          g.loads ? g.read_us / g.loads / 1000.0 : 0.0, g.read_us_max / 1000.0);
}

}  // namespace wcache
