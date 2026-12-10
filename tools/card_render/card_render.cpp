// vise-skate tools: offline render of the LB card (hud_overlay.cpp) without the game (2026-12-09, cardstyle rounds).
//
// Includes src/hud_overlay.cpp textually (its drawing lives in an anonymous namespace), stubs the other overlay panels
// and writes one BMP per sample frame, composited over a dark scene colour with a light checker on the right half (to
// see the translucency). Not part of the plugin build.
//
// Build (x64 Native Tools prompt, from this folder):
//   cl /nologo /std:c++20 /EHsc /O2 /W4 /D_CRT_SECURE_NO_WARNINGS /I..\..\src /I..\..\generated\include /I<VISE>\sdk\include
//      /I<SK8V>\host\include card_render.cpp user32.lib gdi32.lib dwmapi.lib ole32.lib windowscodecs.lib
// 2026-12-09 preview: also renders the Boards / Ramps pages with the model thumbnails (preview_*.bmp, a cross-fade strip)
// Run:  card_render.exe <scale> [outdir]   (scale = client height / 1080 x legend_scale; 1.333 = 1440p)
// Renders of each round are kept in extracted/_analysis/card-render/<date>-<topic>/.
#include "hud_overlay.cpp"
#include "ramp_models_data.hpp"  // 2026-12-09 forge2: the palette names / ids for the editor proofs

#include <initializer_list>
#include <string>

namespace trick_hud { bool enabled() { return false; } Painter::Painter() {} Painter::~Painter() {} bool Painter::frame(int, int, PaintOut&) { return false; } void Painter::release() {} }
namespace bake_panel { bool enabled() { return false; } Painter::Painter() {} Painter::~Painter() {} bool Painter::frame(int, int, PaintOut&) { return false; } void Painter::release() {} }
namespace log_panel { bool enabled() { return false; } Painter::Painter() {} Painter::~Painter() {} bool Painter::frame(int, int, PaintOut&) { return false; } void Painter::release() {} }
namespace cview { void thread_build(std::vector<hud_overlay::ViewSeg>&, uint64_t&, unsigned long long&) {} }

using namespace hud_overlay;

static std::string g_out = ".";

static void save(const char* name, Gdi& g, const Layout& L) {
    const int M = 24, W = L.w + 2 * M, H = L.h + 2 * M;
    std::vector<uint8_t> out(static_cast<size_t>(W) * H * 3);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            float bg[3] = {5, 12, 11};  // BGR of the capture's dark scene (11, 12, 5)
            if (((x / 40) + (y / 40)) % 2 && x > W / 2) bg[0] = 150, bg[1] = 160, bg[2] = 170;
            float c[3] = {bg[0], bg[1], bg[2]};
            const int sx = x - M, sy = y - M;
            if (sx >= 0 && sy >= 0 && sx < L.w && sy < L.h) {
                const uint8_t* p = g.cv_bits + (static_cast<size_t>(sy) * L.w + sx) * 4;
                const float a = p[3] / 255.0f;
                for (int k = 0; k < 3; ++k) c[k] = p[k] + bg[k] * (1 - a);
            }
            uint8_t* o = &out[(static_cast<size_t>(H - 1 - y) * W + x) * 3];
            for (int k = 0; k < 3; ++k) o[k] = static_cast<uint8_t>(std::clamp(c[k], 0.0f, 255.0f));
        }
    const int stride = (W * 3 + 3) & ~3;
    BITMAPFILEHEADER fh{};
    BITMAPINFOHEADER ih{};
    ih.biSize = sizeof(ih); ih.biWidth = W; ih.biHeight = H; ih.biPlanes = 1; ih.biBitCount = 24;
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof(fh) + sizeof(ih); fh.bfSize = fh.bfOffBits + stride * H;
    const std::string path = g_out + "\\" + name;
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fwrite(&fh, sizeof(fh), 1, f); std::fwrite(&ih, sizeof(ih), 1, f);
    std::vector<uint8_t> row(stride);
    for (int y = 0; y < H; ++y) { std::memcpy(row.data(), &out[static_cast<size_t>(y) * W * 3], W * 3); std::fwrite(row.data(), stride, 1, f); }
    std::fclose(f);
    std::printf("%s: %d x %d (slot %.0f, body %.0f, bar %.0f)\n", name, L.w, L.h, L.slot, L.body_h, L.bar_h);
}

