// vise-skate: rail clearance, pure part. See rail_clearance.hpp. 2026-12-09 clearfast.
// The geometry (make_vol, clip, poly_area, box_overlap, subtract) and the per-triangle steps are the 0.8.2 code moved
// here from world_rails.cpp unchanged (same float operations in the same order: the results are byte-identical).

#include "rail_clearance.hpp"

#include <chrono>
#include <cstring>

namespace clr {

Vol make_vol(const Seg& s, float dl, float dr, float zl, float zh, float e, uint32_t rail) {
    Vol v{};
    v.rail = rail;
    const float ux = s.ux, uy = s.uy, sx = -uy, sy = ux;
    const float k = s.L > 1e-5f ? (s.b.z - s.a.z) / s.L : 0.0f;
    const float pu = ux * s.a.x + uy * s.a.y, ps = sx * s.a.x + sy * s.a.y;
    v.p[0] = {-ux, -uy, 0, pu - e};
    v.p[1] = {ux, uy, 0, -pu - s.L - e};
    v.p[2] = {sx, sy, 0, -ps - dl};
    v.p[3] = {-sx, -sy, 0, ps - dr};
    v.p[4] = {-k * ux, -k * uy, 1, -s.a.z + k * pu - zh};
    v.p[5] = {k * ux, k * uy, -1, s.a.z - k * pu + zl};
    for (int i = 0; i < 3; ++i) v.lo[i] = INFINITY, v.hi[i] = -INFINITY;
    for (int c = 0; c < 8; ++c) {
        const float t = (c & 1) ? s.L + e : -e, a = (c & 2) ? dl : -dr, z = (c & 4) ? zh : zl;
        const float pt[3] = {s.a.x + ux * t + sx * a, s.a.y + uy * t + sy * a, s.a.z + k * t + z};
        for (int i = 0; i < 3; ++i) v.lo[i] = std::min(v.lo[i], pt[i]), v.hi[i] = std::max(v.hi[i], pt[i]);
        for (int i = 0; i < 3; ++i) v.cn[c][i] = pt[i];
    }
    return v;
}

// Sutherland-Hodgman: keeps the part with f <= 0 (inside) or f > 0 (outside).
void clip(const Poly& in, const Plane& pl, bool outside, Poly& out) {
    out.n = 0;
    for (int i = 0; i < in.n; ++i) {
        const P3& a = in.v[i];
        const P3& b = in.v[(i + 1) % in.n];
        const float fa = pl.f(a), fb = pl.f(b);
        const bool ka = outside ? fa > 0 : fa <= 0, kb = outside ? fb > 0 : fb <= 0;
        if (ka && out.n < 24) out.v[out.n++] = a;
        if (ka != kb && out.n < 24) {
            const float t = fa / (fa - fb);
            out.v[out.n++] = {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
        }
    }
}

float poly_area(const Poly& p) {
    float x = 0, y = 0, z = 0;
    for (int i = 1; i + 1 < p.n; ++i) {
        const float e1x = p.v[i].x - p.v[0].x, e1y = p.v[i].y - p.v[0].y, e1z = p.v[i].z - p.v[0].z;
        const float e2x = p.v[i + 1].x - p.v[0].x, e2y = p.v[i + 1].y - p.v[0].y, e2z = p.v[i + 1].z - p.v[0].z;
        x += e1y * e2z - e1z * e2y, y += e1z * e2x - e1x * e2z, z += e1x * e2y - e1y * e2x;
    }
    return 0.5f * std::sqrt(x * x + y * y + z * z);
}

bool box_overlap(const Poly& p, const float lo[3], const float hi[3]) {
    float plo[3] = {INFINITY, INFINITY, INFINITY}, phi[3] = {-INFINITY, -INFINITY, -INFINITY};
    for (int i = 0; i < p.n; ++i) {
        const float c[3] = {p.v[i].x, p.v[i].y, p.v[i].z};
        for (int a = 0; a < 3; ++a) plo[a] = std::min(plo[a], c[a]), phi[a] = std::max(phi[a], c[a]);
    }
    for (int a = 0; a < 3; ++a)
        if (phi[a] < lo[a] || plo[a] > hi[a]) return false;
    return true;
}

// Appends (poly minus vol) to out; true when a part of the polygon was inside the volume.
bool subtract(const Poly& poly, const Vol& vol, std::vector<Poly>& out) {
    for (const Plane& pl : vol.p) {  // all on the outside of one face: untouched
        bool all_out = true;
        for (int i = 0; i < poly.n && all_out; ++i) all_out = pl.f(poly.v[i]) >= -1e-5f;
        if (all_out) {
            out.push_back(poly);
            return false;
        }
    }
    const size_t base = out.size();
    Poly cur = poly, tmp, piece;
    for (const Plane& pl : vol.p) {
        clip(cur, pl, true, piece);
        if (piece.n >= 3 && poly_area(piece) > 1e-7f) out.push_back(piece);
        clip(cur, pl, false, tmp);
        cur = tmp;
        if (cur.n < 3) break;
    }
    if (cur.n < 3 || poly_area(cur) < 1e-6f) {  // nothing (measurable) inside: keep the polygon whole
        out.resize(base);
        out.push_back(poly);
        return false;
    }
    return true;
}

void Index::build(const std::vector<SegNear>& segs, const float near_lo[2], const float near_hi[2]) {
    lo[0] = near_lo[0], lo[1] = near_lo[1], hi[0] = near_hi[0], hi[1] = near_hi[1];
    const float ext = std::max(hi[0] - lo[0], hi[1] - lo[1]);
    cell = std::max(1.0f, ext / 256.0f);
    gw = std::max(1, static_cast<int>(std::ceil((hi[0] - lo[0]) / cell)) + 1);
    gh = std::max(1, static_cast<int>(std::ceil((hi[1] - lo[1]) / cell)) + 1);
    start.assign(static_cast<size_t>(gw) * gh + 1, 0);
    items.clear();
    nodes.clear();
    order.clear();
    box.clear();
    if (segs.empty()) return;
    // box tree: median split on the longest axis, leaves of up to 4 boxes
    order.resize(segs.size());
    for (uint32_t k = 0; k < segs.size(); ++k) order[k] = k;
    auto bound = [&](Node& nd) {
        for (int a = 0; a < 3; ++a) nd.lo[a] = INFINITY, nd.hi[a] = -INFINITY;
        for (uint32_t q = nd.first; q < nd.first + nd.count; ++q)
            for (int a = 0; a < 3; ++a)
                nd.lo[a] = std::min(nd.lo[a], segs[order[q]].lo[a]), nd.hi[a] = std::max(nd.hi[a], segs[order[q]].hi[a]);
    };
    nodes.reserve(2 * segs.size() + 1);
    nodes.push_back(Node{{0, 0, 0}, {0, 0, 0}, 0, static_cast<uint32_t>(segs.size())});
    bound(nodes[0]);
    zlo = nodes[0].lo[2], zhi = nodes[0].hi[2];
    std::vector<uint32_t> todo{0};
    while (!todo.empty()) {
        const uint32_t ni = todo.back();
        todo.pop_back();
        Node nd = nodes[ni];
        if (nd.count <= 4) continue;
        int ax = 0;
        for (int a = 1; a < 3; ++a)
            if (nd.hi[a] - nd.lo[a] > nd.hi[ax] - nd.lo[ax]) ax = a;
        const uint32_t mid = nd.first + nd.count / 2;
        std::nth_element(order.begin() + nd.first, order.begin() + mid, order.begin() + nd.first + nd.count,
                         [&](uint32_t p, uint32_t q) { return segs[p].lo[ax] + segs[p].hi[ax] < segs[q].lo[ax] + segs[q].hi[ax]; });
        const uint32_t c = static_cast<uint32_t>(nodes.size());
        nodes.push_back(Node{{0, 0, 0}, {0, 0, 0}, nd.first, mid - nd.first});
        nodes.push_back(Node{{0, 0, 0}, {0, 0, 0}, mid, nd.first + nd.count - mid});
        bound(nodes[c]);
        bound(nodes[c + 1]);
        nodes[ni].first = c, nodes[ni].count = 0;
        todo.push_back(c);
        todo.push_back(c + 1);
    }
    box.resize(order.size() * 6);
    for (size_t q = 0; q < order.size(); ++q)
        for (int a = 0; a < 3; ++a) box[q * 6 + a] = segs[order[q]].lo[a], box[q * 6 + 3 + a] = segs[order[q]].hi[a];
    std::vector<uint32_t> fill;
    for (int pass = 0; pass < 2; ++pass) {
        if (pass == 1) {
            for (size_t i = 1; i < start.size(); ++i) start[i] += start[i - 1];
            items.assign(start.back(), 0);
            fill.assign(start.begin(), start.end() - 1);
        }
        for (uint32_t k = 0; k < segs.size(); ++k) {
            const SegNear& sn = segs[k];
            int x0, y0, x1, y1;
            cells(sn.lo[0], sn.lo[1], sn.hi[0], sn.hi[1], x0, y0, x1, y1);
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const size_t c = static_cast<size_t>(y) * gw + x;
                    if (pass == 0) ++start[c + 1];
                    else items[fill[c]++] = k;
                }
        }
    }
}

void Index::cells(float lx, float ly, float hx, float hy, int& x0, int& y0, int& x1, int& y1) const {
    x0 = std::clamp(static_cast<int>(std::floor((lx - lo[0]) / cell)), 0, gw - 1);
    y0 = std::clamp(static_cast<int>(std::floor((ly - lo[1]) / cell)), 0, gh - 1);
    x1 = std::clamp(static_cast<int>(std::floor((hx - lo[0]) / cell)), 0, gw - 1);
    y1 = std::clamp(static_cast<int>(std::floor((hy - lo[1]) / cell)), 0, gh - 1);
}

bool Index::any(const float qlo[3], const float qhi[3]) const {
    if (nodes.empty() || qhi[2] < zlo || qlo[2] > zhi) return false;
    uint32_t stack[64];
    int sp = 0;
    stack[sp++] = 0;
    while (sp) {
        const Node& nd = nodes[stack[--sp]];
        bool hit = true;
        for (int a = 0; a < 3 && hit; ++a) hit = !(qhi[a] < nd.lo[a] || qlo[a] > nd.hi[a]);
        if (!hit) continue;
        if (nd.count == 0) {
            if (sp + 2 > 64) return true;  // (depth ~log2(segments): never) be safe: let the grid decide
            stack[sp++] = nd.first;
            stack[sp++] = nd.first + 1;
            continue;
        }
        for (uint32_t q = nd.first; q < nd.first + nd.count; ++q) {  // the leaf's boxes one by one
            const float* b = &box[static_cast<size_t>(q) * 6];
            if (!(qhi[0] < b[0] || qlo[0] > b[3] || qhi[1] < b[1] || qlo[1] > b[4] || qhi[2] < b[2] || qlo[2] > b[5]))
                return true;
        }
    }
    return false;
}

namespace {

double now_us() {
    return static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now().time_since_epoch())
                                   .count()) *
           1e-3;
}

