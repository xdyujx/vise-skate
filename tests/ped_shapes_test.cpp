// 2026-12-09 dynbounds: standalone checks of ped_shapes_core.hpp (ped body parts for sv_set_ped_parts). No VISE, no
// game. Build: cmake -DVISE_SKATE_TESTS=ON, target ped_shapes_test; run with no argument.
// Bone positions: the model-space object translations of two live player poses dumped by the plugin's skeleton
// reader on 2026-12-08 (bin\plugins\skate\skeleton_6B13B6B43F959856.json: standing; skeleton_FBF1DAE41545B75D.json:
// crouched), placed at an arbitrary world origin.
#include "../src/ped_shapes_core.hpp"

#include <cstdio>
#include <vector>

using namespace pedshape;

static int g_fail = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                                \
        }                                                            \
    } while (0)

static const V kStanding[kBones] = {
    {0.0060f, 0.0499f, 0.3804f}, {-0.0052f, -0.0194f, 0.2557f}, {-0.0176f, -0.0413f, -0.0062f},
    {-0.0951f, -0.0090f, -0.2612f}, {-0.1277f, 0.0989f, -0.6635f}, {-0.1571f, 0.0412f, -1.0731f},
    {-0.1578f, 0.1582f, -1.1226f}, {0.0768f, -0.0714f, -0.2512f}, {0.1278f, -0.0725f, -0.6659f},
    {0.1034f, -0.1629f, -1.0698f}, {0.1703f, -0.0670f, -1.1191f}, {-0.1572f, 0.0213f, 0.2176f},
    {-0.2280f, -0.0016f, -0.0439f}, {-0.2640f, 0.0964f, -0.2856f}, {0.1426f, -0.0628f, 0.2178f},
    {0.1844f, -0.1347f, -0.0410f}, {0.2347f, -0.0962f, -0.2966f}};
static const V kCrouched[kBones] = {
    {0.0736f, -0.3619f, 0.4744f}, {0.0254f, -0.3671f, 0.3500f}, {-0.0614f, -0.3340f, 0.0851f},
    {-0.0667f, -0.1970f, -0.1811f}, {0.1720f, 0.0139f, -0.4936f}, {-0.0635f, 0.0419f, -0.8459f},
    {0.0508f, 0.1377f, -0.8981f}, {-0.0157f, -0.3728f, -0.2136f}, {0.2088f, -0.2987f, -0.5921f},
    {-0.0620f, -0.3585f, -0.9137f}, {0.0740f, -0.3266f, -0.9864f}, {-0.0317f, -0.1833f, 0.2617f},
    {-0.0456f, -0.0341f, 0.0025f}, {0.0751f, 0.0575f, -0.2073f}, {-0.0100f, -0.5308f, 0.2263f},
    {-0.0188f, -0.5678f, -0.0707f}, {0.0167f, -0.6003f, -0.3250f}};

static float top_of(const SvPedPart& p) {  // highest point of the part (world z)
    const float ax[3][3] = {{p.right.x, p.right.y, p.right.z}, {p.forward.x, p.forward.y, p.forward.z}, {p.up.x, p.up.y, p.up.z}};
    if (p.kind == kKindCapsule) return p.centre.z + std::fabs(ax[1][2]) * p.half_extents.y + p.radius;
    return p.centre.z + std::fabs(ax[0][2]) * p.half_extents.x + std::fabs(ax[1][2]) * p.half_extents.y +
           std::fabs(ax[2][2]) * p.half_extents.z;
}
static float bottom_of(const SvPedPart& p) {
    const float c = p.centre.z, t = top_of(p);
    return c - (t - c);
}

