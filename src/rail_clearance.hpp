// vise-skate: rail clearance, pure part (2026-12-09 clearfast; PORT.md section 24 for the clearance itself).
//
// Every non-rail host-world triangle is clipped out of the emitted rails' acceptance volumes before the push (the
// runtime rejects a rail whose lip zone or burial column holds other geometry). Until 2026-12-09 world_rails.cpp ran
// this inline on the script thread: 5.4-6.5 ms per push (~138k composed triangles, 2-3 pushes a second; game
// 2026-12-09 15:39). This part holds the geometry and the pass, with no VISE, no natives and no game memory, so it
// runs on worker threads and in tools/clearance/clearance_harness.cpp (which checks it against the old pass).
//
// Speed-up, results byte-identical to the old pass:
//   1. The segments' grid (Index) is built once per emitted rail set (rebuild), not once per push.
//   2. The triangle loop runs in chunks on a small worker pool (Pool) plus the calling thread: phase 1 finds the
//      triangles that meet a volume and clips them (the only real work), phase 2 writes the output in the original
//      order (untouched runs copied whole, clipped triangles replaced by their pieces). Chunk results are joined in
//      chunk order, so the output, the audit snapshots and the per-rail counts equal the serial pass exactly.
//   The caller blocks until the pass is done (fork-join): the push stays synchronous and the runtime only ever gets a
//   whole set.
#pragma once

#include <skatev_runtime.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>

namespace clr {

struct P3 {
    float x, y, z;
};
struct Plane {
    float nx, ny, nz, d;
    float f(const P3& p) const { return nx * p.x + ny * p.y + nz * p.z + d; }
};
struct Vol {
    Plane p[6];
    float lo[3], hi[3];
    uint32_t rail;   // index in the caller's rail list
    float cn[8][3];  // 0.8.5 (PORT.md section 27): corners, for the collision view
};
struct SegNear {
    float lo[3], hi[3];  // near box (audit snapshot)
    uint32_t vol0, nvol;
};
struct Seg {
    P3 a, b;
    float ux, uy, L;  // plan unit direction, plan length
};

// Clearance volume of one segment: along [-e, L+e], across [-dr, dl] (left positive), z - top in [zl, zh].
Vol make_vol(const Seg& s, float dl, float dr, float zl, float zh, float e, uint32_t rail);

struct Poly {
    P3 v[24];
    int n = 0;
};
void clip(const Poly& in, const Plane& pl, bool outside, Poly& out);
float poly_area(const Poly& p);
bool box_overlap(const Poly& p, const float lo[3], const float hi[3]);
bool subtract(const Poly& poly, const Vol& vol, std::vector<Poly>& out);

// Dense grid of the segments' near boxes (the old pass built it on every push) + a box tree of the same boxes.
// The old pass found most of its time (~9 of 10 ms) in the candidate search of triangles that meet no segment at all:
// big world-cache triangles span hundreds of 1 m cells (or scan every segment). The tree answers "does any near box
// overlap this triangle's box" first (same inclusive test); only a yes runs the grid search, in the old order, so the
// candidate lists (and the clipping order) are unchanged.
struct Index {
    float lo[2] = {0, 0}, hi[2] = {0, 0};
    float cell = 1.0f;
    int gw = 1, gh = 1;
    std::vector<uint32_t> start, items;
    struct Node {
        float lo[3], hi[3];
        uint32_t first, count;  // leaf: segs order[first .. first + count); inner: count 0, children first, first + 1
    };
    std::vector<Node> nodes;
    std::vector<uint32_t> order;
    std::vector<float> box;  // per order position: lo xyz, hi xyz
    float zlo = 0, zhi = 0;
    void build(const std::vector<SegNear>& segs, const float near_lo[2], const float near_hi[2]);
    void cells(float lx, float ly, float hx, float hy, int& x0, int& y0, int& x1, int& y1) const;
    bool any(const float qlo[3], const float qhi[3]) const;  // a near box overlaps [qlo, qhi] (inclusive)
};

struct Volumes {  // view of the emitted set's volumes (must not change while a pass runs)
    const SegNear* segs = nullptr;
    size_t nsegs = 0;
    const Vol* vols = nullptr;
    const Index* idx = nullptr;
    float near_lo[2] = {0, 0}, near_hi[2] = {0, 0};
};

struct Opts {
    bool clearance = true;     // rails_clearance (off: only the audit snapshots are taken)
    bool audit_before = true;  // rails_audit_before: keep the candidates before clipping (pre_t)
    bool rail_kind[256] = {};  // push kinds that are rail strips (never clipped)
};

struct RailHit {
    uint32_t rail, kind_bit;
};

struct Result {
    std::vector<SvHostTri> out;
    std::vector<uint8_t> out_k;
    std::vector<SvHostTri> pre_t, post_t;
    std::vector<uint8_t> pre_k, post_k;
    std::vector<RailHit> hits;  // one per (triangle, volume) hit, in pass order
    uint32_t removed = 0, clipped = 0, pieces = 0, kinds = 0, intruded = 0;
    uint32_t chunks = 0, threads = 1;
    double phase1_us = 0, phase2_us = 0, join_us = 0;  // wall time of each phase on the calling thread
    double worker_us = 0;                               // summed busy time of all threads (calling one included)
};

// Small fork-join pool: workers sleep until run(); the calling thread works too and returns when all chunks are done.
// Heap-allocate it and never free it (as world_rails' map worker): the DLL's statics go away at exit while the
// threads may still be parked.
class Pool {
public:
    explicit Pool(int workers);
    int workers() const { return static_cast<int>(threads_.size()); }
    // Calls fn(i) for i in [0, n) on the workers and the caller; returns when every call has returned.
    template <class F>
    void run(uint32_t n, F&& fn) {
        using Fn = std::remove_reference_t<F>;
        struct Thunk {
            static void call(void* p, uint32_t i) { (*static_cast<Fn*>(p))(i); }
        };
        dispatch(n, &Thunk::call, const_cast<void*>(static_cast<const void*>(&fn)));
    }

private:
    void dispatch(uint32_t n, void (*call)(void*, uint32_t), void* ctx);
    void main();
    void drain();
    std::vector<std::thread> threads_;
    std::mutex m_;
    std::condition_variable cv_, done_cv_;
    uint64_t gen_ = 0;
    bool open_ = false;  // workers may still join the current run (closed once the caller finished draining)
    int active_ = 0;     // workers inside drain() for the current run
    void (*call_)(void*, uint32_t) = nullptr;
    void* ctx_ = nullptr;
    uint32_t n_ = 0;
    std::atomic<uint32_t> next_{0};
};

// The serial pass, as world_rails.cpp ran it before 2026-12-09 (kept for the harness and as the pool-less path).
void run_serial(const SvHostTri* tris, const uint8_t* kinds, size_t n, const Volumes& v, const Opts& o, Result& r);
// The chunked pass. pool may be null (then the chunks run on the calling thread). chunk_tris: triangles per chunk.
void run_chunked(const SvHostTri* tris, const uint8_t* kinds, size_t n, const Volumes& v, const Opts& o, Result& r,
                 Pool* pool, uint32_t chunk_tris);

}  // namespace clr
