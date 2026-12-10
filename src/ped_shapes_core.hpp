// vise-skate: ped body shapes for the runtime's ped-part path (2026-12-09 dynbounds; PORT.md section 47,
// code/brain/world/skate/notes/2026-12-09-dynamic-bounds.md). Pure geometry: no VISE, no natives, no Windows (the
// standalone test tests/ped_shapes_test.cpp builds it alone).
//
// Why parts and not a template: peds animate, and the runtime's dynamic-body templates (dynamic.rs Templates) are one
// fixed triangle set per model low32, moved only by the entity's axes. The runtime has a second path made for peds:
// sv_set_ped_parts (SK8V lib.rs / ped_bodies.rs; exported by the installed SkateVRuntime.dll): per tick, a list of
// posed capsules (kind 1, along the part's local Y = `forward`) and rounded boxes (kind 3), GTA world space, with
// masses. The runtime turns each ped (by tag) into one rigid contact proxy whose volumes are those parts (SK8V's GTA V
// host sent the ped's ragdoll compound read from memory; GTA VI's ragdoll bound is not mapped, so the parts here are
// built from live bone positions instead).
//
// Two shapes:
// - body: 14 parts from 17 bones (GET_PED_BONE_COORDS by bone key id16, the keys verified on the player models
//   6B13B6B43F959856 / FBF1DAE41545B75D, skeleton dumps 2026-12-08): head, neck, upper and lower trunk (rounded boxes
//   as wide as the shoulders / hips), upper arms, forearms + hands, thighs, shins, feet (capsules).
// - column: one vertical capsule from the feet to the top of the model's box (GET_MODEL_DIMENSIONS z), radius
//   dyn_ped_radius: farther peds, peds whose bones are unknown or implausible.
// Radii / masses are typical adult values [guess], not read from the game.
#pragma once

#include <skatev_runtime.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace pedshape {

enum Bone : int {
    kHead = 0, kNeck, kSpine3,
    kLThigh, kLCalf, kLFoot, kLToe,
    kRThigh, kRCalf, kRFoot, kRToe,
    kLUpperArm, kLForearm, kLHand,
    kRUpperArm, kRForearm, kRHand,
    kBones
};
// GET_PED_BONE_COORDS / GET_PED_BONE_INDEX keys (bone record +0x4A id16), same in both dumped player skeletons
// [us 2026-12-08 skeleton dumps]; NPC skeletons: checked per model at run time (GET_PED_BONE_INDEX >= 0).
constexpr int32_t kBoneKey[kBones] = {
    21030 /*SKEL_Head*/,      14283 /*SKEL_Neck0*/,     14413 /*SKEL_Spine3*/,
    65478 /*SKEL_L_Thigh*/,   55120 /*SKEL_L_Calf*/,    45454 /*SKEL_L_Foot*/,    53081 /*SKEL_L_Toe0*/,
    6884 /*SKEL_R_Thigh*/,    43312 /*SKEL_R_Calf*/,    33646 /*SKEL_R_Foot*/,    41273 /*SKEL_R_Toe0*/,
    37873 /*SKEL_L_UpperArm*/, 53675 /*SKEL_L_Forearm*/, 34606 /*SKEL_L_Hand*/,
    46065 /*SKEL_R_UpperArm*/, 54187 /*SKEL_R_Forearm*/, 22798 /*SKEL_R_Hand*/,
};
constexpr const char* kBoneName[kBones] = {
    "SKEL_Head", "SKEL_Neck0", "SKEL_Spine3", "SKEL_L_Thigh", "SKEL_L_Calf", "SKEL_L_Foot", "SKEL_L_Toe0",
    "SKEL_R_Thigh", "SKEL_R_Calf", "SKEL_R_Foot", "SKEL_R_Toe0", "SKEL_L_UpperArm", "SKEL_L_Forearm", "SKEL_L_Hand",
    "SKEL_R_UpperArm", "SKEL_R_Forearm", "SKEL_R_Hand"};

constexpr uint32_t kKindCapsule = 1, kKindBox = 3;  // ped_bodies.rs KIND_CAPSULE / KIND_BOX
constexpr int kBodyParts = 14;

