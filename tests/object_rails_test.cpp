// 2026-12-09 rail-editor: standalone checks of object_rails_core.hpp (JSON round trip, model -> world transforms,
// collision primitives, review.json append). No VISE, no game. Build: cmake -DVISE_SKATE_TESTS=ON, target
// object_rails_test; run with no argument (self tests) or with an object_rails.json path (prints its world rails as
// "rail <src> x y z ..." lines, compared against the Python side by code/tools/skate-rail-editor/test_roundtrip.py).
#include "../src/object_rails_core.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

using namespace orails;

static int g_fail = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);     \
            ++g_fail;                                                    \
        }                                                                \
    } while (0)

static bool near(float a, float b, float e = 1e-4f) { return std::fabs(a - b) <= e; }
static bool near3(const V3& a, float x, float y, float z, float e = 1e-4f) {
    return near(a[0], x, e) && near(a[1], y, e) && near(a[2], z, e);
}

static void outward(const std::vector<float>& t, const V3& inside, int& bad) {
    for (size_t i = 0; i + 8 < t.size(); i += 9) {
        const float e1[3] = {t[i + 3] - t[i], t[i + 4] - t[i + 1], t[i + 5] - t[i + 2]};
        const float e2[3] = {t[i + 6] - t[i], t[i + 7] - t[i + 1], t[i + 8] - t[i + 2]};
        const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        const float m[3] = {(t[i] + t[i + 3] + t[i + 6]) / 3 - inside[0], (t[i + 1] + t[i + 4] + t[i + 7]) / 3 - inside[1],
                            (t[i + 2] + t[i + 5] + t[i + 8]) / 3 - inside[2]};
        if (n[0] * m[0] + n[1] * m[1] + n[2] * m[2] <= 0) ++bad;
    }
}

static const char* kDoc = R"({"format": 1,
 "models": {
  "0x30BB5632014C0100": {"name": "prop_am_escalator_10m_a", "replace_auto": true,
    "rails": [{"name": "hand L", "kind": "rail", "width": 0.06, "points": [[0, 0, 1], [0, 10, 5]]},
              {"name": "lip", "kind": "lip", "side": "left", "points": [[1, 0, 0.5], [1, 2, 0.5], [2, 3, 0.5]]},
              {"name": "bad", "points": [[0, 0, 0]]}],
    "collision": [{"type": "box", "center": [0, 0, 0.5], "half": [1, 2, 0.5]},
                  {"type": "wedge", "center": [0, 5, 0.25], "half": [1, 1, 0.25], "quat": [0, 0, 0.7071068, 0.7071068]},
                  {"type": "quad", "points": [[0, 0, 0], [0, 1, 0], [1, 1, 0], [1, 0, 0]]},
                  {"type": "sphere"}]},
  "0x1": {"rails": [], "static": false}
 },
 "world": [{"name": "map lip", "kind": "lip", "side": "right", "points": [[-1000, 100, 3], [-998, 100, 3]]}],
 "world_collision": [{"type": "box", "center": [-1000, 100, 1], "half": [0.5, 0.5, 0.5]}],
 "placed": [{"model": "0x30BB5632014C0100", "pos": [10, 20, 30], "quat": [0, 0, 0.7071068, 0.7071068], "scale": [1, 1, 2]},
            {"model": "0x99", "pos": [0, 0, 0], "quat": [0, 0, 0, 1]}]
})";

