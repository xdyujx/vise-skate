// vise-skate: runtime data files (2026-12-09 runtime-data). See skate_data.hpp and tools/gen/skate_datafile.py.

#include "skate_data.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>

namespace skate_data {

const char* status_name(Status s) {
    switch (s) {
        case Status::not_loaded: return "not loaded";
        case Status::ok: return "ok";
        case Status::missing: return "missing";
        case Status::io_error: return "read error";
        case Status::bad_header: return "bad header";
        case Status::bad_version: return "other format version";
        case Status::bad_build: return "other game build";
        case Status::bad_crc: return "CRC mismatch";
        default: return "bad payload";
    }
}

namespace {

std::string narrow(const std::wstring& w) {
    std::string s;
    s.reserve(w.size());
    for (wchar_t c : w) s.push_back(c < 0x80 ? static_cast<char>(c) : '?');
    return s;
}

// Bounds-checked little-endian reader over the payload; any overrun sets `bad` and returns zeros.
struct Reader {
    const uint8_t* p;
    size_t n, at = 0;
    bool bad = false;
    bool need(size_t k) {
        if (bad || n - at < k) return bad = true, false;
        return true;
    }
    template <typename T>
    T get() {
        T v{};
        if (!need(sizeof(T))) return v;
        std::memcpy(&v, p + at, sizeof(T));  // x64 is little-endian, as the files
        at += sizeof(T);
        return v;
    }
    uint8_t u8() { return get<uint8_t>(); }
    int8_t i8() { return get<int8_t>(); }
    uint16_t u16() { return get<uint16_t>(); }
    uint32_t u32() { return get<uint32_t>(); }
    uint64_t u64() { return get<uint64_t>(); }
    float f32() { return get<float>(); }
    // A string into `pool` (NUL-terminated there); returns its offset in the pool.
    size_t str(std::string& pool) {
        const uint16_t len = u16();
        if (!need(len)) return 0;
        const size_t off = pool.size();
        pool.append(reinterpret_cast<const char*>(p + at), len);
        pool.push_back('\0');
        at += len;
        return off;
    }
    // A count that must fit in the bytes left (each entry at least `min_bytes`).
    uint32_t count(size_t min_bytes) {
        const uint32_t c = u32();
        if (!bad && min_bytes && static_cast<uint64_t>(c) * min_bytes > n - at) bad = true;
        return bad ? 0 : c;
    }
    bool done() const { return !bad && at == n; }
};

bool fail(LoadInfo& li, Status st, std::string why) {
    li.status = st;
    li.why = std::move(why);
    return false;
}

bool finite(float v) { return v == v && v < 3.0e38f && v > -3.0e38f; }

}  // namespace

uint32_t crc32(const uint8_t* p, size_t n, uint32_t crc) {
    static uint32_t table[256];
    static bool init = [] {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        return true;
    }();
    (void)init;
    crc = ~crc;
    for (size_t i = 0; i < n; ++i) crc = table[(crc ^ p[i]) & 0xFFu] ^ (crc >> 8);
    return ~crc;
}

bool read_file(const std::wstring& path, std::vector<uint8_t>& out, LoadInfo& li) {
    li.path = path;
    out.clear();
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) {
        // ENOENT (and a missing folder) = not generated / installed; anything else = cannot read
        FILE* probe = nullptr;
        const bool exists = _wfopen_s(&probe, path.c_str(), L"r") == 0 && probe;
        if (probe) std::fclose(probe);
        return fail(li, exists ? Status::io_error : Status::missing, exists ? "cannot open" : "no such file");
    }
    bool ok = std::fseek(f, 0, SEEK_END) == 0;
    const long len = ok ? std::ftell(f) : -1;
    ok = ok && len >= 0 && static_cast<unsigned long>(len) <= kMaxFileBytes && std::fseek(f, 0, SEEK_SET) == 0;
    if (ok) {
        out.resize(static_cast<size_t>(len));
        ok = out.empty() || std::fread(out.data(), 1, out.size(), f) == out.size();
    }
    std::fclose(f);
    if (!ok) {
        out.clear();
        return fail(li, Status::io_error, len > static_cast<long>(kMaxFileBytes) ? "file too large" : "read failed");
    }
    li.file_bytes = static_cast<uint32_t>(out.size());
    return true;
}

