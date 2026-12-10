// vise-skate: skatable-edge pass, pure part. See edges_core.hpp. 2026-12-09 automesh.

#include "edges_core.hpp"

#include <algorithm>
#include <unordered_map>

namespace edges_core {
namespace {

constexpr int kDX[8] = {1, 1, 0, -1, -1, -1, 0, 1};
constexpr int kDY[8] = {0, 1, 1, 1, 0, -1, -1, -1};

uint64_t ij_key(int i, int j) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(i)) << 32) | static_cast<uint32_t>(j);
}

// The fine grid's terrace rule (world_fine.cpp classify), cell with lower-left corner (i, j): two flat levels with a
// clean gap and no diagonal saddle. The fine mesh builds a vertical riser there (a lip the runtime finds already).
bool terrace_cell(const Lattice& L, int i, int j, const Params& p) {
    const float zc[4] = {L.at(i, j), L.at(i + 1, j), L.at(i + 1, j + 1), L.at(i, j + 1)};
    for (float v : zc)
        if (!std::isfinite(v)) return false;
    float s[4] = {zc[0], zc[1], zc[2], zc[3]};
    std::sort(s, s + 4);
    int cut = 0;
    float gap = 0;
    for (int k = 0; k < 3; ++k)
        if (s[k + 1] - s[k] > gap) gap = s[k + 1] - s[k], cut = k;
    const bool levels = gap >= p.terr_curb && s[cut] - s[0] <= p.terr_flat && s[3] - s[cut + 1] <= p.terr_flat &&
                        gap <= p.terr_max;
    if (!levels) return false;
    const float split = (s[cut] + s[cut + 1]) * 0.5f;
    bool hi[4];
    for (int k = 0; k < 4; ++k) hi[k] = zc[k] > split;
    return !(hi[0] == hi[2] && hi[1] == hi[3]);
}

bool edge_in_terrace(const Lattice& L, int i, int j, int d, const Params& p) {
    const int dx = kDX[d], dy = kDY[d];
    if (dx && dy) return terrace_cell(L, std::min(i, i + dx), std::min(j, j + dy), p);
    if (dx) {
        const int x0 = std::min(i, i + dx);
        return terrace_cell(L, x0, j, p) || terrace_cell(L, x0, j - 1, p);
    }
    const int y0 = std::min(j, j + dy);
    return terrace_cell(L, i, y0, p) || terrace_cell(L, i - 1, y0, p);
}

struct Flag {
    int i, j;
    float z, ground;
};

float dp_dist(const P3& p, const P3& a, const P3& b) {  // 3D distance from p to segment ab
    const float vx = b.x - a.x, vy = b.y - a.y, vz = b.z - a.z;
    const float l2 = vx * vx + vy * vy + vz * vz;
    float t = l2 > 1e-12f ? ((p.x - a.x) * vx + (p.y - a.y) * vy + (p.z - a.z) * vz) / l2 : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    const float dx = a.x + vx * t - p.x, dy = a.y + vy * t - p.y, dz = a.z + vz * t - p.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void dp(const std::vector<P3>& in, size_t a, size_t b, float tol, std::vector<uint8_t>& keep) {
    if (b <= a + 1) return;
    float best = -1;
    size_t bi = a;
    for (size_t k = a + 1; k < b; ++k) {
        const float d = dp_dist(in[k], in[a], in[b]);
        if (d > best) best = d, bi = k;
    }
    if (best > tol) {
        keep[bi] = 1;
        dp(in, a, bi, tol, keep);
        dp(in, bi, b, tol, keep);
    }
}

std::vector<P3> simplify(const std::vector<P3>& in, float tol) {
    if (in.size() <= 2) return in;
    std::vector<uint8_t> keep(in.size(), 0);
    keep.front() = keep.back() = 1;
    dp(in, 0, in.size() - 1, tol, keep);
    std::vector<P3> out;
    for (size_t k = 0; k < in.size(); ++k)
        if (keep[k]) out.push_back(in[k]);
    return out;
}

void dir_of(const std::vector<P3>& l, float& ux, float& uy) {
    ux = l.back().x - l.front().x, uy = l.back().y - l.front().y;
    const float n = std::hypot(ux, uy);
    if (n > 1e-6f) ux /= n, uy /= n;
    else ux = 1, uy = 0;
}

// Points every `step` m along a polyline.
std::vector<P3> resample(const std::vector<P3>& l, float step) {
    std::vector<P3> out;
    if (l.empty()) return out;
    out.push_back(l.front());
    float carry = 0;
    for (size_t k = 0; k + 1 < l.size(); ++k) {
        const P3 a = l[k], b = l[k + 1];
        const float L = std::hypot(b.x - a.x, b.y - a.y);
        if (L < 1e-6f) continue;
        float t = step - carry;
        while (t <= L) {
            const float f = t / L;
            out.push_back({a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f, a.z + (b.z - a.z) * f});
            t += step;
        }
        carry = L - (t - step);
    }
    if (std::hypot(out.back().x - l.back().x, out.back().y - l.back().y) > 0.02f) out.push_back(l.back());
    return out;
}

// Share of A's lip samples lying on one of B's lips.
float lip_cover(const Feature& a, const Feature& b, const Params& p) {
    std::vector<std::vector<P3>> la, lb;
    lips(a, la);
    lips(b, lb);
    uint32_t n = 0, hit = 0;
    const float cos_tol = std::cos(p.dup_deg * 3.14159265f / 180.0f);
    for (const auto& l : la) {
        float aux = 0, auy = 0;
        dir_of(l, aux, auy);
        for (const P3& q : resample(l, 0.2f)) {
            ++n;
            for (const auto& m : lb) {
                float z = 0, ux = 0, uy = 0;
                const float d = line_dist(m, q.x, q.y, z, &ux, &uy);
                if (d <= p.dup_m && std::fabs(z - q.z) <= p.dup_dz && std::fabs(aux * ux + auy * uy) >= cos_tol) {
                    ++hit;
                    break;
                }
            }
        }
    }
    return n ? static_cast<float>(hit) / static_cast<float>(n) : 0.0f;
}

void reverse_feature(Feature& f) {
    std::reverse(f.line.begin(), f.line.end());
    if (f.open == 1) f.open = 2;
    else if (f.open == 2) f.open = 1;
}

}  // namespace