struct Scratch {
    std::vector<uint32_t> cand, stamp;
    uint32_t tag = 0;
    std::vector<Poly> a, b;
};

enum Fate { kPass = 0, kUntouched = 1, kTouched = 2 };

// One triangle, the 0.8.2 steps. kPass: not near any segment (kept as is, no snapshot); kUntouched: a candidate that
// no volume clipped; kTouched: clipped, the surviving pieces are in sc.a (pieces() turns them into triangles).
// min3 / max3 equal std::min({a, b, c}) / std::max({a, b, c}) (first-wins comparisons, NaN included) without the
// initializer list; finite(s) equals std::isfinite(s) (s - s is 0 only for a finite s) without the CRT call. Those two
// took ~6 of the old pass's ~10 ms (harness, 176k triangles).
inline float min3(float a, float b, float c) {
    const float m = b < a ? b : a;
    return c < m ? c : m;
}
inline float max3(float a, float b, float c) {
    const float m = a < b ? b : a;
    return m < c ? c : m;
}
inline bool finite(float s) {
    volatile float z = s - s;  // volatile: keep the subtraction (no fast-math folding)
    return z == 0.0f;
}

Fate one(const SvHostTri& t, uint8_t kd, const Volumes& v, const Opts& o, Scratch& sc, std::vector<RailHit>& hits) {
    if (o.rail_kind[kd]) return kPass;
    const float lo[3] = {min3(t.a.x, t.b.x, t.c.x), min3(t.a.y, t.b.y, t.c.y), min3(t.a.z, t.b.z, t.c.z)};
    const float hi[3] = {max3(t.a.x, t.b.x, t.c.x), max3(t.a.y, t.b.y, t.c.y), max3(t.a.z, t.b.z, t.c.z)};
    // (2D test first: it is false for NaN, so only the triangles that pass it need the finite check)
    if (hi[0] < v.near_lo[0] || lo[0] > v.near_hi[0] || hi[1] < v.near_lo[1] || lo[1] > v.near_hi[1]) return kPass;
    if (!finite(lo[0] + lo[1] + lo[2] + hi[0] + hi[1] + hi[2])) return kPass;
    if (!v.idx->any(lo, hi)) return kPass;  // no near box meets it: the grid search would find no candidate
    int x0, y0, x1, y1;
    v.idx->cells(lo[0], lo[1], hi[0], hi[1], x0, y0, x1, y1);
    sc.cand.clear();
    ++sc.tag;
    const bool scan_all = static_cast<size_t>(x1 - x0 + 1) * static_cast<size_t>(y1 - y0 + 1) > v.nsegs;
    auto consider = [&](uint32_t k) {
        if (sc.stamp[k] == sc.tag) return;
        sc.stamp[k] = sc.tag;
        const SegNear& sn = v.segs[k];
        for (int ax = 0; ax < 3; ++ax)
            if (hi[ax] < sn.lo[ax] || lo[ax] > sn.hi[ax]) return;
        sc.cand.push_back(k);
    };
    if (scan_all) {
        for (uint32_t k = 0; k < v.nsegs; ++k) consider(k);
    } else {
        const Index& ix = *v.idx;
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x) {
                const size_t c = static_cast<size_t>(y) * ix.gw + x;
                for (uint32_t q = ix.start[c]; q < ix.start[c + 1]; ++q) consider(ix.items[q]);
            }
    }
    if (sc.cand.empty()) return kPass;
    bool touched = false;
    if (o.clearance) {
        std::vector<Poly>& a = sc.a;
        std::vector<Poly>& b = sc.b;
        a.clear();
        Poly p0;
        p0.n = 3;
        p0.v[0] = {t.a.x, t.a.y, t.a.z}, p0.v[1] = {t.b.x, t.b.y, t.b.z}, p0.v[2] = {t.c.x, t.c.y, t.c.z};
        a.push_back(p0);
        for (uint32_t k : sc.cand) {
            const SegNear& sn = v.segs[k];
            for (uint32_t vi = sn.vol0; vi < sn.vol0 + sn.nvol; ++vi) {
                const Vol& vol = v.vols[vi];
                b.clear();
                bool hit = false;
                for (const Poly& p : a) {
                    if (!box_overlap(p, vol.lo, vol.hi)) {
                        b.push_back(p);
                        continue;
                    }
                    if (subtract(p, vol, b)) hit = true;
                }
                if (hit) {
                    touched = true;
                    hits.push_back({vol.rail, 1u << std::min<uint32_t>(kd, 15u)});
                }
                a.swap(b);
                if (a.size() > 512) break;  // pathological: stop splitting (logged in the counts)
            }
            if (a.size() > 512) break;
        }
    }
    return touched ? kTouched : kUntouched;
}

