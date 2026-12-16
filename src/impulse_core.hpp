// Pure, no natives: the runtime's per-contact impulses (SvDynamicImpulse, GTA world, N s) of one entity summed into the
// single impulse the plugin applies to GTA, unchanged. The Skate solve already used the game's real mass, so there are
// no clamps, gains, minimums or cooldowns here.
#pragma once

#include <skatev_runtime.h>

#include <cmath>
#include <cstdint>
#include <vector>

namespace impulse {

struct Apply {
    float jx = 0, jy = 0, jz = 0;  // plain sum of the impulses
    float px = 0, py = 0, pz = 0;  // impulse-weighted mean of the contact points (plain mean if every weight is 0)
    bool any = false;
};

// A record the runtime flags SV_BODY_NO_REPLY (a mission entity or mover) tells who struck the rider; it is never
// applied to GTA.
inline bool applies(const SvDynamicImpulse& r) { return (r.body_flags & SV_BODY_NO_REPLY) == 0; }

inline Apply plan(const std::vector<SvDynamicImpulse>& in, uint32_t tag) {
    Apply a;
    double jx = 0, jy = 0, jz = 0, wx = 0, wy = 0, wz = 0, wsum = 0, mx = 0, my = 0, mz = 0;
    uint32_t n = 0;
    for (const SvDynamicImpulse& r : in) {
        if (r.tag != tag || !applies(r)) continue;
        if (!std::isfinite(r.impulse.x + r.impulse.y + r.impulse.z + r.point.x + r.point.y + r.point.z)) continue;
        const double w = std::sqrt(double(r.impulse.x) * r.impulse.x + double(r.impulse.y) * r.impulse.y +
                                   double(r.impulse.z) * r.impulse.z);
        jx += r.impulse.x, jy += r.impulse.y, jz += r.impulse.z;
        wx += w * r.point.x, wy += w * r.point.y, wz += w * r.point.z, wsum += w;
        mx += r.point.x, my += r.point.y, mz += r.point.z;
        ++n;
    }
    if (n == 0) return a;
    a.any = true;
    a.jx = static_cast<float>(jx), a.jy = static_cast<float>(jy), a.jz = static_cast<float>(jz);
    if (wsum > 0) a.px = static_cast<float>(wx / wsum), a.py = static_cast<float>(wy / wsum), a.pz = static_cast<float>(wz / wsum);
    else a.px = static_cast<float>(mx / n), a.py = static_cast<float>(my / n), a.pz = static_cast<float>(mz / n);
    return a;
}

// ---- the "GTA holds this prop" verdict (pure) ----
// The plugin samples a pushed prop on the ticks right after the push (before friction can stop it) and asks: did GTA
// move it? Only a prop that did not move although the push implied a speed change that cannot have decayed within the
// sample window is held.
//
// Measurement tolerances (not outcome rules): the smallest linear travel / speed / turn rate taken as "it moved".
constexpr float kMeasureTolM = 0.05f, kMeasureTolMps = 0.2f, kMeasureTolRadS = 0.5f;
// The speed change a push must imply (horizontal part, |J_xy| / mass) before "did not move" means anything: friction
// on asphalt removes up to about 8 m/s^2 and the sample window is ~100 ms, so a smaller change may have been stopped.
constexpr float kMinImpliedDv = 1.0f;

struct Observed {  // maxima over the samples taken after the push
    float max_lin = 0, max_ang = 0, moved = 0;  // m/s, rad/s, m from where it stood
    void add(float lin, float ang, float moved_m) {
        if (lin > max_lin) max_lin = lin;
        if (ang > max_ang) max_ang = ang;
        if (moved_m > moved) moved = moved_m;
    }
};

enum class Verdict { NoVerdict, Moved, Held };

inline Verdict verdict(const Apply& a, float mass_kg, const Observed& o) {
    if (!a.any) return Verdict::NoVerdict;
    if (o.max_lin > kMeasureTolMps || o.max_ang > kMeasureTolRadS || o.moved > kMeasureTolM) return Verdict::Moved;
    if (!(mass_kg > 0.0f) || !std::isfinite(mass_kg)) return Verdict::NoVerdict;
    const float implied = std::sqrt(a.jx * a.jx + a.jy * a.jy) / mass_kg;  // horizontal: a push into the support is not one
    return implied > kMinImpliedDv ? Verdict::Held : Verdict::NoVerdict;
}

// The sticky "GTA holds this prop" flag after one judged push. A push it took frees it; a push too small to judge keeps
// what was known.
inline bool held_after(bool held, Verdict v) {
    if (v == Verdict::Held) return true;
    if (v == Verdict::Moved) return false;
    return held;
}

// The flag after a regular scan read the prop's position. A held prop still gets every push, as GTA would feel a
// collision (GTA uproots a map prop only past its own threshold, so a harder push can free one a soft push left
// standing), but its pushes are not sampled: that would cost natives on every contact tick. The scan already reads its
// position, and a held prop it finds moved from where it was held (by our push, a car, a fragment break) is free.
inline bool held_after_scan(bool held, float moved_from_held_pose_m) {
    return held && !(moved_from_held_pose_m > kMeasureTolM);
}

// ---- following a pushed prop across ticks (pure) ----
// How far a focused re-find looks around a prop's last known pose (m): 1.5 m, plus twice the distance it covers in one
// follow interval at its last speed (at most 20 m/s).
inline float follow_radius_m(float speed_mps, int follow_scan_ms) {
    const float speed = speed_mps < 20.0f ? speed_mps : 20.0f;
    return 1.5f + speed * static_cast<float>(follow_scan_ms) / 1000.0f * 2.0f;
}

// Whether a handle, or a scanned object of the tracked model, still names the tracked prop. Existence and model alone
// do not prove it: a later handle can name a neighbour of the same model. So no other track may have been given it this
// tick, it must stand within the follow radius of where the tracked prop was, and no other track of the model may stand
// nearer to it (that track's prop, as a focused scan taking the nearest object would decide).
inline bool names_tracked_prop(float dist_from_tracked_m, float follow_radius_m, bool taken_by_other_track,
                               float dist_from_nearest_other_track_m) {
    return !taken_by_other_track && dist_from_tracked_m <= follow_radius_m &&
           !(dist_from_nearest_other_track_m < dist_from_tracked_m);
}

// Whether a tracked prop may be metres from where it was last seen without a focused scan having followed it: followed
// after a push but its handle went stale, or held by GTA (never followed) and pushed since its last scan, which may have
// uprooted it. A scan then matches it farther out than a resting prop.
inline bool travels_unfollowed(bool following, bool stale, bool held, bool pushed_since_scan) {
    return (following && stale) || (held && pushed_since_scan);
}

}  // namespace impulse