float plan_len(const std::vector<P3>& l) {
    float s = 0;
    for (size_t k = 0; k + 1 < l.size(); ++k) s += std::hypot(l[k + 1].x - l[k].x, l[k + 1].y - l[k].y);
    return s;
}

float line_dist(const std::vector<P3>& l, float x, float y, float& z, float* ux, float* uy) {
    float best = INFINITY;
    z = NAN;
    for (size_t k = 0; k + 1 < l.size(); ++k) {
        const P3 a = l[k], b = l[k + 1];
        const float vx = b.x - a.x, vy = b.y - a.y, L2 = vx * vx + vy * vy;
        float t = L2 > 1e-12f ? ((x - a.x) * vx + (y - a.y) * vy) / L2 : 0.0f;
        t = std::clamp(t, 0.0f, 1.0f);
        const float d = std::hypot(a.x + vx * t - x, a.y + vy * t - y);
        if (d < best) {
            best = d;
            z = a.z + (b.z - a.z) * t;
            const float L = std::sqrt(L2);
            if (ux) *ux = L > 1e-6f ? vx / L : 1.0f;
            if (uy) *uy = L > 1e-6f ? vy / L : 0.0f;
        }
    }
    if (l.size() == 1) {
        best = std::hypot(l[0].x - x, l[0].y - y);
        z = l[0].z;
    }
    return best;
}

void lips(const Feature& f, std::vector<std::vector<P3>>& out) {
    out.clear();
    const size_t n = f.line.size();
    if (n < 2) return;
    std::vector<float> lx(n), ly(n);
    for (size_t i = 0; i < n; ++i) {
        float sx = 0, sy = 0;
        if (i > 0) {
            const float dx = f.line[i].x - f.line[i - 1].x, dy = f.line[i].y - f.line[i - 1].y, L = std::hypot(dx, dy);
            if (L > 1e-6f) sx += -dy / L, sy += dx / L;
        }
        if (i + 1 < n) {
            const float dx = f.line[i + 1].x - f.line[i].x, dy = f.line[i + 1].y - f.line[i].y, L = std::hypot(dx, dy);
            if (L > 1e-6f) sx += -dy / L, sy += dx / L;
        }
        const float L = std::hypot(sx, sy);
        lx[i] = L > 1e-6f ? sx / L : 0.0f;
        ly[i] = L > 1e-6f ? sy / L : 0.0f;
    }
    const float hw = f.w * 0.5f;
    for (int side = 0; side < 2; ++side) {
        if (!(f.open & (1u << side))) continue;
        const float sgn = side == 0 ? 1.0f : -1.0f;
        std::vector<P3> l(n);
        for (size_t i = 0; i < n; ++i) l[i] = {f.line[i].x + lx[i] * hw * sgn, f.line[i].y + ly[i] * hw * sgn, f.line[i].z};
        out.push_back(std::move(l));
    }
}

