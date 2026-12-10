// vise-skate: runtime data files (2026-12-09 runtime-data). The plugin carries no game-derived data: the card
// thumbnails, the placeable ramp models and the skate park rails are read at startup from files the user's own setup
// generates (tools/gen/gen_skate_previews.py, gen_skate_ramp_models.py, gen_skate_park_rails.py -> generated/data/,
// installed to bin\plugins\skate\data\; ini data_dir). Format: tools/gen/skate_datafile.py and
// code/brain/world/skate/notes/2026-12-09-runtime-data-files.md.
//
// Each table keeps the struct layout of the generated header it replaces (preview_data::Image, ramp_data::Model /
// Category, rails_data::ParkRail / TemplateRail / RailTemplate / StaticProp), so the code reading them is unchanged
// apart from the accessors. A missing or invalid file leaves its table empty (the loader never throws); callers check
// the table's `ok` / size and degrade (icon instead of a thumbnail, no ramps, no extra park rails).
//
// Pure C++ (no VISE, no game): also built into tests/skate_data_test.cpp.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace skate_data {

// The build the plugin supports (the same constants as board.cpp / skeleton.cpp): GTA VI Xbox Series 1.0.2.1.
inline constexpr uint32_t kImageSize = 0x0B06D000u;
inline constexpr uint32_t kTimestamp = 1794606036u;
inline constexpr uint16_t kFormatVersion = 1;
inline constexpr uint32_t kHeaderSize = 32;
inline constexpr uint32_t kMaxFileBytes = 64u << 20;  // sanity cap (the real files are 2-4 MB at most)

enum class Status : uint8_t {
    not_loaded,   // load() not called
    ok,
    missing,      // no file (setup did not generate / install it)
    io_error,     // could not be read
    bad_header,   // too short, wrong magic or header size
    bad_version,  // another format version
    bad_build,    // generated from another game build than 1.0.2.1
    bad_crc,      // payload CRC-32 mismatch (truncated / damaged)
    bad_payload,  // the payload does not parse / fails a sanity check
};
const char* status_name(Status s);

// What a load found (for the log line and the menus).
struct LoadInfo {
    Status status = Status::not_loaded;
    std::wstring path;
    uint32_t file_bytes = 0, count = 0, version = 0, image_size = 0, timestamp = 0, crc = 0;
    double ms = 0.0;
    std::string why;  // detail for a failure ("expected SKRM, got ...", "model 'x': triangles out of range", ...)
    bool ok() const { return status == Status::ok; }
};

// One-line summary: "ok: 37 entries, 2.3 MB, 12.0 ms (path)" / "MISSING (path): run Setup" / "INVALID (...)".
std::string describe(const LoadInfo& li, const char* what);

// CRC-32 (IEEE 802.3, zlib.crc32), exposed for the tests.
uint32_t crc32(const uint8_t* p, size_t n, uint32_t crc = 0);

// Header check of an in-memory file (magic, version, header size, build, payload size, CRC). On success `payload`
// / `payload_n` point into `file` past the header and `li` holds the header fields.
bool check_header(const std::vector<uint8_t>& file, const char magic[4], LoadInfo& li, const uint8_t*& payload,
                  size_t& payload_n);

// Reads a whole file (binary). False + li.status missing / io_error.
bool read_file(const std::wstring& path, std::vector<uint8_t>& out, LoadInfo& li);

}  // namespace skate_data

// ---- card thumbnails (skate_previews.bin, magic SKPV) ------------------------------------------------------------
namespace preview_data {

struct Image {
    const char* key;  // "board:<id>" / "ramp:<id>" (board::model_id / ramps::model_id)
    const unsigned char* png;
    uint32_t len;
};

struct Table {
    skate_data::LoadInfo info;
    std::vector<Image> images;  // pointers into `blob` / `strings`
    std::vector<uint8_t> blob;  // the file (png bytes are referenced in place)
    std::string strings;        // keys, NUL-separated
};

bool parse(std::vector<uint8_t> file, Table& out);  // header + payload; `out` empty on failure (out.info says why)
bool load(const std::wstring& path, Table& out);    // read_file + parse

// The plugin's table (loaded once by skate_data::load_all before any thread uses it; read-only afterwards).
const Table& table();
inline const std::vector<Image>& images() { return table().images; }

}  // namespace preview_data