bool check_header(const std::vector<uint8_t>& file, const char magic[4], LoadInfo& li, const uint8_t*& payload,
                  size_t& payload_n) {
    payload = nullptr;
    payload_n = 0;
    li.file_bytes = static_cast<uint32_t>(file.size());
    if (file.size() < kHeaderSize) return fail(li, Status::bad_header, "shorter than the 32-byte header");
    Reader r{file.data(), kHeaderSize};
    char m[4];
    for (char& c : m) c = static_cast<char>(r.u8());
    const uint16_t version = r.u16(), hsize = r.u16();
    li.image_size = r.u32();
    li.timestamp = r.u32();
    li.count = r.u32();
    const uint32_t plen = r.u32();
    li.crc = r.u32();
    li.version = version;
    if (std::memcmp(m, magic, 4) != 0) {
        char b[64];
        std::snprintf(b, sizeof(b), "magic '%.4s' (expected '%.4s')", m, magic);
        return fail(li, Status::bad_header, b);
    }
    if (version != kFormatVersion) {
        char b[64];
        std::snprintf(b, sizeof(b), "format version %u (this plugin reads %u): run Setup again", version, kFormatVersion);
        return fail(li, Status::bad_version, b);
    }
    if (hsize != kHeaderSize) return fail(li, Status::bad_header, "header size " + std::to_string(hsize));
    if (li.image_size != kImageSize || li.timestamp != kTimestamp) {
        char b[160];
        std::snprintf(b, sizeof(b), "generated from game image size 0x%X timestamp %u, not 1.0.2.1 (0x%X, %u)",
                      li.image_size, li.timestamp, kImageSize, kTimestamp);
        return fail(li, Status::bad_build, b);
    }
    if (static_cast<uint64_t>(plen) + kHeaderSize != file.size()) {
        char b[96];
        std::snprintf(b, sizeof(b), "payload %u bytes, file holds %zu (truncated?)", plen, file.size() - kHeaderSize);
        return fail(li, Status::bad_header, b);
    }
    const uint32_t crc = crc32(file.data() + kHeaderSize, plen);
    if (crc != li.crc) {
        char b[80];
        std::snprintf(b, sizeof(b), "payload CRC 0x%08X, header says 0x%08X", crc, li.crc);
        return fail(li, Status::bad_crc, b);
    }
    payload = file.data() + kHeaderSize;
    payload_n = plen;
    return true;
}

std::string describe(const LoadInfo& li, const char* what) {
    char b[768];
    const std::string path = narrow(li.path);
    if (li.ok()) {
        std::snprintf(b, sizeof(b), "%s: ok, %u entries, %.2f MB, %.1f ms (%s)", what, li.count,
                      li.file_bytes / (1024.0 * 1024.0), li.ms, path.c_str());
    } else if (li.status == Status::missing) {
        std::snprintf(b, sizeof(b), "%s: MISSING (%s): not generated / installed: run Setup (setup.ps1 / the wizard) "
                      "and install.ps1", what, path.c_str());
    } else {
        std::snprintf(b, sizeof(b), "%s: INVALID, %s: %s (%s): run Setup again", what, status_name(li.status),
                      li.why.c_str(), path.c_str());
    }
    return b;
}

std::wstring resolve_dir(const std::wstring& plugin_dir, const std::wstring& value) {
    std::wstring v = value;
    while (!v.empty() && (v.back() == L'\\' || v.back() == L'/' || v.back() == L' ')) v.pop_back();
    while (!v.empty() && v.front() == L' ') v.erase(v.begin());
    if (v.empty()) v = L"skate\\data";
    const bool absolute = (v.size() > 1 && v[1] == L':') || (v.size() > 1 && v[0] == L'\\' && v[1] == L'\\');
    return absolute ? v : plugin_dir + L"\\" + v;
}

}  // namespace skate_data

