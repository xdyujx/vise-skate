// vise-skate: exact collision shapes for cars and dynamic props (2026-12-09 entity bounds). See entity_bounds.hpp.
//
// Object enumeration natives (layouts from the story scripts, Shared.cs func_246FCC / 0x73A92201.cs 5819, the same
// sequence world_rails.cpp props_scan uses; [static], first run in game by this module):
//   CREATE_ITEMSET 0xCCDFF9A55E50E9F7 (i32 1 -> u64 set), IS_ITEMSET_VALID 0xAC10A3892CF89A2E (u64 -> b),
//   _GET_ENTITIES_NEAR_POINT 0xF9ACE1E1A64A83B4 (v3, f32 radius, u64 set, i32 type 3 -> i32 count),
//   GET_INDEXED_ITEM_IN_ITEMSET 0xF05489EDD8A5D1D3 (i32 index, u64 set -> u64 item),
//   _DOES_ITEM_HAVE_VALID_BASE 0x36387E8742391C9B (u64 -> b), _GET_ENTITY_FROM_ITEM 0x2B1050F111FB3F50 (u64 -> h),
//   DOES_ENTITY_EXIST 0xD1F0E9882BD42914, GET_ENTITY_MODEL 0x6DEF2C9A2589560C (h -> u64 key),
//   DESTROY_ITEMSET 0xEFAB646D8ED43960 (u64 ->).
// the runtime no longer reads these templates (no prop-models folder): it looks a body's model hash up in its own prop
// caches (plugins\skate\cache\props.svpm, props-runtime.svpm) or reads the shape from GTA's memory. The templates here
// still give the host its rails, budgets, collision view and mover static copies.

#include "entity_bounds.hpp"
#include "mover_core.hpp"  // 2026-12-10 (user): mover / fixed tiers by model name

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <array>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>
#include <tuple>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace ebounds {
namespace {

namespace nh {
constexpr uint64_t CREATE_ITEMSET = 0xCCDFF9A55E50E9F7ull;
constexpr uint64_t IS_ITEMSET_VALID = 0xAC10A3892CF89A2Eull;
constexpr uint64_t GET_ENTITIES_NEAR_POINT = 0xF9ACE1E1A64A83B4ull;
constexpr uint64_t GET_INDEXED_ITEM_IN_ITEMSET = 0xF05489EDD8A5D1D3ull;
constexpr uint64_t DOES_ITEM_HAVE_VALID_BASE = 0x36387E8742391C9Bull;
constexpr uint64_t GET_ENTITY_FROM_ITEM = 0x2B1050F111FB3F50ull;
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;
constexpr uint64_t DESTROY_ITEMSET = 0xEFAB646D8ED43960ull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;  // 2026-12-09 dynobj: candidate positions
}  // namespace nh

struct Entry {  // one index.tsv row
    std::string name;
    uint8_t cls = kObject;
    uint32_t tris_before = 0, tris = 0, rails = 0;
    float lo[3] = {}, hi[3] = {};
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    std::wstring dir;
    std::unordered_map<uint64_t, Entry> index;
    std::unordered_map<uint64_t, Model> models;     // loaded
    std::unordered_set<uint64_t> failed;            // listed but unreadable
    std::unordered_set<uint64_t> wanted;            // already in wanted.txt
    std::unordered_set<uint64_t> dims_logged;
    std::unordered_set<uint64_t> marked;                 // 2026-12-09 dynobj: marked.tsv
    std::unordered_map<uint64_t, std::string> names;     // 2026-12-09 dynobj: names.tsv (generator)
    std::vector<std::string> mover_pats, fixed_pats;     // 2026-12-10 (user): dyn_mover_patterns / dyn_fixed_patterns
    std::unordered_map<uint64_t, unsigned char> tiers;   // 2026-12-10 (user): tier per model key (cached)
    // templates load on a worker (on the script thread a vehicle template load took 17 ms avg, 38 ms max). status()
    // queues a model (kPending); begin_tick() takes the finished ones into `models` (script thread: `models` is never
    // touched by the worker).
    struct Loaded {
        uint64_t key = 0;
        bool ok = false;
        Model m;
        uint32_t us = 0;
    };
    struct Loader {
        std::mutex mu;
        std::condition_variable cv;
        std::deque<std::pair<uint64_t, Entry>> todo;
        std::vector<Loaded> done;
        bool started = false;
        bool stop = false;  // shutdown: the thread ends after the load in hand
        std::thread thread;
    };
    Loader* loader = nullptr;  // made at the first load; stopped and joined at unload (shutdown)
    std::unordered_set<uint64_t> queued;  // script thread: asked, not taken in yet
    uint32_t loads = 0, load_us_max = 0;
    uint32_t scans = 0, scan_failed = 0, scan_seen = 0;
    LARGE_INTEGER freq{};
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
    vise::Host(s.host).log(lvl, std::string("[skate] bounds: ") + buf);
}
#define BLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define BLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n : 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    w.resize(wcslen(w.c_str()));
    return w;
}
std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n : 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    s.resize(strlen(s.c_str()));
    return s;
}
std::string ini_str(const std::wstring& path, const char* key, const char* def) {
    std::vector<wchar_t> buf(4096, 0);
    GetPrivateProfileStringW(L"skate", widen(key).c_str(), widen(def).c_str(), buf.data(),
                             static_cast<DWORD>(buf.size()), path.c_str());
    return narrow(buf.data());
}
double ini_num(const std::wstring& path, const char* key, double def) {
    const std::string v = ini_str(path, key, "");
    if (v.empty()) return def;
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    return end == v.c_str() ? def : d;
}
std::wstring resolve(const std::wstring& bin, const std::string& p) {
    if (p.empty()) return {};
    const std::wstring w = widen(p);
    const bool absolute = (w.size() > 1 && w[1] == L':') || (w.size() > 1 && w[0] == L'\\' && w[1] == L'\\');
    return absolute ? w : bin + L"\\" + w;
}
std::wstring key_name(uint64_t key, const wchar_t* ext) {
    wchar_t b[64];
    std::swprintf(b, 64, L"%016llX.%s", static_cast<unsigned long long>(key), ext);
    return b;
}