static void check_pose(const V (&pose)[kBones], const char* what, float min_top, float max_top) {
    const V org{1000.0f, -2000.0f, 30.0f};
    V b[kBones];
    for (int i = 0; i < kBones; ++i) b[i] = pose[i] + org;
    std::vector<SvPedPart> parts;
    Tuning tu;
    const int r = body(b, org, (1u << 28) | 7u, V{1.0f, 0.0f, 0.0f}, tu, parts);
    CHECK(r == kOk);
    CHECK(parts.size() == static_cast<size_t>(kBodyParts));
    float mass = 0, top = -1e9f, bottom = 1e9f;
    int caps = 0, boxes = 0;
    for (const SvPedPart& p : parts) {
        CHECK(valid(p));
        mass += p.mass_kg;
        top = std::max(top, top_of(p));
        bottom = std::min(bottom, bottom_of(p));
        (p.kind == kKindCapsule ? caps : boxes) += 1;
        // right-handed frame: right x forward = up
        const V rr{p.right.x, p.right.y, p.right.z}, ff{p.forward.x, p.forward.y, p.forward.z}, uu{p.up.x, p.up.y, p.up.z};
        CHECK(len(cross(rr, ff) - uu) < 1e-3f);
        CHECK(std::fabs(dot(rr, ff)) < 1e-3f && std::fabs(dot(rr, uu)) < 1e-3f && std::fabs(dot(ff, uu)) < 1e-3f);
        CHECK(p.tag == ((1u << 28) | 7u));
        CHECK(p.linear_velocity.x == 1.0f);
    }
    CHECK(std::fabs(mass - tu.total_mass) < 0.01f);
    CHECK(caps == 12 && boxes == 2);
    std::printf("%s: %zu parts (%d capsules, %d boxes), %.1f kg, z %.2f .. %.2f m above the origin (height %.2f m)\n", what,
                parts.size(), caps, boxes, mass, bottom - org.z, top - org.z, top - bottom);
    CHECK(top - org.z > min_top && top - org.z < max_top);
    CHECK(bottom - org.z < -0.8f);  // feet near the floor (origin ~1.1 m above it when standing)
    int lines = 0;
    for (const SvPedPart& p : parts) wire(p, [&](const float*, const float*) { ++lines; });
    std::printf("%s: %d wireframe lines\n", what, lines);
    CHECK(lines == 12 * (2 * (8 + 4) + 4) + 2 * 12);  // capsule: 2 rings of 8 + 2 x 4 cap lines + 4 sides
}

int main() {
    check_pose(kStanding, "standing (6B13B6B43F959856)", 0.5f, 0.75f);
    check_pose(kCrouched, "crouched (FBF1DAE41545B75D)", 0.55f, 0.85f);
    {  // refusals: NaN bone, a bone far from the entity, a stretched limb
        V b[kBones];
        std::vector<SvPedPart> parts;
        for (int i = 0; i < kBones; ++i) b[i] = kStanding[i];
        b[kLHand].x = NAN;
        CHECK(body(b, V{}, 1u << 28, V{}, Tuning{}, parts) == kNotFinite);
        b[kLHand] = kStanding[kLHand] + V{0, 0, -5};
        CHECK(body(b, V{}, 1u << 28, V{}, Tuning{}, parts) == kFarFromEntity);
        b[kLHand] = kStanding[kLForearm] + V{0, 0, -0.9f};
        CHECK(body(b, V{}, 1u << 28, V{}, Tuning{}, parts) == kBadLimb);
        for (int i = 0; i < kBones; ++i) b[i] = V{};  // every bone at the origin (missing bones read as the root)
        CHECK(body(b, V{}, 1u << 28, V{}, Tuning{}, parts) == kBadLimb);
        CHECK(parts.empty());
    }
    {  // column
        std::vector<SvPedPart> parts;
        Tuning tu;
        CHECK(column(V{5, 6, 0}, 10.0f, 11.8f, 1u << 28, V{}, tu, parts));
        CHECK(parts.size() == 1 && valid(parts[0]));
        CHECK(std::fabs(bottom_of(parts[0]) - 10.0f) < 1e-3f && std::fabs(top_of(parts[0]) - 11.8f) < 1e-3f);
        CHECK(std::fabs(parts[0].forward.z - 1.0f) < 1e-5f);
        CHECK(!column(V{NAN, 0, 0}, 0, 1, 1u << 28, V{}, tu, parts));
    }
    std::printf(g_fail ? "%d FAILED\n" : "all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