// ---- previews --------------------------------------------------------------------------------------------------
namespace preview_data {

bool parse(std::vector<uint8_t> file, Table& out) {
    out.images.clear();
    out.strings.clear();
    out.blob = std::move(file);
    const uint8_t* pl = nullptr;
    size_t pn = 0;
    skate_data::LoadInfo& li = out.info;
    if (!skate_data::check_header(out.blob, "SKPV", li, pl, pn)) return out.blob.clear(), false;
    skate_data::Reader r{pl, pn};
    struct Raw {
        size_t key;
        size_t png;
        uint32_t len;
    };
    std::vector<Raw> raw;
    if (static_cast<uint64_t>(li.count) * 6u > pn) return skate_data::fail(li, skate_data::Status::bad_payload, "entry count"), out.blob.clear(), false;
    raw.reserve(li.count);
    for (uint32_t i = 0; i < li.count && !r.bad; ++i) {
        Raw e{};
        e.key = r.str(out.strings);
        e.len = r.u32();
        if (!r.need(e.len)) break;
        e.png = static_cast<size_t>(pl - out.blob.data()) + r.at;
        r.at += e.len;
        if (e.len < 8) r.bad = true;  // not even a PNG signature
        raw.push_back(e);
    }
    if (!r.done()) {
        out.blob.clear();
        out.strings.clear();
        return skate_data::fail(li, skate_data::Status::bad_payload, "image table does not parse");
    }
    out.images.reserve(raw.size());
    for (const Raw& e : raw) out.images.push_back({out.strings.c_str() + e.key, out.blob.data() + e.png, e.len});
    li.status = skate_data::Status::ok;
    return true;
}

bool load(const std::wstring& path, Table& out) {
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<uint8_t> f;
    out = Table{};
    if (!skate_data::read_file(path, f, out.info)) return false;
    const bool ok = parse(std::move(f), out);
    out.info.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return ok;
}

}  // namespace preview_data