struct V {
    float x = 0, y = 0, z = 0;
};
inline V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V operator*(V a, float k) { return {a.x * k, a.y * k, a.z * k}; }
inline float dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V cross(V a, V b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float len(V a) { return std::sqrt(dot(a, a)); }
inline bool finite(V a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }
inline V unit(V a) {
    const float l = len(a);
    return l > 1e-6f ? a * (1.0f / l) : V{0, 0, 1};
}
inline SvVec3 sv(V a) { return {a.x, a.y, a.z}; }

struct Tuning {
    float scale = 1.0f;        // dyn_ped_part_scale: every radius / half width times this
    float column_radius = 0.25f;  // dyn_ped_radius
    float total_mass = 75.0f;  // kg, split over the parts by kMassShare
};

// Right-handed unit frame whose `forward` (local Y) is `f`: right x forward = up.
inline void frame_along(V f, V& right, V& up) {
    const V ref = std::fabs(f.z) < 0.95f ? V{0, 0, 1} : V{1, 0, 0};
    right = unit(cross(f, ref));
    up = cross(right, f);
}

inline SvPedPart blank(uint32_t tag, uint32_t component, V vel) {
    SvPedPart p{};
    p.size = sizeof(SvPedPart);
    p.tag = tag;
    p.component = component;
    p.linear_velocity = sv(vel);
    p.angular_velocity = {0, 0, 0};
    return p;
}

// Capsule from a to b (segment end centres), radius r.
inline SvPedPart capsule(uint32_t tag, uint32_t component, V a, V b, float r, float mass, V vel) {
    SvPedPart p = blank(tag, component, vel);
    p.kind = kKindCapsule;
    const V d = b - a;
    const V f = len(d) > 1e-4f ? unit(d) : V{0, 0, 1};
    V right, up;
    frame_along(f, right, up);
    p.right = sv(right), p.forward = sv(f), p.up = sv(up);
    p.centre = sv((a + b) * 0.5f);
    p.half_extents = {r, len(d) * 0.5f, r};
    p.radius = r;
    p.mass_kg = mass;
    return p;
}

// Rounded box from a to b along `forward`, `width_dir` (made orthogonal) as `right`; outer half extents
// (half_w, |b-a|/2 + margin, half_d), edge radius `margin`.
inline SvPedPart box(uint32_t tag, uint32_t component, V a, V b, V width_dir, float half_w, float half_d,
                     float margin, float mass, V vel) {
    SvPedPart p = blank(tag, component, vel);
    p.kind = kKindBox;
    const V d = b - a;
    const V f = len(d) > 1e-4f ? unit(d) : V{0, 0, 1};
    V w = width_dir - f * dot(width_dir, f);
    V right, up;
    if (len(w) > 1e-3f) {
        right = unit(w);
        up = cross(right, f);
    } else {
        frame_along(f, right, up);
    }
    p.right = sv(right), p.forward = sv(f), p.up = sv(up);
    p.centre = sv((a + b) * 0.5f);
    p.half_extents = {half_w, len(d) * 0.5f + margin, half_d};
    p.radius = margin;
    p.mass_kg = mass;
    return p;
}

// Mass share of each body part (head, neck, upper trunk, lower trunk, 2 upper arms, 2 forearms, 2 thighs, 2 shins,
// 2 feet) [guess: adult segment tables, rounded]; sums to 1.
constexpr float kMassShare[kBodyParts] = {0.060f, 0.013f, 0.260f, 0.222f, 0.028f, 0.028f, 0.023f, 0.023f,
                                          0.111f, 0.111f, 0.046f, 0.046f, 0.0145f, 0.0145f};

// Why a bone set was refused (0 = accepted).
enum Reject : int { kOk = 0, kNotFinite, kFarFromEntity, kBadLimb, kBadTrunk };
inline const char* reject_name(int r) {
    switch (r) {
        case kOk: return "ok";
        case kNotFinite: return "bone not finite";
        case kFarFromEntity: return "bone > 2.5 m from the entity";
        case kBadLimb: return "limb length out of range";
        case kBadTrunk: return "trunk length out of range";
        default: return "?";
    }
}

// The 14 body parts from live bone positions (GTA world). `origin` = GET_ENTITY_COORDS (plausibility only). Appends
// nothing and returns the reason when the bones do not look like a standing / moving human.
inline int body(const V bone[kBones], V origin, uint32_t tag, V vel, const Tuning& tu, std::vector<SvPedPart>& out) {
    for (int i = 0; i < kBones; ++i) {
        if (!finite(bone[i])) return kNotFinite;
        if (len(bone[i] - origin) > 2.5f) return kFarFromEntity;
    }
    auto seg_ok = [&](int a, int b, float lo, float hi) {
        const float l = len(bone[b] - bone[a]);
        return l >= lo && l <= hi;
    };
    // limb chains (metres; generous: children, large peds, scaled models)
    if (!seg_ok(kLUpperArm, kLForearm, 0.12f, 0.6f) || !seg_ok(kRUpperArm, kRForearm, 0.12f, 0.6f) ||
        !seg_ok(kLForearm, kLHand, 0.10f, 0.6f) || !seg_ok(kRForearm, kRHand, 0.10f, 0.6f) ||
        !seg_ok(kLThigh, kLCalf, 0.18f, 0.8f) || !seg_ok(kRThigh, kRCalf, 0.18f, 0.8f) ||
        !seg_ok(kLCalf, kLFoot, 0.18f, 0.8f) || !seg_ok(kRCalf, kRFoot, 0.18f, 0.8f) ||
        !seg_ok(kLFoot, kLToe, 0.03f, 0.35f) || !seg_ok(kRFoot, kRToe, 0.03f, 0.35f))
        return kBadLimb;
    const V hips = (bone[kLThigh] + bone[kRThigh]) * 0.5f;
    const float lower = len(bone[kSpine3] - hips), upper = len(bone[kNeck] - bone[kSpine3]);
    if (lower < 0.08f || lower > 0.8f || upper < 0.08f || upper > 0.8f || len(bone[kHead] - bone[kNeck]) > 0.4f)
        return kBadTrunk;
    const float k = tu.scale;
    auto m = [&](int part) { return tu.total_mass * kMassShare[part]; };
    // head: a capsule from just above SKEL_Head (the skull base) along neck -> head
    const V hd = unit(bone[kHead] - bone[kNeck]);
    out.push_back(capsule(tag, 0, bone[kHead] + hd * 0.03f, bone[kHead] + hd * 0.11f, 0.095f * k, m(0), vel));
    out.push_back(capsule(tag, 1, bone[kNeck], bone[kHead], 0.06f * k, m(1), vel));
    // trunk: rounded boxes, as wide as the shoulders (upper) / hips (lower), 0.12 m half depth
    const V shoulders = bone[kRUpperArm] - bone[kLUpperArm], hip_line = bone[kRThigh] - bone[kLThigh];
    const float sw = std::clamp(len(shoulders) * 0.5f, 0.12f, 0.26f) * k;
    const float hw = std::clamp(len(hip_line) * 0.5f + 0.07f, 0.12f, 0.24f) * k;
    const V up_dir = unit(bone[kNeck] - bone[kSpine3]);
    out.push_back(box(tag, 2, bone[kSpine3], bone[kNeck] + up_dir * 0.02f, shoulders, sw, 0.12f * k, 0.05f * k, m(2), vel));
    const V low_dir = unit(bone[kSpine3] - hips);
    out.push_back(box(tag, 3, hips - low_dir * 0.08f, bone[kSpine3], hip_line, hw, 0.12f * k, 0.05f * k, m(3), vel));
    // arms: upper arm, forearm + hand (the hand bone is the wrist: 0.09 m past it)
    out.push_back(capsule(tag, 4, bone[kLUpperArm], bone[kLForearm], 0.055f * k, m(4), vel));
    out.push_back(capsule(tag, 5, bone[kRUpperArm], bone[kRForearm], 0.055f * k, m(5), vel));
    out.push_back(capsule(tag, 6, bone[kLForearm], bone[kLHand] + unit(bone[kLHand] - bone[kLForearm]) * 0.09f,
                          0.045f * k, m(6), vel));
    out.push_back(capsule(tag, 7, bone[kRForearm], bone[kRHand] + unit(bone[kRHand] - bone[kRForearm]) * 0.09f,
                          0.045f * k, m(7), vel));
    // legs: thigh, shin, foot (ankle -> 4 cm past the toe joint)
    out.push_back(capsule(tag, 8, bone[kLThigh], bone[kLCalf], 0.085f * k, m(8), vel));
    out.push_back(capsule(tag, 9, bone[kRThigh], bone[kRCalf], 0.085f * k, m(9), vel));
    out.push_back(capsule(tag, 10, bone[kLCalf], bone[kLFoot], 0.06f * k, m(10), vel));
    out.push_back(capsule(tag, 11, bone[kRCalf], bone[kRFoot], 0.06f * k, m(11), vel));
    out.push_back(capsule(tag, 12, bone[kLFoot], bone[kLToe] + unit(bone[kLToe] - bone[kLFoot]) * 0.04f, 0.045f * k,
                          m(12), vel));
    out.push_back(capsule(tag, 13, bone[kRFoot], bone[kRToe] + unit(bone[kRToe] - bone[kRFoot]) * 0.04f, 0.045f * k,
                          m(13), vel));
    return kOk;
}

// One vertical capsule from z_lo to z_hi (world) at (x, y); radius tu.column_radius.
inline bool column(V base_xy, float z_lo, float z_hi, uint32_t tag, V vel, const Tuning& tu,
                   std::vector<SvPedPart>& out) {
    const float r = tu.column_radius;
    float h = z_hi - z_lo;
    if (!std::isfinite(h) || !finite(base_xy)) return false;
    h = std::clamp(h, 2.0f * r + 0.05f, 2.6f);
    const V a{base_xy.x, base_xy.y, z_lo + r}, b{base_xy.x, base_xy.y, z_lo + h - r};
    out.push_back(capsule(tag, 0, a, b, r, tu.total_mass, vel));
    return true;
}

// The runtime's ped_bodies.rs PedPart::valid, mirrored (a ped with one invalid part is dropped there).
inline bool valid(const SvPedPart& p) {
    auto fin = [](SvVec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); };
    auto unit_ok = [&](SvVec3 v) { return fin(v) && std::fabs(std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z) - 1.0f) < 0.01f; };
    return p.size == sizeof(SvPedPart) && unit_ok(p.right) && unit_ok(p.forward) && unit_ok(p.up) && fin(p.centre) &&
           fin(p.half_extents) && p.half_extents.x >= 0 && p.half_extents.y >= 0 && p.half_extents.z >= 0 &&
           std::isfinite(p.radius) && p.radius > 0 && std::isfinite(p.mass_kg) && p.mass_kg > 0 &&
           fin(p.linear_velocity) && fin(p.angular_velocity) && (p.kind == kKindCapsule || p.kind == kKindBox);
}