void read_index() {
    State& s = S();
    std::ifstream f(s.dir + L"\\index.tsv");
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> c;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, '\t')) c.push_back(cell);
        if (c.size() < 14) continue;
        const uint64_t key = std::strtoull(c[0].c_str(), nullptr, 16);
        if (!key) continue;
        Entry e;
        e.name = c[2];
        e.cls = c[3] == "vehicle" ? kVehicle : c[3] == "prop" ? kProp : kObject;
        e.tris_before = static_cast<uint32_t>(std::strtoul(c[4].c_str(), nullptr, 10));
        e.tris = static_cast<uint32_t>(std::strtoul(c[5].c_str(), nullptr, 10));
        e.rails = static_cast<uint32_t>(std::strtoul(c[7].c_str(), nullptr, 10));
        for (int k = 0; k < 3; ++k) e.lo[k] = std::strtof(c[8 + k].c_str(), nullptr), e.hi[k] = std::strtof(c[11 + k].c_str(), nullptr);
        s.index[key] = e;
    }
}

bool read_file(const std::wstring& p, std::vector<char>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n <= 0 || n > (8 << 20)) return false;
    out.resize(static_cast<size_t>(n));
    f.seekg(0);
    f.read(out.data(), n);
    return static_cast<bool>(f);
}

// SVWC v2 (raw): "SVWC", u32 2, f32 tile, u32 tiles, u32 records, tiles x (i32, i32, u32 first, u32 count), records
// (9 f32 + u8 material + 3 pad). v3 (zstd) files are left to the runtime (no view / no rails check here).
bool parse_svwc(const std::vector<char>& b, std::vector<float>& tris) {
    auto u32 = [&](size_t o) {
        uint32_t v;
        std::memcpy(&v, b.data() + o, 4);
        return v;
    };
    if (b.size() < 20 || std::memcmp(b.data(), "SVWC", 4) != 0 || u32(4) != 2) return false;
    const uint32_t tiles = u32(12), records = u32(16);
    const size_t base = 20 + static_cast<size_t>(tiles) * 16;
    if (tiles > 4096 || records > 200000 || base + static_cast<size_t>(records) * 40 > b.size()) return false;
    struct K9 {
        std::array<uint32_t, 9> v;
        bool operator==(const K9& o) const { return v == o.v; }
    };
    struct H9 {
        size_t operator()(const K9& k) const {
            uint64_t h = 0xCBF29CE484222325ull;
            for (uint32_t x : k.v) h = (h ^ x) * 0x100000001B3ull;
            return static_cast<size_t>(h);
        }
    };
    std::unordered_set<K9, H9> seen;  // not a std::set of vectors: that allocates per triangle
    seen.reserve(records);
    for (uint32_t i = 0; i < records; ++i) {
        float v[9];
        std::memcpy(v, b.data() + base + static_cast<size_t>(i) * 40, sizeof(v));
        bool ok = true;
        for (float x : v) ok = ok && std::isfinite(x) && std::fabs(x) < 1000.0f;
        if (!ok) return false;
        K9 k;
        std::memcpy(k.v.data(), v, sizeof(v));
        if (!seen.insert(k).second) continue;  // tile duplicates
        tris.insert(tris.end(), v, v + 9);
    }
    return !tris.empty();
}