// The surviving pieces of a touched triangle as triangles (fan), slivers left out. Returns the count appended.
// 2026-12-12: `cut_tile` (a world-cache tile triangle, push kind 21) marks its pieces with material bit 29: the runtime
// gates their changes by distance (they change with the rails; static_bounds host_sig).
uint32_t pieces(const SvHostTri& t, const std::vector<Poly>& a, std::vector<SvHostTri>& out, bool cut_tile) {
    uint32_t made = 0;
    const uint32_t mat = cut_tile ? t.material | 0x20000000u : t.material;
    for (const Poly& p : a)
        for (int k = 1; k + 1 < p.n; ++k) {
            const SvHostTri nt{{p.v[0].x, p.v[0].y, p.v[0].z}, {p.v[k].x, p.v[k].y, p.v[k].z},
                               {p.v[k + 1].x, p.v[k + 1].y, p.v[k + 1].z}, mat};
            Poly tp;
            tp.n = 3, tp.v[0] = p.v[0], tp.v[1] = p.v[k], tp.v[2] = p.v[k + 1];
            if (poly_area(tp) < 1e-7f) continue;
            out.push_back(nt);
            ++made;
        }
    return made;
}

void reset(Result& r) {
    r.pre_t.clear(), r.pre_k.clear(), r.post_t.clear(), r.post_k.clear(), r.hits.clear();
    r.removed = r.clipped = r.pieces = r.kinds = r.intruded = 0;
    r.chunks = 0, r.threads = 1;
    r.phase1_us = r.phase2_us = r.join_us = r.worker_us = 0;
}

}  // namespace