// Wireframe of a part for the collision view / HUD: capsules as two 8-sided rings at the segment ends + 4 side lines
// + a cap cross at each end; boxes as their 12 edges. `line(a, b)` gets world points.
template <class F>
void wire(const SvPedPart& p, F&& line) {
    const V c{p.centre.x, p.centre.y, p.centre.z};
    const V r{p.right.x, p.right.y, p.right.z}, f{p.forward.x, p.forward.y, p.forward.z}, u{p.up.x, p.up.y, p.up.z};
    auto emit = [&](V a, V b) {
        const float A[3] = {a.x, a.y, a.z}, B[3] = {b.x, b.y, b.z};
        line(A, B);
    };
    if (p.kind == kKindBox) {
        V cn[8];
        for (int k = 0; k < 8; ++k)
            cn[k] = c + r * ((k & 1) ? p.half_extents.x : -p.half_extents.x) +
                    f * ((k & 2) ? p.half_extents.y : -p.half_extents.y) + u * ((k & 4) ? p.half_extents.z : -p.half_extents.z);
        static const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        for (const auto& ed : e) emit(cn[ed[0]], cn[ed[1]]);
        return;
    }
    const float rad = p.radius, hs = p.half_extents.y;
    constexpr int kN = 8;
    V ring[2][kN];
    for (int end = 0; end < 2; ++end) {
        const V e = c + f * (end ? hs : -hs);
        for (int i = 0; i < kN; ++i) {
            const float a = 6.2831853f * static_cast<float>(i) / kN;
            ring[end][i] = e + r * (std::cos(a) * rad) + u * (std::sin(a) * rad);
        }
        for (int i = 0; i < kN; ++i) emit(ring[end][i], ring[end][(i + 1) % kN]);
        const V tip = e + f * (end ? rad : -rad);  // cap: two half circles through the tip
        for (int i = 0; i < kN; i += 2) emit(ring[end][i], tip);
    }
    for (int i = 0; i < kN; i += 2) emit(ring[0][i], ring[1][i]);
}

}  // namespace pedshape
