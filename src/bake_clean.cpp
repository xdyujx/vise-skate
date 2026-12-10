// vise-skate: baked cell cleanup. See bake_clean.hpp and PORT.md section 27.

#include "bake_clean.hpp"

#include "world_bake.hpp"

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
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <iterator>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <utility>

namespace bake_clean {
namespace {

// ---- the cell file format (mirror of world_bake.cpp's Header / LayerHdr; checked by size) ----
constexpr uint32_t kMagic = 0x4B424B53u;  // "SKBK"
constexpr uint32_t kImageSize = 0x0B06D000u, kTimestamp = 1794606036u;
constexpr char kStampTag = 'C';
constexpr uint8_t kCleanerVersion = 1;
constexpr const char* kPluginVersion = "0.8.5-exp";
constexpr float kCell = 64.0f;

#pragma pack(push, 1)
struct Header {
    uint32_t magic, format, image_size, timestamp;
    char plugin[16];
    int32_t cx, cy;
    uint64_t mask;
    uint32_t ntris, reserved;
};
struct LayerHdr {
    float x0, y0, x1, y1, cov_step;
    uint8_t detail, pad[3];
    uint32_t time;
    uint64_t model;
    int32_t cw, ch;
    uint32_t ntris, reserved;
};
#pragma pack(pop)
static_assert(sizeof(Header) == 56, "cell header layout");
static_assert(sizeof(LayerHdr) == 52, "layer header layout");

struct List {
    bool layer = false;
    LayerHdr h{};
    std::vector<uint8_t> cov;
    std::vector<SvHostTri> t;
    std::vector<uint8_t> k;
    uint64_t prio = 0;  // base 0; layers 1 | detail << 40 | time (as world_bake for user layers)
    size_t order = 0;   // file order
    bool covers(float x, float y) const {
        if (!layer || h.cw <= 0 || h.ch <= 0 || x < h.x0 || y < h.y0) return false;
        const int ix = static_cast<int>((x - h.x0) / h.cov_step), iy = static_cast<int>((y - h.y0) / h.cov_step);
        return ix < h.cw && iy < h.ch && cov[size_t(iy) * h.cw + ix] != 0;
    }
};

struct CellFile {
    Header h{};
    std::vector<List> lists;  // [0] = base, then layers in file order
};

struct Cfg {
    bool after_bake = true, on_load = true;
    int keep_backups = 3;
    float needle_deg = 0.5f, needle_alt = 0.005f;
    float weld = 0.001f, dup = 0.002f, coplanar = 0.002f, coplanar_deg = 2.0f;
};

struct Job {
    int cx = 0, cy = 0;
    std::string why;
    bool only_if_stale = false;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    std::wstring dir;  // ...\skate\bake
    Cfg cfg;
    std::atomic<bool> req_all{false}, req_here{false};
    // worker
    std::mutex mx;
    std::condition_variable cv;
    std::deque<Job> jobs;
    std::set<std::pair<int, int>> queued;
    std::thread th;
    bool stop = false;
    std::vector<std::string> logs;            // queued for the tick
    std::vector<std::pair<int, int>> reload;  // cells rewritten: the tick reloads them
    std::set<std::pair<int, int>> load_checked;
    uint32_t run_files = 0, run_written = 0;
    uint64_t run_before = 0, run_after = 0;
} g;

void qlog(const char* fmt, ...) {
    char buf[1400];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lk(g.mx);
    if (g.logs.size() < 400) g.logs.emplace_back(buf);
}

double ini_num(const std::wstring& path, const wchar_t* key, double def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", key, L"", buf, 64, path.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double d = std::wcstod(buf, &end);
    return end == buf ? def : d;
}

std::wstring cell_path(int cx, int cy) {
    wchar_t b[64];
    std::swprintf(b, 64, L"\\%d_%d.bin", cx, cy);
    return g.dir + b;
}

bool stamped(const Header& h) {
    return h.plugin[14] == kStampTag && static_cast<uint8_t>(h.plugin[15]) >= kCleanerVersion;
}

// ---- file IO ----
bool read_all(const std::wstring& p, std::vector<uint8_t>& out, ULONGLONG& size, FILETIME& mt) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a)) return false;
    size = (ULONGLONG(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
    mt = a.ftLastWriteTime;
    if (size > 512ull * 1024 * 1024) return false;
    HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    out.resize(static_cast<size_t>(size));
    DWORD got = 0;
    const bool ok = size == 0 || (ReadFile(f, out.data(), static_cast<DWORD>(size), &got, nullptr) && got == size);
    CloseHandle(f);
    return ok;
}

bool parse(const std::vector<uint8_t>& b, int cx, int cy, CellFile& c, std::string& why) {
    size_t at = 0;
    auto take = [&](void* dst, size_t n) {
        if (at + n > b.size()) return false;
        if (n) std::memcpy(dst, b.data() + at, n);
        at += n;
        return true;
    };
    if (!take(&c.h, sizeof(Header))) return why = "short header", false;
    const Header& h = c.h;
    if (h.magic != kMagic) return why = "bad magic", false;
    if (h.format != 1 && h.format != 2) return why = "format " + std::to_string(h.format), false;
    if (h.image_size != kImageSize || h.timestamp != kTimestamp) return why = "other game build", false;
    if (h.cx != cx || h.cy != cy) return why = "cell coordinates differ from the name", false;
    if (h.ntris > 2000000) return why = "triangle count not sane", false;
    // 2026-12-09 audit: sizes checked against the buffer before any resize.
    auto left = [&](uint64_t need) { return need <= uint64_t(b.size() - at); };
    if (!left(uint64_t(h.ntris) * (sizeof(SvHostTri) + 1))) return why = "short body", false;
    c.lists.clear();
    List base;
    base.t.resize(h.ntris);
    base.k.resize(h.ntris);
    if (!take(base.t.data(), h.ntris * sizeof(SvHostTri)) || !take(base.k.data(), h.ntris)) return why = "short body", false;
    c.lists.push_back(std::move(base));
    const uint32_t nl = h.format >= 2 ? h.reserved : 0;
    if (nl > 256) return why = "layer count not sane", false;
    for (uint32_t i = 0; i < nl; ++i) {
        List l;
        l.layer = true;
        if (!take(&l.h, sizeof(LayerHdr))) return why = "short layer header", false;
        const LayerHdr& lh = l.h;
        if (lh.cw < 0 || lh.ch < 0 || int64_t(lh.cw) * lh.ch > 4000000 || lh.ntris > 2000000 || lh.detail > 2 ||
            !(lh.cov_step > 0.01f && lh.cov_step < 64.0f) || !std::isfinite(lh.x0 + lh.y0 + lh.x1 + lh.y1))
            return why = "layer header not sane", false;
        if (!left(uint64_t(lh.cw) * uint64_t(lh.ch) + uint64_t(lh.ntris) * (sizeof(SvHostTri) + 1)))
            return why = "short layer body", false;
        l.cov.resize(size_t(lh.cw) * size_t(lh.ch));
        l.t.resize(lh.ntris);
        l.k.resize(lh.ntris);
        if (!take(l.cov.data(), l.cov.size()) || !take(l.t.data(), lh.ntris * sizeof(SvHostTri)) || !take(l.k.data(), lh.ntris))
            return why = "short layer body", false;
        l.prio = 1ull | (uint64_t(lh.detail) << 40) | (uint64_t(lh.time) << 1);
        l.order = i + 1;
        c.lists.push_back(std::move(l));
    }
    if (at != b.size()) why = "trailing bytes ignored";
    return true;
}

void serialize(const CellFile& c, std::vector<uint8_t>& out) {
    out.clear();
    auto put = [&](const void* p, size_t n) {
        const uint8_t* q = static_cast<const uint8_t*>(p);
        out.insert(out.end(), q, q + n);
    };
    Header h = c.h;
    h.format = c.lists.size() > 1 || h.format >= 2 ? 2u : 1u;
    std::memset(h.plugin, 0, sizeof(h.plugin));
    std::snprintf(h.plugin, 14, "%s", kPluginVersion);
    h.plugin[14] = kStampTag;
    h.plugin[15] = static_cast<char>(kCleanerVersion);
    h.ntris = static_cast<uint32_t>(c.lists[0].t.size());
    h.reserved = h.format >= 2 ? static_cast<uint32_t>(c.lists.size() - 1) : 0;
    put(&h, sizeof(h));
    put(c.lists[0].t.data(), c.lists[0].t.size() * sizeof(SvHostTri));
    put(c.lists[0].k.data(), c.lists[0].k.size());
    for (size_t i = 1; i < c.lists.size(); ++i) {
        const List& l = c.lists[i];
        LayerHdr lh = l.h;
        lh.ntris = static_cast<uint32_t>(l.t.size());
        put(&lh, sizeof(lh));
        put(l.cov.data(), l.cov.size());
        put(l.t.data(), l.t.size() * sizeof(SvHostTri));
        put(l.k.data(), l.k.size());
    }
}

void backup(int cx, int cy, const std::wstring& src, std::wstring& made) {
    const std::wstring bdir = g.dir + L"\\_backup";
    CreateDirectoryW(bdir.c_str(), nullptr);
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[96];
    std::swprintf(name, 96, L"\\%d_%d.%04u%02u%02u-%02u%02u%02u.bin", cx, cy, st.wYear, st.wMonth, st.wDay, st.wHour,
                  st.wMinute, st.wSecond);
    made = bdir + name;
    if (!CopyFileW(src.c_str(), made.c_str(), FALSE)) made.clear();
    // keep the last N per cell (names sort by time)
    wchar_t pat[64];
    std::swprintf(pat, 64, L"\\%d_%d.*.bin", cx, cy);
    std::vector<std::wstring> have;
    WIN32_FIND_DATAW fd{};
    if (HANDLE h = FindFirstFileW((bdir + pat).c_str(), &fd); h != INVALID_HANDLE_VALUE) {
        do have.emplace_back(fd.cFileName);
        while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(have.begin(), have.end());
    const size_t keep = static_cast<size_t>(std::max(1, g.cfg.keep_backups));
    for (size_t i = 0; i + keep < have.size(); ++i) DeleteFileW((bdir + L"\\" + have[i]).c_str());
}

// ---- geometry ----
struct V3 {
    float x, y, z;
};
inline V3 vv(const SvVec3& a) { return {a.x, a.y, a.z}; }
inline V3 sub(const V3& a, const V3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline float dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(const V3& a, const V3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float d2(const SvVec3& a, const SvVec3& b) {
    const float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
    return x * x + y * y + z * z;
}

// 0 ok, 1 non-finite, 2 edge, 3 area, 4 needle
int classify(const SvHostTri& t) {
    const float s = t.a.x + t.a.y + t.a.z + t.b.x + t.b.y + t.b.z + t.c.x + t.c.y + t.c.z;
    if (!std::isfinite(s)) return 1;
    const float e0 = d2(t.a, t.b), e1 = d2(t.b, t.c), e2 = d2(t.c, t.a);
    if (e0 <= 1e-6f || e1 <= 1e-6f || e2 <= 1e-6f) return 2;
    const V3 n = cross(sub(vv(t.b), vv(t.a)), sub(vv(t.c), vv(t.a)));
    const float area2 = std::sqrt(dot(n, n));  // 2 * area
    if (area2 <= 2e-6f) return 3;              // area under 1 mm^2
    // needle: smallest altitude (2A / longest edge) under needle_alt and smallest angle under needle_deg
    const float emax = std::sqrt(std::max({e0, e1, e2}));
    const float alt = area2 / emax;
    if (alt < g.cfg.needle_alt) {
        // smallest angle is opposite the shortest edge: sin = 2A / (product of the other two edges)
        const float ls[3] = {std::sqrt(e0), std::sqrt(e1), std::sqrt(e2)};
        int mi = 0;
        for (int i = 1; i < 3; ++i)
            if (ls[i] < ls[mi]) mi = i;
        const float other = ls[(mi + 1) % 3] * ls[(mi + 2) % 3];
        const float sin_min = other > 0 ? area2 / other : 0.0f;
        if (sin_min < std::sin(g.cfg.needle_deg * 3.14159265f / 180.0f)) return 4;
    }
    return 0;
}

uint64_t cell_key(int64_t x, int64_t y, int64_t z) {
    return (uint64_t(x & 0x1FFFFF) << 42) | (uint64_t(y & 0x1FFFFF) << 21) | uint64_t(z & 0x1FFFFF);
}

struct CleanStats {
    size_t before = 0, after = 0;
    uint32_t welded = 0, dup_exact = 0, dup_near = 0, dup_cross = 0, coplanar = 0;
    DropCounts bad;
};

void weld(CellFile& c, CleanStats& st) {
    const float cs = g.cfg.weld, r2 = cs * cs;
    std::unordered_map<uint64_t, std::vector<SvVec3>> grid;
    size_t nv = 0;
    for (const List& l : c.lists) nv += l.t.size() * 3;
    grid.reserve(nv);
    for (List& l : c.lists)
        for (SvHostTri& t : l.t)
            for (SvVec3* v : {&t.a, &t.b, &t.c}) {
                if (!std::isfinite(v->x + v->y + v->z)) continue;
                const int64_t ix = static_cast<int64_t>(std::floor(v->x / cs)), iy = static_cast<int64_t>(std::floor(v->y / cs)),
                              iz = static_cast<int64_t>(std::floor(v->z / cs));
                const SvVec3* rep = nullptr;
                for (int dz = -1; dz <= 1 && !rep; ++dz)
                    for (int dy = -1; dy <= 1 && !rep; ++dy)
                        for (int dx = -1; dx <= 1 && !rep; ++dx) {
                            auto it = grid.find(cell_key(ix + dx, iy + dy, iz + dz));
                            if (it == grid.end()) continue;
                            for (const SvVec3& r : it->second)
                                if (d2(r, *v) <= r2) {
                                    rep = &r;
                                    break;
                                }
                        }
                if (rep) {
                    if (rep->x != v->x || rep->y != v->y || rep->z != v->z) {
                        *v = *rep;
                        ++st.welded;
                    }
                } else {
                    grid[cell_key(ix, iy, iz)].push_back(*v);
                }
            }
}

// Processes the lists highest priority first; `alive[i][j]` = keep triangle j of list i.
void dedupe(CellFile& c, std::vector<size_t>& order, std::vector<std::vector<uint8_t>>& alive, CleanStats& st) {
    const float cs = g.cfg.dup, r2 = cs * cs;
    struct Ref {
        uint32_t list, idx;
    };
    std::unordered_map<uint64_t, std::vector<Ref>> grid;
    auto same = [&](const SvHostTri& a, const SvHostTri& b, bool& exact) {
        const SvVec3* pa[3] = {&a.a, &a.b, &a.c};
        const SvVec3* pb[3] = {&b.a, &b.b, &b.c};
        static const int perm[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
        for (const auto& p : perm) {
            if (d2(*pa[0], *pb[p[0]]) <= r2 && d2(*pa[1], *pb[p[1]]) <= r2 && d2(*pa[2], *pb[p[2]]) <= r2) {
                exact = d2(*pa[0], *pb[p[0]]) == 0 && d2(*pa[1], *pb[p[1]]) == 0 && d2(*pa[2], *pb[p[2]]) == 0;
                return true;
            }
        }
        return false;
    };
    for (size_t li : order) {
        const List& l = c.lists[li];
        for (size_t j = 0; j < l.t.size(); ++j) {
            if (!alive[li][j]) continue;
            const SvHostTri& t = l.t[j];
            const float mx = (t.a.x + t.b.x + t.c.x) / 3, my = (t.a.y + t.b.y + t.c.y) / 3, mz = (t.a.z + t.b.z + t.c.z) / 3;
            const int64_t ix = static_cast<int64_t>(std::floor(mx / cs)), iy = static_cast<int64_t>(std::floor(my / cs)),
                          iz = static_cast<int64_t>(std::floor(mz / cs));
            bool dup = false, exact = false, cross_list = false;
            for (int dz = -1; dz <= 1 && !dup; ++dz)
                for (int dy = -1; dy <= 1 && !dup; ++dy)
                    for (int dx = -1; dx <= 1 && !dup; ++dx) {
                        auto it = grid.find(cell_key(ix + dx, iy + dy, iz + dz));
                        if (it == grid.end()) continue;
                        for (const Ref& r : it->second)
                            if (same(t, c.lists[r.list].t[r.idx], exact)) {
                                dup = true;
                                cross_list = r.list != li;
                                break;
                            }
                    }
            if (dup) {
                alive[li][j] = 0;
                if (cross_list) ++st.dup_cross;
                else if (exact) ++st.dup_exact;
                else ++st.dup_near;
            } else {
                grid[cell_key(ix, iy, iz)].push_back({static_cast<uint32_t>(li), static_cast<uint32_t>(j)});
            }
        }
    }
}

// A triangle of a lower-priority list that a higher-priority layer covers and reproduces coplanar.
void coplanar_covered(CellFile& c, std::vector<size_t>& order, std::vector<std::vector<uint8_t>>& alive, CleanStats& st) {
    const float cos_tol = std::cos(g.cfg.coplanar_deg * 3.14159265f / 180.0f), dtol = g.cfg.coplanar;
    for (size_t oi = 0; oi < order.size(); ++oi) {
        const List& hi = c.lists[order[oi]];
        if (!hi.layer || hi.t.empty()) continue;
        // plan grid (1 m) of hi's non-vertical triangles
        std::unordered_map<uint64_t, std::vector<uint32_t>> grid;
        std::vector<V3> nrm(hi.t.size());
        for (size_t j = 0; j < hi.t.size(); ++j) {
            if (!alive[order[oi]][j]) continue;
            const SvHostTri& t = hi.t[j];
            V3 n = cross(sub(vv(t.b), vv(t.a)), sub(vv(t.c), vv(t.a)));
            const float nl = std::sqrt(dot(n, n));
            if (!(nl > 0)) continue;
            n = {n.x / nl, n.y / nl, n.z / nl};
            nrm[j] = n;
            if (std::fabs(n.z) < 0.3f) continue;
            const int64_t x0 = static_cast<int64_t>(std::floor(std::min({t.a.x, t.b.x, t.c.x})));
            const int64_t x1 = static_cast<int64_t>(std::floor(std::max({t.a.x, t.b.x, t.c.x})));
            const int64_t y0 = static_cast<int64_t>(std::floor(std::min({t.a.y, t.b.y, t.c.y})));
            const int64_t y1 = static_cast<int64_t>(std::floor(std::max({t.a.y, t.b.y, t.c.y})));
            if ((x1 - x0 + 1) * (y1 - y0 + 1) > 20000) continue;
            for (int64_t y = y0; y <= y1; ++y)
                for (int64_t x = x0; x <= x1; ++x) grid[cell_key(x, y, 0)].push_back(static_cast<uint32_t>(j));
        }
        if (grid.empty()) continue;
        for (size_t oj = oi + 1; oj < order.size(); ++oj) {  // every lower-priority list
            const size_t li = order[oj];
            const List& lo = c.lists[li];
            for (size_t j = 0; j < lo.t.size(); ++j) {
                if (!alive[li][j]) continue;
                const SvHostTri& t = lo.t[j];
                const float mx = (t.a.x + t.b.x + t.c.x) / 3, my = (t.a.y + t.b.y + t.c.y) / 3;
                if (!hi.covers(mx, my)) continue;
                V3 n = cross(sub(vv(t.b), vv(t.a)), sub(vv(t.c), vv(t.a)));
                const float nl = std::sqrt(dot(n, n));
                if (!(nl > 0)) continue;
                n = {n.x / nl, n.y / nl, n.z / nl};
                if (std::fabs(n.z) < 0.3f) continue;
                auto it = grid.find(cell_key(static_cast<int64_t>(std::floor(mx)), static_cast<int64_t>(std::floor(my)), 0));
                if (it == grid.end()) continue;
                for (uint32_t u : it->second) {
                    const SvHostTri& h = hi.t[u];
                    const V3 hn = nrm[u];
                    if (dot(hn, n) < cos_tol) continue;
                    const V3 ha = vv(h.a);
                    const float pd = dot(hn, ha);
                    if (std::fabs(dot(hn, vv(t.a)) - pd) > dtol || std::fabs(dot(hn, vv(t.b)) - pd) > dtol ||
                        std::fabs(dot(hn, vv(t.c)) - pd) > dtol)
                        continue;
                    // centroid inside h in plan
                    const float ux = h.b.x - h.a.x, uy = h.b.y - h.a.y, wx = h.c.x - h.a.x, wy = h.c.y - h.a.y;
                    const float den = ux * wy - uy * wx;
                    if (std::fabs(den) < 1e-9f) continue;
                    const float px = mx - h.a.x, py = my - h.a.y;
                    const float l1 = (px * wy - py * wx) / den, l2 = (ux * py - uy * px) / den;
                    if (l1 < -1e-4f || l2 < -1e-4f || l1 + l2 > 1.0001f) continue;
                    alive[li][j] = 0;
                    ++st.coplanar;
                    break;
                }
            }
        }
    }
}

bool clean_cell(const Job& j) {
    const std::wstring p = cell_path(j.cx, j.cy);
    std::vector<uint8_t> raw;
    ULONGLONG size = 0;
    FILETIME mt{};
    if (!read_all(p, raw, size, mt)) {
        if (!j.only_if_stale) qlog("clean cell %d_%d (%s): no readable file", j.cx, j.cy, j.why.c_str());
        return false;
    }
    CellFile c;
    std::string why;
    if (!parse(raw, j.cx, j.cy, c, why)) {
        qlog("[WARN] clean cell %d_%d (%s): SKIPPED, %s (file left as is)", j.cx, j.cy, j.why.c_str(), why.c_str());
        return false;
    }
    if (j.only_if_stale && stamped(c.h)) return false;
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    CleanStats st;
    std::vector<size_t> before_n;
    for (const List& l : c.lists) st.before += l.t.size(), before_n.push_back(l.t.size());
    weld(c, st);
    std::vector<std::vector<uint8_t>> alive(c.lists.size());
    for (size_t i = 0; i < c.lists.size(); ++i) {
        alive[i].assign(c.lists[i].t.size(), 1);
        for (size_t k = 0; k < c.lists[i].t.size(); ++k) {
            switch (classify(c.lists[i].t[k])) {
                case 0: continue;
                case 1: ++st.bad.nonfinite; break;
                case 2: ++st.bad.edge; break;
                case 3: ++st.bad.area; break;
                default: ++st.bad.needle; break;
            }
            alive[i][k] = 0;
        }
    }
    std::vector<size_t> order(c.lists.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        if (c.lists[a].prio != c.lists[b].prio) return c.lists[a].prio > c.lists[b].prio;
        return c.lists[a].order > c.lists[b].order;  // equal priority: the later piece wins (as merge_cell)
    });
    dedupe(c, order, alive, st);
    coplanar_covered(c, order, alive, st);
    for (size_t i = 0; i < c.lists.size(); ++i) {
        List& l = c.lists[i];
        size_t w = 0;
        for (size_t k = 0; k < l.t.size(); ++k)
            if (alive[i][k]) l.t[w] = l.t[k], l.k[w] = l.k[k], ++w;
        l.t.resize(w);
        l.k.resize(w);
        st.after += w;
    }
    QueryPerformanceCounter(&t1);
    const double ms = static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart);
    const bool changed = st.after != st.before || st.welded > 0;
    std::string per;
    for (size_t i = 0; i < c.lists.size(); ++i) {
        if (before_n[i] == c.lists[i].t.size()) continue;
        char b[96];
        std::snprintf(b, sizeof(b), "%s%s %zu->%zu", per.empty() ? "" : ", ", i == 0 ? "base" : ("layer " + std::to_string(i)).c_str(),
                      before_n[i], c.lists[i].t.size());
        per += b;
    }
    {
        std::lock_guard<std::mutex> lk(g.mx);
        ++g.run_files;
        g.run_before += st.before;
        g.run_after += st.after;
    }
    if (!changed && stamped(c.h)) {
        qlog("clean cell %d_%d (%s): %zu triangles, nothing to clean (%.0f ms)", j.cx, j.cy, j.why.c_str(), st.before, ms);
        return false;
    }
    std::vector<uint8_t> out;
    serialize(c, out);
    // the file must not have changed while we cleaned (a bake writes on the tick)
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a) || CompareFileTime(&a.ftLastWriteTime, &mt) != 0 ||
        ((ULONGLONG(a.nFileSizeHigh) << 32) | a.nFileSizeLow) != size) {
        qlog("[WARN] clean cell %d_%d (%s): the file changed while cleaning: not written (queued again)", j.cx, j.cy,
             j.why.c_str());
        std::lock_guard<std::mutex> lk(g.mx);
        if (g.queued.insert({j.cx, j.cy}).second) g.jobs.push_back({j.cx, j.cy, j.why + ", retry", false});
        return false;
    }
    std::wstring bk;
    backup(j.cx, j.cy, p, bk);
    const std::wstring tmp = p + L".clean.tmp";
    HANDLE fh = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    bool ok = fh != INVALID_HANDLE_VALUE;
    if (ok) {
        DWORD put = 0;
        ok = WriteFile(fh, out.data(), static_cast<DWORD>(out.size()), &put, nullptr) && put == out.size();
        CloseHandle(fh);
    }
    for (int tries = 0; ok && tries < 10; ++tries) {
        if (MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING)) break;
        if (tries == 9) ok = false;
        else Sleep(30);  // the tick may be reading it (shared read)
    }
    if (!ok) {
        DeleteFileW(tmp.c_str());
        qlog("[WARN] clean cell %d_%d (%s): could not write (error %lu): file left as is", j.cx, j.cy, j.why.c_str(),
             GetLastError());
        return false;
    }
    char bname[160] = {};
    if (!bk.empty()) {
        const size_t s = bk.find_last_of(L'\\');
        for (size_t i = s + 1, o = 0; i < bk.size() && o + 1 < sizeof(bname); ++i, ++o) bname[o] = static_cast<char>(bk[i]);
    }
    qlog("clean cell %d_%d (%s): %zu -> %zu triangles (%s%s) | welded %u vertices (1 mm) | dropped: duplicates %u exact + "
         "%u near (2 mm) + %u across layers, %u coplanar under a higher layer, bad %u (%s) | backup %s%s | %.0f ms",
         j.cx, j.cy, j.why.c_str(), st.before, st.after, per.empty() ? "no triangle removed" : per.c_str(),
         stamped(c.h) ? "" : "; stamp added", st.welded, st.dup_exact, st.dup_near, st.dup_cross, st.coplanar,
         st.bad.total(), counts_text(st.bad).c_str(), bk.empty() ? "FAILED" : "bake\\_backup\\", bname, ms);
    std::lock_guard<std::mutex> lk(g.mx);
    ++g.run_written;
    g.reload.push_back({j.cx, j.cy});
    return true;
}

