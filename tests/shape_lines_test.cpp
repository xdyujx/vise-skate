// 2026-12-09 (user): standalone checks of shape_lines_core.hpp (skater / board collision wireframes). No VISE, no game.
// Build: cmake -DVISE_SKATE_TESTS=ON, target shape_lines_test; run with no argument.
#include "../src/shape_lines_core.hpp"

#include <cmath>
#include <cstdio>
#include <initializer_list>

static int g_fail = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                                \
        }                                                            \
    } while (0)

// Every segment end of `s` lies within [lo, hi] of the distance to its centre axis segment (capsule) / centre.
struct Bounds {
    int n = 0;
    float lo = 1e30f, hi = 0, zlo = 1e30f, zhi = -1e30f;
};

static Bounds run(const SvCollisionShape& s, float (*dist)(const float*)) {
    Bounds b;
    shapes::lines(s, [&](const float a[3], const float e[3]) {
        ++b.n;
        for (const float* p : {a, e}) {
            const float d = dist(p);
            b.lo = std::fmin(b.lo, d), b.hi = std::fmax(b.hi, d);
            b.zlo = std::fmin(b.zlo, p[2]), b.zhi = std::fmax(b.zhi, p[2]);
        }
    });
    return b;
}

int main() {
    {  // sphere r 0.5 at (1, 2, 3): 3 circles of 12 segments, every point on the sphere
        SvCollisionShape s{};
        s.kind = 0, s.radius = 0.5f, s.center = {1, 2, 3};
        const Bounds b = run(s, [](const float* p) {
            return std::sqrt((p[0] - 1) * (p[0] - 1) + (p[1] - 2) * (p[1] - 2) + (p[2] - 3) * (p[2] - 3));
        });
        CHECK(b.n == 36);
        CHECK(std::fabs(b.lo - 0.5f) < 1e-4f && std::fabs(b.hi - 0.5f) < 1e-4f);
    }
    {  // capsule along z, half length 1, r 0.25: every point at distance r from the axis segment; z spans +-1.25
        SvCollisionShape s{};
        s.kind = 1, s.radius = 0.25f, s.axes[0] = {0, 0, 2}, s.half_extents = {1, 0, 0};  // axis not unit: normalised
        const Bounds b = run(s, [](const float* p) {
            const float z = std::fmax(-1.0f, std::fmin(1.0f, p[2]));
            return std::sqrt(p[0] * p[0] + p[1] * p[1] + (p[2] - z) * (p[2] - z));
        });
        CHECK(b.n == 2 * 3 * 12 + 4);
        CHECK(std::fabs(b.lo - 0.25f) < 1e-4f && std::fabs(b.hi - 0.25f) < 1e-4f);
        CHECK(std::fabs(b.zlo + 1.25f) < 1e-4f && std::fabs(b.zhi - 1.25f) < 1e-4f);
    }
    {  // rounded box rotated 90 deg about x (y -> z): 12 edges, z extent = half y + rounding
        SvCollisionShape s{};
        s.kind = 2, s.radius = 0.1f, s.half_extents = {0.4f, 0.2f, 0.05f};
        s.axes[0] = {1, 0, 0}, s.axes[1] = {0, 0, 1}, s.axes[2] = {0, -1, 0};
        const Bounds b = run(s, [](const float*) { return 0.0f; });
        CHECK(b.n == 12);
        CHECK(std::fabs(b.zhi - 0.3f) < 1e-5f && std::fabs(b.zlo + 0.3f) < 1e-5f);
    }
    {  // triangle: 3 edges; unknown kind: nothing
        SvCollisionShape s{};
        s.kind = 3, s.center = {0, 0, 0}, s.axes[0] = {1, 0, 0}, s.axes[1] = {0, 1, 0};
        CHECK(run(s, [](const float*) { return 0.0f; }).n == 3);
        s.kind = 9;
        CHECK(run(s, [](const float*) { return 0.0f; }).n == 0);
    }
    std::printf(g_fail ? "shape_lines_test: %d FAILED\n" : "shape_lines_test: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
