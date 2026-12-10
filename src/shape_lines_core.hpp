// vise-skate: wireframe of one runtime collision primitive (2026-12-09, Debug "Show skater / board collision";
// sv_get_collision_shapes, notes/2026-12-09-debug-collision-view.md). Header-only, no natives (tests/shape_lines_test).
// Sphere: 3 great circles. Capsule: end rings + 4 side lines + 2 cap arcs per end. Rounded box: the box grown by its
// rounding (12 edges). Triangle: its 3 edges (fatness not drawn).
#pragma once

#include <skatev_runtime.h>

#include <cmath>
#include <initializer_list>

namespace shapes {

// add(const float a[3], const float b[3]) per segment.
template <class F>
void lines(const SvCollisionShape& s, F&& add) {
    constexpr int kSeg = 12;
    constexpr float kTau = 6.2831853f;
    const float c[3] = {s.center.x, s.center.y, s.center.z};
    auto seg = [&](const float* a, const float* b) { add(a, b); };
    // arc of radius r around o in the plane of unit u, v, from angle a0 over span (radians)
    auto arc = [&](const float o[3], const float u[3], const float v[3], float r, float a0, float span) {
        float prev[3] = {};
        for (int i = 0; i <= kSeg; ++i) {
            const float t = a0 + span * static_cast<float>(i) / kSeg, cu = std::cos(t) * r, sv = std::sin(t) * r;
            const float p[3] = {o[0] + u[0] * cu + v[0] * sv, o[1] + u[1] * cu + v[1] * sv, o[2] + u[2] * cu + v[2] * sv};
            if (i) seg(prev, p);
            prev[0] = p[0], prev[1] = p[1], prev[2] = p[2];
        }
    };
    switch (s.kind) {
        case 0: {  // sphere
            const float x[3] = {1, 0, 0}, y[3] = {0, 1, 0}, z[3] = {0, 0, 1};
            arc(c, x, y, s.radius, 0, kTau);
            arc(c, y, z, s.radius, 0, kTau);
            arc(c, z, x, s.radius, 0, kTau);
            break;
        }
        case 1: {  // capsule along axes[0]
            float a[3] = {s.axes[0].x, s.axes[0].y, s.axes[0].z};
            const float al = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
            if (!(al > 1e-6f)) return;
            for (float& k : a) k /= al;
            // u: any unit vector normal to a; v = a x u
            const float h[3] = {std::fabs(a[2]) < 0.9f ? 0.0f : 1.0f, 0.0f, std::fabs(a[2]) < 0.9f ? 1.0f : 0.0f};
            float u[3] = {a[1] * h[2] - a[2] * h[1], a[2] * h[0] - a[0] * h[2], a[0] * h[1] - a[1] * h[0]};
            const float ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
            for (float& k : u) k /= ul;
            const float v[3] = {a[1] * u[2] - a[2] * u[1], a[2] * u[0] - a[0] * u[2], a[0] * u[1] - a[1] * u[0]};
            const float hl = s.half_extents.x, r = s.radius;
            const float e[2][3] = {{c[0] + a[0] * hl, c[1] + a[1] * hl, c[2] + a[2] * hl},
                                   {c[0] - a[0] * hl, c[1] - a[1] * hl, c[2] - a[2] * hl}};
            for (int end = 0; end < 2; ++end) {
                arc(e[end], u, v, r, 0, kTau);
                const float sgn = end ? -1.0f : 1.0f, out[3] = {a[0] * sgn, a[1] * sgn, a[2] * sgn};
                arc(e[end], u, out, r, 0, kTau * 0.5f);  // cap arcs (half circles away from the middle)
                arc(e[end], v, out, r, 0, kTau * 0.5f);
            }
            const float* const side[2] = {u, v};
            for (const float* w : side)
                for (float sg : {1.0f, -1.0f}) {
                    const float p0[3] = {e[0][0] + w[0] * r * sg, e[0][1] + w[1] * r * sg, e[0][2] + w[2] * r * sg};
                    const float p1[3] = {e[1][0] + w[0] * r * sg, e[1][1] + w[1] * r * sg, e[1][2] + w[2] * r * sg};
                    seg(p0, p1);
                }
            break;
        }
        case 2: {  // rounded box: basis columns axes[0..2], half extents grown by the rounding
            const float hx = s.half_extents.x + s.radius, hy = s.half_extents.y + s.radius, hz = s.half_extents.z + s.radius;
            float cn[8][3];
            for (int k = 0; k < 8; ++k) {
                const float fx = (k & 1 ? 1 : -1) * hx, fy = (k & 2 ? 1 : -1) * hy, fz = (k & 4 ? 1 : -1) * hz;
                cn[k][0] = c[0] + s.axes[0].x * fx + s.axes[1].x * fy + s.axes[2].x * fz;
                cn[k][1] = c[1] + s.axes[0].y * fx + s.axes[1].y * fy + s.axes[2].y * fz;
                cn[k][2] = c[2] + s.axes[0].z * fx + s.axes[1].z * fy + s.axes[2].z * fz;
            }
            static const int ed[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                          {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
            for (const auto& e : ed) seg(cn[e[0]], cn[e[1]]);
            break;
        }
        case 3: {  // triangle: center = a, axes[0] = b, axes[1] = c
            const float b[3] = {s.axes[0].x, s.axes[0].y, s.axes[0].z}, d[3] = {s.axes[1].x, s.axes[1].y, s.axes[1].z};
            seg(c, b);
            seg(b, d);
            seg(d, c);
            break;
        }
        default: break;
    }
}

}  // namespace shapes
