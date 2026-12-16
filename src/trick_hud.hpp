// vise-skate: Skate 3 trick display (the current trick live, bottom-left). 2026-12-08, written for 0.8.x.
// Research and design: code/brain/world/skate/notes/2026-12-08-trick-display.md.
//
// Source of truth: Skate's own scorer in the runtime (sv_get_score_state, ABI 8): sequence_active, sequence_score,
// line_score, multiplier, stance / clean / sketchy flags and trick_utf8 = the announced scorable's label, a Skate 3
// string ID ("ID_TRICK_FLIP_KICKFLIP", "GRIND_BS_50_50"). Labels are localised with Skate 3's English language table
// (the "language" map of <data_root>\private\hud\runtime\trickdisplay.json, 13607 entries; "Kickflip", "BS 50-50")
// and drawn with Skate 3's own bitmap fonts from the same movie (futuraheavy over futurashadow, RGBA atlases).
// Without those assets it falls back to a prettified ID and GDI Segoe UI.
//
// 2026-12-13 names and layout (trick_names_core.hpp, tests/trick_names_test.cpp): as Skate's own trickdisplay movie,
// the panel shows the CURRENT trick big, updated live (a spin in the same air joins its name: "FS 180 Kickflip"), and
// the two tricks before it smaller and dimmer; names are never joined into a chain. Stance prefixes come from the
// scorer's latched stance (switch feet, fakie travel) and the pop end in the label (nollie animation = nose pop):
// "Nollie Kickflip", "Fakie 360 Flip", "Switch Heelflip", a fakie nose pop is "Switch Ollie" (never "Fakie Nollie").
//
// Threads:
//  - plugin init (no natives): init() reads the ini and starts a one-shot loader thread (JSON + atlases).
//  - script thread (tick): bind() after sv_create, tick() every tick; the only place that calls the runtime
//    (SEH-guarded; a fault switches the feature off). It publishes a Panel snapshot under a mutex.
//  - overlay thread (hud_overlay.cpp window thread): a Painter turns the latest Panel into a premultiplied BGRA DIB
//    for UpdateLayeredWindow. Never calls natives or the runtime. Its log lines are queued and written by tick().
//
// ini [skate]: tricks=on|off (default on), tricks_x=0.015, tricks_y=0.74 (bottom-left corner of the panel, client
// fractions), tricks_scale=1.0, tricks_hold_ms=2500, tricks_fade_ms=700, tricks_live=1 (show the current trick while
// the line runs; 0: only the landed / bailed panel), tricks_line=1 (line score row), tricks_font=skate|gdi,
// tricks_spin_flip=0 (1 swaps FS / BS), tricks_apt_probe=0 (diagnostic: switch the runtime's own APT trickdisplay
// movie on and log its draw-list counts; nothing is drawn from it).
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

namespace trick_hud {

// Plugin init (no natives). data_root = the ini data_root (Skate data assets dir); empty = no assets (fallback text).
void init(const vise_host_api_v1* host, const std::wstring& ini_path, const std::wstring& data_root);

// Script thread (or init) after sv_create: resolves sv_get_score_state (+ the HUD exports for the probe) from the
// runtime module. rt == nullptr unbinds (call before sv_destroy). Safe to call repeatedly.
void bind(HMODULE runtime_mod, void* rt);

// Script thread, every tick. riding = skate state active and the runtime live; paused = game paused / loading /
// faded (hides the panel). Reads the scorer, detects new tricks / landings / bails, publishes the panel, writes the
// queued overlay-thread log lines.
void tick(bool riding, bool paused);
// Loading hold: while on, the panel shows LOADING (the runtime holds the physics until the
// collision around the skater is in: a far marker return / teleport).
void set_loading(bool on);

// Plugin unload (no natives): joins the loader thread. Call after the overlay thread has stopped.
void shutdown();

// True when the feature is on (ini) and not switched off after a fault.
bool enabled();

// ---- overlay thread ----
struct PaintOut {
    bool visible = false;   // false: destroy / hide the trick window
    bool repainted = false; // the DIB changed this call (call UpdateLayeredWindow)
    POINT pos{};            // window top-left, client-relative pixels
    SIZE size{};            // window size, pixels
    HDC dc = nullptr;       // memory DC holding the premultiplied 32-bit DIB (valid until the next frame() / release())
    BYTE alpha = 255;       // BLENDFUNCTION.SourceConstantAlpha (fade); changes without a repaint
};

// Owned by the overlay thread (one instance, created on that thread, released there before it exits).
class Painter {
public:
    Painter();
    ~Painter();
    Painter(const Painter&) = delete;
    Painter& operator=(const Painter&) = delete;
    // client_w / client_h: the game's client area in pixels. Returns out.visible. Cheap when nothing changed.
    bool frame(int client_w, int client_h, PaintOut& out);
    void release();  // frees GDI objects (also done by the destructor)

private:
    struct Impl;
    Impl* p_;
};

}  // namespace trick_hud