static void tabs(Frame& f, int cur) {
    const char* t[] = {"Marker", "Boards", "Teleport", "Ramps", "Review", "Debug"};
    f.ntabs = 6; f.tab_cur = static_cast<int8_t>(cur);
    for (int i = 0; i < 6; ++i) std::snprintf(f.tabs[i], 16, "%s", t[i]);
}

static void stop_bar(Frame& f) {
    std::snprintf(f.bar_text, sizeof(f.bar_text), "Stop");
    f.bar_arm = kLeft;
    f.tab_glyph = true;  // cardstyle4: next-page glyph before the tabs
    f.tab_arm = kRight;
}

// 2026-12-09 preview: a Boards / Ramps list page with the highlighted row's thumbnail in the slot
static void list_page(Frame& f, int tab, const char* title, std::initializer_list<const char*> rows, int sel, int cur,
                      const char* key) {
    f = Frame{};
    f.visible = true; f.mode = kModeSkate; stop_bar(f);
    set_row(f, kTitle, title);
    int i = 0;
    for (const char* r : rows) {
        if (Row* rr = set_row(f, kItem, r)) rr->cur = i == cur;
        if (i == sel) f.highlight = static_cast<int8_t>(f.nrows - 1);
        ++i;
    }
    set_row(f, kHint, "A pick  B back");
    tabs(f, tab);
    std::snprintf(f.preview, sizeof(f.preview), "%s", key);
}

static void previews(Gdi& g, float sc) {
    auto go = [&](Frame& f, const char* name, const Anim& an) { const Layout L = measure(g, f, sc); render(g, f, L, an); save(name, g, L); };
    auto with = [](const char* key) { Anim an; an.tnew = thumb(key); return an; };
    const auto boards = {"Skateboard", "Surfboard (short)", "Surfboard", "Surfboard (long)", "Boogie board", "Plank",
                         "Plank (long)", "Ironing board"};
    Frame f;
    list_page(f, 1, "Boards > Boards  2/10", boards, 1, 0, "board:surf_short");
    go(f, "preview_boards_surf_short.bmp", with("board:surf_short"));
    list_page(f, 1, "Boards > Boards  1/10", boards, 0, 0, "board:skateboard");
    go(f, "preview_boards_skateboard_icon.bmp", with("board:skateboard"));
    list_page(f, 1, "Boards > Jokes  5/6", {"Stop sign", "Stop sign + pole", "Coffin", "Pallet of beer", "Giant tire", "BBQ grill"},
              4, -1, "board:tire");
    go(f, "preview_jokes_tire.bmp", with("board:tire"));
    list_page(f, 1, "Boards > Weapons  1/10", {"Assault rifle", "AK rifle", "Sniper rifle", "Machine gun", "Baseball bat",
                                                "Pool cue", "Assault rifle (shop)", "Sniper rifle (shop)"}, 0, -1, "board:ar_adb");
    go(f, "preview_weapons_ar_adb.bmp", with("board:ar_adb"));
    list_page(f, 1, "Board: Surfboard (short)", {"Boards  >", "Jokes  >", "Weapons  >"}, 0, -1, "board:surf_short");
    go(f, "preview_boards_groups_current.bmp", with("board:surf_short"));
    list_page(f, 3, "Ramps (2 placed)", {"Model: Kicker 10 deg (0.9 m)  >", "Place in front of me", "Rotate nearest",
                                          "Remove nearest", "Clear all (2 placed)"}, 1, -1, "ramp:kicker");
    go(f, "preview_ramps_ops_kicker.bmp", with("ramp:kicker"));
    const auto ramps = {"Kicker 10 deg (0.9 m)", "Ramp 20 deg (1.7 m)", "Ramp 30 deg (2.5 m)", "Mega ramp (7.5 m)",
                        "Bench ledge (0.45 m)", "Low box (0.25 m)", "Pallet (0.16 m)", "Concrete block (0.8 m)"};
    list_page(f, 3, "Ramps > Model  4/12", ramps, 3, 0, "ramp:mega");
    go(f, "preview_ramps_mega.bmp", with("ramp:mega"));
    list_page(f, 3, "Ramps > Model  11/12", {"Mega ramp (7.5 m)", "Bench ledge (0.45 m)", "Low box (0.25 m)",
                                               "Pallet (0.16 m)", "Concrete block (0.8 m)", "Jersey barrier (0.9 m)",
                                               "Picnic table (0.76 m)", "Crowd barrier rail (1.0 m)"}, 7, -1, "ramp:rail_crowd");
    go(f, "preview_ramps_rail_crowd.bmp", with("ramp:rail_crowd"));
    // the cross-fade (legend_preview_fade 0.15 s, smoothstep) from the surfboard to the long surfboard, 4 steps
    list_page(f, 1, "Boards > Boards  4/10", boards, 3, 0, "board:surf_long");
    for (int k = 0; k <= 4; ++k) {
        Anim an = with("board:surf_long");
        an.told = thumb("board:surf_short");
        const float u = k / 4.0f;
        an.mix = u * u * (3 - 2 * u);
        an.fading = k < 4;
        char name[48];
        std::snprintf(name, sizeof(name), "preview_fade_%d.bmp", k);
        go(f, name, an);
    }
}