void build_edges(Model& m) {
    std::map<std::pair<std::tuple<int, int, int>, std::tuple<int, int, int>>, int> seen;
    auto q = [](const float* p) {
        return std::tuple<int, int, int>(static_cast<int>(std::lround(p[0] * 200.0f)), static_cast<int>(std::lround(p[1] * 200.0f)),
                                         static_cast<int>(std::lround(p[2] * 200.0f)));
    };
    for (size_t t = 0; t + 9 <= m.tris.size(); t += 9) {
        for (int e = 0; e < 3; ++e) {
            const float* a = &m.tris[t + 3 * e];
            const float* b = &m.tris[t + 3 * ((e + 1) % 3)];
            auto ka = q(a), kb = q(b);
            if (kb < ka) std::swap(ka, kb);
            if (seen.emplace(std::make_pair(ka, kb), 1).second) m.edges.insert(m.edges.end(), {a[0], a[1], a[2], b[0], b[1], b[2]});
        }
    }
}

// Worker-safe: file I/O and parsing only (no natives, no logging, no State but the read-only dir / freq).
bool load_model(uint64_t key, const Entry& e, const std::wstring& dir, const LARGE_INTEGER& freq, Model& m, uint32_t& us) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    m.key = key;
    m.name = e.name;
    m.cls = e.cls;
    m.tris_before = e.tris_before;
    for (int k = 0; k < 3; ++k) m.lo[k] = e.lo[k], m.hi[k] = e.hi[k];
    std::vector<char> b;
    if (!read_file(dir + L"\\" + key_name(key, L"svwc"), b)) return false;
    const bool raw = parse_svwc(b, m.tris);
    if (raw) m.material = static_cast<uint8_t>(b[20 + static_cast<size_t>(*reinterpret_cast<const uint32_t*>(&b[12])) * 16 + 36]);
    m.n_tris = raw ? static_cast<uint32_t>(m.tris.size() / 9) : e.tris;
    if (raw) build_edges(m);
    std::ifstream rf(dir + L"\\" + key_name(key, L"rails"));
    std::string line;
    while (std::getline(rf, line)) {
        if (line.empty() || line[0] == '#') continue;
        Rail r{};
        if (sscanf_s(line.c_str(), "%f %f %f %f %f %f", &r.a[0], &r.a[1], &r.a[2], &r.b[0], &r.b[1], &r.b[2]) == 6)
            m.rails.push_back(r);
    }
    QueryPerformanceCounter(&t1);
    us = static_cast<uint32_t>((t1.QuadPart - t0.QuadPart) * 1000000 / (freq.QuadPart ? freq.QuadPart : 1));
    return true;
}

void loader_main(State::Loader* L, std::wstring dir, LARGE_INTEGER freq) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        std::pair<uint64_t, Entry> job;
        {
            std::unique_lock<std::mutex> lk(L->mu);
            L->cv.wait(lk, [&] { return !L->todo.empty() || L->stop; });
            if (L->stop) return;
            job = std::move(L->todo.front());
            L->todo.pop_front();
        }
        State::Loaded r;
        r.key = job.first;
        try {
            r.ok = load_model(job.first, job.second, dir, freq, r.m, r.us);
        } catch (...) {
            r.ok = false;
        }
        std::lock_guard<std::mutex> lk(L->mu);
        L->done.push_back(std::move(r));
    }
}