void worker() {
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> lk(g.mx);
            g.cv.wait(lk, [] { return g.stop || !g.jobs.empty(); });
            if (g.stop) return;
            j = g.jobs.front();
            g.jobs.pop_front();
            g.queued.erase({j.cx, j.cy});
        }
        clean_cell(j);
        bool idle = false;
        {
            std::lock_guard<std::mutex> lk(g.mx);
            idle = g.jobs.empty();
        }
        if (idle) {
            uint32_t files = 0, written = 0;
            uint64_t b = 0, a = 0;
            {
                std::lock_guard<std::mutex> lk(g.mx);
                files = g.run_files, written = g.run_written, b = g.run_before, a = g.run_after;
                g.run_files = g.run_written = 0;
                g.run_before = g.run_after = 0;
            }
            if (files) qlog("clean: queue done: %u cell files checked, %u rewritten, %llu -> %llu triangles", files, written,
                            static_cast<unsigned long long>(b), static_cast<unsigned long long>(a));
        }
    }
}

void enqueue(int cx, int cy, const std::string& why, bool only_if_stale) {
    {
        std::lock_guard<std::mutex> lk(g.mx);
        if (!g.queued.insert({cx, cy}).second) return;
        g.jobs.push_back({cx, cy, why, only_if_stale});
        if (!g.th.joinable()) g.th = std::thread(worker);
    }
    g.cv.notify_one();
}