// ---- ramp models -----------------------------------------------------------------------------------------------
namespace ramp_data {

bool parse(std::vector<uint8_t> file, Table& out) {
    out.categories.clear();
    out.models.clear();
    out.tris.clear();
    out.strings.clear();
    const uint8_t* pl = nullptr;
    size_t pn = 0;
    skate_data::LoadInfo& li = out.info;
    using skate_data::Status;
    if (!skate_data::check_header(file, "SKRM", li, pl, pn)) return false;
    auto bad = [&](const std::string& why) {
        out.categories.clear();
        out.models.clear();
        out.tris.clear();
        out.strings.clear();
        return skate_data::fail(li, Status::bad_payload, why);
    };
    skate_data::Reader r{pl, pn};
    struct RawCat {
        size_t id, display;
    };
    std::vector<RawCat> cats(r.count(4));
    for (RawCat& c : cats) c.id = r.str(out.strings), c.display = r.str(out.strings);
    const uint32_t ntri = r.count(36);
    out.tris.resize(static_cast<size_t>(ntri) * 9u);
    for (float& v : out.tris) {
        v = r.f32();
        if (!skate_data::finite(v)) r.bad = true;
    }
    if (r.bad) return bad("category / triangle table does not parse");
    if (li.count == 0 || li.count > static_cast<uint32_t>(kMaxModels))
        return bad("model count " + std::to_string(li.count) + " (1.." + std::to_string(kMaxModels) + ")");
    struct RawModel {
        size_t id, display, group, name;
    };
    std::vector<RawModel> names(li.count);
    out.models.resize(li.count);
    for (uint32_t i = 0; i < li.count && !r.bad; ++i) {
        RawModel& n = names[i];
        Model& m = out.models[i];
        n.id = r.str(out.strings);
        n.display = r.str(out.strings);
        n.group = r.str(out.strings);
        n.name = r.str(out.strings);
        m.key = r.u64();
        m.kind = r.u8();
        m.material = r.u8();
        m.fwd_axis = r.u8();
        m.fwd_sign = r.i8();
        for (float* v : {m.lo, m.hi, m.arch_lo, m.arch_hi})
            for (int k = 0; k < 3; ++k) v[k] = r.f32();
        m.first = r.u32();
        m.count = r.u32();
        m.category = r.u8();
        m.z_lift = r.f32();
    }
    if (!r.done()) return bad("model table does not parse");
    // the checks the old compiled-in table had as static_asserts, and the bounds the code relies on
    std::vector<int> per_cat(cats.size(), 0);
    for (uint32_t i = 0; i < li.count; ++i) {
        const Model& m = out.models[i];
        const std::string id(out.strings.c_str() + names[i].id);
        if (static_cast<uint64_t>(m.first) + m.count > ntri || m.count == 0) return bad("model '" + id + "': triangles out of range");
        if (m.category >= cats.size()) return bad("model '" + id + "': category out of range");
        if (m.fwd_axis > 1 || (m.fwd_sign != 1 && m.fwd_sign != -1) || m.kind > 2) return bad("model '" + id + "': axis / kind");
        for (const float* v : {m.lo, m.hi, m.arch_lo, m.arch_hi})
            for (int k = 0; k < 3; ++k)
                if (!skate_data::finite(v[k])) return bad("model '" + id + "': box not finite");
        if (!skate_data::finite(m.z_lift)) return bad("model '" + id + "': z_lift not finite");
        if (id.empty()) return bad("model " + std::to_string(i) + ": empty id");
        if (++per_cat[m.category] > kMaxPerCategory) return bad("more than 12 models in a category (skate_ui kLabelPool)");
    }
    // strings are final: set the pointers
    out.categories.reserve(cats.size());
    for (const RawCat& c : cats) out.categories.push_back({out.strings.c_str() + c.id, out.strings.c_str() + c.display});
    for (uint32_t i = 0; i < li.count; ++i) {
        Model& m = out.models[i];
        m.id = out.strings.c_str() + names[i].id;
        m.display = out.strings.c_str() + names[i].display;
        m.group = out.strings.c_str() + names[i].group;
        m.name = out.strings.c_str() + names[i].name;
    }
    li.status = Status::ok;
    return true;
}

bool load(const std::wstring& path, Table& out) {
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<uint8_t> f;
    out = Table{};
    if (!skate_data::read_file(path, f, out.info)) return false;
    const bool ok = parse(std::move(f), out);
    out.info.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return ok;
}

}  // namespace ramp_data