// Script thread: a finished load goes into `models` (logged here).
void install(State::Loaded& r) {
    State& s = S();
    s.queued.erase(r.key);
    const auto e = s.index.find(r.key);
    if (!r.ok) {
        s.failed.insert(r.key);
        BLOGW("model %016llX %s: listed in index.tsv but its .svwc is unreadable: box", static_cast<unsigned long long>(r.key),
              e != s.index.end() ? e->second.name.c_str() : "?");
        return;
    }
    Model& m = r.m;
    const uint32_t us = r.us;
    s.load_us_max = std::max(s.load_us_max, us);
    ++s.loads;
    BLOGI("model %016llX %s (%s): exact template, source cache\\bounds (fragment bound), %u -> %u triangles, %zu rails, "
          "%zu view edges, bbox (%.2f %.2f %.2f) (%.2f %.2f %.2f), loaded in %u us",
          static_cast<unsigned long long>(r.key), m.name.c_str(), m.cls == kVehicle ? "vehicle" : m.cls == kProp ? "prop" : "object",
          m.tris_before, m.n_tris, m.rails.size(), m.edges.size() / 6, m.lo[0], m.lo[1], m.lo[2], m.hi[0], m.hi[1], m.hi[2],
          us);
    s.models.emplace(r.key, std::move(m));
}

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            BLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        }
        return false;
    }
    return true;
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    QueryPerformanceFrequency(&s.freq);
    Cfg& c = s.cfg;
    c.on = ini_num(ini, "bnd_on", 1) != 0;
    c.tri_budget = std::clamp(static_cast<int>(ini_num(ini, "bnd_tri_budget", 9000)), 0, 100000);
    c.props = ini_num(ini, "bnd_props", 1) != 0;
    c.scan_ms = std::clamp(static_cast<int>(ini_num(ini,"bnd_scan_ms",12)),0,100);
    c.props_radius = std::clamp(static_cast<float>(ini_num(ini, "bnd_props_radius", 25)), 5.0f, 80.0f);
    c.props_ms = std::clamp(static_cast<int>(ini_num(ini, "bnd_props_ms", 500)), 100, 10000);
    c.props_max = std::clamp(static_cast<int>(ini_num(ini, "bnd_props_max", 40)), 1, 128);
    c.objects_all = ini_num(ini, "bnd_objects_all", 0) != 0;
    {  // 2026-12-11 (user) experiment: every scanned object is a candidate, loaded near / ahead only
        const std::string pa = ini_str(ini, "bnd_props_all", "off");
        c.props_all = pa == "all" || pa == "1" ? 1 : pa == "cover" || pa == "2" ? 2 : 0;
        c.props_all_near = std::clamp(static_cast<float>(ini_num(ini, "bnd_props_all_near", 5)), 1.0f, 25.0f);
        c.props_all_ahead_s = std::clamp(static_cast<float>(ini_num(ini, "bnd_props_all_ahead_s", 1.5)), 0.0f, 5.0f);
        // 2026-12-11: off by default: tree shapes reach past the trunk (palm hit 2.5 m from its origin at ground level,
        // 374 N s; oak / pigeonplum contacts at 7-9 m) [log, combined test]
        c.props_all_trees = ini_num(ini, "bnd_props_all_trees", 0) != 0;
        // bnd_props_all_skip: comma / space separated; 16 hex digits (0x optional) = a model key, else a name part
        std::string tok;
        for (const char ch : ini_str(ini, "bnd_props_all_skip", "") + ",") {
            if (ch != ',' && ch != ' ' && ch != '\t') {
                tok += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                continue;
            }
            if (tok.empty()) continue;
            const std::string hex = tok.rfind("0x", 0) == 0 ? tok.substr(2) : tok;
            if (hex.size() == 16 && hex.find_first_not_of("0123456789abcdef") == std::string::npos)
                c.props_all_skip_keys.insert(std::strtoull(hex.c_str(), nullptr, 16));
            else
                c.props_all_skip_names.push_back(tok);
            tok.clear();
        }
        if (c.props_all)
            BLOGI("config bnd_props_all=%s: every scanned object without a rule of its own loads within %.1f m or ahead "
                  "(speed x %.1f s, max 30 m); shape memory > template, else no collision; never veg_* except veg_tree_* "
                  "(bushes, hedges, pots, debris) or unnamed foliage (flag 0x80000), veg_tree_* %s, skip list %zu keys + %zu name parts; never attached, "
                  "collision-disabled or our own entities",
                  c.props_all == 1 ? "all" : "cover (archetype flag 0x10 / 0x3e, >= 0.3 m)", c.props_all_near,
                  c.props_all_ahead_s, c.props_all_trees ? "on" : "off", c.props_all_skip_keys.size(),
                  c.props_all_skip_names.size());
    }
    c.wanted = ini_num(ini, "bnd_wanted", 1) != 0;
    c.rails = ini_num(ini, "bnd_rails", 1) != 0;
    c.rails_ms = std::clamp(static_cast<int>(ini_num(ini, "bnd_rails_ms", 500)), 100, 10000);
    c.still_ms = std::clamp(static_cast<int>(ini_num(ini, "bnd_rails_still_ms", 1000)), 0, 30000);
    c.still_speed = std::clamp(static_cast<float>(ini_num(ini, "bnd_rails_still_speed", 0.15)), 0.01f, 5.0f);
    c.rails_radius = std::clamp(static_cast<float>(ini_num(ini, "bnd_rails_radius", 30)), 5.0f, 100.0f);
    c.rails_vehicle_still_ms = std::clamp(static_cast<int>(ini_num(ini, "bnd_rails_vehicle_still_ms", 10000)), 0, 600000);
    c.rails_cache_max = std::clamp(static_cast<int>(ini_num(ini, "bnd_rails_cache_max", 2048)), 64, 100000);
    c.rails_confirm_m = std::clamp(static_cast<float>(ini_num(ini, "bnd_rails_confirm_m", 12)), 2.0f, 50.0f);
    c.rails_gone_ms = std::clamp(static_cast<int>(ini_num(ini, "bnd_rails_gone_ms", 3000)), 500, 60000);
    c.rail_width = std::clamp(static_cast<float>(ini_num(ini, "bnd_rail_width", 0.05)), 0.01f, 0.5f);
    c.view = ini_num(ini, "bnd_view", 1) != 0;
    c.view_max_lines = std::clamp(static_cast<int>(ini_num(ini, "bnd_view_max_lines", 30000)), 0, 50000);
    c.mismatch_m = std::clamp(static_cast<float>(ini_num(ini, "bnd_mismatch_m", 0.3)), 0.0f, 100.0f);

    const size_t slash = ini.find_last_of(L"\\/");
    const std::wstring plugins = slash == std::wstring::npos ? L"." : ini.substr(0, slash);
    const size_t s2 = plugins.find_last_of(L"\\/");
    const std::wstring bin = s2 == std::wstring::npos ? plugins : plugins.substr(0, s2);
    // 2026-12-09 dynbounds fix: the shipped ini has the key with an EMPTY value ("bnd_dir="), and
    // GetPrivateProfileString only returns the default when the key is missing, so the folder was "" and every car
    // stayed a box ("no templates in :" in the log). An empty value now means the default folder.
    std::string bnd_dir = ini_str(ini, "bnd_dir", "");
    if (bnd_dir.find_first_not_of(" \t") == std::string::npos) bnd_dir = "plugins\\skate\\cache\\bounds";
    s.dir = resolve(bin, bnd_dir);

    {  // 2026-12-09 dynobj: user-marked models + the generator's model names (both optional)
        std::ifstream mf(s.dir + L"\\marked.tsv");
        std::string line;
        while (std::getline(mf, line))
            if (!line.empty() && line[0] != '#')
                if (const uint64_t k = std::strtoull(line.c_str(), nullptr, 16)) s.marked.insert(k);
        std::ifstream nf(s.dir + L"\\names.tsv");
        while (std::getline(nf, line)) {
            if (line.empty() || line[0] == '#') continue;
            const size_t tab = line.find('\t');
            if (tab == std::string::npos) continue;
            if (const uint64_t k = std::strtoull(line.c_str(), nullptr, 16)) s.names[k] = line.substr(tab + 1);
        }
        BLOGI("config dynobj: %zu models marked as solid (marked.tsv), %zu model names (names.tsv)", s.marked.size(),
              s.names.size());
    }
    // bridges and their barriers move by themselves: tracked live, never pushed; fences / posts never move: read once.
    // Matched against the model name (index.tsv / names.tsv), case-insensitive substrings.
    const std::string mp = ini_str(ini, "dyn_mover_patterns", "prefab_am_bridge_,_bascule,barrier_bridge,drawbridge");
    const std::string fp = ini_str(ini, "dyn_fixed_patterns", "fence,post,bollard,railing,wall_");
    s.mover_pats = mover::parse_patterns(mp);
    s.fixed_pats = mover::parse_patterns(fp);
    BLOGI("config movers: mover models '%s' (re-read live), fixed models '%s' (read once)",
          mp.c_str(), fp.c_str());
    if (!c.on) {
        BLOGI("config: OFF (ini bnd_on=0): cars / props stay boxes");
        return;
    }
    read_index();
    {  // wanted.txt: keys already asked for
        std::ifstream f(s.dir + L"\\wanted.txt");
        std::string line;
        while (std::getline(f, line))
            if (!line.empty() && line[0] != '#') s.wanted.insert(std::strtoull(line.c_str(), nullptr, 16));
    }
    uint32_t veh = 0, props = 0, objs = 0;
    for (const auto& kv : s.index) (kv.second.cls == kVehicle ? veh : kv.second.cls == kProp ? props : objs) += 1;
    BLOGI("config: templates %s: %zu in index.tsv (%u vehicles, %u props, %u other objects), %zu models in wanted.txt; "
          "%d exact triangles per send (nearest first, the rest boxes); props %s within "
          "%.0f m every %d ms (max %d%s); rails %s for entities still %d ms (< %.2f m/s) within %.0f m; view %s",
          narrow(s.dir).c_str(), s.index.size(), veh, props, objs, s.wanted.size(), c.tri_budget,
          c.props ? "ON" : "off", c.props_radius, c.props_ms, c.props_max, c.objects_all ? ", every templated object" : "",
          c.rails ? "ON" : "off", c.still_ms, c.still_speed, c.rails_radius, c.view ? "on" : "off");
    BLOGI("object scan time cap: bnd_scan_ms=%d (0 walks every entity in one tick; a cut scan does not drop props it "
          "did not reach)",
          c.scan_ms);
    if (s.index.empty())
        BLOGW("no templates in %s: run  python -I code/tools/re/gen_skate_entity_bounds.py --vehicles  (game closed or "
              "not; read at the next start)", narrow(s.dir).c_str());
}