void hlog(const std::string& line) {
    if (!g.host) return;
    vise_log_level_t lvl = VISE_LOG_INFO;
    std::string s = line;
    if (s.rfind("[WARN] ", 0) == 0) lvl = VISE_LOG_WARN, s = s.substr(7);
    vise::Host(g.host).log(lvl, "[skate] bake: " + s);
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini_path, const std::wstring& skate_dir) {
    g.host = host;
    g.dir = skate_dir + L"\\bake";
    Cfg& c = g.cfg;
    c.after_bake = ini_num(ini_path, L"bake_clean_after_bake", 1.0) != 0.0;
    c.on_load = ini_num(ini_path, L"bake_clean_on_load", 1.0) != 0.0;
    c.keep_backups = static_cast<int>(std::clamp(ini_num(ini_path, L"bake_clean_backups", 3.0), 1.0, 50.0));
    c.needle_deg = static_cast<float>(std::clamp(ini_num(ini_path, L"bake_clean_needle_deg", 0.5), 0.0, 10.0));
    c.needle_alt = static_cast<float>(std::clamp(ini_num(ini_path, L"bake_clean_needle_mm", 5.0), 0.0, 100.0) / 1000.0);
    hlog("clean: init: after each bake " + std::string(c.after_bake ? "ON" : "off") + ", on load of an older file " +
         (c.on_load ? "ON" : "off") + ", keep " + std::to_string(c.keep_backups) +
         " backups per cell (bake\\_backup\\), cleaner version " + std::to_string(kCleanerVersion) +
         "; weld 1 mm, duplicates 2 mm, coplanar 2 mm / 2 deg, bad = non-finite / edge < 1 mm / area < 1 mm^2 / needle < " +
         std::to_string(c.needle_deg).substr(0, 4) + " deg with altitude < " + std::to_string(c.needle_alt * 1000).substr(0, 4) +
         " mm; bake\\prebake\\ files are never touched");
}