static void self_tests() {
    Doc d;
    std::string err;
    CHECK(parse_doc(kDoc, d, err));
    CHECK(d.models.size() == 2);
    const ModelDef& m = d.models.at(0x30BB5632014C0100ull);
    CHECK(m.replace_auto && m.is_static);
    CHECK(!d.models.at(1).is_static);
    CHECK(m.rails.size() == 2 && d.bad_rails == 1);
    CHECK(m.rails[0].profile == 0 && m.rails[0].open_side == 3 && near(m.rails[0].width, 0.06f));
    CHECK(m.rails[1].profile == 1 && m.rails[1].open_side == 1 && m.rails[1].pts.size() == 3);
    CHECK(m.prims.size() == 3 && d.bad_prims == 1);
    CHECK(d.world.size() == 1 && d.world[0].open_side == 2);
    CHECK(d.world_prims.size() == 1);
    CHECK(d.placed.size() == 1 && d.bad_placed == 1);  // 0x99 has no model entry

    // placement: yaw +90 deg (model +x -> world +y), z scale 2
    const Pose p = pose_of(d.placed[0]);
    CHECK(near3(to_world(p, {1, 0, 0}), 10, 21, 30));
    CHECK(near3(to_world(p, {0, 1, 0}), 9, 20, 30));
    CHECK(near3(to_world(p, {0, 0, 1}), 10, 20, 32));
    CHECK(near3(to_world(p, m.rails[0].pts[1]), 0, 20, 40));  // (0,10,5) -> (-10, 0, 10) + pos

    // entity pose from axes (as read from GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS)
    Pose e;
    e.o[0] = 5, e.o[1] = 6, e.o[2] = 7;
    const float ax[3][3] = {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}};  // yaw -90 deg
    std::memcpy(e.ax, ax, sizeof(ax));
    CHECK(near3(to_world(e, {2, 3, 4}), 8, 4, 11));

    // prims: counts and outward winding
    std::vector<float> t;
    prim_tris(m.prims[0], t);
    CHECK(t.size() == 12 * 9);
    int bad = 0;
    outward(t, {0, 0, 0.5f}, bad);
    CHECK(bad == 0);
    t.clear();
    prim_tris(m.prims[1], t);
    CHECK(t.size() == 8 * 9);
    {  // inside point of the rotated wedge: local (0, +hy/3, -hz/3) -> rotated yaw 90: (-hy/3, 0)
        int b2 = 0;
        outward(t, {-1.0f / 3.0f, 5.0f, 0.25f - 0.25f / 3.0f}, b2);
        CHECK(b2 == 0);
        float zmax = -1e9f;
        for (size_t i = 2; i < t.size(); i += 3) zmax = std::max(zmax, t[i]);
        CHECK(near(zmax, 0.5f));
    }
    t.clear();
    prim_tris(m.prims[2], t);
    CHECK(t.size() == 2 * 9);
    for (size_t i = 0; i + 8 < t.size(); i += 9) {  // up-facing
        const float e1[2] = {t[i + 3] - t[i], t[i + 4] - t[i + 1]}, e2[2] = {t[i + 6] - t[i], t[i + 7] - t[i + 1]};
        CHECK(e1[0] * e2[1] - e1[1] * e2[0] > 0);
    }

    // review.json append: fresh, second entry, garbage
    mini_json::Value e1 = jobj();
    jset(e1, "id", jstr("m1"));
    const float hit[3] = {1.5f, -2.25f, 3.0f};
    jset(e1, "hit", jvec(hit, 3));
    jset(e1, "what", jstr("entity \"quoted\" \\ slash"));
    bool reset = true;
    size_t n = 0;
    std::string a = review_append("", e1, reset, n);
    CHECK(!reset && n == 1);
    mini_json::Value e2 = jobj();
    jset(e2, "id", jstr("m2"));
    std::string b = review_append(a, e2, reset, n);
    CHECK(!reset && n == 2);
    mini_json::Value root;
    CHECK(mini_json::Parser(b).parse(root, err));
    const mini_json::Value* l = root.get("entries");
    CHECK(l && l->arr.size() == 2 && l->arr[0].str_or("what", "") == "entity \"quoted\" \\ slash");
    CHECK(l && near(static_cast<float>(l->arr[0].get("hit")->arr[1].num), -2.25f));
    std::string c = review_append("{not json", e2, reset, n);
    CHECK(reset && n == 1);
    // keys the editor adds survive an append
    std::string withkeys = R"({"format": 1, "note": "x", "entries": [{"id": "m1", "status": "done"}]})";
    std::string d2 = review_append(withkeys, e2, reset, n);
    mini_json::Value r2;
    CHECK(mini_json::Parser(d2).parse(r2, err) && r2.str_or("note", "") == "x" && n == 2);
    CHECK(r2.get("entries")->arr[0].str_or("status", "") == "done");
}

static int dump_file(const char* path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    Doc d;
    std::string err;
    if (!parse_doc(ss.str(), d, err)) {
        std::printf("parse error %s\n", err.c_str());
        return 2;
    }
    std::printf("models %zu world %zu world_prims %zu placed %zu bad %u %u %u\n", d.models.size(), d.world.size(),
                d.world_prims.size(), d.placed.size(), d.bad_rails, d.bad_prims, d.bad_placed);
    for (const RailDef& r : d.world) {
        std::printf("rail world/%s %u %u %.4f", r.name.c_str(), r.profile, r.open_side, r.width);
        for (const V3& p : r.pts) std::printf(" %.4f %.4f %.4f", p[0], p[1], p[2]);
        std::printf("\n");
    }
    for (const Placement& pl : d.placed) {
        const ModelDef& m = d.models.at(pl.model);
        const Pose p = pose_of(pl);
        for (const RailDef& r : m.rails) {
            std::printf("rail %s@%.2f,%.2f/%s %u %u %.4f", m.name.c_str(), pl.pos[0], pl.pos[1], r.name.c_str(), r.profile,
                        r.open_side, r.width);
            for (const V3& q : r.pts) {
                const V3 w = to_world(p, q);
                std::printf(" %.4f %.4f %.4f", w[0], w[1], w[2]);
            }
            std::printf("\n");
        }
        std::vector<float> t;
        for (const PrimDef& pr : m.prims) prim_tris(pr, t);
        std::printf("prims %s@%.2f,%.2f %zu triangles\n", m.name.c_str(), pl.pos[0], pl.pos[1], t.size() / 9);
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1) return dump_file(argv[1]);
    self_tests();
    std::printf("%s (%d failed checks)\n", g_fail ? "FAILED" : "all object_rails core checks passed", g_fail);
    return g_fail ? 1 : 0;
}