const Cfg& cfg() { return S().cfg; }

void shutdown() {
    State& s = S();
    if (!s.loader) return;
    {
        std::lock_guard<std::mutex> lk(s.loader->mu);
        s.loader->stop = true;
    }
    s.loader->cv.notify_one();
    if (s.loader->thread.joinable()) s.loader->thread.join();
    delete s.loader;
    s.loader = nullptr;
    s.queued.clear();
}

void begin_tick() {
    State& s = S();
    if (!s.loader || s.queued.empty()) return;
    std::vector<State::Loaded> got;
    {
        std::lock_guard<std::mutex> lk(s.loader->mu);
        got.swap(s.loader->done);
    }
    for (State::Loaded& r : got) install(r);
}

bool listed(uint64_t key, uint8_t* cls) {
    const State& s = S();
    auto it = s.index.find(key);
    if (it == s.index.end()) return false;
    if (cls) *cls = it->second.cls;
    return true;
}

Status status(uint64_t key) {
    State& s = S();
    if (!s.cfg.on) return kNone;
    if (auto it = s.models.find(key); it != s.models.end()) return !it->second.rejected ? kReady : kNone;
    auto e = s.index.find(key);
    if (e == s.index.end() || s.failed.count(key)) return kNone;
    // loaded on the worker; ready from a later tick
    if (!s.queued.insert(key).second) return kPending;
    if (!s.loader) {
        s.loader = new State::Loader();
        s.loader->thread = std::thread(loader_main, s.loader, s.dir, s.freq);
    }
    {
        std::lock_guard<std::mutex> lk(s.loader->mu);
        s.loader->todo.emplace_back(key, e->second);
    }
    s.loader->cv.notify_one();
    return kPending;
}

