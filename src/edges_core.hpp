// vise-skate: second, targeted pass for skatable edges: the pure part (no natives, no Windows), shared by the plugin
// (world_edges.cpp) and the offline harness (tools/automesh/edges_harness.cpp). 2026-12-09 automesh.
// Design and validation: code/brain/world/skate/notes/2026-12-09-automesh-pass2.md (PORT.md section 43).
//
// 1. Candidates (find_candidates): over the fine lattice (world_fine, 0.5 m), a lattice point P is an edge point in
//    drop direction d (8 lattice directions) when P sits on a top (the sample inward, P - d, is not higher), the next
//    sample P + d is at least cand_drop lower, the ground beyond settles (P + 2d not much lower than P + d: not a slope)
//    and the height over that ground is in [cand_drop, h_max + 0.4]. Cells the fine grid already terraces (two flat
//    levels: a vertical riser with a lip) are skipped. Edge points of one direction that touch (8-neighbourhood, not
//    across) form chains; chains at least min_chain long, at most 2 lattice units deep across, near the skater or ahead
//    of him, are candidates (split at max_chain).
// 2. Refine (Transect): per candidate, transects across the chain every `along` m; each transect takes coarse samples
//    every `across` m from span_in behind the expected edge to span_out beyond it (vertical ground probes started
//    probe_up above the expected top), finds the top (highest sample in the inner part), the outer edge (first sample
//    below top - lip_drop after the top run) and the inner edge (the same inward, if any), then bisects each edge
//    (`bisect` probes: 0.1 m / 2^3 = 1.25 cm). Checks: height over the ground beyond in [h_min, h_max], drop sharp
//    (below top - lip_drop within `sharp` of the flat top's end), nothing rising again within 0.12 m beyond the edge.
// 3. Features (assemble / merge): runs of consecutive valid transects with continuous top height and edge offset,
//    at least min_len long, become a ridge (inner and outer edge, width <= strip_max: a strip over the whole top, both
//    long edges open) or a ledge (outer edge only: a strip_w wide strip on the top, open on the drop side). The line is
//    simplified (Douglas-Peucker, `simplify`). Duplicates (the other side's chain of the same ridge, re-refined pieces)
//    are dropped, end-to-end pieces joined.
#pragma once

#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

namespace edges_core {

struct P3 {
    float x, y, z;
};

struct Params {
    // candidates (lattice)
    float h_min = 0.20f, h_max = 1.30f;  // feature height above the ground beyond the edge
    float cand_drop = 0.15f;             // lattice drop over one step at the edge
    float top_flat = 0.08f;              // P is on a top: z(P - d) <= z(P) + top_flat
    float low_flat = 0.12f;              // the ground beyond settles: z(P + d) - z(P + 2d) <= low_flat
    int min_chain = 3, max_chain = 16;   // lattice points per candidate
    bool skip_terraces = true;           // fine already builds a riser (lip) in two-flat-level cells
    float terr_flat = 0.05f, terr_curb = 0.06f, terr_max = 3.0f;
    bool ledges = true;                  // false: ridges only (a drop on the inner side too, within 1.5 m)
    float near_r = 8.0f, ahead_r = 14.0f, ahead_cos = 0.5f;
    // refine (transects)
    float along = 0.30f, across = 0.10f, span_in = 0.70f, span_out = 0.60f, probe_up = 0.80f;
    int bisect = 3;
    float top_tol = 0.035f, lip_drop = 0.076f, sharp = 0.06f, closed_band = 0.12f;
    float face_dx = 0.06f, face_dz = 0.20f;  // steep face: face_dx past the edge at least min(face_dz, 0.7 H) down
    float ext_max = 4.0f;                    // CandRun: extend past each end of a candidate up to this far
    float ground_win = 0.35f;                // the feature's ground: lowest sample within this past the first drop
    float min_valid = 0.6f;              // share of coarse samples that must succeed
    // features
    float strip_max = 0.60f, strip_w = 0.30f, min_len = 0.60f;
    float cont_dz = 0.05f, cont_lat = 0.08f, max_slope = 0.5f;
    float simplify = 0.02f;
    float dup_m = 0.10f, dup_dz = 0.05f, dup_deg = 15.0f;
    float join_gap = 0.70f;
};

// The fine lattice: (2R + 1)^2 samples, world point (cix + i, ciy + j) * step for offsets i, j in [-R, R]; z NaN =
// unknown. Row (j + R), column (i + R).
struct Lattice {
    int cix = 0, ciy = 0, R = 0;
    float step = 0.5f;
    std::vector<float> z;
    float at(int i, int j) const {
        if (i < -R || i > R || j < -R || j > R) return NAN;
        return z[static_cast<size_t>(j + R) * static_cast<size_t>(2 * R + 1) + static_cast<size_t>(i + R)];
    }
};

// World lattice key of a candidate point (ix, iy world lattice indices, d = drop direction 0..7).
inline uint64_t point_key(int ix, int iy, int d) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(ix) & 0x0FFFFFFFu) << 32) |
           (static_cast<uint64_t>(static_cast<uint32_t>(iy) & 0x0FFFFFFFu) << 3) | static_cast<uint64_t>(d & 7);
}