std::vector<Candidate> find_candidates(const Lattice& L, const Params& p, float px, float py, bool heading, float hx,
                                       float hy, const std::function<bool(float, float, uint64_t)>& skip,
                                       CandStats* st) {
    CandStats local;
    CandStats& S = st ? *st : local;
    std::vector<Candidate> out;
    if (L.R <= 2 || L.z.size() != static_cast<size_t>(2 * L.R + 1) * static_cast<size_t>(2 * L.R + 1)) return out;
    const float step = L.step;
    if (heading) {
        const float n = std::hypot(hx, hy);
        if (n > 1e-4f) hx /= n, hy /= n;
        else heading = false;
    }
    for (int d = 0; d < 8; ++d) {
        const int dx = kDX[d], dy = kDY[d];
        std::vector<Flag> flags;
        std::unordered_map<uint64_t, uint32_t> at;
        for (int j = -L.R; j <= L.R; ++j) {
            for (int i = -L.R; i <= L.R; ++i) {
                const float zp = L.at(i, j), z1 = L.at(i + dx, j + dy), z2 = L.at(i + 2 * dx, j + 2 * dy);
                if (!std::isfinite(zp) || !std::isfinite(z1) || !std::isfinite(z2)) continue;
                if (zp - z1 < p.cand_drop) continue;
                const float zin = L.at(i - dx, j - dy);
                if (std::isfinite(zin) && zin > zp + p.top_flat) continue;  // still rising inward: a slope / face
                if (z1 - z2 > p.low_flat) continue;                        // keeps falling beyond: a slope
                const float ground = std::min(z1, z2);
                const float H = zp - ground;
                if (H < p.cand_drop || H > p.h_max + 0.4f) continue;
                if (!p.ledges) {
                    bool other = false;
                    for (int k = 1; k <= 3 && !other; ++k) {
                        const float zo = L.at(i - k * dx, j - k * dy);
                        other = std::isfinite(zo) && zo <= zp - p.cand_drop;
                    }
                    if (!other) {
                        ++S.ridge_only;
                        continue;
                    }
                }
                if (p.skip_terraces && edge_in_terrace(L, i, j, d, p)) {
                    ++S.terrace_skips;
                    continue;
                }
                const int ix = L.cix + i, iy = L.ciy + j;
                const float wx = static_cast<float>(ix) * step, wy = static_cast<float>(iy) * step;
                if (skip && skip(wx, wy, point_key(ix, iy, d))) {
                    ++S.skipped;
                    continue;
                }
                at[ij_key(i, j)] = static_cast<uint32_t>(flags.size());
                flags.push_back({i, j, zp, ground});
                ++S.points;
            }
        }
        if (flags.empty()) continue;
        // world unit vectors: drop d, along e (d turned left)
        const float dl = std::hypot(static_cast<float>(dx), static_cast<float>(dy));
        const float dnx = static_cast<float>(dx) / dl, dny = static_cast<float>(dy) / dl;
        const float enx = -dny, eny = dnx;
        std::vector<uint8_t> seen(flags.size(), 0);
        for (size_t f0 = 0; f0 < flags.size(); ++f0) {
            if (seen[f0]) continue;
            std::vector<uint32_t> comp{static_cast<uint32_t>(f0)};
            seen[f0] = 1;
            for (size_t q = 0; q < comp.size(); ++q) {
                const Flag& c = flags[comp[q]];
                for (int b = -1; b <= 1; ++b)
                    for (int a = -1; a <= 1; ++a) {
                        if ((a == 0 && b == 0) || (a == dx && b == dy) || (a == -dx && b == -dy)) continue;
                        auto it = at.find(ij_key(c.i + a, c.j + b));
                        if (it == at.end() || seen[it->second]) continue;
                        seen[it->second] = 1;
                        comp.push_back(it->second);
                    }
                for (int sgn2 = -2; sgn2 <= 2; sgn2 += 4) {  // bridge one missing point along the edge
                    auto it = at.find(ij_key(c.i - dy * sgn2, c.j + dx * sgn2));
                    if (it == at.end() || seen[it->second]) continue;
                    seen[it->second] = 1;
                    comp.push_back(it->second);
                }
            }
            ++S.chains;
            // depth across (lattice units of d) and order along
            float amin = INFINITY, amax = -INFINITY;
            std::vector<std::pair<float, uint32_t>> along;
            for (uint32_t k : comp) {
                const float fx = static_cast<float>(flags[k].i), fy = static_cast<float>(flags[k].j);
                const float acr = (fx * dnx + fy * dny) / dl;
                amin = std::min(amin, acr), amax = std::max(amax, acr);
                along.push_back({fx * enx + fy * eny, k});
            }
            if (amax - amin > 2.01f) {
                ++S.wide_chains;
                continue;
            }
            if (static_cast<int>(comp.size()) < p.min_chain) {
                ++S.short_chains;
                continue;
            }
            std::sort(along.begin(), along.end());
            const int maxc = std::max(p.min_chain, p.max_chain);
            const size_t pieces = (along.size() + static_cast<size_t>(maxc) - 1) / static_cast<size_t>(maxc);
            const size_t per = (along.size() + pieces - 1) / pieces;
            for (size_t pc = 0; pc < pieces; ++pc) {
                const size_t k0 = pc * per, k1 = std::min(along.size(), k0 + per);
                if (k1 - k0 < static_cast<size_t>(p.min_chain)) {
                    ++S.short_chains;
                    continue;
                }
                Candidate c;
                c.dir = d;
                float sx = 0, sy = 0, top = -INFINITY, ground = INFINITY, dist = INFINITY;
                bool ahead = false;
                for (size_t k = k0; k < k1; ++k) {
                    const Flag& f = flags[along[k].second];
                    const int ix = L.cix + f.i, iy = L.ciy + f.j;
                    const P3 q{static_cast<float>(ix) * step, static_cast<float>(iy) * step, f.z};
                    c.pts.push_back(q);
                    c.keys.push_back(point_key(ix, iy, d));
                    sx += q.x, sy += q.y;
                    top = std::max(top, f.z);
                    ground = std::min(ground, f.ground);
                    const float vx = q.x - px, vy = q.y - py, dd = std::hypot(vx, vy);
                    dist = std::min(dist, dd);
                    if (heading && dd > 1e-3f && dd <= p.ahead_r && (vx * hx + vy * hy) / dd >= p.ahead_cos) ahead = true;
                }
                if (!(dist <= p.near_r || ahead)) {
                    ++S.far;
                    continue;
                }
                const float n = static_cast<float>(c.pts.size());
                c.ox = sx / n, c.oy = sy / n;
                // PCA of the points (plan); fall back to the lattice's along direction
                float cxx = 0, cxy = 0, cyy = 0;
                for (const P3& q : c.pts) {
                    const float vx = q.x - c.ox, vy = q.y - c.oy;
                    cxx += vx * vx, cxy += vx * vy, cyy += vy * vy;
                }
                const float ang = 0.5f * std::atan2(2.0f * cxy, cxx - cyy);
                float ux = std::cos(ang), uy = std::sin(ang);
                if (ux * enx + uy * eny < 0) ux = -ux, uy = -uy;
                if (ux * enx + uy * eny < 0.70f) ux = enx, uy = eny;  // > 45 deg off: noisy chain, keep the lattice axis
                c.ux = ux, c.uy = uy;
                float nx = dnx - (dnx * ux + dny * uy) * ux, ny = dny - (dnx * ux + dny * uy) * uy;
                const float nl = std::hypot(nx, ny);
                nx /= nl, ny /= nl;
                c.nx = nx, c.ny = ny;
                c.off = 0.5f * dl * step * (dnx * nx + dny * ny);
                c.a_s = INFINITY, c.b_s = -INFINITY;
                float mean_n = 0;
                for (const P3& q : c.pts) {
                    const float t = (q.x - c.ox) * ux + (q.y - c.oy) * uy;
                    c.a_s = std::min(c.a_s, t), c.b_s = std::max(c.b_s, t);
                    mean_n += (q.x - c.ox) * nx + (q.y - c.oy) * ny;
                }
                (void)mean_n;
                c.ext = 0.5f * step;
                c.top_est = top;
                c.ground_est = ground;
                c.dist = dist;
                c.prio = dist - (ahead ? 3.0f : 0.0f);
                out.push_back(std::move(c));
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const Candidate& a, const Candidate& b) { return a.prio < b.prio; });
    return out;
}

std::vector<TransectPlan> plan_transects(const Candidate& c, const Params& p) {
    std::vector<TransectPlan> out;
    const float a = c.a_s - c.ext, b = c.b_s + c.ext;
    const float span = std::max(0.0f, b - a);
    const int n = std::max(2, static_cast<int>(std::floor(span / std::max(0.05f, p.along))) + 1);
    const float st = n > 1 ? span / static_cast<float>(n - 1) : 0.0f;
    for (int k = 0; k < n; ++k) {
        const float t = a + st * static_cast<float>(k);
        out.push_back({c.ox + c.ux * t + c.nx * c.off, c.oy + c.uy * t + c.ny * c.off, t});
    }
    return out;
}

// ---- Transect ----------------------------------------------------------------------------------------------------
// Phases: 0 coarse samples, 1 bisect the outer edge, 2 face probe beyond it, 3 bisect the inner edge, 4 face probe
// beyond that, 5 done. The inner edge is optional (a failure there only drops it: the feature becomes a ledge).

void Transect::begin(float ox, float oy, float nx, float ny, float zstart, const Params& p) {
    p_ = p;
    ox_ = ox, oy_ = oy, nx_ = nx, ny_ = ny, zs_ = zstart;
    n_ = std::max(3, static_cast<int>(std::lround((p.span_in + p.span_out) / std::max(0.02f, p.across))) + 1);
    s_.resize(static_cast<size_t>(n_));
    z_.assign(static_cast<size_t>(n_), NAN);
    for (int k = 0; k < n_; ++k) s_[static_cast<size_t>(k)] = -p.span_in + static_cast<float>(k) * p.across;
    k_ = 0;
    phase_ = 0;
    res_ = TResult{};
    first_below_out_ = first_below_in_ = NAN;
    in_lo_ = in_hi_ = NAN;
}

bool Transect::next(float& x, float& y, float& z) {
    float s = NAN;
    switch (phase_) {
        case 0:
            if (k_ >= n_) return false;
            s = s_[static_cast<size_t>(k_)];
            break;
        case 1:
        case 3:
            cur_ = 0.5f * (lo_ + hi_);
            s = cur_;
            break;
        case 2: s = res_.s_out + p_.face_dx; break;
        case 4: s = edge_in_ - p_.face_dx; break;
        default: return false;
    }
    x = ox_ + nx_ * s, y = oy_ + ny_ * s, z = zs_;
    return true;
}

void Transect::feed(bool ok, float z) {
    ++res_.probes;
    if (!ok || !std::isfinite(z) || z > zs_ + 0.01f) z = NAN;
    switch (phase_) {
        case 0:
            z_[static_cast<size_t>(k_++)] = z;
            if (k_ >= n_) analyse();
            break;
        case 1:
        case 3: bisect_step(z); break;
        case 2: face_out(z); break;
        case 4: face_in(z); break;
        default: break;
    }
}

void Transect::finish(TResult::Why why) {
    res_.why = why;
    phase_ = 5;
}

void Transect::analyse() {
    int fin = 0;
    for (float v : z_) fin += std::isfinite(v) ? 1 : 0;
    if (static_cast<float>(fin) < p_.min_valid * static_cast<float>(n_)) return finish(TResult::fail);
    // the top: highest sample in the inner part (up to 0.45 m past the expected edge)
    int km = -1;
    for (int k = 0; k < n_; ++k) {
        const float v = z_[static_cast<size_t>(k)];
        if (!std::isfinite(v) || s_[static_cast<size_t>(k)] > 0.45f) continue;
        if (km < 0 || v > z_[static_cast<size_t>(km)]) km = k;
    }
    if (km < 0) return finish(TResult::no_top);
    const float top = z_[static_cast<size_t>(km)];
    res_.top = top;
    auto zt = [&](int k) { return z_[static_cast<size_t>(k)]; };
    auto is_top = [&](float v) { return std::isfinite(v) && v >= top - p_.top_tol; };
    auto below = [&](float v) { return std::isfinite(v) && v < top - p_.lip_drop; };
    int r0 = km, r1 = km;
    while (r0 > 0 && is_top(zt(r0 - 1))) --r0;
    while (r1 + 1 < n_ && is_top(zt(r1 + 1))) ++r1;
    int ko = -1;
    for (int k = r1 + 1; k < n_; ++k)
        if (below(zt(k))) {
            ko = k;
            break;
        }
    if (ko < 0) return finish(TResult::no_drop);
    // the ground the face stands on: lowest sample within ground_win past the first drop (a second drop further out,
    // e.g. a freeway deck's edge 0.5 m behind its parapet, is not this feature's height)
    float g = INFINITY;
    for (int k = ko; k < n_; ++k)
        if (std::isfinite(zt(k)) && s_[static_cast<size_t>(k)] - s_[static_cast<size_t>(ko)] <= p_.ground_win)
            g = std::min(g, zt(k));
    res_.ground_out = g;
    const float H = top - g;
    if (H < p_.h_min || H > p_.h_max) return finish(TResult::height);
    first_below_out_ = s_[static_cast<size_t>(ko)];
    int ki = -1;
    for (int k = r0 - 1; k >= 0; --k)
        if (below(zt(k))) {
            ki = k;
            break;
        }
    if (ki >= 0) {
        first_below_in_ = s_[static_cast<size_t>(ki)];
        float gi = INFINITY;
        for (int k = 0; k <= ki; ++k)
            if (std::isfinite(zt(k)) && s_[static_cast<size_t>(ki)] - s_[static_cast<size_t>(k)] <= p_.ground_win)
                gi = std::min(gi, zt(k));
        res_.ground_in = gi;
        in_lo_ = s_[static_cast<size_t>(r0)];      // inner bracket: top side
        in_hi_ = s_[static_cast<size_t>(r0 - 1)];  // and the sample before it
    }
    lo_ = s_[static_cast<size_t>(r1)];
    hi_ = s_[static_cast<size_t>(r1 + 1)];
    bis_left_ = p_.bisect;
    phase_ = 1;
    if (bis_left_ <= 0) bisect_step(NAN);
}

void Transect::bisect_step(float z) {
    const float top = res_.top;
    if (bis_left_ > 0) {
        if (std::isfinite(z) && z >= top - p_.top_tol) {
            lo_ = cur_;
        } else {
            hi_ = cur_;
            if (std::isfinite(z) && z < top - p_.lip_drop) {
                if (phase_ == 1) first_below_out_ = std::min(first_below_out_, cur_);
                else first_below_in_ = std::max(first_below_in_, cur_);
            }
        }
        --bis_left_;
    }
    if (bis_left_ > 0) return;
    auto zt = [&](int k) { return z_[static_cast<size_t>(k)]; };
    if (phase_ == 1) {
        const float edge = lo_;
        if (first_below_out_ - edge > p_.sharp) return finish(TResult::soft);
        for (int k = 0; k < n_; ++k) {  // nothing rises to the lip again just beyond the edge
            const float s = s_[static_cast<size_t>(k)];
            if (s <= first_below_out_ || s - edge > p_.closed_band) continue;
            if (std::isfinite(zt(k)) && zt(k) >= top - p_.lip_drop) return finish(TResult::closed);
        }
        res_.s_out = edge;
        phase_ = 2;  // face probe
        return;
    }
    // phase 3: the inner edge
    const float edge = lo_;
    bool ok = edge - first_below_in_ <= p_.sharp;
    for (int k = 0; k < n_ && ok; ++k) {
        const float s = s_[static_cast<size_t>(k)];
        if (s >= first_below_in_ || edge - s > p_.closed_band) continue;
        if (std::isfinite(zt(k)) && zt(k) >= top - p_.lip_drop) ok = false;
    }
    if (!ok) {
        res_.ground_in = NAN;
        return finish(TResult::ok);
    }
    edge_in_ = edge;
    phase_ = 4;
}

// The face below the edge must be steep: face_dx beyond the edge the surface is at least min(face_dz, 0.7 H) down
// (a vertical ledge side, a barrier's upper face). A bank / quarter-pipe top (a slope falling away, ~60 deg) fails:
// a strip there would put a vertical side in the transition (the 0.8.7 bowl-lip bump).
bool Transect::face_ok(float z, float ground) const {
    const float H = res_.top - ground;
    const float need = std::min(p_.face_dz, 0.7f * H);
    return !std::isfinite(z) || z <= res_.top - need;  // nothing there (a gap) counts as a drop
}

void Transect::face_out(float z) {
    if (!face_ok(z, res_.ground_out)) return finish(TResult::soft);
    if (std::isfinite(in_lo_)) {
        lo_ = in_lo_;
        hi_ = in_hi_;
        bis_left_ = p_.bisect;
        phase_ = 3;
        if (bis_left_ <= 0) bisect_step(NAN);
        return;
    }
    finish(TResult::ok);
}

void Transect::face_in(float z) {
    if (face_ok(z, res_.ground_in)) res_.s_in = edge_in_;
    else res_.ground_in = NAN;
    finish(TResult::ok);
}

// ---- features ----------------------------------------------------------------------------------------------------

std::vector<Feature> assemble(const Candidate& c, const std::vector<TransectPlan>& plan, const std::vector<TResult>& res,
                              const Params& p) {
    std::vector<Feature> out;
    const size_t n = std::min(plan.size(), res.size());
    size_t i = 0;
    while (i < n) {
        if (!res[i].valid()) {
            ++i;
            continue;
        }
        size_t j = i + 1;
        while (j < n && res[j].valid()) {
            const float da = std::fabs(plan[j].t - plan[j - 1].t);
            if (std::fabs(res[j].top - res[j - 1].top) > p.cont_dz + p.max_slope * da) break;
            auto acr = [&](size_t k) {  // the edge's offset across the candidate line (extension origins drift)
                return (plan[k].ox - c.ox) * c.nx + (plan[k].oy - c.oy) * c.ny + res[k].s_out;
            };
            if (std::fabs(acr(j) - acr(j - 1)) > p.cont_lat + 0.3f * da) break;
            ++j;
        }
        // run [i, j)
        uint32_t ridge_n = 0, cnt = static_cast<uint32_t>(j - i);
        float wmin = INFINITY, wsum = 0, hsum = 0, gsum = 0;
        for (size_t k = i; k < j; ++k) {
            hsum += res[k].top - res[k].ground_out;
            gsum += res[k].ground_out;
            if (std::isfinite(res[k].s_in)) {
                const float w = res[k].s_out - res[k].s_in;
                wmin = std::min(wmin, w);
                if (w <= p.strip_max) ++ridge_n, wsum += w;
            }
        }
        const bool ridge = ridge_n * 10 >= cnt * 7 && ridge_n >= 2;
        Feature f;
        f.type = ridge ? 0 : 1;
        f.h = hsum / static_cast<float>(cnt);
        f.ground = gsum / static_cast<float>(cnt);
        std::vector<P3> pts;
        if (ridge) {
            f.w = wsum / static_cast<float>(ridge_n);
            for (size_t k = i; k < j; ++k) {
                if (!std::isfinite(res[k].s_in) || res[k].s_out - res[k].s_in > p.strip_max) continue;
                const float s = 0.5f * (res[k].s_out + res[k].s_in);
                pts.push_back({plan[k].ox + c.nx * s, plan[k].oy + c.ny * s, res[k].top});
            }
            f.open = 3;
        } else {
            f.w = std::min(p.strip_w, std::isfinite(wmin) ? std::max(0.05f, wmin) : p.strip_w);
            for (size_t k = i; k < j; ++k) {
                const float s = res[k].s_out - 0.5f * f.w;
                pts.push_back({plan[k].ox + c.nx * s, plan[k].oy + c.ny * s, res[k].top});
            }
        }
        f.transects = static_cast<uint16_t>(cnt);
        i = j;
        if (pts.size() < 2) continue;
        f.len = plan_len(pts);
        if (f.len < p.min_len) continue;
        f.line = simplify(pts, p.simplify);
        if (!ridge) {
            float ux = 0, uy = 0;
            dir_of(f.line, ux, uy);
            f.open = (c.nx * -uy + c.ny * ux) > 0 ? 1 : 2;  // the drop side: left (bit 0) or right (bit 1)
        }
        out.push_back(std::move(f));
    }
    return out;
}

// ---- CandRun ------------------------------------------------------------------------------------------------------

void CandRun::begin(const Candidate& c, const Params& p) {
    c_ = c;
    p_ = p;
    plan_ = plan_transects(c, p);
    res_.clear();
    zs_.clear();
    for (const TransectPlan& tp : plan_) zs_.push_back(zstart_at(tp.t));
    idx_ = 0;
    stage_ = 0;
    ext_left_ = 0;
    last_ = 0;
    active_ = false;
    probes_ = ext_n_ = 0;
}

float CandRun::zstart_at(float t) const {
    float z = -INFINITY;
    for (const P3& q : c_.pts) {
        const float tq = (q.x - c_.ox) * c_.ux + (q.y - c_.oy) * c_.uy;
        if (std::fabs(tq - t) <= 0.75f) z = std::max(z, q.z);
    }
    return (std::isfinite(z) ? z : c_.top_est) + p_.probe_up;
}

bool CandRun::start_next() {
    const int ext_steps = std::max(0, static_cast<int>(std::ceil(p_.ext_max / std::max(0.05f, p_.along))));
    for (;;) {
        if (stage_ == 0) {
            if (idx_ < plan_.size()) {
                res_.push_back(TResult{});
                tr_.begin(plan_[idx_].ox, plan_[idx_].oy, c_.nx, c_.ny, zs_[idx_], p_);
                ++idx_;
                return active_ = true;
            }
            stage_ = 1;
            ext_left_ = ext_steps;
            last_ = plan_.empty() ? 0 : plan_.size() - 1;  // the far end (largest t)
            continue;
        }
        if (stage_ == 1 || stage_ == 2) {
            if (!res_.empty() && ext_left_ > 0 && res_[last_].valid()) {
                const float dt = stage_ == 1 ? p_.along : -p_.along;
                const TransectPlan& from = plan_[last_];
                TransectPlan tp{from.ox + c_.ux * dt, from.oy + c_.uy * dt, from.t + dt};
                // follow the edge: shift the origin by the last offset drift (keeps the edge near s = 0)
                const float drift = std::clamp(res_[last_].s_out, -0.25f, 0.25f);
                tp.ox += c_.nx * drift, tp.oy += c_.ny * drift;
                plan_.push_back(tp);
                zs_.push_back(res_[last_].top + p_.probe_up);
                res_.push_back(TResult{});
                last_ = plan_.size() - 1;
                --ext_left_;
                ++ext_n_;
                tr_.begin(tp.ox, tp.oy, c_.nx, c_.ny, zs_.back(), p_);
                return active_ = true;
            }
            if (stage_ == 1) {
                stage_ = 2;
                ext_left_ = ext_steps;
                last_ = 0;  // the near end (smallest planned t)
                continue;
            }
            stage_ = 3;
        }
        return active_ = false;
    }
}

bool CandRun::next(float& x, float& y, float& z) {
    if (stage_ >= 3) return false;
    if (!active_ && !start_next()) return false;
    while (!tr_.next(x, y, z)) {  // a transect that needs no (more) probes
        res_.back() = tr_.result();
        active_ = false;
        if (!start_next()) return false;
    }
    return true;
}

void CandRun::feed(bool ok, float z) {
    if (!active_) return;
    ++probes_;
    tr_.feed(ok, z);
    if (tr_.done()) {
        res_.back() = tr_.result();
        active_ = false;
    }
}

uint32_t CandRun::valid() const {
    uint32_t n = 0;
    for (const TResult& r : res_) n += r.valid() ? 1u : 0u;
    return n;
}

uint32_t CandRun::why_count(TResult::Why w) const {
    uint32_t n = 0;
    for (const TResult& r : res_) n += r.why == w ? 1u : 0u;
    return n;
}

bool CandRun::covered(float& t0, float& t1) const {
    t0 = INFINITY, t1 = -INFINITY;
    for (size_t k = 0; k < res_.size() && k < plan_.size(); ++k)
        if (res_[k].valid()) t0 = std::min(t0, plan_[k].t), t1 = std::max(t1, plan_[k].t);
    return t0 <= t1;
}

std::vector<Feature> CandRun::features() const {
    const size_t n = std::min(plan_.size(), res_.size());
    std::vector<size_t> order(n);
    for (size_t k = 0; k < n; ++k) order[k] = k;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return plan_[a].t < plan_[b].t; });
    std::vector<TransectPlan> pl;
    std::vector<TResult> rs;
    for (size_t k : order) pl.push_back(plan_[k]), rs.push_back(res_[k]);
    return assemble(c_, pl, rs, p_);
}