const std::wstring& dir() { return S().dir; }

const Model* model(uint64_t key) {
    State& s = S();
    auto it = s.models.find(key);
    return it != s.models.end() && !it->second.rejected ? &it->second : nullptr;
}

void note_missing(uint64_t key, uint32_t kind, const float lo[3], const float hi[3]) {
    State& s = S();
    if (!s.cfg.on || !s.cfg.wanted || !key || kind == 1 || s.index.count(key) || !s.wanted.insert(key).second) return;
    CreateDirectoryW((s.dir.substr(0, s.dir.find_last_of(L"\\/"))).c_str(), nullptr);
    CreateDirectoryW(s.dir.c_str(), nullptr);
    std::ofstream f(s.dir + L"\\wanted.txt", std::ios::app);
    char line[200];
    std::snprintf(line, sizeof(line), "%016llX %s  # dims (%.2f %.2f %.2f) (%.2f %.2f %.2f)\n",
                  static_cast<unsigned long long>(key), kind == 0 ? "vehicle" : "object", lo[0], lo[1], lo[2], hi[0], hi[1],
                  hi[2]);
    f << line;
    BLOGI("model %016llX (%s): no exact template; box; added to wanted.txt for gen_skate_entity_bounds.py",
          static_cast<unsigned long long>(key), kind == 0 ? "vehicle" : "object");
}

bool note_dims(uint64_t key, const float lo[3], const float hi[3]) {
    State& s = S();
    auto it = s.models.find(key);
    if (it == s.models.end()) return false;
    Model* m = &it->second;
    if (!s.dims_logged.insert(key).second) return !m->rejected;
    float dl = 0, dh = 0;
    for (int k = 0; k < 3; ++k) dl = std::max(dl, std::fabs(m->lo[k] - lo[k])), dh = std::max(dh, std::fabs(m->hi[k] - hi[k]));
    BLOGI("model %016llX %s: template bbox vs GET_MODEL_DIMENSIONS: min (%.2f %.2f %.2f) vs (%.2f %.2f %.2f), max (%.2f %.2f "
          "%.2f) vs (%.2f %.2f %.2f): worst %.2f / %.2f m -> %s",
          static_cast<unsigned long long>(key), m->name.c_str(), m->lo[0], m->lo[1], m->lo[2], lo[0], lo[1], lo[2], m->hi[0],
          m->hi[1], m->hi[2], hi[0], hi[1], hi[2], dl, dh,
          dl < 0.3f && dh < 0.3f ? "same model space" : "DIFFERENT (check the template's origin)");
    // 2026-12-10: the dims are the drawable's bbox, which holds the collision; only a template sticking OUT of it is
    // wrong (type-13 shapes read as cylinders: 49 of the 63 DIFFERENT). Smaller is normal (buried posts, foliage, roll
    // bars without collision: the other 14).
    float out = 0;
    for (int k = 0; k < 3; ++k) out = std::max({out, lo[k] - m->lo[k], m->hi[k] - hi[k]});
    const float lim = s.cfg.mismatch_m;
    if (lim > 0 && out > lim) {
        m->rejected = true;
        BLOGW("model %016llX %s: template rejected: it sticks out of the GET_MODEL_DIMENSIONS box by %.2f m (> "
              "bnd_mismatch_m %.2f): the game's dimension box is used instead (no exact shape, no template rails)",
              static_cast<unsigned long long>(key), m->name.c_str(), out, lim);
    }
    return !m->rejected;
}

bool scan_begin(const vise::Vec3& at, float radius, int max, ScanJob& j) {
    State& s = S();
    j = ScanJob{};
    ++s.scans;
    vise::NativeCall c;
    c.push_i32(1);
    if (!nat(nh::CREATE_ITEMSET, c, "CREATE_ITEMSET")) return ++s.scan_failed, false;
    const uint64_t set = c.return_u64(0);
    vise::NativeCall v;
    v.push_u64(set);
    if (!nat(nh::IS_ITEMSET_VALID, v, "IS_ITEMSET_VALID")) {
        // 2026-12-14 (review): the set was created but its check did not run: free it (an answered "not valid" set
        // holds nothing, so it is left alone)
        vise::NativeCall d;
        d.push_u64(set);
        nat(nh::DESTROY_ITEMSET, d, "DESTROY_ITEMSET");
        return ++s.scan_failed, false;
    }
    if (!v.return_bool(0)) return ++s.scan_failed, false;
    j.set = set;
    j.active = true;
    j.at = at;
    j.radius = radius;
    j.max = max;
    vise::NativeCall q;
    q.push_vec3(at);
    q.push_f32(radius);
    q.push_u64(set);
    q.push_i32(3);
    j.count = nat(nh::GET_ENTITIES_NEAR_POINT, q, "_GET_ENTITIES_NEAR_POINT") ? q.return_i32(0) : -1;
    j.ok = j.count >= 0;
    if (!j.ok) {
        scan_abort(j);
        return ++s.scan_failed, false;
    }
    return true;
}