// 2026-12-09 debuglegend: the Debug page, each layer row's check box a swatch in its collision view colour
// (pad_menu.cpp kDebug; colours = cview::legend_colour: world 21, static 19, dynamic objects 20, rails 4, cars / NPCs 6)
static void debug_pages(Gdi& g, float sc) {
    struct R {
        const char* text;
        int8_t check, swatch;
    };
    auto page = [&](const char* name, std::initializer_list<R> rows, int sel) {
        Frame f;
        f.visible = true; f.mode = kModeSkate; stop_bar(f);
        set_row(f, kTitle, "Debug");
        int i = 0;
        for (const R& r : rows) {
            if (Row* rr = set_row(f, kItem, r.text)) rr->check = r.check, rr->swatch = r.swatch;
            if (i++ == sel) f.highlight = static_cast<int8_t>(f.nrows - 1);
        }
        set_row(f, kHint, "A toggle");
        tabs(f, 5);
        const Layout L = measure(g, f, sc);
        render(g, f, L);
        save(name, g, L);
    };
    page("debug_legend_all_on.bmp",
         {{"Show Skate collision", 1, -1}, {"Show world", 1, 21}, {"Show static objects", 1, 19},
          {"Show dynamic objects", 1, 20}, {"Show rails", 1, 4}, {"Show cars and NPCs", 1, 6}, {"Hulk", 0, -1}}, 0);
    page("debug_legend_mixed.bmp",
         {{"Show Skate collision", 1, -1}, {"Show world", 0, 21}, {"Show static objects", 1, 19},
          {"Show dynamic objects", 0, 20}, {"Show rails", 1, 4}, {"Show cars and NPCs", 0, 6}, {"Hulk", 1, -1}}, 2);
    page("debug_legend_view_off.bmp",
         {{"Show Skate collision", 0, -1}, {"Show world", 0, 21}, {"Show static objects", 0, 19},
          {"Show dynamic objects", 0, 20}, {"Show rails", 0, 4}, {"Show cars and NPCs", 0, 6}, {"Hulk", 0, -1}}, 4);
}

