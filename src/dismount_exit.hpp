#pragma once

#include <skatev_runtime.h>

// The runtime owns the step-off animation. Keep feeding it frames through
// GroundAnimation until its lifecycle monitor confirms a settled biped.
struct DismountExit {
    enum class Action { neutral, press, finished, fallback };
    bool pending = false;
    unsigned attempts = 0;
    std::uint64_t started = 0, pressed = 0;

    bool begin(const SvLifecycleState& life, std::uint64_t now) {
        const auto group = life.skate_state / 100;
        const bool mounted = life.phase == SV_LIFECYCLE_RIDING && life.board_possession == 0 &&
                             (group == 1 || group == 2 || group == 4 || group == 6);
        if (!mounted && life.phase != SV_LIFECYCLE_DISMOUNTING) return false;
        *this = {};
        pending = true;
        started = now;
        return true;
    }

    Action advance(const SvLifecycleState& life, std::uint64_t now) {
        if (life.phase == SV_LIFECYCLE_RELEASED && life.skate_state == 500 && life.board_possession == 1)
            return Action::finished;
        if (now - started >= 3500 || life.skate_state == 300 || life.skate_state == 702 ||
            life.phase == SV_LIFECYCLE_INACTIVE)
            return Action::fallback;

        // Let a jump or grind land first. A neutral frame creates a clean Y
        // edge even if the physical button was already down at exit.
        if (life.skate_state != 100 || life.board_possession != 0 || now == started)
            return Action::neutral;
        if (attempts && now - pressed < 80) return Action::press;
        // The phase alone can say DISMOUNTING after an ignored button press.
        // Retry once only if still riding on the ground, never while on foot.
        if ((!attempts && (life.phase == SV_LIFECYCLE_RIDING || now - started >= 650)) ||
            (attempts == 1 && now - pressed >= 650)) {
            ++attempts;
            pressed = now;
            return Action::press;
        }
        return Action::neutral;
    }
};