void scan_abort(ScanJob& j) {
    if (!j.active) return;
    vise::NativeCall d;
    d.push_u64(j.set);
    nat(nh::DESTROY_ITEMSET, d, "DESTROY_ITEMSET");
    j.active = false;
}

int scan_step(ScanJob& j, int budget, std::vector<Obj>& out, bool time_capped) {
    State& s = S();
    if (!j.active) return -1;
    const int last = std::min(j.count, 256);
    // Scan budget adapted from Zyder99/vise-skate, commit acbc4ce.
    const bool timed = time_capped && s.cfg.scan_ms > 0 && s.freq.QuadPart > 0;
    LARGE_INTEGER w0{};
    QueryPerformanceCounter(&w0);
    for (int n = 0; n < budget && j.i < last && j.produced < j.max; ++n, ++j.i) {
        if (timed && (n & 7) == 7) {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            const double walked_ms = static_cast<double>(now.QuadPart - w0.QuadPart) * 1000.0 /
                                     static_cast<double>(s.freq.QuadPart);
            if (walked_ms >= static_cast<double>(s.cfg.scan_ms)) {
                j.cut = true;
                break;
            }
        }
        vise::NativeCall it;
        it.push_i32(j.i);
        it.push_u64(j.set);
        if (!nat(nh::GET_INDEXED_ITEM_IN_ITEMSET, it, "GET_INDEXED_ITEM_IN_ITEMSET")) {
            j.ok = false;
            break;
        }
        const uint64_t item = it.return_u64(0);
        vise::NativeCall vb;
        vb.push_u64(item);
        if (!nat(nh::DOES_ITEM_HAVE_VALID_BASE, vb, "_DOES_ITEM_HAVE_VALID_BASE") || !vb.return_bool(0)) continue;
        vise::NativeCall ef;
        ef.push_u64(item);
        if (!nat(nh::GET_ENTITY_FROM_ITEM, ef, "_GET_ENTITY_FROM_ITEM")) continue;
        const vise::NativeHandle h = ef.return_handle(0);
        if (!h.valid()) continue;
        vise::NativeCall ex;
        ex.push_handle(h);
        if (!nat(nh::DOES_ENTITY_EXIST, ex, "DOES_ENTITY_EXIST") || !ex.return_bool(0)) continue;
        vise::NativeCall md;
        md.push_handle(h);
        if (!nat(nh::GET_ENTITY_MODEL, md, "GET_ENTITY_MODEL")) continue;
        const uint64_t model = md.return_u64(0);
        if (!model) continue;
        ++s.scan_seen;
        const bool is_marked = s.marked.count(model) != 0;  // 2026-12-09 dynobj: marked models with or without a template
        if (!listed(model) && !is_marked) {
            // 2026-12-09: every scanned object model without a template goes to wanted.txt (benches, containers, ...)
            // so the generator can add it; class 'object' until the generator's prop words / archives cover it
            static const float z3[3] = {0, 0, 0};
            note_missing(model, 2, z3, z3);
        }
        const bool extra = !body_model(model);  // 2026-12-11 bnd_props_all: kept, the caller gates it
        if (extra && !s.cfg.props_all) continue;
        vise::NativeCall pc;  // 2026-12-09 dynobj: position (identity + nearest-first cap in world_dynamic)
        pc.push_handle(h);
        pc.push_bool(false);
        const vise::Vec3 p = nat(nh::GET_ENTITY_COORDS, pc, "GET_ENTITY_COORDS") ? pc.return_vec3(0)
                                                                                 : vise::Vec3{NAN, NAN, NAN};
        if (!std::isfinite(p.x + p.y + p.z)) continue;
        out.push_back({h, model, p, is_marked, extra});
        ++j.produced;
    }
    if (!j.ok) {
        scan_abort(j);
        ++s.scan_failed;
        return -1;
    }
    if (!j.cut && j.i < last && j.produced < j.max) return 0;
    scan_abort(j);
    if (s.scans == 1 || (s.scans % 120) == 0)
        BLOGI("object scan %u at (%.1f, %.1f, %.1f) r %.1f m: %d entities, %d become bodies (prop template or marked; "
              "%u scans failed so far)",
              s.scans, j.at.x, j.at.y, j.at.z, j.radius, j.count, j.produced, s.scan_failed);
    return 1;
}