struct Candidate {
    std::vector<P3> pts;          // high-side lattice points (world)
    std::vector<uint64_t> keys;   // point_key of each
    int dir = 0;                  // drop direction index
    float nx = 1, ny = 0;         // unit drop direction (perpendicular to u)
    float ux = 0, uy = 1;         // unit along direction
    float ox = 0, oy = 0;         // transect origin line passes through (ox, oy) + n * off
    float off = 0;                // offset of the expected edge from the high points along n
    float a_s = 0, b_s = 0;       // along range of the points from (ox, oy)
    float ext = 0.25f;            // transects reach this far past the end points (half a lattice step)
    float top_est = 0, ground_est = 0;
    float dist = 0, prio = 0;     // nearest point's distance from the skater; sort key (smaller first)
};

struct CandStats {
    uint32_t points = 0;          // edge points flagged
    uint32_t terrace_skips = 0, skipped = 0, chains = 0, short_chains = 0, wide_chains = 0, far = 0, ridge_only = 0;
};

// skip(x, y, key): true = do not use this lattice point (refined already, baked cell, ...).
std::vector<Candidate> find_candidates(const Lattice& L, const Params& p, float px, float py, bool heading, float hx,
                                       float hy, const std::function<bool(float, float, uint64_t)>& skip,
                                       CandStats* st = nullptr);

// One transect across a candidate's edge: a probe state machine.
struct TResult {
    enum Why : uint8_t { ok = 0, fail, no_top, no_drop, height, soft, closed };
    Why why = fail;
    float top = NAN;
    float s_out = NAN, s_in = NAN;      // edge offsets along n from the origin (NaN: none)
    float ground_out = NAN, ground_in = NAN;
    uint16_t probes = 0;
    bool valid() const { return why == ok; }
};

class Transect {
public:
    void begin(float ox, float oy, float nx, float ny, float zstart, const Params& p);
    // The next probe: (x, y) and the start height z. False when the transect is finished.
    bool next(float& x, float& y, float& z);
    // The probe's result (ok false = no ground found).
    void feed(bool ok, float z);
    const TResult& result() const { return res_; }
    bool done() const { return phase_ == 5; }
    float ox() const { return ox_; }
    float oy() const { return oy_; }

private:
    void analyse();
    void bisect_step(float z);
    void face_out(float z);
    void face_in(float z);
    bool face_ok(float z, float ground) const;
    void finish(TResult::Why why);
    Params p_{};
    float ox_ = 0, oy_ = 0, nx_ = 1, ny_ = 0, zs_ = 0;
    int n_ = 0, k_ = 0;
    std::vector<float> s_, z_;
    int phase_ = 0;  // 0 coarse, 1 bisect out, 2 face out, 3 bisect in, 4 face in, 5 done
    int bis_left_ = 0;
    float lo_ = 0, hi_ = 0, cur_ = 0;  // bisection bracket (lo = top side)
    float in_lo_ = NAN, in_hi_ = NAN, edge_in_ = NAN;  // inner edge bracket / result
    float first_below_out_ = NAN, first_below_in_ = NAN;
    TResult res_{};
};