// 2026-12-09 forge2: the park editor card (fixed height = legend_editor_h, scrolling palette, the slot thumbnail of the
// highlighted item, the floating legend card) through hud_overlay's own editor_frame(), as forge.cpp fills it
static const char* const kNl = "\n";
static void editor_proofs(Gdi& g, float sc) {
    using ramp_data::kModels;
    using ramp_data::kModelCount;
    using ramp_data::kCategories;
    using ramp_data::kCategoryCount;
    auto fill = [&](LegendIn::Editor& e, int cat, int sel, int held_model, const char* axis, bool menu) {
        e = LegendIn::Editor{};
        e.ntabs = kCategoryCount;
        e.tab = menu ? -1 : cat;
        for (int i = 0; i < kCategoryCount; ++i) {
            const char* n = kCategories[i].display;
            int k = 0;
            while (n[k] && n[k] != ' ' && k < 15) ++k;
            std::snprintf(e.tabs[i], sizeof(e.tabs[i]), "%.*s", k, n);
        }
        auto face = [&](char gl, const char* t) {
            LegendIn::QuickRow& r = e.faces[e.nfaces++];
            r.glyph = gl;
            std::snprintf(r.text, sizeof(r.text), "%s", t);
        };
        if (menu) {
            const char* rows[] = {"Snap to ground: on", "Grid: off", "Rotate step: 15 deg", "Layout slot: 1 (saved)",
                                  "Save layout to slot 1", "Load layout slot 1", "Clear all pieces", "Exit editor"};
            for (const char* r : rows) std::snprintf(e.items[e.nitems++].text, 48, "%s", r);
            e.sel = sel;
            std::snprintf(e.status, sizeof(e.status), "Editor menu");
            face('A', "Do / toggle");
            face('B', "Close menu");
            std::snprintf(e.hint[0], sizeof(e.hint[0]), "D-pad up/down: pick");
            return;
        }
        int ms[64], n = 0;
        for (int m = 0; m < kModelCount; ++m)
            if (kModels[m].category == cat) ms[n++] = m;
        for (int i = 0; i < n; ++i) {
            std::snprintf(e.items[e.nitems].text, 48, "%s", kModels[ms[i]].display);
            e.items[e.nitems].cur = ms[i] == held_model;
            ++e.nitems;
        }
        e.sel = sel;
        std::snprintf(e.preview, sizeof(e.preview), "ramp:%s", kModels[ms[sel]].id);
        std::snprintf(e.status, sizeof(e.status), "%s %d/%d, %d placed", kCategories[cat].display, sel + 1, n, 7);
        if (held_model >= 0) {
            std::snprintf(e.axis, sizeof(e.axis), "LB/RB: %s 15 deg (L3 axis)", axis);
            face('A', "Place a copy");
            face('X', "Release");
            face('Y', "Delete");
            face('B', "Put back");
            std::snprintf(e.hint[0], sizeof(e.hint[0]), "LS / LT RT nudge, grid off");
            std::snprintf(e.status, sizeof(e.status), "yaw 90  pitch 15  roll 0");
        } else {
            std::snprintf(e.axis, sizeof(e.axis), "LB/RB: yaw 15 deg, grid off");
            face('A', "Spawn at the aim");
            face('X', "Grab");
            face('Y', "Delete");
            face('B', "Exit (hold)");
            std::snprintf(e.hint[0], sizeof(e.hint[0]), "L3 fast, R3 grid, Back menu");
        }
    };
    auto go = [&](const LegendIn::Editor& e, const char* name) {
        Frame f;
        f.mode = kModeSkate;
        editor_frame(e, true, f);
        f.mode = kModeSkate;
        Anim an;
        an.tnew = f.preview[0] ? thumb(f.preview) : nullptr;
        const Layout L = measure(g, f, sc);
        render(g, f, L, an);
        save(name, g, L);
        std::printf("  %s: rows %d, visible %d from %d, side %d rows, preview %s -> %s%s", name, f.nrows, L.nvis,
                    L.row0, f.side_n, f.preview, an.tnew ? "thumbnail" : "ICON (no image)", kNl);
    };
    LegendIn::Editor e;
    fill(e, 0, 2, -1, "", false), go(e, "editor_ramps_free.bmp");
    fill(e, 2, 0, -1, "", false), go(e, "editor_ledges_top.bmp");
    fill(e, 2, 5, -1, "", false), go(e, "editor_ledges_mid.bmp");
    fill(e, 2, 10, -1, "", false), go(e, "editor_ledges_bottom.bmp");
    fill(e, 1, 2, 7, "pitch", false), go(e, "editor_rails_held_pitch.bmp");
    fill(e, 3, 0, -1, "", false), go(e, "editor_bowls.bmp");
    fill(e, 4, 6, -1, "", false), go(e, "editor_park.bmp");
    fill(e, 5, 5, -1, "", false), go(e, "editor_misc.bmp");
    fill(e, 0, 4, -1, "", true), go(e, "editor_menu.bmp");
    // every palette model has a thumbnail under its key
    int missing = 0;
    for (int m = 0; m < kModelCount; ++m) {
        char key[40];
        std::snprintf(key, sizeof(key), "ramp:%s", kModels[m].id);
        if (!thumb(key)) std::printf("  NO THUMBNAIL: %s%s", key, kNl), ++missing;
    }
    std::printf("palette thumbnails: %d of %d models have one%s", kModelCount - missing, kModelCount, kNl);
}

