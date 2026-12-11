// 2026-12-10 (user): standalone checks of mover_core.hpp (mover / fixed / prop tiers by model name, pose deltas and
// the derived turn speed). No VISE, no game. Build: cmake -DVISE_SKATE_TESTS=ON, target mover_core_test.
#include "../src/mover_core.hpp"

#include <cmath>
#include <cstdio>

static int g_fail = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                                \
        }                                                            \
    } while (0)

static bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) < eps; }

static mover::Pose yawed(float deg, float x = 0, float scale = 1) {
    const float r = deg / 57.29578f, c = std::cos(r) * scale, s = std::sin(r) * scale;
    mover::Pose p;
    p.ax[0][0] = c, p.ax[0][1] = s, p.ax[0][2] = 0;   // right
    p.ax[1][0] = -s, p.ax[1][1] = c, p.ax[1][2] = 0;  // forward
    p.ax[2][0] = 0, p.ax[2][1] = 0, p.ax[2][2] = scale;
    p.o[0] = x;
    return p;
}

static mover::Pose pitched(float deg) {  // deck lifting: forward tilts up about the right axis
    const float r = deg / 57.29578f;
    mover::Pose p;
    p.ax[1][0] = 0, p.ax[1][1] = std::cos(r), p.ax[1][2] = std::sin(r);
    p.ax[2][0] = 0, p.ax[2][1] = -std::sin(r), p.ax[2][2] = std::cos(r);
    return p;
}

int main() {
    using namespace mover;
    // patterns: trimmed, lowercase, empty items dropped
    const auto mv = parse_patterns(" prefab_am_bridge_ ,_BASCULE,,barrier_bridge,drawbridge ");
    CHECK(mv.size() == 4 && mv[0] == "prefab_am_bridge_" && mv[1] == "_bascule");
    const auto fx = parse_patterns("fence,post,bollard,railing,wall_");
    CHECK(parse_patterns("").empty() && parse_patterns(" , ").empty());
    // tiers (mover wins over fixed; unknown name = prop)
    CHECK(classify("prefab_am_bridge_03_slod", mv, fx) == kMover);
    CHECK(classify("PROP_AM_BARRIER_BRIDGE_01A_R", mv, fx) == kMover);
    CHECK(classify("id_23b_bridge_bascule", mv, fx) == kMover);
    CHECK(classify("lo_spl_road_drawbridgebase", mv, fx) == kMover);
    CHECK(classify("prop_fence_wood_01", mv, fx) == kFixed);
    CHECK(classify("prop_bollard_02a", mv, fx) == kFixed);
    CHECK(classify("barrier_bridge_railing", mv, fx) == kMover);
    CHECK(classify("prop_bench_01a", mv, fx) == kProp);
    CHECK(classify("", mv, fx) == kProp);
    // still: nothing moved, zero velocity
    Delta d = delta(yawed(30), yawed(30), 0.1f);
    CHECK(!moved(d) && near(d.angle_deg, 0, 0.05f) && near(d.lin[0], 0) && near(d.ang[2], 0));
    // 2 deg yaw in 0.1 s: 20 deg/s about +z, yaw change +2; scale does not matter
    d = delta(yawed(10, 0, 2.0f), yawed(12, 0, 2.0f), 0.1f);
    CHECK(moved(d) && near(d.angle_deg, 2.0f, 0.01f) && near(d.dypr[0], 2.0f, 0.01f));
    CHECK(near(d.ang[2], 20.0f / 57.29578f, 1e-3f) && near(d.ang[0], 0) && near(d.ang[1], 0));
    // yaw wraps across +-180
    d = delta(yawed(179), yawed(-179), 0.1f);
    CHECK(near(d.dypr[0], 2.0f, 0.01f));
    // deck lifting 1 deg: pitch +1, rotation about +x (right)
    d = delta(pitched(0), pitched(1), 0.1f);
    CHECK(moved(d) && near(d.dypr[1], 1.0f, 0.01f) && d.ang[0] > 0.17f && near(d.ang[2], 0));
    // translation 5 mm: not "moved"; 5 cm in 0.1 s: 0.5 m/s
    CHECK(!moved(delta(yawed(0, 0), yawed(0, 0.005f), 0.1f)));
    d = delta(yawed(0, 0), yawed(0, 0.05f), 0.1f);
    CHECK(moved(d) && near(d.lin[0], 0.5f));
    // clamps and the read gap: > 1 s -> no velocity
    d = delta(yawed(0, 0), yawed(0, 10.0f), 0.1f);
    CHECK(near(d.lin[0], 20.0f));
    d = delta(yawed(0), yawed(90), 0.1f);
    CHECK(near(d.ang[2], 3.0f));
    d = delta(yawed(0, 0), yawed(5, 1.0f), 1.5f);
    CHECK(moved(d) && near(d.lin[0], 0) && near(d.ang[2], 0));
    CHECK(near(delta(yawed(0), yawed(5), 0.0f).ang[2], 0));
    // cadence: fast while it moved within idle_ms, else slow
    CHECK(next_read(10000, 9000, 100, 3000, 500) == 10100);
    CHECK(next_read(10000, 6000, 100, 3000, 500) == 10500);
    CHECK(next_read(10000, 0, 100, 3000, 500) == 10500);
    std::printf(g_fail ? "mover_core_test: %d FAILED\n" : "mover_core_test: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