bool scan_objects(const vise::Vec3& at, float radius, int max, std::vector<Obj>& out, int* count_out) {
    ScanJob j;
    const bool begun = scan_begin(at, radius, max, j);
    if (count_out) *count_out = begun ? j.count : -1;
    if (!begun) return false;
    return scan_step(j, 1 << 30, out) == 1;
}

// ---- 2026-12-09 dynobj ------------------------------------------------------------------------------------------
bool body_model(uint64_t key) {
    const State& s = S();
    if (s.marked.count(key)) return true;
    uint8_t cls = kObject;
    if (!listed(key, &cls)) return false;
    // 2026-12-10 (user): movers with a template always (any class); the bridge prefabs' _hd / _lod drawables have no
    // bound, so no template: they stay out (only the _slod fragment collides)
    return tier(key) == mover::kMover || cls == kProp || (cls == kObject && s.cfg.objects_all);
}

bool marked(uint64_t key) { return S().marked.count(key) != 0; }
size_t marked_count() { return S().marked.size(); }

int mark(uint64_t key, const float lo[3], const float hi[3], const char* source) {
    State& s = S();
    if (!key) return -1;
    if (!s.marked.insert(key).second) return 0;
    CreateDirectoryW((s.dir.substr(0, s.dir.find_last_of(L"\\/"))).c_str(), nullptr);
    CreateDirectoryW(s.dir.c_str(), nullptr);
    const std::wstring path = s.dir + L"\\marked.tsv";
    const bool fresh = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
    std::ofstream f(path, std::ios::app);
    if (!f) return -1;
    if (fresh)
        f << "# vise-skate: models the user marked as solid (Review page, A). Every instance collides: its exact "
             "template when index.tsv has one, else the GET_MODEL_DIMENSIONS box. gen_skate_entity_bounds.py builds "
             "these keys as class 'prop'.\n# key64\tname\tmarked\tdims lo.x lo.y lo.z hi.x hi.y hi.z\tsource\n";
    char when[32] = "?";
    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::snprintf(when, sizeof(when), "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                  st.wSecond);
    char line[400];
    std::snprintf(line, sizeof(line), "%016llX\t%s\t%s\t%.3f %.3f %.3f %.3f %.3f %.3f\t%s\n",
                  static_cast<unsigned long long>(key), name_of(key)[0] ? name_of(key) : "?", when, lo[0], lo[1], lo[2],
                  hi[0], hi[1], hi[2], source ? source : "");
    f << line;
    f.flush();
    return f ? 1 : -1;
}

const char* name_of(uint64_t key) {
    const State& s = S();
    if (auto it = s.index.find(key); it != s.index.end()) return it->second.name.c_str();
    if (auto it = s.names.find(key); it != s.names.end()) return it->second.c_str();
    return "";
}

unsigned char tier(uint64_t key) {
    State& s = S();
    auto [it, fresh] = s.tiers.try_emplace(key, mover::kProp);
    if (fresh) it->second = mover::classify(name_of(key), s.mover_pats, s.fixed_pats);
    return it->second;
}

bool index_bbox(uint64_t key, float lo[3], float hi[3]) {
    const State& s = S();
    auto it = s.index.find(key);
    if (it == s.index.end()) return false;
    for (int k = 0; k < 3; ++k) lo[k] = it->second.lo[k], hi[k] = it->second.hi[k];
    return true;
}

void log_stats(const char* why) {
    const State& s = S();
    BLOGI("stats (%s): %zu templates indexed, %zu loaded (%u loads, slowest %u us), %zu failed; %zu models in "
          "wanted.txt, %zu marked as solid; object scans %u (%u failed, %u objects seen)",
          why, s.index.size(), s.models.size(), s.loads, s.load_us_max, s.failed.size(), s.wanted.size(),
          s.marked.size(), s.scans, s.scan_failed, s.scan_seen);
}

}  // namespace ebounds

namespace ebounds {
bool note(uint64_t key, const char* name, const char* verdict, const float at[3], const char* shape) {
    State& s = S();
    CreateDirectoryW(s.dir.c_str(), nullptr);
    const std::wstring path = s.dir + L"\\review_notes.tsv";
    const bool fresh = GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
    std::ofstream f(path, std::ios::app);
    if (!f) return false;
    if (fresh)
        f << "# vise-skate: object review verdicts (pad card > Debug > Mark aimed object: A solid + right shape, X solid + "
             "wrong shape, B not solid)\n# key64\tname\tverdict\tat x y z\tcollision shown then\twhen\n";
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char line[400];
    std::snprintf(line, sizeof(line), "%016llX\t%s\t%s\t%.2f %.2f %.2f\t%s\t%04u-%02u-%02u %02u:%02u:%02u\n",
                  static_cast<unsigned long long>(key), name && name[0] ? name : "?", verdict, at[0], at[1], at[2],
                  shape ? shape : "", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    f << line;
    f.flush();
    return true;
}
}  // namespace ebounds
