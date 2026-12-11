// vise-skate: moving map objects (bridge decks, bridge barriers) vs fixed props, pure part (no VISE, no game).
// 2026-12-10 (user): "do we need to evaluate the moving body every tick? ... lower that for different tiered moving
// objects ... differentiate between fences and definitely automatically moving objects like bridges". Tiers by model
// name (ini dyn_mover_patterns / dyn_fixed_patterns), pose deltas between two matrix reads, and the turn speed derived
// from them (the runtime carries a skater standing on a moving deck by the body's linear + angular velocity).
// Research: code/brain/world/skate/notes/2026-12-10-live-bridge-collision.md. Test: tests/mover_core_test.cpp.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace mover {

enum Tier : unsigned char { kProp = 0, kMover = 1, kFixed = 2 };

// "a, B ,c" -> {"a", "b", "c"} (lowercase, trimmed, empty items dropped)
inline std::vector<std::string> parse_patterns(const std::string& csv) {
    std::vector<std::string> out;
    std::string cur;
    auto flush = [&] {
        const size_t a = cur.find_first_not_of(" \t"), b = cur.find_last_not_of(" \t");
        if (a != std::string::npos) out.push_back(cur.substr(a, b - a + 1));
        cur.clear();
    };
    for (char ch : csv) {
        if (ch == ',') flush();
        else cur.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    flush();
    return out;
}

// case-insensitive substring match of any pattern
inline bool matches(const std::string& name, const std::vector<std::string>& pats) {
    std::string low(name);
    for (char& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (const std::string& p : pats)
        if (low.find(p) != std::string::npos) return true;
    return false;
}

// mover wins over fixed (a "bridge barrier railing" still moves); unknown names are ordinary props
inline Tier classify(const std::string& name, const std::vector<std::string>& movers,
                     const std::vector<std::string>& fixed) {
    if (name.empty()) return kProp;
    if (matches(name, movers)) return kMover;
    if (matches(name, fixed)) return kFixed;
    return kProp;
}

// A pose: model axes (right, forward, up; scale included) and origin, as make_body reads them.
struct Pose {
    float ax[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    float o[3] = {};
};

struct Delta {
    float moved_m = 0;     // origin displacement
    float angle_deg = 0;   // rotation angle between the two orientations
    float lin[3] = {};     // m/s (0 when dt is out of range)
    float ang[3] = {};     // rad/s, world space (0 when dt is out of range)
    float dypr[3] = {};    // yaw / pitch / roll change, degrees
};

inline void unit_axes(const Pose& p, float u[3][3]) {
    for (int i = 0; i < 3; ++i) {
        const float l = std::sqrt(p.ax[i][0] * p.ax[i][0] + p.ax[i][1] * p.ax[i][1] + p.ax[i][2] * p.ax[i][2]);
        for (int k = 0; k < 3; ++k) u[i][k] = l > 1e-6f ? p.ax[i][k] / l : (i == k ? 1.0f : 0.0f);
    }
}

// yaw (heading of forward), pitch (forward up), roll (right down), degrees
inline void ypr(const Pose& p, float out[3]) {
    float u[3][3];
    unit_axes(p, u);
    constexpr float kDeg = 57.29578f;
    out[0] = std::atan2(-u[1][0], u[1][1]) * kDeg;
    out[1] = std::asin(std::clamp(u[1][2], -1.0f, 1.0f)) * kDeg;
    out[2] = std::atan2(-u[0][2], u[2][2]) * kDeg;
}

// Change from `a` to `b` over dt seconds. Velocities are clamped (max_lin m/s, max_ang rad/s) and zero when dt is not
// in (0, max_dt] (a read gap over a second says nothing about the motion now).
inline Delta delta(const Pose& a, const Pose& b, float dt, float max_dt = 1.0f, float max_lin = 20.0f,
                   float max_ang = 3.0f) {
    Delta d;
    const float dp[3] = {b.o[0] - a.o[0], b.o[1] - a.o[1], b.o[2] - a.o[2]};
    d.moved_m = std::sqrt(dp[0] * dp[0] + dp[1] * dp[1] + dp[2] * dp[2]);
    float ua[3][3], ub[3][3];
    unit_axes(a, ua);
    unit_axes(b, ub);
    // R_rel = Rb * Ra^T (columns of R = the axes): R_rel[r][c] = sum_i ub[i][r] * ua[i][c]
    float m[3][3];
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) m[r][c] = ub[0][r] * ua[0][c] + ub[1][r] * ua[1][c] + ub[2][r] * ua[2][c];
    const float cosv = std::clamp((m[0][0] + m[1][1] + m[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f);
    const float ang = std::acos(cosv);
    d.angle_deg = ang * 57.29578f;
    float ya[3], yb[3];
    ypr(a, ya);
    ypr(b, yb);
    for (int k = 0; k < 3; ++k) {
        float v = yb[k] - ya[k];
        while (v > 180.0f) v -= 360.0f;
        while (v < -180.0f) v += 360.0f;
        d.dypr[k] = v;
    }
    if (!(dt > 0.0f && dt <= max_dt)) return d;
    for (int k = 0; k < 3; ++k) d.lin[k] = dp[k] / dt;
    const float ll = std::sqrt(d.lin[0] * d.lin[0] + d.lin[1] * d.lin[1] + d.lin[2] * d.lin[2]);
    if (ll > max_lin)
        for (float& v : d.lin) v *= max_lin / ll;
    if (ang > 1e-5f) {  // axis from the skew part (small / moderate angles: a mover turns a few degrees per read)
        float ax[3] = {m[2][1] - m[1][2], m[0][2] - m[2][0], m[1][0] - m[0][1]};
        const float al = std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
        if (al > 1e-7f) {
            const float w = std::min(ang / dt, max_ang);
            for (int k = 0; k < 3; ++k) d.ang[k] = ax[k] / al * w;
        }
    }
    return d;
}

// "it moved" thresholds (user: > 1 cm or > 0.2 deg)
inline bool moved(const Delta& d, float min_m = 0.01f, float min_deg = 0.2f) {
    return d.moved_m > min_m || d.angle_deg > min_deg;
}

// Next pose read for a mover: fast while it moved in the last idle_ms, else the slow (prop scan) cadence.
inline unsigned long long next_read(unsigned long long now, unsigned long long moved_at, int fast_ms, int idle_ms,
                                    int slow_ms) {
    const bool recent = moved_at && now - moved_at < static_cast<unsigned long long>(idle_ms);
    return now + static_cast<unsigned long long>(recent ? fast_ms : slow_ms);
}

}  // namespace mover