int main(int argc, char** argv) {
    const float sc = argc > 1 ? static_cast<float>(std::atof(argv[1])) : 1.3333f;
    if (argc > 2) g_out = argv[2];
    (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // 2026-12-09 preview: WIC
    Gdi g;
    g.init();
    S().preview_on = true;
    previews(g, sc);
    debug_pages(g, sc);  // 2026-12-09 debuglegend
    editor_proofs(g, sc);  // 2026-12-09 forge2
    auto go = [&](Frame& f, const char* name) { const Layout L = measure(g, f, sc); render(g, f, L); save(name, g, L); };
    Frame w; w.visible = true; w.mode = kModeWheel; set_row(w, kLeft, "");
    go(w, "wheel.bmp");
    Frame b; b.visible = true; b.mode = kModeSkate; stop_bar(b);
    set_row(b, kUp, "Go to marker (hold)"); set_row(b, kDown, "Place marker");
    tabs(b, 0); b.highlight = 1;
    go(b, "skate_marker.bmp");
    Frame c; c.visible = true; c.mode = kModeSkate; stop_bar(c); c.bar_lit = true;
    set_row(c, kTitle, "Board: Plain");
    for (const char* r : {"Boards  >", "Jokes  >", "Weapons  >"}) set_row(c, kItem, r);
    if (Row* rr = set_row(c, kItem, "Dropped board stays (LT/RT fetch)")) rr->check = 1;
    set_row(c, kHint, "A open / toggle"); c.tab_lit = true;
    c.highlight = 2; tabs(c, 1);
    go(c, "skate_boards.bmp");
    // cardstyle4: the wheel slot's open animation with the default ini curve, one BMP per 33 ms (30 fps) step
    for (int k = 0; k <= 7; ++k) {
        const float ta = k / 30.0f;
        auto ss = [](float u) { u = std::clamp(u, 0.0f, 1.0f); return u * u * (3 - 2 * u); };
        Anim an;
        an.dy = 22.0f * sc * std::pow(1.0f - std::clamp(ta / 0.133f, 0.0f, 1.0f), 2.0f);
        an.a_slot = ss(ta / 0.08f);
        an.a_glyph = ss((ta - 0.09f) / 0.08f);
        const Layout L = measure(g, w, sc);
        render(g, w, L, an);
        char name[32];
        std::snprintf(name, sizeof(name), "wheel_open_%02d.bmp", k);
        save(name, g, L);
    }
    return 0;
}