std::vector<uint64_t> covered_keys(const Candidate& c, float t0, float t1, float step) {
    std::vector<uint64_t> out;
    const float pad = 0.75f;
    const float ax = c.ox + c.ux * t0, ay = c.oy + c.uy * t0, bx = c.ox + c.ux * t1, by = c.oy + c.uy * t1;
    const int i0 = static_cast<int>(std::floor((std::min(ax, bx) - pad) / step));
    const int i1 = static_cast<int>(std::ceil((std::max(ax, bx) + pad) / step));
    const int j0 = static_cast<int>(std::floor((std::min(ay, by) - pad) / step));
    const int j1 = static_cast<int>(std::ceil((std::max(ay, by) + pad) / step));
    for (int j = j0; j <= j1; ++j)
        for (int i = i0; i <= i1; ++i) {
            const float x = static_cast<float>(i) * step - c.ox, y = static_cast<float>(j) * step - c.oy;
            const float t = x * c.ux + y * c.uy, a = x * c.nx + y * c.ny;
            if (t < t0 - 0.3f || t > t1 + 0.3f || std::fabs(a) > 0.6f) continue;
            for (int dd = -1; dd <= 1; ++dd) out.push_back(point_key(i, j, (c.dir + dd + 8) & 7));
        }
    return out;
}

