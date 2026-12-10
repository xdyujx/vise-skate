// vise-skate: bake progress panel (2026-12-08, PORT.md section 23). Top-right of the game window.
//
// Threads:
//  - script thread (tick): world_bake.cpp (area bakes, Medium) and bake_tool.cpp (layer bakes: aimed / area Low and
//    High / marks) call running() every tick while a bake runs and result() once when it ends. Both only copy into a
//    snapshot under a mutex. No natives here at all.
//  - overlay thread (hud_overlay.cpp window thread): a Painter turns the latest snapshot into a premultiplied BGRA DIB
//    for UpdateLayeredWindow (same technique as the legend / trick windows). It never calls natives.
// Shown whenever a bake runs, independent of the legend / collision view toggles (needs the window thread, i.e.
// legend=overlay, and a borderless / windowed game). The result line is held bake_panel_hold_ms (4 s), then fades.
//
// ini [skate]: bake_panel=1, bake_panel_x=0.985 (right edge, client fraction), bake_panel_y=0.04 (top edge),
// bake_panel_scale=1, bake_panel_hold_ms=4000.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <vise.hpp>

#include <cstdint>
#include <string>

namespace bake_panel {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);
bool enabled();

// ---- tick side ----
// what: "Area r 60 m", "Aimed object 0x1234ABCD (model)", "Mark 2 of 5: ..."; detail: "High" / "Medium" / "Low";
// phase: "ground grid", "walls", "edge refinement", "saving", ...; eta_s < 0 = unknown.
void running(const char* what, const char* detail, const char* phase, float progress, uint64_t done, uint64_t total,
             double elapsed_s, double eta_s);
// kind: 1 done (green), 2 cancelled (amber), 3 failed (red). text: "Baked 3 cells, 12,345 tris, 58 s".
// what / detail (optional) replace the title (results that follow no running bake: refusals, "Mark added").
void result(int kind, const char* text, const char* what = nullptr, const char* detail = nullptr);
// Writes the painter's queued log lines (tick).
void drain_log();

// ---- overlay thread ----
struct PaintOut {
    bool visible = false;
    bool repainted = false;
    POINT pos{};        // window top-left, client-relative pixels
    SIZE size{};
    HDC dc = nullptr;   // memory DC holding the premultiplied 32-bit DIB
    BYTE alpha = 255;   // fade
};

class Painter {
public:
    Painter();
    ~Painter();
    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;
    bool frame(int client_w, int client_h, PaintOut& out);
    void release();

private:
    struct Impl;
    Impl* p_;
};

}  // namespace bake_panel