void run_serial(const SvHostTri* tris, const uint8_t* kinds, size_t n, const Volumes& v, const Opts& o, Result& r) {
    reset(r);
    r.out.clear();
    r.out_k.clear();
    r.out.reserve(n + 256);
    r.out_k.reserve(n + 256);
    const double t0 = now_us();
    Scratch sc;
    sc.stamp.assign(v.nsegs, 0);
    for (size_t i = 0; i < n; ++i) {
        const SvHostTri& t = tris[i];
        const uint8_t kd = kinds[i];
        const Fate f = v.nsegs ? one(t, kd, v, o, sc, r.hits) : kPass;
        if (f == kPass) {
            r.out.push_back(t);
            r.out_k.push_back(kd);
            continue;
        }
        if (o.audit_before) r.pre_t.push_back(t), r.pre_k.push_back(kd);
        if (f == kUntouched) {
            r.out.push_back(t);
            r.out_k.push_back(kd);
            r.post_t.push_back(t), r.post_k.push_back(kd);
            continue;
        }
        ++r.intruded;
        r.kinds |= 1u << std::min<uint32_t>(kd, 15u);
        const size_t b = r.out.size();
        const uint32_t made = pieces(t, sc.a, r.out, kd == 21);
        r.out_k.resize(r.out.size(), kd);
        r.post_t.insert(r.post_t.end(), r.out.begin() + static_cast<ptrdiff_t>(b), r.out.end());
        r.post_k.resize(r.post_t.size(), kd);
        if (made) ++r.clipped, r.pieces += made;
        else ++r.removed;
    }
    r.phase1_us = r.worker_us = now_us() - t0;
    r.chunks = 1;
}

