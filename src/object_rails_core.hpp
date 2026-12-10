// vise-skate: user-authored rails / collision per world object, the pure part (2026-12-09 rail-editor).
// No VISE, no natives, no Windows: parsing of object_rails.json, model -> world transforms, collision primitives as
// triangles, the review.json writer. Unit-tested by tests/object_rails_test.cpp (standalone). See object_rails.hpp,
// PORT.md section 41 and code/brain/world/skate/COLLISION.md 3.7 (reusable by other plugins: no skate dependency).
//
// object_rails.json (written by code/tools/skate-rail-editor/serve.py; "placed" by gen_skate_object_rails.py expand):
//   {"format": 1,
//    "models": {"0x<model key 64>": {"name": "...", "static": true, "replace_auto": false,
//                 "rails": [{"name": "...", "kind": "rail" | "lip", "side": "auto" | "left" | "right" | "both",
//                            "width": 0.05, "points": [[x, y, z], ...]}],          // model space
//                 "collision": [prim, ...]}},                                     // model space
//    "world": [rail, ...], "world_collision": [prim, ...],                        // world space (map geometry)
//    "placed": [{"model": "0x...", "pos": [x, y, z], "quat": [x, y, z, w], "scale": [sx, sy, sz]}, ...]}
//   prim: {"type": "box" | "wedge", "center": [x, y, z], "half": [hx, hy, hz], "quat": [x, y, z, w]}
//         {"type": "quad", "points": [[x, y, z] x 3 or 4]}
//   wedge: the box's top face slopes from z = -hz at local y = -hy up to z = +hz at y = +hy (a kicker / ramp).
//   side (lips): the side that drops away, seen along the travel a -> b in plan (left = (-dy, dx)); rails are open on
//   both sides.
#pragma once

#include "mini_json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <vector>

namespace orails {

using V3 = std::array<float, 3>;

struct RailDef {
    std::string name;
    uint8_t profile = 0;    // 0 tube ("rail"), 1 ledge edge ("lip")
    uint8_t open_side = 3;  // bit 0 left open, bit 1 right open
    float width = 0.05f;
    std::vector<V3> pts;
};

enum PrimType : uint8_t { kBox = 0, kWedge = 1, kQuad = 2 };

struct PrimDef {
    uint8_t type = kBox;
    V3 c{0, 0, 0}, h{0.5f, 0.5f, 0.5f};
    float q[4] = {0, 0, 0, 1};
    std::vector<V3> pts;  // quad
};

struct ModelDef {
    uint64_t key = 0;
    std::string name;
    bool is_static = true;
    bool replace_auto = false;
    std::vector<RailDef> rails;
    std::vector<PrimDef> prims;
};

struct Placement {
    uint64_t model = 0;
    float pos[3] = {0, 0, 0};
    float q[4] = {0, 0, 0, 1};
    float s[3] = {1, 1, 1};
};

struct Doc {
    std::unordered_map<uint64_t, ModelDef> models;
    std::vector<RailDef> world;
    std::vector<PrimDef> world_prims;
    std::vector<Placement> placed;
    uint32_t bad_rails = 0, bad_prims = 0, bad_placed = 0;
};

// ---- math ---------------------------------------------------------------------------------------------------------

// v rotated by the unit quaternion q (x, y, z, w).
inline V3 qrot(const float q[4], const V3& v) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float cx = y * v[2] - z * v[1], cy = z * v[0] - x * v[2], cz = x * v[1] - y * v[0];
    const float ccx = y * cz - z * cy, ccy = z * cx - x * cz, ccz = x * cy - y * cx;
    return {v[0] + 2 * (w * cx + ccx), v[1] + 2 * (w * cy + ccy), v[2] + 2 * (w * cz + ccz)};
}

