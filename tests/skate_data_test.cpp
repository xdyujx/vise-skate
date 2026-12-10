// 2026-12-09 runtime-data: standalone checks of the runtime data file loader (src/skate_data.cpp, the plugin's own
// code). No VISE, no game. Build: cmake -DVISE_SKATE_TESTS=ON, target skate_data_test.
//   skate_data_test                  self tests: synthetic files (round trip, missing, truncated, bad magic / version /
//                                    build / CRC, out-of-range tables)
//   skate_data_test <data dir>       + loads skate_previews.bin, ramp_models.bin, park_rails.bin from <data dir> and,
//                                    when the generators' reference headers were found at build time
//                                    (VISE_SKATE_REFERENCE_DIR, default generated/include), compares every entry with
//                                    them: keys / names / counts equal, PNG bytes and floats bit-identical.
// The reference headers are only compiled into this test (inside namespace ref): the plugin never includes them.
#include "../src/skate_data.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if defined(VISE_SKATE_HAVE_REFERENCE)
namespace ref {
#include "skate_previews_data.hpp"
#include "ramp_models_data.hpp"
#include "park_rails_data.hpp"
}  // namespace ref
#endif

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        ++g_checks;                                                  \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                                \
        }                                                            \
    } while (0)

[[maybe_unused]] static bool same_bits(float a, float b) { return std::memcmp(&a, &b, 4) == 0; }
static bool same_str(const char* a, const char* b) { return a && b && std::strcmp(a, b) == 0; }

// ---- a writer mirroring tools/gen/skate_datafile.py --------------------------------------------------------------
struct W {
    std::vector<uint8_t> b;
    template <class T>
    void put(T v) {
        const auto* p = reinterpret_cast<const uint8_t*>(&v);
        b.insert(b.end(), p, p + sizeof(T));
    }
    void str(const char* s) {
        const auto n = static_cast<uint16_t>(std::strlen(s));
        put(n);
        b.insert(b.end(), s, s + n);
    }
};
static std::vector<uint8_t> file(const char magic[4], uint32_t count, const std::vector<uint8_t>& payload,
                                 uint16_t version = 1, uint32_t image = skate_data::kImageSize,
                                 uint32_t stamp = skate_data::kTimestamp) {
    W h;
    h.b.insert(h.b.end(), magic, magic + 4);
    h.put(version);
    h.put<uint16_t>(32);
    h.put(image);
    h.put(stamp);
    h.put(count);
    h.put(static_cast<uint32_t>(payload.size()));
    h.put(skate_data::crc32(payload.data(), payload.size()));
    h.put<uint32_t>(0);
    h.b.insert(h.b.end(), payload.begin(), payload.end());
    return h.b;
}

static std::vector<uint8_t> ramp_payload(uint32_t first, uint32_t count, uint8_t category) {
    W w;
    w.put<uint32_t>(2);
    w.str("ramps"), w.str("Ramps");
    w.str("rails"), w.str("Rails");
    w.put<uint32_t>(2);  // two triangles
    for (int i = 0; i < 18; ++i) w.put(static_cast<float>(i) * 0.25f);
    w.str("kicker"), w.str("Kicker (0.3 m)"), w.str("ramps"), w.str("prop_test_ramp");
    w.put<uint64_t>(0x1122334455667788ull);
    w.put<uint8_t>(0), w.put<uint8_t>(53), w.put<uint8_t>(1), w.put<int8_t>(-1);
    for (int i = 0; i < 12; ++i) w.put(static_cast<float>(i) - 6.0f);
    w.put(first), w.put(count), w.put(category);
    w.put(0.05f);
    return w.b;
}