namespace {

struct Edit {
    uint32_t idx;     // triangle index (input)
    uint32_t piece0;  // first piece in Chunk::pieces
    uint32_t npieces;
};

struct Chunk {
    size_t b = 0, e = 0;
    std::vector<Edit> edits;
    std::vector<SvHostTri> pieces;
    std::vector<SvHostTri> pre_t, post_t;
    std::vector<uint8_t> pre_k, post_k;
    std::vector<RailHit> hits;
    uint32_t removed = 0, clipped = 0, npieces = 0, kinds = 0, intruded = 0;
    size_t out_n = 0, out0 = 0;
    double us = 0;
};

}  // namespace

void run_chunked(const SvHostTri* tris, const uint8_t* kinds, size_t n, const Volumes& v, const Opts& o, Result& r,
                 Pool* pool, uint32_t chunk_tris) {
    reset(r);
    chunk_tris = std::max<uint32_t>(256, chunk_tris);
    const uint32_t nch = static_cast<uint32_t>((n + chunk_tris - 1) / chunk_tris);
    // kept between passes (capacity reuse). One pass at a time: world_rails runs it on the script thread
    // (rails_clear_async=0) or on its job thread, never both at once (the push waits while a set is out)
    static std::vector<Chunk> ch;
    if (ch.size() < nch) ch.resize(nch);
    r.chunks = nch;
    r.threads = pool ? static_cast<uint32_t>(pool->workers()) + 1u : 1u;
    // phase 1: candidates and clipping per chunk
    double t0 = now_us();
    auto p1 = [&](uint32_t c) {
        const double c0 = now_us();
        Chunk& k = ch[c];
        k.b = static_cast<size_t>(c) * chunk_tris;
        k.e = std::min(n, k.b + chunk_tris);
        k.edits.clear(), k.pieces.clear(), k.pre_t.clear(), k.pre_k.clear(), k.post_t.clear(), k.post_k.clear();
        k.hits.clear();
        k.removed = k.clipped = k.npieces = k.kinds = k.intruded = 0;
        thread_local Scratch sc;
        if (sc.stamp.size() != v.nsegs) sc.stamp.assign(v.nsegs, 0), sc.tag = 0;
        if (sc.tag > 0xFFFF0000u) std::fill(sc.stamp.begin(), sc.stamp.end(), 0u), sc.tag = 0;
        for (size_t i = k.b; i < k.e; ++i) {
            const SvHostTri& t = tris[i];
            const uint8_t kd = kinds[i];
            const Fate f = v.nsegs ? one(t, kd, v, o, sc, k.hits) : kPass;
            if (f == kPass) continue;
            if (o.audit_before) k.pre_t.push_back(t), k.pre_k.push_back(kd);
            if (f == kUntouched) {
                k.post_t.push_back(t), k.post_k.push_back(kd);
                continue;
            }
            ++k.intruded;
            k.kinds |= 1u << std::min<uint32_t>(kd, 15u);
            const size_t pb = k.pieces.size();
            const uint32_t made = pieces(t, sc.a, k.pieces, kd == 21);
            k.edits.push_back({static_cast<uint32_t>(i), static_cast<uint32_t>(pb), made});
            k.post_t.insert(k.post_t.end(), k.pieces.begin() + static_cast<ptrdiff_t>(pb), k.pieces.end());
            k.post_k.resize(k.post_t.size(), kd);
            if (made) ++k.clipped, k.npieces += made;
            else ++k.removed;
        }
        k.out_n = (k.e - k.b) - k.edits.size() + k.pieces.size();
        k.us = now_us() - c0;
    };
    if (pool) pool->run(nch, p1);
    else
        for (uint32_t c = 0; c < nch; ++c) p1(c);
    r.phase1_us = now_us() - t0;
    // join the small parts in chunk order; output offsets
    t0 = now_us();
    size_t total = 0;
    for (uint32_t c = 0; c < nch; ++c) {
        Chunk& k = ch[c];
        k.out0 = total;
        total += k.out_n;
        r.pre_t.insert(r.pre_t.end(), k.pre_t.begin(), k.pre_t.end());
        r.pre_k.insert(r.pre_k.end(), k.pre_k.begin(), k.pre_k.end());
        r.post_t.insert(r.post_t.end(), k.post_t.begin(), k.post_t.end());
        r.post_k.insert(r.post_k.end(), k.post_k.begin(), k.post_k.end());
        r.hits.insert(r.hits.end(), k.hits.begin(), k.hits.end());
        r.removed += k.removed, r.clipped += k.clipped, r.pieces += k.npieces, r.kinds |= k.kinds;
        r.intruded += k.intruded;
        r.worker_us += k.us;
    }
    if (r.out.capacity() < total + 256) r.out.reserve(total + total / 8 + 256);
    if (r.out_k.capacity() < total + 256) r.out_k.reserve(total + total / 8 + 256);
    r.out.resize(total);  // grows / shrinks by the clipping delta only once the buffers are warm
    r.out_k.resize(total);
    r.join_us = now_us() - t0;
    // phase 2: write the output in the original order
    t0 = now_us();
    SvHostTri* ot = r.out.data();
    uint8_t* ok = r.out_k.data();
    auto p2 = [&](uint32_t c) {
        const double c0 = now_us();
        const Chunk& k = ch[c];
        size_t w = k.out0, cur = k.b;
        auto run = [&](size_t to) {  // untouched triangles [cur, to)
            if (to > cur) {
                std::memcpy(ot + w, tris + cur, (to - cur) * sizeof(SvHostTri));
                std::memcpy(ok + w, kinds + cur, to - cur);
                w += to - cur;
            }
        };
        for (const Edit& e : k.edits) {
            run(e.idx);
            if (e.npieces) {
                std::memcpy(ot + w, k.pieces.data() + e.piece0, e.npieces * sizeof(SvHostTri));
                std::memset(ok + w, kinds[e.idx], e.npieces);
                w += e.npieces;
            }
            cur = static_cast<size_t>(e.idx) + 1;
        }
        run(k.e);
        ch[c].us = now_us() - c0;
    };
    if (pool) pool->run(nch, p2);
    else
        for (uint32_t c = 0; c < nch; ++c) p2(c);
    for (uint32_t c = 0; c < nch; ++c) r.worker_us += ch[c].us;
    r.phase2_us = now_us() - t0;
}