// ---- placeable ramp models (ramp_models.bin, magic SKRM) ---------------------------------------------------------
namespace ramp_data {

inline constexpr int kMaxModels = 64;         // ramps.cpp fixed per-model arrays; pad_menu lists one category
inline constexpr int kMaxPerCategory = 12;    // skate_ui lends at most 12 labels (kLabelPool)

struct Model {
    const char* id;       // ini / json name
    const char* display;  // menu text
    const char* group;    // category id (categories)
    const char* name;     // archetype
    uint64_t key;         // name64 (GET_ENTITY_MODEL / REQUEST_MODEL)
    uint8_t kind;         // 0 ramp, 1 ledge, 2 rail
    uint8_t material;     // SK8V surface id
    uint8_t fwd_axis;     // 0 x, 1 y
    int8_t fwd_sign;      // +1 / -1
    float lo[3], hi[3];   // bbox of the triangles
    float arch_lo[3], arch_hi[3];  // archetype record box (drawable extents)
    uint32_t first, count;         // triangles in tris (9 floats each)
    uint8_t category;              // index into categories (2026-12-09 forge)
    float z_lift;                  // origin height above the probed ground on placement (m)
};

struct Category {
    const char* id;
    const char* display;
};

struct Table {
    skate_data::LoadInfo info;
    std::vector<Category> categories;
    std::vector<Model> models;
    std::vector<float> tris;  // 9 floats per triangle, model space
    std::string strings;      // all names, NUL-separated (the Model / Category pointers point here)
};

bool parse(std::vector<uint8_t> file, Table& out);
bool load(const std::wstring& path, Table& out);

const Table& table();

}  // namespace ramp_data

// ---- skate park rails (park_rails.bin, magic SKPR) ---------------------------------------------------------------
namespace rails_data {

struct ParkRail {
    float ax, ay, az, bx, by, bz;  // top line ends (world m)
    float width;                   // bar width in plan (m)
    const char* src;               // lip / drawable suffix + primitive / prop#placement
    uint8_t kind;                  // 0 lip pair, 1 tube (v1), 2 static prop
};

struct TemplateRail {
    float ax, ay, az, bx, by, bz, width;  // prop space (m)
};

struct RailTemplate {
    uint64_t model;  // name64 (GET_ENTITY_MODEL)
    uint32_t joaat;
    const char* name;
    uint16_t first, count;  // into template_rails
};

// Static placements already among the park rails (kind 2): the live object scan skips objects within 0.5 m of one.
struct StaticProp {
    uint64_t model;
    float x, y, z;
    float qx, qy, qz, qw;  // world rotation (ymap conjugated)
};

struct Table {
    skate_data::LoadInfo info;
    std::vector<ParkRail> park_rails;
    std::vector<TemplateRail> template_rails;
    std::vector<RailTemplate> templates;
    std::vector<StaticProp> statics;
    std::string strings;
};

bool parse(std::vector<uint8_t> file, Table& out);
bool load(const std::wstring& path, Table& out);

const Table& table();

}  // namespace rails_data

namespace skate_data {

// Plugin startup (VISE init, not the script thread; before the overlay thread starts and before any module reads a
// table): resolves the folder (ini [skate] data_dir, default "skate\data" relative to the plugin folder; absolute
// paths as they are) and loads the three files. Logs through `log` (one line per file; a warning when missing or
// invalid). Safe to call once; never throws.
using LogFn = void (*)(bool warn, const char* text);
void load_all(const std::wstring& dir, LogFn log);

// Ini resolution helper (exposed for the tests): `value` relative to `plugin_dir` unless absolute.
std::wstring resolve_dir(const std::wstring& plugin_dir, const std::wstring& value);

}  // namespace skate_data