void shutdown() {
    {
        std::lock_guard<std::mutex> lk(g.mx);
        g.stop = true;
    }
    g.cv.notify_all();
    if (g.th.joinable()) g.th.join();
}

uint32_t drop_bad(std::vector<SvHostTri>& tris, std::vector<uint8_t>* kinds, DropCounts& c) {
    size_t w = 0;
    uint32_t dropped = 0;
    for (size_t i = 0; i < tris.size(); ++i) {
        const int r = classify(tris[i]);
        if (r) {
            ++dropped;
            if (r == 1) ++c.nonfinite;
            else if (r == 2) ++c.edge;
            else if (r == 3) ++c.area;
            else ++c.needle;
            continue;
        }
        if (w != i) {
            tris[w] = tris[i];
            if (kinds && i < kinds->size()) (*kinds)[w] = (*kinds)[i];
        }
        ++w;
    }
    tris.resize(w);
    if (kinds && kinds->size() > w) kinds->resize(w);
    return dropped;
}

std::string counts_text(const DropCounts& c) {
    char b[160];
    std::snprintf(b, sizeof(b), "%u non-finite, %u edge < 1 mm, %u area < 1 mm^2, %u needle", c.nonfinite, c.edge, c.area,
                  c.needle);
    return b;
}

void queue_cell(int cx, int cy, const char* why) {
    if (!g.cfg.after_bake) return;
    enqueue(cx, cy, why ? why : "after a bake", false);
}

