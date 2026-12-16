// PlayStation pads: DualSense (PS5) / DualShock 4 read straight from Windows HID when neither the runner's
// SDL3 nor XInput has a controller (no Steam Input / DS4Windows needed). Read-only: the pad is opened shared and
// nothing is ever written to it (no feature reports: a Bluetooth DualSense stays in its simple report mode).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace pspad {

// XInput layout (XINPUT_GAMEPAD): Cross = A, Circle = B, Square = X, Triangle = Y, Create / Share = Back,
// Options = Start, L1 / R1 = shoulders, L2 / R2 = triggers, sticks Y positive up.
struct State {
    uint16_t buttons = 0;
    uint8_t left_trigger = 0, right_trigger = 0;
    int16_t left_x = 0, left_y = 0, right_x = 0, right_y = 0;
};

constexpr uint16_t kVendorSony = 0x054C;
// 0: not a supported pad, 1: DualShock 4, 2: DualSense (incl. Edge)
int model_of(uint16_t vendor, uint16_t product);

// One input report as ReadFile returns it (report id first). False when the report is not an input state report
// (the pad also sends others). Pure: unit-tested in tests/ps_pad_test.cpp.
bool parse_report(int model, const uint8_t* r, size_t n, State& out);

// Background reader. start() is cheap and idempotent; the thread scans for a pad every 2 s while none is open.
void start();
void stop();
// While another source (SDL3 / XInput) delivers a pad, the reader does not scan for one (an open pad keeps being read).
void set_wanted(bool wanted);
// The latest state; false when no PlayStation pad is open.
bool latest(State& out);
// "DualSense (USB)" / "DualShock 4 (Bluetooth)" / "" when none.
std::string name();
// Diagnostics: "vid:pid" of every present HID interface (tests/ps_pad_test.cpp --list).
std::string list_hid();

// Button names for the pad in use: set by the pad reader when the source changes, read by the overlay / menus.
void set_ps_names(bool on);
bool ps_names();
// Hint text with Xbox button words as PlayStation ones: whole tokens A / B / X / Y / LB / RB / LT / RT / LS / RS
// become Cross / Circle / Square / Triangle / L1 / R1 / L2 / R2 / L3 / R3 (case-sensitive, so "back" stays).
std::string ps_rename(const std::string& s);

}  // namespace pspad