uint32_t merge(std::vector<Feature>& f, const Params& p) {
    uint32_t dropped = 0;
    // duplicates
    std::vector<uint8_t> dead(f.size(), 0);
    for (size_t a = 0; a < f.size(); ++a) {
        if (dead[a]) continue;
        for (size_t b = a + 1; b < f.size() && !dead[a]; ++b) {
            if (dead[b]) continue;
            // cheap reject: bounding boxes
            float ax0 = INFINITY, ay0 = INFINITY, ax1 = -INFINITY, ay1 = -INFINITY;
            for (const P3& q : f[a].line) ax0 = std::min(ax0, q.x), ay0 = std::min(ay0, q.y), ax1 = std::max(ax1, q.x), ay1 = std::max(ay1, q.y);
            float bx0 = INFINITY, by0 = INFINITY, bx1 = -INFINITY, by1 = -INFINITY;
            for (const P3& q : f[b].line) bx0 = std::min(bx0, q.x), by0 = std::min(by0, q.y), bx1 = std::max(bx1, q.x), by1 = std::max(by1, q.y);
            const float pad = 1.0f;
            if (ax1 + pad < bx0 || bx1 + pad < ax0 || ay1 + pad < by0 || by1 + pad < ay0) continue;
            const float ab = lip_cover(f[a], f[b], p), ba = lip_cover(f[b], f[a], p);
            if (ab < 0.6f && ba < 0.6f) {
                // partial overlap of the same edge (pieces refined from different lattice passes): union
                if ((ab < 0.15f && ba < 0.15f) || f[a].type != f[b].type || std::fabs(f[a].w - f[b].w) > 0.05f) continue;
                Feature fb = f[b];
                float aux = 0, auy = 0, bux = 0, buy = 0;
                dir_of(f[a].line, aux, auy);
                dir_of(fb.line, bux, buy);
                if (aux * bux + auy * buy < 0) reverse_feature(fb), bux = -bux, buy = -buy;
                if (fb.open != f[a].open) continue;
                const P3 o = f[a].line.front();
                auto proj = [&](const P3& q) { return (q.x - o.x) * aux + (q.y - o.y) * auy; };
                const float a0 = proj(f[a].line.front()), a1 = proj(f[a].line.back());
                std::vector<P3> pts;
                for (const P3& q : fb.line)
                    if (proj(q) < a0 - 0.05f) pts.push_back(q);
                pts.insert(pts.end(), f[a].line.begin(), f[a].line.end());
                for (const P3& q : fb.line)
                    if (proj(q) > a1 + 0.05f) pts.push_back(q);
                Feature u = f[a];
                u.line = simplify(pts, p.simplify);
                u.len = plan_len(u.line);
                u.transects = static_cast<uint16_t>(std::min(65535, f[a].transects + fb.transects));
                u.w = 0.5f * (f[a].w + fb.w);
                f[a] = std::move(u);
                dead[b] = 1;
                ++dropped;
                continue;
            }
            size_t lose;
            if (ab >= 0.6f && ba >= 0.6f) lose = f[a].transects >= f[b].transects ? b : a;
            else lose = ab >= 0.6f ? a : b;  // a's lips lie on b's: a adds nothing
            dead[lose] = 1;
            ++dropped;
        }
    }
    std::vector<Feature> keep;
    for (size_t k = 0; k < f.size(); ++k)
        if (!dead[k]) keep.push_back(std::move(f[k]));
    f.swap(keep);
    // end-to-end joins
    const float cos_tol = std::cos(p.dup_deg * 3.14159265f / 180.0f);
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t a = 0; a < f.size() && !changed; ++a) {
            for (size_t b = 0; b < f.size() && !changed; ++b) {
                if (a == b || f[a].type != f[b].type || std::fabs(f[a].w - f[b].w) > 0.05f) continue;
                for (int rev = 0; rev < 4 && !changed; ++rev) {  // either end of a meets either end of b
                    Feature fa = f[a], fb = f[b];
                    if (rev & 2) reverse_feature(fa);
                    if (rev & 1) reverse_feature(fb);
                    if (fb.open != fa.open) continue;
                    const P3 e = fa.line.back(), s = fb.line.front();
                    if (std::fabs(e.z - s.z) > 2.0f * p.dup_dz + 0.5f * std::hypot(e.x - s.x, e.y - s.y)) continue;
                    float aux = 0, auy = 0, bux = 0, buy = 0;
                    dir_of(fa.line, aux, auy);
                    dir_of(fb.line, bux, buy);
                    if (aux * bux + auy * buy < cos_tol) continue;
                    // b starts at most join_gap past a's end, or overlaps it (up to 3 m back), on a's line
                    const size_t na = fa.line.size();
                    const P3 e0 = fa.line[na - 2];
                    float lx = e.x - e0.x, ly = e.y - e0.y;
                    const float ll = std::hypot(lx, ly);
                    if (ll < 1e-4f) continue;
                    lx /= ll, ly /= ll;
                    const float along = (s.x - e.x) * lx + (s.y - e.y) * ly;
                    const float lateral = std::fabs((s.x - e.x) * -ly + (s.y - e.y) * lx);
                    if (along > p.join_gap || along < -3.0f || lateral > 1.5f * p.dup_m) continue;
                    if (along < 0 && std::hypot(fb.line.back().x - e.x, fb.line.back().y - e.y) < 0.05f) continue;
                    Feature j = fa;
                    for (const P3& q : fb.line)  // b's points past a's end
                        if ((q.x - e.x) * lx + (q.y - e.y) * ly > 0.05f) j.line.push_back(q);
                    if (j.line.size() == na) continue;  // b lies inside a (the duplicate pass keeps such pairs apart)
                    j.line = simplify(j.line, p.simplify);
                    j.len = plan_len(j.line);
                    j.transects = static_cast<uint16_t>(std::min(65535, fa.transects + fb.transects));
                    j.h = 0.5f * (fa.h + fb.h);
                    j.ground = 0.5f * (fa.ground + fb.ground);
                    j.w = 0.5f * (fa.w + fb.w);
                    f[a] = std::move(j);
                    f.erase(f.begin() + static_cast<std::ptrdiff_t>(b));
                    changed = true;
                }
            }
        }
    }
    return dropped;
}

}  // namespace edges_core