void note_loaded(int cx, int cy) {
    if (!g.cfg.on_load) return;
    if (!g.load_checked.insert({cx, cy}).second) return;  // once per session per cell (a rewrite reloads it)
    enqueue(cx, cy, "loaded, older than the cleaner", true);
}

void VISE_CALL menu_clean_all(void*) { g.req_all.store(true); }
void VISE_CALL menu_clean_here(void*) { g.req_here.store(true); }

void tick(float px, float py, float radius) {
    if (g.req_all.exchange(false)) {
        int n = 0;
        WIN32_FIND_DATAW fd{};
        if (HANDLE h = FindFirstFileW((g.dir + L"\\*.bin").c_str(), &fd); h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                int cx = 0, cy = 0;
                wchar_t tail[8] = {};
                if (swscanf_s(fd.cFileName, L"%d_%d.%3ls", &cx, &cy, tail, static_cast<unsigned>(std::size(tail))) == 3 && std::wcscmp(tail, L"bin") == 0) {
                    enqueue(cx, cy, "menu: all", false);
                    ++n;
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        hlog("clean: menu 'all': " + std::to_string(n) + " user cell files queued (bake\\prebake\\ is not touched)");
    }
    if (g.req_here.exchange(false)) {
        if (!std::isfinite(px + py)) {
            hlog("clean: menu 'here': no player position");
        } else {
            int n = 0;
            const int x0 = static_cast<int>(std::floor((px - radius) / kCell)), x1 = static_cast<int>(std::floor((px + radius) / kCell));
            const int y0 = static_cast<int>(std::floor((py - radius) / kCell)), y1 = static_cast<int>(std::floor((py + radius) / kCell));
            for (int cx = x0; cx <= x1; ++cx)
                for (int cy = y0; cy <= y1; ++cy)
                    if (GetFileAttributesW(cell_path(cx, cy).c_str()) != INVALID_FILE_ATTRIBUTES) {
                        enqueue(cx, cy, "menu: here", false);
                        ++n;
                    }
            char b[200];
            std::snprintf(b, sizeof(b), "clean: menu 'here': %d user cell files within %.0f m of (%.0f, %.0f) queued", n,
                          radius, px, py);
            hlog(b);
        }
    }
    std::vector<std::string> logs;
    std::vector<std::pair<int, int>> rl;
    {
        std::lock_guard<std::mutex> lk(g.mx);
        logs.swap(g.logs);
        rl.swap(g.reload);
    }
    for (const auto& s : logs) hlog(s);
    for (const auto& c : rl) bake::reload_cell(c.first, c.second);
}

}  // namespace bake_clean