// Entity pose as the plugin reads it: origin + model axes in world (right, forward, up; scale included), i.e.
// GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(e, (1,0,0)) - origin etc. (world_dynamic.cpp make_body).
struct Pose {
    float o[3] = {0, 0, 0};
    float ax[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
};

inline V3 to_world(const Pose& p, const V3& v) {
    V3 w;
    for (int k = 0; k < 3; ++k) w[k] = p.o[k] + p.ax[0][k] * v[0] + p.ax[1][k] * v[1] + p.ax[2][k] * v[2];
    return w;
}

inline Pose pose_of(const Placement& pl) {
    Pose p;
    for (int k = 0; k < 3; ++k) p.o[k] = pl.pos[k];
    for (int a = 0; a < 3; ++a) {
        V3 e{0, 0, 0};
        e[a] = pl.s[a];
        const V3 r = qrot(pl.q, e);
        for (int k = 0; k < 3; ++k) p.ax[a][k] = r[k];
    }
    return p;
}

inline bool finite3(const V3& v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

// Collision primitive -> triangles (9 floats each, CCW seen from outside; quads face up), in the prim's space.
inline void prim_tris(const PrimDef& p, std::vector<float>& out) {
    auto put = [&](const V3& a, const V3& b, const V3& c, const V3& ref) {
        const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        const float m[3] = {(a[0] + b[0] + c[0]) / 3 - ref[0], (a[1] + b[1] + c[1]) / 3 - ref[1], (a[2] + b[2] + c[2]) / 3 - ref[2]};
        const bool flip = n[0] * m[0] + n[1] * m[1] + n[2] * m[2] < 0;
        const V3& b2 = flip ? c : b;
        const V3& c2 = flip ? b : c;
        out.insert(out.end(), {a[0], a[1], a[2], b2[0], b2[1], b2[2], c2[0], c2[1], c2[2]});
    };
    if (p.type == kQuad) {
        if (p.pts.size() < 3) return;
        // reference below the plane's centroid: up-facing (a vertical quad keeps the given winding)
        V3 cen{0, 0, 0};
        for (const V3& v : p.pts)
            for (int k = 0; k < 3; ++k) cen[k] += v[k] / static_cast<float>(p.pts.size());
        const V3 ref{cen[0], cen[1], cen[2] - 1.0f};
        put(p.pts[0], p.pts[1], p.pts[2], ref);
        if (p.pts.size() >= 4) put(p.pts[0], p.pts[2], p.pts[3], ref);
        return;
    }
    const float hx = std::fabs(p.h[0]), hy = std::fabs(p.h[1]), hz = std::fabs(p.h[2]);
    auto P = [&](float x, float y, float z) {
        const V3 r = qrot(p.q, {x, y, z});
        return V3{p.c[0] + r[0], p.c[1] + r[1], p.c[2] + r[2]};
    };
    if (p.type == kBox) {
        const V3 v[8] = {P(-hx, -hy, -hz), P(hx, -hy, -hz), P(hx, hy, -hz), P(-hx, hy, -hz),
                         P(-hx, -hy, hz),  P(hx, -hy, hz),  P(hx, hy, hz),  P(-hx, hy, hz)};
        static const int f[6][4] = {{0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4}, {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}};
        for (const auto& q : f) {
            put(v[q[0]], v[q[1]], v[q[2]], p.c);
            put(v[q[0]], v[q[2]], v[q[3]], p.c);
        }
        return;
    }
    // wedge: bottom 0-3 at -hz, top edge 4, 5 at y = +hy, z = +hz
    const V3 v[6] = {P(-hx, -hy, -hz), P(hx, -hy, -hz), P(hx, hy, -hz), P(-hx, hy, -hz), P(-hx, hy, hz), P(hx, hy, hz)};
    const V3 cen = P(0, hy / 3.0f, -hz / 3.0f);  // inside the prism
    put(v[0], v[1], v[2], cen);
    put(v[0], v[2], v[3], cen);  // bottom
    put(v[0], v[1], v[5], cen);
    put(v[0], v[5], v[4], cen);  // slope
    put(v[3], v[2], v[5], cen);
    put(v[3], v[5], v[4], cen);  // back
    put(v[0], v[3], v[4], cen);  // side -x
    put(v[1], v[2], v[5], cen);  // side +x
}

// ---- parsing ------------------------------------------------------------------------------------------------------

inline bool num3(const mini_json::Value* a, V3& out) {
    if (!a || a->kind != mini_json::Value::Array || a->arr.size() < 3) return false;
    for (int k = 0; k < 3; ++k) {
        const mini_json::Value& e = a->arr[static_cast<size_t>(k)];
        if (e.kind != mini_json::Value::Number || !std::isfinite(e.num)) return false;
        out[static_cast<size_t>(k)] = static_cast<float>(e.num);
    }
    return true;
}

inline bool num4(const mini_json::Value* a, float out[4]) {
    if (!a || a->kind != mini_json::Value::Array || a->arr.size() < 4) return false;
    for (int k = 0; k < 4; ++k) {
        const mini_json::Value& e = a->arr[static_cast<size_t>(k)];
        if (e.kind != mini_json::Value::Number || !std::isfinite(e.num)) return false;
        out[k] = static_cast<float>(e.num);
    }
    return true;
}

inline uint64_t parse_key(const std::string& s) { return std::strtoull(s.c_str(), nullptr, 0); }

inline bool parse_rail(const mini_json::Value& o, RailDef& r) {
    if (o.kind != mini_json::Value::Object) return false;
    r.name = o.str_or("name", "");
    const std::string kind = o.str_or("kind", "rail");
    r.profile = kind == "lip" || kind == "ledge" || kind == "ledge-edge" ? 1 : 0;
    const std::string side = o.str_or("side", "auto");
    r.open_side = r.profile == 0 ? 3 : side == "left" ? 1 : side == "right" ? 2 : 3;
    r.width = static_cast<float>(std::clamp(o.num_or("width", 0.05), 0.02, 0.30));
    const mini_json::Value* pts = o.get("points");
    if (!pts || pts->kind != mini_json::Value::Array) return false;
    for (const mini_json::Value& p : pts->arr) {
        V3 v;
        if (!num3(&p, v)) return false;
        r.pts.push_back(v);
    }
    return r.pts.size() >= 2 && r.pts.size() <= 4096;
}

inline bool parse_prim(const mini_json::Value& o, PrimDef& p) {
    if (o.kind != mini_json::Value::Object) return false;
    const std::string t = o.str_or("type", "box");
    if (t == "quad") {
        p.type = kQuad;
        const mini_json::Value* pts = o.get("points");
        if (!pts || pts->kind != mini_json::Value::Array) return false;
        for (const mini_json::Value& e : pts->arr) {
            V3 v;
            if (!num3(&e, v)) return false;
            p.pts.push_back(v);
        }
        return p.pts.size() == 3 || p.pts.size() == 4;
    }
    if (t != "box" && t != "wedge") return false;
    p.type = t == "box" ? kBox : kWedge;
    if (!num3(o.get("center"), p.c) || !num3(o.get("half"), p.h)) return false;
    if (const mini_json::Value* q = o.get("quat")) {
        if (!num4(q, p.q)) return false;
        const float n = std::sqrt(p.q[0] * p.q[0] + p.q[1] * p.q[1] + p.q[2] * p.q[2] + p.q[3] * p.q[3]);
        if (!(n > 1e-6f)) return false;
        for (float& c : p.q) c /= n;
    }
    for (float h : p.h)
        if (!(std::fabs(h) >= 0.005f && std::fabs(h) <= 50.0f)) return false;
    return true;
}

// Parses object_rails.json. False (and err) when the text is not JSON or not an object; entries that do not parse are
// skipped and counted (bad_*).
inline bool parse_doc(const std::string& text, Doc& d, std::string& err) {
    mini_json::Value root;
    if (!mini_json::Parser(text).parse(root, err)) return false;
    if (root.kind != mini_json::Value::Object) {
        err = "top level is not an object";
        return false;
    }
    if (const mini_json::Value* ms = root.get("models"); ms && ms->kind == mini_json::Value::Object) {
        for (const auto& kv : ms->obj) {
            ModelDef m;
            m.key = parse_key(kv.first);
            if (!m.key || kv.second.kind != mini_json::Value::Object) {
                ++d.bad_rails;
                continue;
            }
            const mini_json::Value& o = kv.second;
            m.name = o.str_or("name", "");
            m.is_static = o.bool_or("static", true);
            m.replace_auto = o.bool_or("replace_auto", false);
            if (const mini_json::Value* rs = o.get("rails"); rs && rs->kind == mini_json::Value::Array)
                for (const mini_json::Value& e : rs->arr) {
                    RailDef r;
                    if (parse_rail(e, r)) m.rails.push_back(std::move(r));
                    else ++d.bad_rails;
                }
            if (const mini_json::Value* cs = o.get("collision"); cs && cs->kind == mini_json::Value::Array)
                for (const mini_json::Value& e : cs->arr) {
                    PrimDef p;
                    if (parse_prim(e, p)) m.prims.push_back(std::move(p));
                    else ++d.bad_prims;
                }
            d.models[m.key] = std::move(m);
        }
    }
    if (const mini_json::Value* ws = root.get("world"); ws && ws->kind == mini_json::Value::Array)
        for (const mini_json::Value& e : ws->arr) {
            RailDef r;
            if (parse_rail(e, r)) d.world.push_back(std::move(r));
            else ++d.bad_rails;
        }
    if (const mini_json::Value* wc = root.get("world_collision"); wc && wc->kind == mini_json::Value::Array)
        for (const mini_json::Value& e : wc->arr) {
            PrimDef p;
            if (parse_prim(e, p)) d.world_prims.push_back(std::move(p));
            else ++d.bad_prims;
        }
    if (const mini_json::Value* pl = root.get("placed"); pl && pl->kind == mini_json::Value::Array)
        for (const mini_json::Value& e : pl->arr) {
            Placement p;
            V3 pos, sc{1, 1, 1};
            if (e.kind != mini_json::Value::Object || !num3(e.get("pos"), pos) || !num4(e.get("quat"), p.q) ||
                (e.get("scale") && !num3(e.get("scale"), sc))) {
                ++d.bad_placed;
                continue;
            }
            p.model = parse_key(e.str_or("model", "0"));
            const float n = std::sqrt(p.q[0] * p.q[0] + p.q[1] * p.q[1] + p.q[2] * p.q[2] + p.q[3] * p.q[3]);
            if (!p.model || !(n > 0.5f && n < 1.5f) || !d.models.count(p.model)) {
                ++d.bad_placed;
                continue;
            }
            for (float& c : p.q) c /= n;
            for (int k = 0; k < 3; ++k) p.pos[k] = pos[static_cast<size_t>(k)], p.s[k] = sc[static_cast<size_t>(k)];
            d.placed.push_back(p);
        }
    return true;
}

// ---- JSON writer (review.json) -------------------------------------------------------------------------------------

inline void dump_string(const std::string& s, std::string& o) {
    o.push_back('"');
    for (char c : s) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') o.push_back('\\'), o.push_back(c);
        else if (c == '\n') o += "\\n";
        else if (c == '\t') o += "\\t";
        else if (u < 0x20) {
            char b[8];
            std::snprintf(b, sizeof(b), "\\u%04x", u);
            o += b;
        } else o.push_back(c);
    }
    o.push_back('"');
}

// Compact for arrays of numbers, one entry per line for the top-level "entries" list (readable diffs).
inline void dump(const mini_json::Value& v, std::string& o, int depth = 0) {
    using K = mini_json::Value;
    switch (v.kind) {
        case K::Null: o += "null"; break;
        case K::Bool: o += v.b ? "true" : "false"; break;
        case K::Number: {
            char b[40];
            if (!std::isfinite(v.num)) std::snprintf(b, sizeof(b), "null");
            else if (v.num == std::floor(v.num) && std::fabs(v.num) < 1e15) std::snprintf(b, sizeof(b), "%.0f", v.num);
            else std::snprintf(b, sizeof(b), "%.9g", v.num);
            o += b;
            break;
        }
        case K::String: dump_string(v.str, o); break;
        case K::Array: {
            o.push_back('[');
            const bool lines = depth == 1;  // the entries list
            for (size_t i = 0; i < v.arr.size(); ++i) {
                if (i) o.push_back(',');
                if (lines) o += "\n  ";
                dump(v.arr[i], o, depth + 1);
            }
            if (lines && !v.arr.empty()) o.push_back('\n');
            o.push_back(']');
            break;
        }
        case K::Object: {
            o.push_back('{');
            for (size_t i = 0; i < v.obj.size(); ++i) {
                if (i) o += ", ";
                dump_string(v.obj[i].first, o);
                o += ": ";
                dump(v.obj[i].second, o, depth + 1);
            }
            o.push_back('}');
            break;
        }
    }
}

inline mini_json::Value jnum(double d) {
    mini_json::Value v;
    v.kind = mini_json::Value::Number;
    v.num = d;
    return v;
}
inline mini_json::Value jstr(const std::string& s) {
    mini_json::Value v;
    v.kind = mini_json::Value::String;
    v.str = s;
    return v;
}
inline mini_json::Value jbool(bool b) {
    mini_json::Value v;
    v.kind = mini_json::Value::Bool;
    v.b = b;
    return v;
}
inline mini_json::Value jvec(const float* p, int n) {
    mini_json::Value v;
    v.kind = mini_json::Value::Array;
    for (int i = 0; i < n; ++i) v.arr.push_back(jnum(static_cast<double>(p[i])));
    return v;
}
inline mini_json::Value jobj() {
    mini_json::Value v;
    v.kind = mini_json::Value::Object;
    return v;
}
inline void jset(mini_json::Value& o, const char* k, mini_json::Value v) { o.obj.emplace_back(k, std::move(v)); }
inline std::string hex64(uint64_t k) {
    char b[24];
    std::snprintf(b, sizeof(b), "0x%016llX", static_cast<unsigned long long>(k));
    return b;
}

// review.json text with `entry` appended to the existing file text (`old` may be empty / not JSON: a fresh document;
// `reset` tells the caller the old text was replaced). Keeps every other key and entry as parsed.
inline std::string review_append(const std::string& old, const mini_json::Value& entry, bool& reset, size_t& count) {
    mini_json::Value root;
    std::string err;
    reset = false;
    if (old.empty() || !mini_json::Parser(old).parse(root, err) || root.kind != mini_json::Value::Object) {
        reset = !old.empty();
        root = jobj();
        jset(root, "format", jnum(1));
    }
    mini_json::Value* list = nullptr;
    for (auto& kv : root.obj)
        if (kv.first == "entries") list = &kv.second;
    if (!list || list->kind != mini_json::Value::Array) {
        if (list) *list = mini_json::Value{};
        else {
            root.obj.emplace_back("entries", mini_json::Value{});
            list = &root.obj.back().second;
        }
        list->kind = mini_json::Value::Array;
    }
    list->arr.push_back(entry);
    count = list->arr.size();
    std::string o;
    dump(root, o, 0);
    o.push_back('\n');
    return o;
}

}  // namespace orails