// Transect origins of a candidate (along from a_s to b_s).
struct TransectPlan {
    float ox, oy;  // origin (on the expected edge line)
    float t;       // along position
};
std::vector<TransectPlan> plan_transects(const Candidate& c, const Params& p);

struct Feature {
    std::vector<P3> line;   // strip top centre line (>= 2 points)
    float w = 0.3f;         // strip width
    uint8_t open = 3;       // bit 0: the left side (of the line direction) drops, bit 1: the right side
    uint8_t type = 0;       // 0 ridge (both edges measured), 1 ledge (outer edge only)
    float h = 0;            // mean height over the ground beyond the outer edge
    float ground = 0;
    uint16_t transects = 0;
    float len = 0;          // plan length
};

// Runs of valid transects -> features. `plan` and `res` are in along order (same size).
std::vector<Feature> assemble(const Candidate& c, const std::vector<TransectPlan>& plan,
                              const std::vector<TResult>& res, const Params& p);

// A candidate's whole refine as one probe state machine: the planned transects, then extensions past the far end and
// the near end, one `along` step at a time, while the edge continues (at most ext_max m each way). Probe starts:
// the local lattice top + probe_up (planned), the neighbour transect's top + probe_up (extensions).
class CandRun {
public:
    void begin(const Candidate& c, const Params& p);
    bool next(float& x, float& y, float& z);
    void feed(bool ok, float z);
    bool done() const { return stage_ >= 3; }
    std::vector<Feature> features() const;  // assemble() over the transects in along order
    const Candidate& cand() const { return c_; }
    uint32_t transects() const { return static_cast<uint32_t>(res_.size()); }
    uint32_t valid() const;
    uint32_t probes() const { return probes_; }
    uint32_t extended() const { return ext_n_; }
    bool covered(float& t0, float& t1) const;  // along range of the valid transects
    uint32_t why_count(TResult::Why w) const;

private:
    bool start_next();
    float zstart_at(float t) const;
    Candidate c_;
    Params p_{};
    std::vector<TransectPlan> plan_;
    std::vector<TResult> res_;
    std::vector<float> zs_;
    size_t idx_ = 0;
    int stage_ = 0;  // 0 planned, 1 extend past the far end, 2 past the near end, 3 done
    int ext_left_ = 0;
    size_t last_ = 0;  // index of the transect an extension continues from
    Transect tr_;
    bool active_ = false;
    uint32_t probes_ = 0, ext_n_ = 0;
};

// World lattice keys (drop directions d - 1 .. d + 1) of the lattice points along a refined candidate's edge over the
// along range [t0, t1] (within 0.6 m across): the plugin's "refined" cache, so the same edge is not refined again.
std::vector<uint64_t> covered_keys(const Candidate& c, float t0, float t1, float step);

// Drops duplicates (keeps the one with more transects) and joins end-to-end pieces. Returns the number dropped.
uint32_t merge(std::vector<Feature>& f, const Params& p);

// The lip lines of a feature (the open long edges), for dedupe / comparisons.
void lips(const Feature& f, std::vector<std::vector<P3>>& out);

// Plan distance from (x, y) to a polyline; z = its height there, (ux, uy) = that segment's direction.
float line_dist(const std::vector<P3>& l, float x, float y, float& z, float* ux = nullptr, float* uy = nullptr);
float plan_len(const std::vector<P3>& l);

}  // namespace edges_core
