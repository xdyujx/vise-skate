// vise-skate: baked area cache. See world_bake.hpp and code/brain/world/skate/PORT.md sections 21 and 23.
// 2026-12-08 (section 23): file format v2 (detail layers per cell; v1 still read), cancel, radius from the menu cycle,
// progress on the bake panel (bake_panel.cpp).

#include "world_bake.hpp"
#include "world_cache.hpp"  // 2026-12-09 worldcache

#include "bake_clean.hpp"  // 0.8.5 (PORT.md section 27): bake-time drop of bad triangles + file cleanup
#include "bake_panel.hpp"

#include "world_fine.hpp"
#include "world_walls.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <tuple>
#include <unordered_map>

namespace bake {
namespace {

constexpr float kCell = 64.0f, kSub = 8.0f;
constexpr int kSubN = 8;  // 8 x 8 sub-tiles per cell (u64 mask)
constexpr uint32_t kMagic = 0x4B424B53u;  // "SKBK"
constexpr uint32_t kFormat = 2;  // 2026-12-08: v2 = v1 + layers (header.reserved = layer count); v1 still read
constexpr uint32_t kImageSize = 0x0B06D000u, kTimestamp = 1794606036u;  // GTA VI Xbox Series 1.0.2.1
constexpr const char* kPluginVersion = "0.8.5-exp";

#pragma pack(push, 1)
struct Header {
    uint32_t magic, format, image_size, timestamp;
    char plugin[16];
    int32_t cx, cy;
    uint64_t mask;
    uint32_t ntris, reserved;  // v2: reserved = layer count
};

// 2026-12-09: the user's sampled bakes (heightfield squares, 1 m .. 0.125 m) cut chords across curved bowl
// transitions and copings: concave curves put the chords ABOVE the real surface, and the wheels hit their edges (heard
// as wall hits while the wall columns were empty). Where the prebake (the game's own .zbn mesh) covers, it now wins.
inline bool g_prebake_wins = true;

struct LayerHdr {
    float x0, y0, x1, y1, cov_step;
    uint8_t detail, pad[3];
    uint32_t time;  // unix seconds (priority among equal details)
    uint64_t model;
    int32_t cw, ch;
    uint32_t ntris, reserved;
};
#pragma pack(pop)

struct Layer {
    LayerHdr h{};
    std::vector<uint8_t> cov;  // cw * ch
    std::vector<SvHostTri> tris;
    std::vector<uint8_t> kinds;
    bool covers(float x, float y) const {
        if (h.cw <= 0 || h.ch <= 0 || x < h.x0 || y < h.y0) return false;
        const int ix = static_cast<int>((x - h.x0) / h.cov_step), iy = static_cast<int>((y - h.y0) / h.cov_step);
        return ix < h.cw && iy < h.ch && cov[size_t(iy) * h.cw + ix] != 0;
    }
    // 0.8.4 (PORT.md section 26): layers from bake\prebake\ (offline, from the decoded .zbn collision) rank below every
    // user layer, whatever their detail.
    bool pre = false;
    uint64_t prio() const {
        const bool top = pre == g_prebake_wins;  // 2026-12-09: bake_prebake_wins=1 puts the exact .zbn mesh on top
        return (top ? (1ull << 50) : 0ull) | (uint64_t(h.detail) << 40) | h.time;
    }
};

struct Cell {
    int cx = 0, cy = 0;
    uint64_t mask = 0;
    std::vector<SvHostTri> tris;  // base (v1 pipeline)
    std::vector<uint8_t> kinds;   // 0 ground, 2 wall, 3 top strip
    std::vector<Layer> layers;    // v2
    std::vector<SvHostTri> out;   // merged at load (what is pushed)
    std::vector<uint8_t> out_kind;  // 5 base, 8 High layer; 0.8.5: 13 Low, 14 Medium, 15 prebake layer
    bool user = false, prebake = false;  // 0.8.4: which files it was loaded from
};

enum class Phase { idle, walls, ground, save };

struct State {
    const vise_host_api_v1* host = nullptr;
    std::wstring dir;  // ...\skate\bake
    std::atomic<bool> on{true}, req_bake{false}, req_clear{false}, req_cancel{false};
    std::atomic<float> radius_req{-1.0f};
    bool last_on = true;
    float radius = 60.0f, load_radius = 48.0f;
    int walls_rays = 96;
    bool prebake = true;  // ini bake_prebake: read bake\prebake\<cell>.bin under the user's cells
    GroundFn ground = nullptr;
    // loaded cells
    std::map<std::pair<int, int>, Cell> loaded;
    std::map<std::pair<int, int>, ULONGLONG> absent;  // no / unusable file: retried after 30 s or a bake / clear
    ULONGLONG next_scan = 0;
    // bake
    Phase ph = Phase::idle;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0, pz = 0;
    std::vector<vise::Vec3> centres;
    size_t ci = 0;
    bool forced = false;
    int reforce = 0;
    ULONGLONG t_start = 0, t_pass = 0;
    int gw = 0, gh = 0;              // 1 m sample grid over the bake square
    std::vector<uint8_t> sample_ok;  // 1 = the fine mesh had ground there
    std::vector<SvHostTri> g_tris;   // ground triangles collected (owner squares)
    uint32_t passes_ok = 0, passes_timeout = 0;
    char what[64] = {};
    ULONGLONG next_panel = 0;
} g;

void logf(int lvl, const char* fmt, ...) {
    if (!g.host) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(g.host).log(static_cast<vise_log_level_t>(lvl), std::string("[skate] bake: ") + buf);
}
#define BLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define BLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

double ini_num(const std::wstring& path, const char* key, double def) {
    wchar_t k[64] = {}, buf[64] = {};
    for (int i = 0; key[i] && i < 63; ++i) k[i] = static_cast<wchar_t>(key[i]);
    GetPrivateProfileStringW(L"skate", k, L"", buf, 64, path.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double d = std::wcstod(buf, &end);
    return end == buf ? def : d;
}

int cell_of(float v) { return static_cast<int>(std::floor(v / kCell)); }

bool cov(float x, float y) {
    if (!g.on.load() || g.loaded.empty()) return false;
    const int cx = cell_of(x), cy = cell_of(y);
    const auto it = g.loaded.find({cx, cy});
    if (it == g.loaded.end()) return false;
    const int sx = std::clamp(static_cast<int>((x - cx * kCell) / kSub), 0, kSubN - 1);
    const int sy = std::clamp(static_cast<int>((y - cy * kCell) / kSub), 0, kSubN - 1);
    if ((it->second.mask >> (sy * kSubN + sx)) & 1u) return true;
    for (const Layer& l : it->second.layers)
        if (l.covers(x, y)) return true;
    return false;
}

// Merged triangle list of a cell (PORT.md section 23): base left out where a layer covers; a layer's triangles left out
// where a higher-priority layer covers. 0.8.4 (section 26): prebake layers (pre) rank below everything the user baked:
// they never hide base triangles, and their own triangles are left out under user layers and under the base's covered
// 8 m sub-tiles.
bool base_covers(const Cell& c, float x, float y) {
    if (!c.mask) return false;
    const int sx = static_cast<int>(std::floor((x - c.cx * kCell) / kSub)), sy = static_cast<int>(std::floor((y - c.cy * kCell) / kSub));
    if (sx < 0 || sy < 0 || sx >= kSubN || sy >= kSubN) return false;
    return ((c.mask >> (sy * kSubN + sx)) & 1u) != 0;
}

void merge_cell(Cell& c) {
    c.out.clear();
    c.out_kind.clear();
    auto centroid = [](const SvHostTri& t, float& x, float& y) {
        x = (t.a.x + t.b.x + t.c.x) / 3.0f;
        y = (t.a.y + t.b.y + t.c.y) / 3.0f;
    };
    for (const SvHostTri& t : c.tris) {
        float x, y;
        centroid(t, x, y);
        bool hide = false;
        for (const Layer& l : c.layers)
            if ((!l.pre || g_prebake_wins) && l.covers(x, y)) {
                hide = true;
                break;
            }
        if (!hide) c.out.push_back(t), c.out_kind.push_back(5);
    }
    for (size_t i = 0; i < c.layers.size(); ++i) {
        const Layer& li = c.layers[i];
        for (const SvHostTri& t : li.tris) {
            float x, y;
            centroid(t, x, y);
            bool hide = li.pre && !g_prebake_wins && base_covers(c, x, y);
            for (size_t j = 0; j < c.layers.size() && !hide; ++j) {
                if (j == i) continue;
                const Layer& lj = c.layers[j];
                const bool higher = lj.prio() > li.prio() || (lj.prio() == li.prio() && j > i);
                if (higher && lj.covers(x, y)) hide = true;
            }
            // ---- 0.8.5 (PORT.md section 27): pushed kind per layer detail, for the collision view's colours (the
            // runtime never sees kinds): 13 Low, 14 Medium, 8 High, 15 prebake (was 5 / 8) ----
            const uint8_t vk = li.pre ? 15 : li.h.detail == kHigh ? 8 : li.h.detail == kLow ? 13 : 14;
            // ---- end 0.8.5 ----
            if (!hide) c.out.push_back(t), c.out_kind.push_back(vk);
        }
    }
}

std::wstring cell_path(int cx, int cy) {
    wchar_t b[64];
    std::swprintf(b, 64, L"\\%d_%d.bin", cx, cy);
    return g.dir + b;
}

std::wstring prebake_path(int cx, int cy) {
    wchar_t b[64];
    std::swprintf(b, 64, L"\\prebake\\%d_%d.bin", cx, cy);
    return g.dir + b;
}

// Reads one cell file (user bake or prebake) into c and merges it.
bool load_path(const std::wstring& path, int cx, int cy, Cell& c, std::string& why) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0) f = nullptr;
    if (!f) return why = "no file", false;
    // 2026-12-09 audit: counts are checked against the bytes left in the file before any resize, so a truncated or
    // corrupt cell cannot force a huge allocation.
    int64_t file_size = -1;
    if (_fseeki64(f, 0, SEEK_END) == 0) file_size = _ftelli64(f);
    std::rewind(f);
    auto fits = [&](uint64_t need) {
        const int64_t pos = _ftelli64(f);
        return file_size >= 0 && pos >= 0 && need <= uint64_t(file_size - pos);
    };
    Header h{};
    bool ok = std::fread(&h, sizeof(h), 1, f) == 1;
    if (!ok) why = "short header";
    else if (h.magic != kMagic) why = "bad magic", ok = false;
    else if (h.format != 1 && h.format != kFormat) why = "format " + std::to_string(h.format) + " (want 1 or 2)", ok = false;
    else if (h.image_size != kImageSize || h.timestamp != kTimestamp) why = "other game build", ok = false;
    else if (h.cx != cx || h.cy != cy) why = "cell coordinates differ from the name", ok = false;
    else if (h.ntris > 2000000) why = "triangle count not sane", ok = false;
    else if (!fits(uint64_t(h.ntris) * (sizeof(SvHostTri) + 1))) why = "short body", ok = false;
    if (ok) {
        c = Cell{};
        c.cx = cx, c.cy = cy, c.mask = h.mask;
        c.tris.resize(h.ntris);
        c.kinds.resize(h.ntris);
        ok = (h.ntris == 0 || std::fread(c.tris.data(), sizeof(SvHostTri), h.ntris, f) == h.ntris) &&
             (h.ntris == 0 || std::fread(c.kinds.data(), 1, h.ntris, f) == h.ntris);
        if (!ok) why = "short body";
        const uint32_t nl = h.format >= 2 ? h.reserved : 0;
        if (ok && nl > 256) ok = false, why = "layer count not sane";
        for (uint32_t i = 0; ok && i < nl; ++i) {
            Layer l;
            if (std::fread(&l.h, sizeof(l.h), 1, f) != 1) {
                ok = false, why = "short layer header";
                break;
            }
            const LayerHdr& lh = l.h;
            if (lh.cw < 0 || lh.ch < 0 || int64_t(lh.cw) * lh.ch > 4000000 || lh.ntris > 2000000 || lh.detail > kHigh ||
                !(lh.cov_step > 0.01f && lh.cov_step < 64.0f) || !std::isfinite(lh.x0 + lh.y0 + lh.x1 + lh.y1)) {
                ok = false, why = "layer header not sane";
                break;
            }
            if (!fits(uint64_t(lh.cw) * uint64_t(lh.ch) + uint64_t(lh.ntris) * (sizeof(SvHostTri) + 1))) {
                ok = false, why = "short layer body";
                break;
            }
            l.cov.resize(size_t(lh.cw) * size_t(lh.ch));
            l.tris.resize(lh.ntris);
            l.kinds.resize(lh.ntris);
            ok = (l.cov.empty() || std::fread(l.cov.data(), 1, l.cov.size(), f) == l.cov.size()) &&
                 (lh.ntris == 0 || std::fread(l.tris.data(), sizeof(SvHostTri), lh.ntris, f) == lh.ntris) &&
                 (lh.ntris == 0 || std::fread(l.kinds.data(), 1, lh.ntris, f) == lh.ntris);
            if (!ok) why = "short layer body";
            else c.layers.push_back(std::move(l));
        }
        auto finite = [](const std::vector<SvHostTri>& v) {
            for (const SvHostTri& t : v)
                if (!std::isfinite(t.a.x + t.a.y + t.a.z + t.b.x + t.b.y + t.b.z + t.c.x + t.c.y + t.c.z)) return false;
            return true;
        };
        if (ok && !finite(c.tris)) ok = false, why = "non-finite vertex";
        for (const Layer& l : c.layers)
            if (ok && !finite(l.tris)) ok = false, why = "non-finite layer vertex";
        if (ok) merge_cell(c);
    }
    std::fclose(f);
    return ok;
}

// The user's own cell file only (what save_layer merges into and rewrites: prebake layers are never saved there).
bool load_file(int cx, int cy, Cell& c, std::string& why) { return load_path(cell_path(cx, cy), cx, cy, c, why); }

// 0.8.4: the cell as used while skating: the user's file, plus bake\prebake\<cell>.bin under it (bake_prebake=1).
// A user bake wins wherever it covers (its layers and its base's sub-tiles); the prebake fills the rest.
bool load_for_use(int cx, int cy, Cell& c, std::string& why, std::string& pre_why) {
    std::string uwhy;
    const bool user = load_file(cx, cy, c, uwhy);
    if (!user) c = Cell{}, c.cx = cx, c.cy = cy;
    bool pre = false;
    pre_why = g.prebake ? "" : "off (bake_prebake=0)";
    if (g.prebake) {
        Cell p;
        pre = load_path(prebake_path(cx, cy), cx, cy, p, pre_why);
        if (pre) {
            size_t n = 0;
            for (Layer& l : p.layers) l.pre = true, c.layers.push_back(std::move(l)), ++n;
            if (!p.tris.empty()) pre_why = "base triangles in a prebake file ignored";
            if (!n) pre = false, pre_why = "no layers";
        }
    }
    c.user = user, c.prebake = pre;
    if (!user && !pre) return why = uwhy, false;
    if (!user && uwhy != "no file") why = "user file unusable (" + uwhy + "): prebake only";
    merge_cell(c);
    return true;
}

bool save_file(const Cell& c) {
    CreateDirectoryW(g.dir.c_str(), nullptr);
    const std::wstring p = cell_path(c.cx, c.cy), tmp = p + L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0) f = nullptr;
    if (!f) return false;
    Header h{};
    h.magic = kMagic, h.format = kFormat, h.image_size = kImageSize, h.timestamp = kTimestamp;
    std::snprintf(h.plugin, sizeof(h.plugin), "%s", kPluginVersion);
    h.cx = c.cx, h.cy = c.cy, h.mask = c.mask, h.ntris = static_cast<uint32_t>(c.tris.size());
    h.reserved = static_cast<uint32_t>(c.layers.size());
    bool ok = std::fwrite(&h, sizeof(h), 1, f) == 1;
    if (ok && !c.tris.empty())
        ok = std::fwrite(c.tris.data(), sizeof(SvHostTri), c.tris.size(), f) == c.tris.size() &&
             std::fwrite(c.kinds.data(), 1, c.kinds.size(), f) == c.kinds.size();
    for (const Layer& l : c.layers) {
        if (!ok) break;
        LayerHdr lh = l.h;
        lh.ntris = static_cast<uint32_t>(l.tris.size());
        ok = std::fwrite(&lh, sizeof(lh), 1, f) == 1 &&
             (l.cov.empty() || std::fwrite(l.cov.data(), 1, l.cov.size(), f) == l.cov.size()) &&
             (l.tris.empty() || (std::fwrite(l.tris.data(), sizeof(SvHostTri), l.tris.size(), f) == l.tris.size() &&
                                 std::fwrite(l.kinds.data(), 1, l.kinds.size(), f) == l.kinds.size()));
    }
    std::fclose(f);
    if (!ok) return DeleteFileW(tmp.c_str()), false;
    return MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// Greedy merge of flat axis-aligned 0.5 m lattice cells (both halves present, same height) into rectangles.
void merge_flat(std::vector<SvHostTri>& tris) {
    constexpr float kStep = 0.5f;
    struct Key {
        int z, x, y;
        bool operator<(const Key& o) const { return std::tie(z, y, x) < std::tie(o.z, o.y, o.x); }
    };
    std::map<Key, int> halves;  // count of triangles per lattice cell
    std::vector<int> cell_of_tri(tris.size(), 0);
    std::vector<Key> keys(tris.size());
    std::vector<uint8_t> cand(tris.size(), 0);
    for (size_t i = 0; i < tris.size(); ++i) {
        const SvHostTri& t = tris[i];
        if (std::fabs(t.a.z - t.b.z) > 0.001f || std::fabs(t.a.z - t.c.z) > 0.001f) continue;
        const float lx = std::min({t.a.x, t.b.x, t.c.x}), hx = std::max({t.a.x, t.b.x, t.c.x});
        const float ly = std::min({t.a.y, t.b.y, t.c.y}), hy = std::max({t.a.y, t.b.y, t.c.y});
        if (std::fabs(hx - lx - kStep) > 0.002f || std::fabs(hy - ly - kStep) > 0.002f) continue;
        const float gx = lx / kStep, gy = ly / kStep;
        if (std::fabs(gx - std::round(gx)) > 0.004f || std::fabs(gy - std::round(gy)) > 0.004f) continue;
        keys[i] = {static_cast<int>(std::lround(t.a.z * 1000.0f)), static_cast<int>(std::lround(gx)),
                   static_cast<int>(std::lround(gy))};
        cand[i] = 1;
        ++halves[keys[i]];
    }
    std::map<Key, bool> full;  // cells with both halves (value = consumed)
    for (const auto& [k, n] : halves)
        if (n == 2) full[k] = false;
    if (full.empty()) return;
    std::vector<SvHostTri> out;
    out.reserve(tris.size());
    for (size_t i = 0; i < tris.size(); ++i)
        if (!cand[i] || !full.count(keys[i])) out.push_back(tris[i]);
    for (auto& [k, used] : full) {
        if (used) continue;
        int w = 1;
        while (true) {
            auto it = full.find({k.z, k.x + w, k.y});
            if (it == full.end() || it->second) break;
            ++w;
        }
        int h = 1;
        while (true) {
            bool row = true;
            for (int dx = 0; dx < w && row; ++dx) {
                auto it = full.find({k.z, k.x + dx, k.y + h});
                row = it != full.end() && !it->second;
            }
            if (!row) break;
            ++h;
        }
        for (int dy = 0; dy < h; ++dy)
            for (int dx = 0; dx < w; ++dx) full[{k.z, k.x + dx, k.y + dy}] = true;
        const float z = k.z / 1000.0f, ax = k.x * kStep, ay = k.y * kStep, bx = ax + w * kStep, by = ay + h * kStep;
        const SvVec3 a{ax, ay, z}, b{bx, ay, z}, c{bx, by, z}, d{ax, by, z};
        out.push_back({a, b, c, 0});  // CCW from above: up-facing
        out.push_back({a, c, d, 0});
    }
    tris.swap(out);
}

void scan(float px, float py, bool& changed) {
    const ULONGLONG now = GetTickCount64();
    const float r = g.load_radius;
    // unload far cells
    for (auto it = g.loaded.begin(); it != g.loaded.end();) {
        const float cx = (it->first.first + 0.5f) * kCell, cy = (it->first.second + 0.5f) * kCell;
        if (std::hypot(cx - px, cy - py) > r + kCell) {
            BLOGI("unloaded cell %d_%d (%zu triangles): out of range", it->first.first, it->first.second,
                  it->second.tris.size());
            it = g.loaded.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    for (int cx = cell_of(px - r); cx <= cell_of(px + r); ++cx)
        for (int cy = cell_of(py - r); cy <= cell_of(py + r); ++cy) {
            const float nx = std::clamp(px, cx * kCell, (cx + 1) * kCell), ny = std::clamp(py, cy * kCell, (cy + 1) * kCell);
            if (std::hypot(nx - px, ny - py) > r) continue;
            if (g.loaded.count({cx, cy})) continue;
            auto ab = g.absent.find({cx, cy});
            if (ab != g.absent.end() && now < ab->second) continue;
            Cell c;
            std::string why, pre_why;
            LARGE_INTEGER t0, t1, f;
            QueryPerformanceCounter(&t0);
            const bool ok = load_for_use(cx, cy, c, why, pre_why);
            QueryPerformanceCounter(&t1);
            QueryPerformanceFrequency(&f);
            if (!ok) {
                if (why != "no file") BLOGW("cell %d_%d SKIPPED: %s", cx, cy, why.c_str());
                g.absent[{cx, cy}] = now + 30000;
                continue;
            }
            int subs = 0;
            for (uint64_t m = c.mask; m; m &= m - 1) ++subs;
            size_t pre_in = 0, pre_out = 0;
            for (const Layer& l : c.layers)
                if (l.pre) pre_in += l.tris.size();
            if (c.prebake) {
                // prebake triangles kept by merge_cell (same rule re-tested; once per load, for the log)
                for (const Layer& l : c.layers) {
                    if (!l.pre) continue;
                    for (const SvHostTri& t : l.tris) {
                        const float x = (t.a.x + t.b.x + t.c.x) / 3.0f, y = (t.a.y + t.b.y + t.c.y) / 3.0f;
                        bool hide = !g_prebake_wins && base_covers(c, x, y);
                        for (const Layer& u : c.layers)
                            if (!hide && !g_prebake_wins && !u.pre && u.covers(x, y)) hide = true;
                        pre_out += hide ? 0 : 1;
                    }
                }
            }
            const char* src = c.user && c.prebake ? "user bake + prebake" : c.user ? "user bake" : "prebake";
            BLOGI("loaded cell %d_%d from %s: %zu base triangles, %d of 64 sub-tiles covered, %zu layers -> %zu triangles "
                  "pushed (%.1f ms)%s%s",
                  cx, cy, src, c.tris.size(), subs, c.layers.size(), c.out.size(),
                  static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart),
                  why.empty() ? "" : "; ", why.c_str());
            if (c.prebake)
                BLOGI("  cell %d_%d prebake (bake\\prebake\\%d_%d.bin, from the game's .zbn collision): %zu of %zu "
                      "triangles used, %zu left out under the user's bake%s",
                      cx, cy, cx, cy, pre_out, pre_in, pre_in - pre_out, c.user ? "" : " (no user bake of this cell)");
            else if (c.user && g.prebake && pre_why != "no file")
                BLOGW("  cell %d_%d prebake file SKIPPED: %s", cx, cy, pre_why.c_str());
            for (const Layer& l : c.layers) {
                size_t ncov = 0;
                for (uint8_t b : l.cov) ncov += b ? 1 : 0;
                BLOGI("  cell %d_%d layer %s%s: (%.1f..%.1f, %.1f..%.1f), %zu triangles, %zu of %d squares covered "
                      "(%.2f m), model %016llX, baked %u",
                      cx, cy, detail_name(l.h.detail), l.pre ? " (prebake)" : "", l.h.x0, l.h.x1, l.h.y0, l.h.y1,
                      l.tris.size(), ncov, l.h.cw * l.h.ch, l.h.cov_step, static_cast<unsigned long long>(l.h.model),
                      l.h.time);
            }
            // ---- 0.8.5 (PORT.md section 27): a user cell older than the cleaner is cleaned on the worker ----
            if (c.user) bake_clean::note_loaded(cx, cy);
            // ---- end 0.8.5 ----
            g.loaded[{cx, cy}] = std::move(c);
            changed = true;
        }
}

void clear_here(float px, float py, bool& changed) {
    const std::wstring cleared = g.dir + L"\\_cleared";
    CreateDirectoryW(cleared.c_str(), nullptr);
    int moved = 0;
    const float r = g.radius;
    for (int cx = cell_of(px - r); cx <= cell_of(px + r); ++cx)
        for (int cy = cell_of(py - r); cy <= cell_of(py + r); ++cy) {
            const std::wstring p = cell_path(cx, cy);
            if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            wchar_t b[96];
            std::swprintf(b, 96, L"\\%d_%d.%llu.bin", cx, cy, static_cast<unsigned long long>(GetTickCount64()));
            if (MoveFileExW(p.c_str(), (cleared + b).c_str(), MOVEFILE_REPLACE_EXISTING)) {
                ++moved;
                BLOGI("cleared cell %d_%d (file moved to bake\\_cleared\\)", cx, cy);
            } else {
                BLOGW("clear: could not move cell %d_%d (error %lu)", cx, cy, GetLastError());
            }
            if (g.loaded.erase({cx, cy})) changed = true;
        }
    g.absent.clear();
    BLOGI("clear: %d cell files within %.0f m moved; loaded cells now %zu (bake\\prebake\\ files are kept and reload "
          "where no user bake covers; bake_prebake=0 turns them off)",
          moved, r, g.loaded.size());
}

void bake_start(const vise::NativeHandle&, float px, float py, float pz) {
    const float r = g.radius;
    g.x0 = std::floor((px - r) / kSub) * kSub;
    g.y0 = std::floor((py - r) / kSub) * kSub;
    g.x1 = std::ceil((px + r) / kSub) * kSub;
    g.y1 = std::ceil((py + r) / kSub) * kSub;
    g.pz = pz;
    std::vector<vise::Vec3> origins;
    for (float y = g.y0 + 6.0f; y < g.y1; y += 12.0f)
        for (float x = g.x0 + 6.0f; x < g.x1; x += 12.0f) {
            float z = pz;
            float gz = 0;
            if (g.ground && g.ground(x, y, gz) && std::isfinite(gz) && std::fabs(gz - pz) < 30.0f) z = gz;
            origins.push_back({x, y, z});
        }
    g.centres.clear();
    for (float y = g.y0 + 11.0f; y < g.y1 + 10.0f; y += 22.0f)
        for (float x = g.x0 + 11.0f; x < g.x1 + 10.0f; x += 22.0f) {
            float z = pz, gz = 0;
            if (g.ground && g.ground(x, y, gz) && std::isfinite(gz) && std::fabs(gz - pz) < 30.0f) z = gz;
            g.centres.push_back({x, y, z});
        }
    g.ci = 0;
    g.forced = false;
    g.gw = static_cast<int>(g.x1 - g.x0);
    g.gh = static_cast<int>(g.y1 - g.y0);
    g.sample_ok.assign(size_t(g.gw) * size_t(g.gh), 0);
    g.g_tris.clear();
    g.passes_ok = g.passes_timeout = 0;
    g.t_start = GetTickCount64();
    std::snprintf(g.what, sizeof(g.what), "area r %.0f m", r);
    walls::bake_begin(origins, g.walls_rays);
    g.ph = Phase::walls;
    BLOGI("bake STARTED at (%.1f, %.1f, %.1f), square (%.0f..%.0f, %.0f..%.0f) = %d x %d m: %zu wall origins, then %zu "
          "fine passes (stand still; progress every 5 s)",
          px, py, pz, g.x0, g.x1, g.y0, g.y1, g.gw, g.gh, origins.size(), g.centres.size());
}

void collect_pass(const vise::Vec3& c) {
    const float ox0 = std::max(c.x - 11.0f, g.x0), oy0 = std::max(c.y - 11.0f, g.y0);
    const float ox1 = std::min(c.x + 11.0f, g.x1), oy1 = std::min(c.y + 11.0f, g.y1);
    static std::vector<SvHostTri> mesh;
    mesh.clear();
    fine::append(mesh);
    for (const SvHostTri& t : mesh) {
        const float cx = (t.a.x + t.b.x + t.c.x) / 3.0f, cy = (t.a.y + t.b.y + t.c.y) / 3.0f;
        if (cx >= ox0 && cx < ox1 && cy >= oy0 && cy < oy1) g.g_tris.push_back(t);
    }
    for (int iy = 0; iy < g.gh; ++iy)
        for (int ix = 0; ix < g.gw; ++ix) {
            const float x = g.x0 + ix + 0.5f, y = g.y0 + iy + 0.5f;
            if (x < ox0 || x >= ox1 || y < oy0 || y >= oy1) continue;
            float z = 0;
            if (fine::covered_at(x, y, z)) g.sample_ok[size_t(iy) * g.gw + ix] = 1;
        }
}

void bake_save(bool& changed) {
    std::vector<SvHostTri> wt;
    std::vector<uint8_t> wk;
    uint32_t columns = 0;
    walls::bake_take(g.x0, g.y0, g.x1, g.y1, wt, wk, columns);
    {  // ---- 0.8.5 (PORT.md section 27): drop non-finite / sliver / zero-area / needle triangles before saving ----
        bake_clean::DropCounts dg, dw;
        const uint32_t ng = bake_clean::drop_bad(g.g_tris, nullptr, dg), nw = bake_clean::drop_bad(wt, &wk, dw);
        BLOGI("bake clean (area bake): ground %u dropped (%s); walls %u dropped (%s)", ng,
              bake_clean::counts_text(dg).c_str(), nw, bake_clean::counts_text(dw).c_str());
    }  // ---- end 0.8.5 ----
    const size_t ground_raw = g.g_tris.size();
    merge_flat(g.g_tris);
    // covered sub-tiles: every 1 m sample produced ground
    const int stx = g.gw / static_cast<int>(kSub), sty = g.gh / static_cast<int>(kSub);
    std::vector<uint8_t> sub_ok(size_t(stx) * size_t(sty), 0);
    int covered = 0;
    for (int ty = 0; ty < sty; ++ty)
        for (int tx = 0; tx < stx; ++tx) {
            bool all = true;
            for (int y = 0; y < 8 && all; ++y)
                for (int x = 0; x < 8 && all; ++x) all = g.sample_ok[size_t(ty * 8 + y) * g.gw + (tx * 8 + x)] != 0;
            sub_ok[size_t(ty) * stx + tx] = all ? 1 : 0;
            covered += all ? 1 : 0;
        }
    auto sub_at = [&](float x, float y) -> bool {
        const int tx = static_cast<int>(std::floor((x - g.x0) / kSub)), ty = static_cast<int>(std::floor((y - g.y0) / kSub));
        return tx >= 0 && ty >= 0 && tx < stx && ty < sty && sub_ok[size_t(ty) * stx + tx];
    };
    std::map<std::pair<int, int>, Cell> cells;
    auto put = [&](const SvHostTri& t, uint8_t kind) {
        const float cx = (t.a.x + t.b.x + t.c.x) / 3.0f, cy = (t.a.y + t.b.y + t.c.y) / 3.0f;
        if (!sub_at(cx, cy)) return;
        Cell& c = cells[{cell_of(cx), cell_of(cy)}];
        c.tris.push_back(t);
        c.kinds.push_back(kind);
    };
    for (const SvHostTri& t : g.g_tris) put(t, 0);
    for (size_t i = 0; i < wt.size(); ++i) put(wt[i], wk[i] ? 3 : 2);
    // masks (also for cells that only got covered ground with no triangles stored, e.g. none)
    for (int ty = 0; ty < sty; ++ty)
        for (int tx = 0; tx < stx; ++tx) {
            if (!sub_ok[size_t(ty) * stx + tx]) continue;
            const float x = g.x0 + tx * kSub + 1.0f, y = g.y0 + ty * kSub + 1.0f;
            const int cx = cell_of(x), cy = cell_of(y);
            Cell& c = cells[{cx, cy}];
            const int sx = static_cast<int>((x - cx * kCell) / kSub), sy = static_cast<int>((y - cy * kCell) / kSub);
            c.mask |= 1ull << (sy * kSubN + sx);
        }
    int saved = 0;
    size_t total = 0;
    for (auto& [k, c] : cells) {
        c.cx = k.first, c.cy = k.second;
        if (!c.mask) continue;
        Cell old;
        std::string why;
        if (load_file(c.cx, c.cy, old, why)) {  // keep the old cell's triangles outside the newly covered sub-tiles
            for (size_t i = 0; i < old.tris.size(); ++i) {
                const SvHostTri& t = old.tris[i];
                const float x = (t.a.x + t.b.x + t.c.x) / 3.0f, y = (t.a.y + t.b.y + t.c.y) / 3.0f;
                const int sx = std::clamp(static_cast<int>((x - c.cx * kCell) / kSub), 0, 7);
                const int sy = std::clamp(static_cast<int>((y - c.cy * kCell) / kSub), 0, 7);
                if ((c.mask >> (sy * kSubN + sx)) & 1u) continue;
                c.tris.push_back(t);
                c.kinds.push_back(old.kinds[i]);
            }
            c.mask |= old.mask;
            c.layers = std::move(old.layers);  // v2: detail layers are kept (they override the base where they cover)
        }
        if (save_file(c)) {
            ++saved;
            total += c.tris.size();
            BLOGI("saved cell %d_%d: %zu triangles, mask %016llX", c.cx, c.cy, c.tris.size(),
                  static_cast<unsigned long long>(c.mask));
            bake_clean::queue_cell(c.cx, c.cy, "after an area bake");  // 0.8.5 (PORT.md section 27)
        } else {
            BLOGW("could not save cell %d_%d (error %lu)", c.cx, c.cy, GetLastError());
        }
        g.loaded.erase({c.cx, c.cy});
    }
    g.absent.clear();
    changed = true;
    BLOGI("bake DONE in %.1f s: %d of %d sub-tiles fully covered; ground %zu -> %zu triangles after the flat merge "
          "(%u passes, %u timed out), walls %zu triangles from %u columns; %d cell files, %zu triangles",
          (GetTickCount64() - g.t_start) / 1000.0, covered, stx * sty, ground_raw, g.g_tris.size(), g.passes_ok,
          g.passes_timeout, wt.size(), columns, saved, total);
    char res[128];
    std::snprintf(res, sizeof(res), "Baked %d cells, %zu tris, %.0f s (%d of %d sub-tiles covered)", saved, total,
                  (GetTickCount64() - g.t_start) / 1000.0, covered, stx * sty);
    bake_panel::result(saved ? 1 : 3, saved ? res : "Failed: no sub-tile fully covered (nothing saved)");
    g.g_tris.clear();
    g.g_tris.shrink_to_fit();
    g.sample_ok.clear();
    walls::invalidate();
}

void panel_tick(ULONGLONG now) {
    if (now < g.next_panel) return;
    g.next_panel = now + 100;
    float p = 0;
    char phase[48];
    if (g.ph == Phase::walls) {
        const float w = walls::bake_progress();
        p = 0.4f * w;
        std::snprintf(phase, sizeof(phase), "walls sweep %.0f %%", w * 100.0f);
    } else if (g.ph == Phase::ground) {
        const float q = g.centres.empty() ? 1.0f : static_cast<float>(g.ci) / static_cast<float>(g.centres.size());
        p = 0.4f + 0.58f * q;
        std::snprintf(phase, sizeof(phase), "ground grid (fine pass %zu of %zu)", std::min(g.ci + 1, g.centres.size()),
                      g.centres.size());
    } else {
        p = 0.99f;
        std::snprintf(phase, sizeof(phase), "saving");
    }
    const double el = (now - g.t_start) / 1000.0;
    bake_panel::running(g.what, "Medium", phase, p, 0, 0, el, p > 0.02f ? el / p * (1.0 - p) : -1.0);
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini_path, const std::wstring& skate_dir) {
    g.host = host;
    g.dir = skate_dir + L"\\bake";
    g.radius = static_cast<float>(std::clamp(ini_num(ini_path, "bake_radius", 60.0), 16.0, 200.0));
    g.load_radius = static_cast<float>(std::clamp(ini_num(ini_path, "bake_load_radius", 48.0), 8.0, 200.0));
    g.walls_rays = static_cast<int>(std::clamp(ini_num(ini_path, "bake_wall_rays_per_tick", 96.0), 8.0, 2048.0));
    g.on.store(ini_num(ini_path, "bake", 1.0) != 0.0);
    g.last_on = g.on.load();
    BLOGI("init: baked cells %s, bake_radius %.0f m, bake_load_radius %.0f m, %d wall rays per tick while baking; "
          "folder plugins\\skate\\bake",
          g.on.load() ? "ON" : "off", g.radius, g.load_radius, g.walls_rays);
    g.prebake = ini_num(ini_path, "bake_prebake", 1.0) != 0.0;
    g_prebake_wins = ini_num(ini_path, "bake_prebake_wins", 1.0) != 0.0;
    BLOGI("init: bake_prebake_wins=%d (%s)", g_prebake_wins ? 1 : 0,
          g_prebake_wins ? "the game's exact park mesh wins over sampled user bakes where it covers"
                         : "user bakes win over the prebake (0.8.4 rule)");
    int npre = 0;
    WIN32_FIND_DATAW fd{};
    if (HANDLE h = FindFirstFileW((g.dir + L"\\prebake\\*.bin").c_str(), &fd); h != INVALID_HANDLE_VALUE) {
        do ++npre;
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    BLOGI("init: prebake %s, %d cell files in bake\\prebake\\ (offline, from the game's .zbn collision; a user bake of "
          "the same area wins)",
          g.prebake ? "ON" : "off (bake_prebake=0)", npre);
}

void set_enabled(bool on) { g.on.store(on); }
bool enabled() { return g.on.load(); }
void request_bake() { g.req_bake.store(true); }
void request_clear() { g.req_clear.store(true); }
void set_ground_lookup(GroundFn fn) { g.ground = fn; }
bool baking() { return g.ph != Phase::idle; }

bool tick(const vise::NativeHandle& ped, float px, float py, float pz, bool skating) {
    bool changed = false;
    const bool on = g.on.load();
    if (on != g.last_on) {
        g.last_on = on;
        BLOGI("baked cells %s (menu)", on ? "ON" : "OFF (live sampling everywhere)");
        walls::invalidate();
        changed = true;
    }
    if (!std::isfinite(px + py + pz)) return changed;
    if (const float rr = g.radius_req.exchange(-1.0f); rr > 0.0f) g.radius = rr;
    if (g.req_clear.exchange(false)) clear_here(px, py, changed), walls::invalidate();
    if (g.req_cancel.exchange(false) && g.ph != Phase::idle) {
        walls::bake_cancel();
        g.ph = Phase::idle;
        g.g_tris.clear();
        g.sample_ok.clear();
        fine::force_pass(px, py, pz);
        BLOGI("bake CANCELLED after %.1f s (menu): nothing saved", (GetTickCount64() - g.t_start) / 1000.0);
        bake_panel::result(2, "Cancelled (nothing saved)");
    }
    if (g.req_bake.exchange(false)) {
        if (skating) BLOGW("bake refused: stop skating first (stand still on foot)"),
            bake_panel::result(3, "Failed: stop skating first", "area bake", "Medium");
        else if (g.ph != Phase::idle) BLOGW("bake refused: one is running");
        else bake_start(ped, px, py, pz);
    }
    const ULONGLONG now = GetTickCount64();
    if (g.ph != Phase::idle) panel_tick(now);
    switch (g.ph) {
        case Phase::idle: break;
        case Phase::walls:
            if (walls::bake_done()) {
                g.ph = Phase::ground;
                BLOGI("bake: walls sweep done after %.1f s; fine passes next", (now - g.t_start) / 1000.0);
            } else if (now >= g.t_pass) {
                g.t_pass = now + 5000;
                BLOGI("bake: walls sweep %.0f %%", walls::bake_progress() * 100.0f);
            }
            break;
        case Phase::ground: {
            if (g.ci >= g.centres.size()) {
                g.ph = Phase::save;
                break;
            }
            const vise::Vec3& c = g.centres[g.ci];
            if (!g.forced) {
                fine::force_pass(c.x, c.y, c.z);
                g.forced = true;
                g.t_pass = now;
            } else if (!fine::busy()) {
                // the published mesh must be this pass's (the fine module may have recentred on the player since)
                float fx0 = 0, fy0 = 0, fx1 = 0, fy1 = 0;
                if (!fine::square(fx0, fy0, fx1, fy1) || std::fabs((fx0 + fx1) * 0.5f - c.x) > 1.0f ||
                    std::fabs((fy0 + fy1) * 0.5f - c.y) > 1.0f) {
                    if (++g.reforce <= 3) {
                        g.forced = false;
                        break;
                    }
                    BLOGW("bake: fine pass at (%.0f, %.0f): the published mesh is centred elsewhere (%.0f, %.0f) after 3 "
                          "tries: skipped", c.x, c.y, (fx0 + fx1) * 0.5f, (fy0 + fy1) * 0.5f);
                    g.reforce = 0;
                    ++g.passes_timeout;
                    ++g.ci;
                    g.forced = false;
                    break;
                }
                g.reforce = 0;
                collect_pass(c);
                ++g.passes_ok;
                ++g.ci;
                g.forced = false;
                if (g.ci % 5 == 0)
                    BLOGI("bake: fine pass %zu of %zu (%.0f s)", g.ci, g.centres.size(), (now - g.t_start) / 1000.0);
            } else if (now - g.t_pass > 20000) {
                ++g.passes_timeout;
                ++g.ci;
                g.forced = false;
                BLOGW("bake: fine pass at (%.0f, %.0f) timed out after 20 s: skipped (its sub-tiles stay live)", c.x, c.y);
            }
            break;
        }
        case Phase::save:
            bake_save(changed);
            g.ph = Phase::idle;
            fine::force_pass(px, py, pz);  // back around the player
            break;
    }
    if (on && now >= g.next_scan) {
        g.next_scan = now + 500;
        bool ch = false;
        scan(px, py, ch);
        if (ch) walls::invalidate(), changed = true;
    }
    return changed;
}

// ---- 2026-12-09 worldcache (PORT.md section 44): the world cache's tiles count as covered too (world_cache.cpp):
// live coarse / fine / wall sampling is left out where a tile has a walkable surface at the player's height ----
bool covered(float x, float y) { return cov(x, y) || wcache::covered(x, y); }

bool covers_square(float x0, float y0, float x1, float y1) {
    if ((!g.on.load() || g.loaded.empty()) && !wcache::active()) return false;
    for (float y = y0 + 0.5f; y < y1; y += kSub * 0.5f)
        for (float x = x0 + 0.5f; x < x1; x += kSub * 0.5f)
            if (!covered(x, y)) return false;
    return covered(x1 - 0.5f, y1 - 0.5f) && covered(x0 + 0.5f, y1 - 0.5f) && covered(x1 - 0.5f, y0 + 0.5f);
}

uint32_t filter(std::vector<SvHostTri>& v, size_t from, std::vector<uint8_t>* kinds) {
    const bool baked = g.on.load() && !g.loaded.empty(), wc = wcache::active();
    if (!baked && !wc) return 0;
    size_t w = from;
    uint32_t by_cache = 0;
    for (size_t i = from; i < v.size(); ++i) {
        const SvHostTri& t = v[i];
        const float x = (t.a.x + t.b.x + t.c.x) / 3.0f, y = (t.a.y + t.b.y + t.c.y) / 3.0f;
        if (baked && cov(x, y)) continue;
        if (wc && wcache::covered(x, y)) {
            ++by_cache;
            continue;
        }
        if (kinds && i < kinds->size()) (*kinds)[w] = (*kinds)[i];
        v[w++] = t;
    }
    const uint32_t n = static_cast<uint32_t>(v.size() - w);
    v.resize(w);
    if (kinds && kinds->size() > w) kinds->resize(w);
    wcache::note_replaced(by_cache);
    return n;
}

int cell_sources(int cx, int cy) {
    if (!g.on.load()) return 0;
    const auto it = g.loaded.find({cx, cy});
    if (it == g.loaded.end()) return 0;
    int r = it->second.user ? 1 : 0;
    for (const Layer& l : it->second.layers) r |= l.pre ? 2 : 1;
    return r;
}

bool covered_layer(float x, float y, bool prebake) {
    if (!g.on.load() || g.loaded.empty()) return false;
    const int cx = cell_of(x), cy = cell_of(y);
    const auto it = g.loaded.find({cx, cy});
    if (it == g.loaded.end()) return false;
    if (!prebake && base_covers(it->second, x, y)) return true;
    for (const Layer& l : it->second.layers)
        if (l.pre == prebake && l.covers(x, y)) return true;
    return false;
}
// ---- end 2026-12-09 worldcache ----

uint32_t append(std::vector<SvHostTri>& out, std::vector<uint8_t>* kinds) {
    if (!g.on.load()) return 0;
    const size_t before = out.size();
    for (const auto& [k, c] : g.loaded) {
        out.insert(out.end(), c.out.begin(), c.out.end());
        if (kinds) kinds->insert(kinds->end(), c.out_kind.begin(), c.out_kind.end());
    }
    return static_cast<uint32_t>(out.size() - before);
}

void log_stats(const char* why) {
    size_t n = 0, nl = 0;
    for (const auto& [k, c] : g.loaded) n += c.out.size(), nl += c.layers.size();
    BLOGI("stats (%s): %s, %zu cells loaded (%zu layers), %zu triangles pushed, area bake radius %.0f m, bake %s", why,
          g.on.load() ? "on" : "off", g.loaded.size(), nl, n, g.radius, g.ph == Phase::idle ? "idle" : "RUNNING");
}

const char* detail_name(int d) { return d == kHigh ? "High" : d == kLow ? "Low" : "Medium"; }

void set_radius(float r) { g.radius_req.store(std::clamp(r, 8.0f, 200.0f)); }
float radius() {
    const float r = g.radius_req.load();
    return r > 0.0f ? r : g.radius;
}
void request_cancel() { g.req_cancel.store(true); }

// ---- 0.8.5 (PORT.md section 27): bake_clean rewrote a user cell file: reload it at the next scan ----
void reload_cell(int cx, int cy) {
    g.loaded.erase({cx, cy});
    g.absent.erase({cx, cy});
    g.next_scan = 0;
}
// ---- end 0.8.5 ----

void layer_rects(float x0, float y0, float x1, float y1, std::vector<LayerRect>& out) {
    for (const auto& [k, c] : g.loaded)
        for (const Layer& l : c.layers) {
            if (l.h.x1 < x0 || l.h.x0 > x1 || l.h.y1 < y0 || l.h.y0 > y1 || l.h.cw <= 0) continue;
            float z = 0;
            size_t n = 0;
            for (const SvHostTri& t : l.tris) z += t.a.z, ++n;
            out.push_back({l.h.x0, l.h.y0, l.h.x1, l.h.y1, n ? z / n : 0.0f, l.h.detail});
        }
}

bool save_layer(const LayerIn& in, int& cells, size_t& tris, std::string& why) {
    cells = 0;
    tris = 0;
    if (in.cw <= 0 || in.ch <= 0 || in.cov.size() != size_t(in.cw) * size_t(in.ch) || in.tris.size() != in.kinds.size())
        return why = "bad layer input", false;
    const float rx1 = in.x0 + in.cw * in.cov_step, ry1 = in.y0 + in.ch * in.cov_step;
    const uint32_t now_s = static_cast<uint32_t>(std::time(nullptr));
    std::map<std::pair<int, int>, Layer> pieces;
    // coverage pieces: region clipped to each cell, aligned to the coverage grid
    for (int cx = cell_of(in.x0); cx <= cell_of(rx1 - 0.001f); ++cx)
        for (int cy = cell_of(in.y0); cy <= cell_of(ry1 - 0.001f); ++cy) {
            const int ix0 = std::max(0, static_cast<int>(std::ceil((cx * kCell - in.x0) / in.cov_step - 1e-4f)));
            const int iy0 = std::max(0, static_cast<int>(std::ceil((cy * kCell - in.y0) / in.cov_step - 1e-4f)));
            const int ix1 = std::min(in.cw, static_cast<int>(std::ceil(((cx + 1) * kCell - in.x0) / in.cov_step - 1e-4f)));
            const int iy1 = std::min(in.ch, static_cast<int>(std::ceil(((cy + 1) * kCell - in.y0) / in.cov_step - 1e-4f)));
            Layer& l = pieces[{cx, cy}];
            l.h = LayerHdr{};
            l.h.cov_step = in.cov_step;
            l.h.detail = in.detail;
            l.h.time = now_s;
            l.h.model = in.model;
            if (ix1 <= ix0 || iy1 <= iy0) {
                l.h.x0 = l.h.x1 = in.x0, l.h.y0 = l.h.y1 = in.y0;
                continue;
            }
            l.h.x0 = in.x0 + ix0 * in.cov_step, l.h.y0 = in.y0 + iy0 * in.cov_step;
            l.h.x1 = in.x0 + ix1 * in.cov_step, l.h.y1 = in.y0 + iy1 * in.cov_step;
            l.h.cw = ix1 - ix0, l.h.ch = iy1 - iy0;
            l.cov.resize(size_t(l.h.cw) * size_t(l.h.ch));
            for (int y = 0; y < l.h.ch; ++y)
                for (int x = 0; x < l.h.cw; ++x) l.cov[size_t(y) * l.h.cw + x] = in.cov[size_t(iy0 + y) * in.cw + ix0 + x];
        }
    for (size_t i = 0; i < in.tris.size(); ++i) {
        const SvHostTri& t = in.tris[i];
        const float x = (t.a.x + t.b.x + t.c.x) / 3.0f, y = (t.a.y + t.b.y + t.c.y) / 3.0f;
        auto it = pieces.find({cell_of(x), cell_of(y)});
        if (it == pieces.end()) {  // margin triangle in a cell the coverage does not reach
            Layer& l = pieces[{cell_of(x), cell_of(y)}];
            l.h = LayerHdr{};
            l.h.cov_step = in.cov_step, l.h.detail = in.detail, l.h.time = now_s, l.h.model = in.model;
            l.h.x0 = l.h.x1 = x, l.h.y0 = l.h.y1 = y;
            it = pieces.find({cell_of(x), cell_of(y)});
        }
        it->second.tris.push_back(t);
        it->second.kinds.push_back(in.kinds[i]);
    }
    CreateDirectoryW(g.dir.c_str(), nullptr);
    bool all_ok = true;
    for (auto& [k, piece] : pieces) {
        if (piece.tris.empty() && piece.h.cw == 0) continue;
        Cell c;
        std::string lwhy;
        if (!load_file(k.first, k.second, c, lwhy)) {
            if (lwhy != "no file") BLOGW("layer save: cell %d_%d had an unusable file (%s): replaced", k.first, k.second,
                                         lwhy.c_str());
            c = Cell{};
        }
        c.cx = k.first, c.cy = k.second;
        // older pieces fully inside the new piece's rectangle are replaced (a re-bake of that region)
        size_t dropped = 0;
        if (piece.h.cw > 0) {
            for (auto it = c.layers.begin(); it != c.layers.end();) {
                const LayerHdr& o = it->h;
                if (o.cw > 0 && o.x0 >= piece.h.x0 - 0.01f && o.y0 >= piece.h.y0 - 0.01f && o.x1 <= piece.h.x1 + 0.01f &&
                    o.y1 <= piece.h.y1 + 0.01f) {
                    it = c.layers.erase(it);
                    ++dropped;
                } else {
                    ++it;
                }
            }
        }
        if (c.layers.size() >= 64) c.layers.erase(c.layers.begin());  // cap: oldest out
        const size_t nt = piece.tris.size();
        c.layers.push_back(std::move(piece));
        if (save_file(c)) {
            ++cells;
            tris += nt;
            BLOGI("layer saved in cell %d_%d: %zu triangles (%s), %zu older pieces replaced, %zu layers in the file", c.cx,
                  c.cy, nt, detail_name(in.detail), dropped, c.layers.size());
            bake_clean::queue_cell(c.cx, c.cy, "after a layer bake");  // 0.8.5 (PORT.md section 27)
        } else {
            all_ok = false;
            BLOGW("layer save: could not write cell %d_%d (error %lu)", c.cx, c.cy, GetLastError());
        }
        g.loaded.erase({c.cx, c.cy});
    }
    g.absent.clear();
    g.next_scan = 0;
    walls::invalidate();
    if (!all_ok) why = "a cell file could not be written";
    return all_ok && cells > 0;
}

}  // namespace bake
