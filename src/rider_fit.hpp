#pragma once
#include <cmath>
#include <cstring>
#include <skatev_runtime.h>

namespace rider_fit {
// Grounded: the bottom of the deck assembly stays on the contact plane.
// Carry and airborne tricks: keep the board and limbs in the same frame.
inline SvVec3 anchor(const SvOutput& out) {
    if (std::strcmp(out.state_utf8,"PhysicsGround") && std::strcmp(out.state_utf8,"SlideGround")
        && std::strcmp(out.state_utf8,"RevertGround")) return out.skater_position;
    const auto& p=out.board_position;
    const auto& q=out.board_rotation;
    const float h=.0852f;
    if (!std::isfinite(p.x+p.y+p.z) || std::fabs(p.z-out.skater_position.z)>1.5f)
        return out.skater_position;
    return {p.x-h*2*(q.x*q.z+q.w*q.y), p.y-h*2*(q.y*q.z-q.w*q.x),
            p.z-h*(1-2*(q.x*q.x+q.y*q.y))};
}
inline SvVec3 around(SvVec3 p, SvVec3 a, float s) {
    if (s==1.f) return p;
    return {a.x+s*(p.x-a.x),a.y+s*(p.y-a.y),a.z+s*(p.z-a.z)};
}
}
