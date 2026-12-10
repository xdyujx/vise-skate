// vise-skate: in-game log panel (2026-12-08, PORT.md section 25). Bottom-right of the game window, 50 % opacity.
//
// The overlay thread (hud_overlay.cpp) tails bin\vise.log itself (shared read, polled every 250 ms) and shows the last
// log_panel_lines lines that contain log_panel_filter ("[skate]" by default; WARN amber, ERROR red). It reads only the
// log file: no natives, no game memory. Toggle: Skate: debug > "Log panel (on/off)", ini log_panel=0/1.
// Needs the overlay window thread (legend=overlay) and a borderless / windowed game, like the other panels.
//
// ini [skate]: log_panel=0, log_panel_lines=14, log_panel_x=0.99 / log_panel_y=0.97 (bottom-right corner, client
// fraction), log_panel_opacity=0.5, log_panel_scale=1,
// log_panel_width=0.42 (client fraction), log_panel_filter=[skate] (empty = every line).
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <vise.hpp>

#include <string>

namespace log_panel {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);
bool enabled();
void set_enabled(bool on);         // menu callback / tick (atomic only)
void drain_log();                  // tick: writes the panel's own queued status lines
void VISE_CALL menu_toggle(void* user, int32_t on);

struct PaintOut {
    bool repainted = false;
    POINT pos{};
    SIZE size{};
    HDC dc = nullptr;
    BYTE alpha = 235;
};

// overlay thread only
class Painter {
public:
    Painter();
    ~Painter();
    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;
    bool frame(int client_w, int client_h, PaintOut& out);  // polls the file, repaints when lines changed
    void release();

private:
    struct Impl;
    Impl* p_;
};

}  // namespace log_panel