// ---- pool -----------------------------------------------------------------------------------------------------

Pool::Pool(int workers) {
    for (int i = 0; i < workers; ++i) threads_.emplace_back(&Pool::main, this);
    for (std::thread& t : threads_) t.detach();  // never joined (the pool lives until the process ends)
}

void Pool::drain() {
    for (;;) {
        const uint32_t i = next_.fetch_add(1, std::memory_order_relaxed);
        if (i >= n_) return;
        call_(ctx_, i);
    }
}

void Pool::dispatch(uint32_t n, void (*call)(void*, uint32_t), void* ctx) {
    {
        std::lock_guard<std::mutex> lk(m_);
        call_ = call, ctx_ = ctx, n_ = n;
        next_.store(0, std::memory_order_relaxed);
        open_ = true;
        active_ = 0;
        ++gen_;
    }
    cv_.notify_all();
    drain();  // the caller works too; a worker that wakes late finds nothing left
    std::unique_lock<std::mutex> lk(m_);
    open_ = false;  // late wakers skip this run (ctx_ dies when we return)
    done_cv_.wait(lk, [&] { return active_ == 0; });
}

void Pool::main() {
    uint64_t seen = 0;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(m_);
            cv_.wait(lk, [&] { return gen_ != seen; });
            seen = gen_;
            if (!open_) continue;
            ++active_;
        }
        drain();
        {
            std::lock_guard<std::mutex> lk(m_);
            if (--active_ == 0) done_cv_.notify_all();
        }
    }
}

}  // namespace clr
