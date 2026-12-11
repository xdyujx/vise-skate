// vise-skate: aim cursor + "mark as solid" for objects (2026-12-09 dynobj). See
// code/brain/world/skate/notes/2026-12-09-dynamic-objects.md (sections 3-4).
//
// While the LB card's Review page is up (pad_menu::review_open), the tick casts the camera-centre ray every dyn_aim_ms
// (the same sync LOS probe + result-with-material read as object_rails' "Mark for rail review"), resolves the hit
// entity (type, model key, pose, GET_MODEL_DIMENSIONS or the template's bbox) and shows, in the collision view's tool
// layer: a dot at the screen centre, a cross at the hit point, the hit object's bounding box, and next to the cursor
// its model name (index.tsv / names.tsv, else the key) and status (templated / marked / box / no collision / static
// map / solid now). The Review card shows the same two lines. With only the aim asking for the view, the view draws
// no collision triangles (aim only).
//
// Mark (A on the Review page "Mark aimed object", or the skate list menu row): object_rails logs the rail-review entry
// as before, and this module marks the model as solid: ebounds::mark appends it to plugins\skate\cache\bounds\
// marked.tsv, the next tick's object scan adds every instance in range (exact template when index.tsv has one, else the
// model box), and the tick reads back for 3 s whether a body of that model is now sent ("mark verified" / "NOT
// verified" in the log). gen_skate_entity_bounds.py reads marked.tsv: a regen builds exact templates for marked keys.
//
// Natives only from tick(). Menu callbacks: request_mark (atomic).
#pragma once

#include <vise.hpp>

#include "hud_overlay.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace aimmark {

// Plugin entry (no natives): ini dyn_aim* keys.
void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// Any thread: the next tick marks the aimed object. 2026-12-10 (user) verdict: kSolidOk (A: solid, right shape),
// kSolidBadShape (X: solid, wrong shape), kNotSolid (B: should not collide). Notes: cache\bounds\review_notes.tsv.
enum Verdict : int { kSolidOk = 0, kSolidBadShape = 1, kNotSolid = 2 };
void request_mark(int verdict = kSolidOk);

// Tick (script thread). `review_open`: the LB card is up on its Review page.
void tick(const vise::NativeHandle& ped, bool review_open);

// The collision view should be up for the cursor (review page open, dyn_aim on).
bool wants_view();
// Tick: the camera-centre ray's hit point (ini dyn_aim_range); false when it hits nothing or fails.
bool centre_hit(const vise::NativeHandle& ped, vise::Vec3& at);

// View tick (script thread): world lines (hit cross, the object's box; colour 10) and screen segments (centre dot and
// the label next to it).
void view_lines(const std::function<void(const float a[3], const float b[3], uint8_t col)>& add);
void view_screen(std::vector<hud_overlay::ViewSeg>& segs);
// 2026-12-10 (user): text in screen units (y up, x right, +-1 = the vertical half-height), stroke font
void screen_text(std::vector<hud_overlay::ViewSeg>& segs, float x, float y, float h, const char* s, uint8_t col);

// The Review card's info rows (name, status); returns the count (<= max).
int card_rows(char rows[][48], int max);

}  // namespace aimmark