static void self_tests() {
    using skate_data::Status;
    // CRC-32 check value ("123456789" -> 0xCBF43926, zlib.crc32)
    CHECK(skate_data::crc32(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0xCBF43926u);
    // resolve_dir
    CHECK(skate_data::resolve_dir(L"C:\\bin\\plugins", L"") == L"C:\\bin\\plugins\\skate\\data");
    CHECK(skate_data::resolve_dir(L"C:\\bin\\plugins", L"skate\\data\\") == L"C:\\bin\\plugins\\skate\\data");
    CHECK(skate_data::resolve_dir(L"C:\\bin\\plugins", L"D:\\x") == L"D:\\x");
    CHECK(skate_data::resolve_dir(L"C:\\bin\\plugins", L"\\\\srv\\x") == L"\\\\srv\\x");

    // previews: round trip
    W pv;
    const uint8_t png[] = {137, 80, 78, 71, 13, 10, 26, 10, 1, 2, 3};
    pv.str("board:surf");
    pv.put<uint32_t>(sizeof(png));
    pv.b.insert(pv.b.end(), png, png + sizeof(png));
    pv.str("ramp:kicker");
    pv.put<uint32_t>(sizeof(png));
    pv.b.insert(pv.b.end(), png, png + sizeof(png));
    {
        preview_data::Table t;
        CHECK(preview_data::parse(file("SKPV", 2, pv.b), t));
        CHECK(t.info.ok() && t.images.size() == 2);
        CHECK(t.images.size() == 2 && same_str(t.images[1].key, "ramp:kicker") && t.images[1].len == sizeof(png) &&
              std::memcmp(t.images[1].png, png, sizeof(png)) == 0);
    }
    {  // damaged: one payload byte flipped -> CRC
        std::vector<uint8_t> f = file("SKPV", 2, pv.b);
        f.back() ^= 0x40;
        preview_data::Table t;
        CHECK(!preview_data::parse(f, t) && t.info.status == Status::bad_crc && t.images.empty());
    }
    {  // truncated
        std::vector<uint8_t> f = file("SKPV", 2, pv.b);
        f.resize(f.size() - 5);
        preview_data::Table t;
        CHECK(!preview_data::parse(f, t) && t.info.status == Status::bad_header && t.images.empty());
    }
    {  // wrong magic, version, build; count larger than the payload
        preview_data::Table t;
        CHECK(!preview_data::parse(file("SKRM", 2, pv.b), t) && t.info.status == Status::bad_header);
        CHECK(!preview_data::parse(file("SKPV", 2, pv.b, 2), t) && t.info.status == Status::bad_version);
        CHECK(!preview_data::parse(file("SKPV", 2, pv.b, 1, 0x0B06E000u), t) && t.info.status == Status::bad_build);
        CHECK(!preview_data::parse(file("SKPV", 2, pv.b, 1, skate_data::kImageSize, 1), t) &&
              t.info.status == Status::bad_build);
        CHECK(!preview_data::parse(file("SKPV", 3, pv.b), t) && t.info.status == Status::bad_payload && t.images.empty());
        CHECK(!preview_data::parse(std::vector<uint8_t>(10, 0), t) && t.info.status == Status::bad_header);
    }
    {  // missing file
        preview_data::Table t;
        CHECK(!preview_data::load(L"Z:\\no\\such\\folder\\skate_previews.bin", t) && t.info.status == Status::missing);
        std::printf("missing file: %s\n", skate_data::describe(t.info, "skate_previews.bin").c_str());
    }

    // ramp models: round trip + range checks
    {
        ramp_data::Table t;
        CHECK(ramp_data::parse(file("SKRM", 1, ramp_payload(0, 2, 0)), t));
        CHECK(t.models.size() == 1 && t.categories.size() == 2 && t.tris.size() == 18);
        if (t.models.size() == 1) {
            const ramp_data::Model& m = t.models[0];
            CHECK(same_str(m.id, "kicker") && same_str(m.display, "Kicker (0.3 m)") && same_str(m.group, "ramps") &&
                  same_str(m.name, "prop_test_ramp"));
            CHECK(m.key == 0x1122334455667788ull && m.material == 53 && m.fwd_axis == 1 && m.fwd_sign == -1);
            CHECK(m.lo[0] == -6.0f && m.arch_hi[2] == 5.0f && m.first == 0 && m.count == 2 && m.z_lift == 0.05f);
            CHECK(same_str(t.categories[1].display, "Rails") && t.tris[17] == 4.25f);
        }
        CHECK(!ramp_data::parse(file("SKRM", 1, ramp_payload(1, 2, 0)), t) && t.info.status == Status::bad_payload &&
              t.models.empty());
        CHECK(!ramp_data::parse(file("SKRM", 1, ramp_payload(0, 2, 5)), t) && t.info.status == Status::bad_payload);
        CHECK(!ramp_data::parse(file("SKRM", 0, ramp_payload(0, 2, 0)), t) && t.models.empty());
    }

    // park rails: round trip + template range
    auto rails_payload = [](uint16_t tfirst) {
        W w;
        for (int i = 0; i < 7; ++i) w.put(static_cast<float>(i));
        w.str("lip"), w.put<uint8_t>(0);
        w.put<uint32_t>(1);
        for (int i = 0; i < 7; ++i) w.put(static_cast<float>(i) * -1.0f);
        w.put<uint32_t>(1);
        w.put<uint64_t>(0xD153F9A6FA590C0Full), w.put<uint32_t>(0xED78562Bu), w.str("prop_am_bench_22a");
        w.put(tfirst), w.put<uint16_t>(1);
        w.put<uint32_t>(1);
        w.put<uint64_t>(0xD153F9A6FA590C0Full);
        for (int i = 0; i < 7; ++i) w.put(0.5f * static_cast<float>(i));
        return w.b;
    };
    {
        rails_data::Table t;
        CHECK(rails_data::parse(file("SKPR", 1, rails_payload(0)), t));
        CHECK(t.park_rails.size() == 1 && t.template_rails.size() == 1 && t.templates.size() == 1 && t.statics.size() == 1);
        if (t.templates.size() == 1 && t.park_rails.size() == 1) {
            CHECK(same_str(t.park_rails[0].src, "lip") && t.park_rails[0].width == 6.0f);
            CHECK(same_str(t.templates[0].name, "prop_am_bench_22a") && t.templates[0].joaat == 0xED78562Bu);
            CHECK(t.statics[0].qw == 3.0f && t.template_rails[0].width == -6.0f);
        }
        CHECK(!rails_data::parse(file("SKPR", 1, rails_payload(1)), t) && t.info.status == Status::bad_payload &&
              t.park_rails.empty() && t.templates.empty());
    }
}

static bool load_real(const std::wstring& dir) {
    bool all = true;
    preview_data::Table pv;
    ramp_data::Table rm;
    rails_data::Table pr;
    preview_data::load(dir + L"\\skate_previews.bin", pv);
    ramp_data::load(dir + L"\\ramp_models.bin", rm);
    rails_data::load(dir + L"\\park_rails.bin", pr);
    for (const skate_data::LoadInfo* li : {&pv.info, &rm.info, &pr.info}) {
        std::printf("%s\n", skate_data::describe(*li, "load").c_str());
        CHECK(li->ok());
        all = all && li->ok();
    }
    if (!all) return false;
#if defined(VISE_SKATE_HAVE_REFERENCE)
    // previews: same keys, same order, same PNG bytes
    const size_t ni = sizeof(ref::preview_data::kImages) / sizeof(ref::preview_data::kImages[0]);
    CHECK(pv.images.size() == ni);
    size_t png_bytes = 0, png_diff = 0;
    for (size_t i = 0; i < ni && i < pv.images.size(); ++i) {
        const auto& a = ref::preview_data::kImages[i];
        const auto& b = pv.images[i];
        png_bytes += a.len;
        if (!same_str(a.key, b.key) || a.len != b.len || std::memcmp(a.png, b.png, a.len) != 0) ++png_diff;
    }
    CHECK(png_diff == 0);
    std::printf("previews: %zu images, %zu PNG bytes, %zu differ from skate_previews_data.hpp\n", pv.images.size(),
                png_bytes, png_diff);
    // ramp models: categories, every triangle float, every model field
    CHECK(static_cast<int>(rm.categories.size()) == ref::ramp_data::kCategoryCount);
    for (size_t c = 0; c < rm.categories.size() && c < static_cast<size_t>(ref::ramp_data::kCategoryCount); ++c)
        CHECK(same_str(rm.categories[c].id, ref::ramp_data::kCategories[c].id) &&
              same_str(rm.categories[c].display, ref::ramp_data::kCategories[c].display));
    CHECK(rm.tris.size() == static_cast<size_t>(ref::ramp_data::kTriCount) * 9u);
    size_t fdiff = 0;
    for (size_t i = 0; i < rm.tris.size() && i < static_cast<size_t>(ref::ramp_data::kTriCount) * 9u; ++i)
        fdiff += !same_bits(rm.tris[i], ref::ramp_data::kTris[i]);
    CHECK(fdiff == 0);
    CHECK(static_cast<int>(rm.models.size()) == ref::ramp_data::kModelCount);
    size_t mdiff = 0;
    for (size_t i = 0; i < rm.models.size() && i < static_cast<size_t>(ref::ramp_data::kModelCount); ++i) {
        const auto& a = ref::ramp_data::kModels[i];
        const auto& b = rm.models[i];
        bool same = same_str(a.id, b.id) && same_str(a.display, b.display) && same_str(a.group, b.group) &&
                    same_str(a.name, b.name) && a.key == b.key && a.kind == b.kind && a.material == b.material &&
                    a.fwd_axis == b.fwd_axis && a.fwd_sign == b.fwd_sign && a.first == b.first && a.count == b.count &&
                    a.category == b.category && same_bits(a.z_lift, b.z_lift);
        for (int k = 0; k < 3; ++k)
            same = same && same_bits(a.lo[k], b.lo[k]) && same_bits(a.hi[k], b.hi[k]) &&
                   same_bits(a.arch_lo[k], b.arch_lo[k]) && same_bits(a.arch_hi[k], b.arch_hi[k]);
        if (!same) {
            ++mdiff;
            std::printf("  model %zu '%s' differs\n", i, b.id);
        }
    }
    CHECK(mdiff == 0);
    std::printf("ramp models: %zu models, %zu categories, %zu triangles: %zu floats / %zu models differ from "
                "ramp_models_data.hpp\n",
                rm.models.size(), rm.categories.size(), rm.tris.size() / 9, fdiff, mdiff);
    // park rails
    size_t rdiff = 0;
    CHECK(pr.park_rails.size() == ref::rails_data::kParkRailCount);
    for (size_t i = 0; i < pr.park_rails.size() && i < ref::rails_data::kParkRailCount; ++i) {
        const auto& a = ref::rails_data::kParkRails[i];
        const auto& b = pr.park_rails[i];
        rdiff += !(same_bits(a.ax, b.ax) && same_bits(a.ay, b.ay) && same_bits(a.az, b.az) && same_bits(a.bx, b.bx) &&
                   same_bits(a.by, b.by) && same_bits(a.bz, b.bz) && same_bits(a.width, b.width) &&
                   same_str(a.src, b.src) && a.kind == b.kind);
    }
    CHECK(pr.templates.size() == ref::rails_data::kRailTemplateCount);
    size_t ntr = 0;
    for (size_t i = 0; i < pr.templates.size() && i < ref::rails_data::kRailTemplateCount; ++i) {
        const auto& a = ref::rails_data::kRailTemplates[i];
        const auto& b = pr.templates[i];
        rdiff += !(a.model == b.model && a.joaat == b.joaat && same_str(a.name, b.name) && a.first == b.first &&
                   a.count == b.count);
        ntr += b.count;
    }
    CHECK(pr.template_rails.size() == ntr || (ntr == 0 && pr.template_rails.empty()));
    for (size_t i = 0; i < pr.template_rails.size(); ++i) {
        const auto& a = ref::rails_data::kTemplateRails[i];
        const auto& b = pr.template_rails[i];
        rdiff += !(same_bits(a.ax, b.ax) && same_bits(a.ay, b.ay) && same_bits(a.az, b.az) && same_bits(a.bx, b.bx) &&
                   same_bits(a.by, b.by) && same_bits(a.bz, b.bz) && same_bits(a.width, b.width));
    }
    CHECK(pr.statics.size() == ref::rails_data::kStaticPropCount);
    for (size_t i = 0; i < pr.statics.size() && i < ref::rails_data::kStaticPropCount; ++i) {
        const auto& a = ref::rails_data::kStaticProps[i];
        const auto& b = pr.statics[i];
        rdiff += !(a.model == b.model && same_bits(a.x, b.x) && same_bits(a.y, b.y) && same_bits(a.z, b.z) &&
                   same_bits(a.qx, b.qx) && same_bits(a.qy, b.qy) && same_bits(a.qz, b.qz) && same_bits(a.qw, b.qw));
    }
    CHECK(rdiff == 0);
    std::printf("park rails: %zu rails, %zu templates (%zu template rails), %zu static props: %zu entries differ from "
                "park_rails_data.hpp\n",
                pr.park_rails.size(), pr.templates.size(), pr.template_rails.size(), pr.statics.size(), rdiff);
#else
    std::printf("no reference headers at build time: loaded only (%zu images, %zu ramp models, %zu park rails)\n",
                pv.images.size(), rm.models.size(), pr.park_rails.size());
#endif
    return true;
}

int wmain(int argc, wchar_t** argv) {
    self_tests();
    if (argc > 1) load_real(argv[1]);
    std::printf("%s: %d checks, %d failed\n", g_fail ? "FAILED" : "OK", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