// ---- park rails ------------------------------------------------------------------------------------------------
namespace rails_data {

bool parse(std::vector<uint8_t> file, Table& out) {
    out = Table{std::move(out.info), {}, {}, {}, {}, {}};
    const uint8_t* pl = nullptr;
    size_t pn = 0;
    skate_data::LoadInfo& li = out.info;
    using skate_data::Status;
    if (!skate_data::check_header(file, "SKPR", li, pl, pn)) return false;
    skate_data::Reader r{pl, pn};
    bool nonfinite = false;
    auto f = [&] {
        const float v = r.f32();
        if (!skate_data::finite(v)) nonfinite = true;
        return v;
    };
    if (static_cast<uint64_t>(li.count) * 31u > pn) r.bad = true;
    std::vector<size_t> src(r.bad ? 0 : li.count);
    out.park_rails.resize(src.size());
    for (size_t i = 0; i < src.size() && !r.bad; ++i) {
        ParkRail& p = out.park_rails[i];
        p.ax = f(), p.ay = f(), p.az = f(), p.bx = f(), p.by = f(), p.bz = f(), p.width = f();
        src[i] = r.str(out.strings);
        p.kind = r.u8();
    }
    out.template_rails.resize(r.count(28));
    for (TemplateRail& t : out.template_rails) t.ax = f(), t.ay = f(), t.az = f(), t.bx = f(), t.by = f(), t.bz = f(), t.width = f();
    std::vector<size_t> tname(r.count(18));
    out.templates.resize(tname.size());
    for (size_t i = 0; i < tname.size() && !r.bad; ++i) {
        RailTemplate& t = out.templates[i];
        t.model = r.u64();
        t.joaat = r.u32();
        tname[i] = r.str(out.strings);
        t.first = r.u16();
        t.count = r.u16();
    }
    out.statics.resize(r.count(36));
    for (StaticProp& s : out.statics) {
        s.model = r.u64();
        s.x = f(), s.y = f(), s.z = f(), s.qx = f(), s.qy = f(), s.qz = f(), s.qw = f();
    }
    std::string why;
    if (!r.done()) why = "tables do not parse";
    else if (nonfinite) why = "a value is not finite";
    for (const RailTemplate& t : out.templates)
        if (why.empty() && static_cast<size_t>(t.first) + t.count > out.template_rails.size()) why = "template rails out of range";
    for (const ParkRail& p : out.park_rails)
        if (why.empty() && p.kind > 2) why = "park rail kind";
    if (!why.empty()) {
        out = Table{std::move(out.info), {}, {}, {}, {}, {}};
        return skate_data::fail(li, Status::bad_payload, why);
    }
    for (size_t i = 0; i < src.size(); ++i) out.park_rails[i].src = out.strings.c_str() + src[i];
    for (size_t i = 0; i < tname.size(); ++i) out.templates[i].name = out.strings.c_str() + tname[i];
    li.status = Status::ok;
    return true;
}

bool load(const std::wstring& path, Table& out) {
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<uint8_t> f;
    out = Table{};
    if (!skate_data::read_file(path, f, out.info)) return false;
    const bool ok = parse(std::move(f), out);
    out.info.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return ok;
}

}  // namespace rails_data

// ---- the plugin's tables ---------------------------------------------------------------------------------------
namespace {
preview_data::Table g_previews;
ramp_data::Table g_ramps;
rails_data::Table g_rails;
bool g_loaded = false;
}  // namespace

const preview_data::Table& preview_data::table() { return g_previews; }
const ramp_data::Table& ramp_data::table() { return g_ramps; }
const rails_data::Table& rails_data::table() { return g_rails; }

void skate_data::load_all(const std::wstring& dir, LogFn log) {
    if (g_loaded) return;
    g_loaded = true;
    try {
        preview_data::load(dir + L"\\skate_previews.bin", g_previews);
        ramp_data::load(dir + L"\\ramp_models.bin", g_ramps);
        rails_data::load(dir + L"\\park_rails.bin", g_rails);
    } catch (...) {  // bad_alloc: leave what failed empty
        if (!g_previews.info.ok()) g_previews = preview_data::Table{};
        if (!g_ramps.info.ok()) g_ramps = ramp_data::Table{};
        if (!g_rails.info.ok()) g_rails = rails_data::Table{};
    }
    if (!log) return;
    const struct {
        const skate_data::LoadInfo& li;
        const char* what;
        const char* fallback;
    } rows[] = {
        {g_previews.info, "data: card thumbnails (skate_previews.bin)", "the card shows the skateboard icon instead"},
        {g_ramps.info, "data: ramp models (ramp_models.bin)", "the Ramps page says so and placing ramps is off"},
        {g_rails.info, "data: skate park rails (park_rails.bin)", "the park has no extra rails (live sampling only)"},
    };
    for (const auto& row : rows) {
        std::string t = skate_data::describe(row.li, row.what);
        if (!row.li.ok()) t += std::string("; ") + row.fallback;
        log(!row.li.ok(), t.c_str());
    }
}
