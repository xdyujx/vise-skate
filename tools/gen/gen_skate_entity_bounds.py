"""Exact collision templates for vise-skate's dynamic bodies: cars and dynamic props (2026-12-09).

vise-skate sends nearby cars, peds and dynamic props to the SK8V runtime as SvDynamicBody records keyed by the low 32
bits of the entity's model key. The runtime (code/SK8V/rust/skatev-runtime/src/dynamic.rs, Templates::triangles)
loads `<world_cache with extension "prop-models">/<low32 %08x>.svwc` once per model and uses its triangles (model
space, transformed by the entity's live axes) instead of the fallback box. This tool writes those templates from the
game's own fragment bounds, offline, locally (never shipped):

  <out>/<key64 %016X>.svwc    SVWC v2 (raw records; read by svwc::Cache::read_all: magic, version 2, tile size, tile
                              count, record count, tile table, then 40-byte records 9 x f32 + u8 material + 3 pad)
  <out>/<key64 %016X>.rails   grindable lips in model space, one per line: ax ay az bx by bz (metres)
  <out>/index.tsv             key64, low32, name, class, triangles before / after, pieces, rails, bbox, source
  <out>/gen.log               this run's per-model lines

vise-skate (entity_bounds.cpp) copies every <key64>.svwc to the runtime's template folder as <low32>.svwc at plugin
start, and turns the .rails lines into live grind rails for entities that stand still.

Evidence (2026-12-09):
  - Model key = archive entry name64 [static + game log]: GET_ENTITY_MODEL returns the 64-bit MurmurHash3_x64_128 low
    half of the model name (VISE ecs reference: qword [archetype+0x60]); the archives name entries with the same
    hash of the file name without its extension. All 201 non-ped model hashes the runtime logged in game ("dynamic
    model xxxxxxxx: exact bound unavailable", skatev-runtime.log 2026-12-08) match the low 32 bits of the name64 of a
    `<model>.zft` (e.g. stanier, emperor, packer, bulldozer, kayak, eboost).
  - Fragment bounds: the zbn.py phBound decoder (validated in game against ss_24 props, notes 2026-12-08-zbn-bounds-
    format.md) applies to the composite embedded in a vehicle `.zft`; vehicles add child type 8 = a wheel disc
    (thin along local x; radius = the y / z half extent) [static: stanier.zft, 8 of 58 children, 4 pairs at the wheel
    positions, inner 0.15 m (hub) and outer 0.33 m (tyre)].
  - Every vehicle child carries the same type / include flags (0x3e / 0x2007f33e40), so the flags cannot tell the
    body from helper shapes. A box child enclosing most of the vehicle (stanier child 9: 2.0 x 5.2 x 1.3 m) would
    turn the car back into a box: a box whose volume exceeds BOX_ENVELOPE of the other pieces' union box is dropped
    (logged per model) [guess: a broad-phase / damage helper].

Shapes: convex pieces (type 4 geometry, boxes, round primitives tessellated) are rebuilt as convex hulls; pieces fully
inside another hull are dropped; while the model is over --budget triangles, the densest hull (faces per metre of
size: wheels and small parts first) has its vertices clustered on a growing grid (capped at MAX_CELL and a quarter of
its size) and is rebuilt (convexity kept); a model that cannot reach the budget that way stays over it (logged). BVH geometry (type 5) keeps its triangles.

Rails: convex hull edges that are near horizontal (rise <= 20 %), at least --rail-min long, between an upward face
(normal z >= 0.6) and a face that drops away (normal z < 0.6, dihedral >= 25 deg), in the upper 60 % of the
model's height, with nothing of the model just
above or beside them (lifted / pushed sample points outside every hull), chained when collinear: roof edges, hood /
boot edges, divider tops. Props also get one ridge rail along a long narrow top (width <= 0.5 m, length >= 3 x width):
the centre line of the up-facing triangles within 4 cm of the top; parallel twin edges beside it are dropped.

Marked models (2026-12-09 dynobj): vise-skate's Review page "Mark aimed object" appends the aimed model to
<out>/marked.tsv (key64, name, time, dims, source); this tool builds those keys as class 'prop' (a key indexed with
another class is rebuilt), and writes <out>/names.tsv (key64, name) for the plugin's aim cursor and logs.
--marked-only builds only the marked keys (fast, after marking in game; restart the game to load them).

Run:
  python -I tools/gen/gen_skate_entity_bounds.py [--out DIR] [--wanted FILE] [--vehicles]
         [--names a,b,...] [--no-props] [--marked-only] [--budget 700] [--rail-min 0.6] [--force]
Defaults: --out <VISE folder>/plugins/skate/cache/bounds (VISE_SKATE_BIN; unset: generated/world/bounds), --wanted <out>/wanted.txt (written
by the plugin: models it met without a template), roadside props on (barriers / bollards / construction / cones; --no-props turns them off).
--vehicles adds every base vehicle fragment (a name with no '_' in a vehicles_*.rpf).
"""
import argparse
import math
import os
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import zbn  # noqa: E402

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import skate_paths as P  # noqa: E402  (game dump, vicerpf, generated/ paths: setup.ps1)
ROOT = P.WORKROOT  # extraction caches live under generated/work
VICERPF = P.VICERPF
GAME = P.GAME
EXTRACT = os.path.join(ROOT, 'extracted')
AN = os.path.join(ROOT, 'extracted', '_analysis', 'entity_bounds')
DEFAULT_OUT = os.path.join(P.BIN, 'plugins', 'skate', 'cache', 'bounds') if P.BIN else os.path.join(P.GEN, 'world',
                           'bounds')

PROP_ARCHIVES = ('am_barriers.rpf', 'am_bollards.rpf', 'am_construction.rpf', 'am_benches.rpf',  # 2026-12-09: + benches
                 'am_bins.rpf', 'am_fence_wire.rpf', 'am_fencetech_wire.rpf', 'am_fencetech_wood.rpf',
                 'am_fencetech_metal.rpf')  # 2026-12-09 dynobj: bins, fences
PROP_WORDS = ('barrier', 'cone', 'roadblock', 'divider', 'bollard', 'barricade', 'jersey', 'sawhorse', 'roadwork', 'bench',
              'fence', 'trashcan', 'dumpster', 'hydrant', '_bin_')  # 2026-12-09 dynobj: + fences, bins, hydrants
BOX_ENVELOPE = 0.5      # a box child with more volume than this share of the other pieces' union box is dropped
MAX_CELL = 0.12        # clustering never moves a vertex more than about this (keeps roofs and tops in place)
MIN_PIECE = 0.06        # pieces smaller than this in every axis are dropped (hinges, lamp markers)
T_WHEEL = 8
T_HEX8 = 13  # 8-corner convex box (zbn.ROUND lists it for find_root; walk reads its corners)
DECODER = 'decoder 2026-12-10'  # in index.tsv's header; an index without it is rebuilt (same string as bounds.rs)

M64 = (1 << 64) - 1


# ---- MurmurHash3 x64_128 low 64 (archive entry names, model keys); same as gen_kitcatalog.murmur64 ----
def _rotl(x, r):
    return ((x << r) | (x >> (64 - r))) & M64


def _fmix(k):
    k ^= k >> 33
    k = (k * 0xff51afd7ed558ccd) & M64
    k ^= k >> 33
    k = (k * 0xc4ceb9fe1a85ec53) & M64
    return k ^ (k >> 33)


def name64(s):
    b = s.lower().encode()
    c1, c2 = 0x87c37b91114253d5, 0x4cf5ad432745937f
    n = len(b)
    h1 = h2 = 0
    nb = n // 16
    for i in range(nb):
        k1, k2 = struct.unpack_from('<QQ', b, i * 16)
        k1 = (k1 * c1) & M64; k1 = _rotl(k1, 31); k1 = (k1 * c2) & M64; h1 ^= k1
        h1 = _rotl(h1, 27); h1 = (h1 + h2) & M64; h1 = (h1 * 5 + 0x52dce729) & M64
        k2 = (k2 * c2) & M64; k2 = _rotl(k2, 33); k2 = (k2 * c1) & M64; h2 ^= k2
        h2 = _rotl(h2, 31); h2 = (h2 + h1) & M64; h2 = (h2 * 5 + 0x38495ab5) & M64
    t = b[nb * 16:]
    k1 = k2 = 0
    if len(t) > 8:
        k2 = int.from_bytes(t[8:], 'little'); k2 = (k2 * c2) & M64; k2 = _rotl(k2, 33); k2 = (k2 * c1) & M64; h2 ^= k2
    if t:
        k1 = int.from_bytes(t[:8], 'little'); k1 = (k1 * c1) & M64; k1 = _rotl(k1, 31); k1 = (k1 * c2) & M64; h1 ^= k1
    h1 ^= n; h2 ^= n
    h1 = (h1 + h2) & M64; h2 = (h2 + h1) & M64
    h1 = _fmix(h1); h2 = _fmix(h2)
    return (h1 + h2) & M64


# ---- vector helpers ----
def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def add(a, b): return (a[0] + b[0], a[1] + b[1], a[2] + b[2])
def mul(a, s): return (a[0] * s, a[1] * s, a[2] * s)
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def length(a): return math.sqrt(dot(a, a))


def norm(a):
    L = length(a)
    return (a[0] / L, a[1] / L, a[2] / L) if L > 1e-12 else (0.0, 0.0, 0.0)


# ---- convex hull (incremental; small point sets) ----
def convex_hull(points, eps=1e-5):
    """Faces (i, j, k) wound counterclockwise seen from outside, over a deduplicated point list. None when the points
    are degenerate (flat / collinear)."""
    pts = []
    seen = set()
    for p in points:
        k = (round(p[0], 5), round(p[1], 5), round(p[2], 5))
        if k not in seen:
            seen.add(k)
            pts.append(p)
    n = len(pts)
    if n < 4:
        return None, pts
    # initial tetrahedron: extreme points
    i0 = min(range(n), key=lambda i: pts[i][0])
    i1 = max(range(n), key=lambda i: length(sub(pts[i], pts[i0])))
    if length(sub(pts[i1], pts[i0])) < eps:
        return None, pts
    d01 = sub(pts[i1], pts[i0])
    i2 = max(range(n), key=lambda i: length(cross(d01, sub(pts[i], pts[i0]))))
    nrm = cross(d01, sub(pts[i2], pts[i0]))
    if length(nrm) < eps:
        return None, pts
    i3 = max(range(n), key=lambda i: abs(dot(nrm, sub(pts[i], pts[i0]))))
    if abs(dot(norm(nrm), sub(pts[i3], pts[i0]))) < eps:
        return None, pts
    centre = mul(add(add(pts[i0], pts[i1]), add(pts[i2], pts[i3])), 0.25)

    def oriented(a, b, c):
        nn = cross(sub(pts[b], pts[a]), sub(pts[c], pts[a]))
        return (a, b, c) if dot(nn, sub(pts[a], centre)) > 0 else (a, c, b)

    faces = [oriented(i0, i1, i2), oriented(i0, i1, i3), oriented(i0, i2, i3), oriented(i1, i2, i3)]

    def plane(f):
        a, b, c = (pts[f[0]], pts[f[1]], pts[f[2]])
        nn = cross(sub(b, a), sub(c, a))
        L = length(nn)
        if L < 1e-14:
            return (0.0, 0.0, 0.0), 0.0
        nn = mul(nn, 1.0 / L)
        return nn, dot(nn, a)

    for i in range(n):
        if i in (i0, i1, i2, i3):
            continue
        p = pts[i]
        visible = []
        for f in faces:
            nn, d = plane(f)
            if dot(nn, p) - d > eps:
                visible.append(f)
        if not visible:
            continue
        edges = {}
        for f in visible:
            for e in ((f[0], f[1]), (f[1], f[2]), (f[2], f[0])):
                if (e[1], e[0]) in edges:
                    del edges[(e[1], e[0])]
                else:
                    edges[e] = True
        vis = set(visible)
        faces = [f for f in faces if f not in vis]
        for (a, b) in edges:
            faces.append((a, b, i))
    return faces, pts


def hull_planes(faces, pts):
    out = []
    for f in faces:
        a, b, c = pts[f[0]], pts[f[1]], pts[f[2]]
        nn = norm(cross(sub(b, a), sub(c, a)))
        if nn != (0.0, 0.0, 0.0):
            out.append((nn, dot(nn, a)))
    return out


def inside(planes, p, eps):
    return all(dot(n, p) - d < -eps for n, d in planes) if planes else False


# ---- bound decode ----
class Piece:
    def __init__(self, kind, pts=None, tris=None, src=''):
        self.kind = kind          # 'convex' | 'mesh'
        self.pts = pts or []      # convex: points
        self.tris = tris or []    # mesh: triangles
        self.src = src
        self.is_box = False
        self.faces = None
        self.hpts = None
        self.planes = []

    def bbox(self):
        P = self.pts if self.kind == 'convex' else [v for t in self.tris for v in t]
        return (tuple(min(p[k] for p in P) for k in range(3)), tuple(max(p[k] for p in P) for k in range(3)))


def find_root(b):
    """The embedded composite (type 6) whose children are all decodable, wheels (type 8) included."""
    virt = len(b)
    best = None
    for o in range(0, max(0, virt - 0xB0), 16):
        if b[o + 0x10] != zbn.T_COMPOSITE:
            continue
        try:
            n, mx = zbn._u16(b, o + 0x9A), zbn._u16(b, o + 0x98)
            if not 0 < n <= mx <= 4096:
                continue
            arr = zbn._ptr(b, o + 0x70)
            if arr is None or arr + 8 * n > virt:
                continue
            kids = [zbn._ptr(b, arr + 8 * i) for i in range(n)]
            ok_types = (zbn.T_BOX, zbn.T_GEOM, zbn.T_BVH, zbn.T_COMPOSITE, T_WHEEL) + tuple(zbn.ROUND)
            if any(k is not None and (k >= virt or b[k + 0x10] not in ok_types) for k in kids):
                continue
            bmn, bmx = zbn._vec(b, o + 0x30), zbn._vec(b, o + 0x20)
            if not all(abs(v) < 1e4 for v in bmn + bmx) or any(bmx[k] < bmn[k] for k in range(3)):
                continue
            if best is None or n > best[1]:
                best = (o, n)
        except (ValueError, struct.error):
            continue
    return best[0] if best else None


def ring_points(p0, p1, r, seg=8):
    ax = sub(p1, p0)
    w = norm(ax) if length(ax) > 1e-6 else (0.0, 0.0, 1.0)
    u = norm(cross(w, (0.0, 0.0, 1.0) if abs(w[2]) < 0.9 else (1.0, 0.0, 0.0)))
    v = cross(w, u)
    out = []
    for end in (p0, p1):
        for i in range(seg):
            a = 2 * math.pi * i / seg
            out.append(add(end, add(mul(u, math.cos(a) * r), mul(v, math.sin(a) * r))))
    return out


def walk(b, o, mat, out, counts):
    t = b[o + 0x10]
    if t == zbn.T_COMPOSITE:
        arr, mats = zbn._ptr(b, o + 0x70), zbn._ptr(b, o + 0x78)
        for i in range(zbn._u16(b, o + 0x9A)):
            c = zbn._ptr(b, arr + 8 * i)
            if c is None:
                continue
            m = None
            if mats is not None:
                v = struct.unpack_from('<16f', b, mats + 0x40 * i)
                m = [v[0:3], v[4:7], v[8:11], v[12:15]]
            walk(b, c, zbn._mul(mat, m), out, counts)
        return
    mn, mx = zbn._vec(b, o + 0x30), zbn._vec(b, o + 0x20)
    counts[t] = counts.get(t, 0) + 1
    if t in (zbn.T_GEOM, zbn.T_BVH):
        p = zbn.Part()
        zbn._geometry(b, o, mat, p)
        if t == zbn.T_GEOM:
            pts = [v for (pt, d) in p.polys if pt == zbn.P_TRI for v in (p.verts[i] for i in d['v'])]
            extra = [x for (pt, d) in p.polys if pt != zbn.P_TRI for x in d['v']]
            if extra or not pts:
                pts = list(p.verts)
            out.append(Piece('convex', pts=pts, src='geom'))
        else:
            tris = [tl[:3] for tl in zbn.triangles([p], seg=8)]
            out.append(Piece('mesh', tris=tris, src='bvh'))
    elif t == zbn.T_BOX:
        corners = [zbn._xf(mat, (x, y, z)) for x in (mn[0], mx[0]) for y in (mn[1], mx[1]) for z in (mn[2], mx[2])]
        pc = Piece('convex', pts=corners, src='box')
        pc.is_box = True
        out.append(pc)
    elif t == T_WHEEL:
        # wheel disc: axis local x, radius = y / z half extent [static, stanier.zft]
        cy, cz = (mn[1] + mx[1]) * 0.5, (mn[2] + mx[2]) * 0.5
        r = max(mx[1] - mn[1], mx[2] - mn[2]) * 0.5
        a, c = zbn._xf(mat, (mn[0], cy, cz)), zbn._xf(mat, (mx[0], cy, cz))
        out.append(Piece('convex', pts=ring_points(a, c, r), src='wheel'))
    elif t == T_HEX8:
        # 2026-12-10: not round: 8 corners (vec4, w = flags) inline at +0x70 (see vise-skate-gen bounds.rs T_HEX8)
        pts = [zbn._xf(mat, struct.unpack_from('<3f', b, o + 0x70 + 16 * i)) for i in range(8)]
        out.append(Piece('convex', pts=pts, src='hex8'))
    elif t in zbn.ROUND:
        cx, cy, cz = [(mn[k] + mx[k]) * 0.5 for k in range(3)]
        r, hy = (mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5
        if t == 0:
            pts = [zbn._xf(mat, add((cx, cy, cz), mul(d, r))) for d in
                   ((1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1),
                    (.7, .7, 0), (-.7, .7, 0), (.7, -.7, 0), (-.7, -.7, 0))]
        else:
            h = max(0.0, hy - r) if t == 1 else hy
            a, c = zbn._xf(mat, (cx, cy - h, cz)), zbn._xf(mat, (cx, cy + h, cz))
            pts = ring_points(a, c, r)
            if t == 1:  # capsule: cap tips
                w = norm(sub(c, a)) if length(sub(c, a)) > 1e-6 else (0.0, 1.0, 0.0)
                pts += [sub(a, mul(w, r)), add(c, mul(w, r))]
        out.append(Piece('convex', pts=pts, src='round%d' % t))
    else:
        raise ValueError('bound type %d at %#x not decoded' % (t, o))


# ---- shapes ----
def tri_count_raw(pieces):
    n = 0
    for p in pieces:
        if p.kind == 'mesh':
            n += len(p.tris)
        else:
            f, _ = convex_hull(p.pts)
            n += len(f) if f else 0
    return n


def cluster(pts, cell):
    if cell <= 0:
        return pts
    cells = {}
    for p in pts:
        k = (math.floor(p[0] / cell), math.floor(p[1] / cell), math.floor(p[2] / cell))
        s = cells.setdefault(k, [0.0, 0.0, 0.0, 0])
        s[0] += p[0]; s[1] += p[1]; s[2] += p[2]; s[3] += 1
    return [(s[0] / s[3], s[1] / s[3], s[2] / s[3]) for s in cells.values()]


def build_hulls(pieces, cell):
    total = 0
    for p in pieces:
        if p.kind != 'convex':
            total += len(p.tris)
            continue
        pts = cluster(p.pts, cell) if cell > 0 else p.pts
        f, hp = convex_hull(pts)
        if not f and cell > 0:
            f, hp = convex_hull(p.pts)
        p.faces, p.hpts = f, hp
        p.planes = hull_planes(f, hp) if f else []
        total += len(f) if f else 0
    return total


def make_template(pieces, budget, log):
    union = None
    nb = [p for p in pieces if not p.is_box]
    if len(nb) >= 3:
        boxes = [p.bbox() for p in nb]
        lo = [min(b_[0][k] for b_ in boxes) for k in range(3)]
        hi = [max(b_[1][k] for b_ in boxes) for k in range(3)]
        union = (hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2])
        ulo, uhi = lo, hi
    kept = []
    dropped_env = dropped_small = 0
    for p in pieces:
        mn, mx = p.bbox()
        ext = [mx[k] - mn[k] for k in range(3)]
        if max(ext) < MIN_PIECE:
            dropped_small += 1
            continue
        # 2026-12-10: an envelope also encloses the other pieces (door panels, car bodies were dropped by volume alone)
        if p.is_box and union and all(mn[k] <= ulo[k] + 0.05 and mx[k] >= uhi[k] - 0.05 for k in range(3)) \
                and ext[0] * ext[1] * ext[2] > BOX_ENVELOPE * union:
            dropped_env += 1
            log('    envelope box dropped: %.2f x %.2f x %.2f m (%.0f %% of the other pieces\' union box)'
                % (ext[0], ext[1], ext[2], 100.0 * ext[0] * ext[1] * ext[2] / union))
            continue
        kept.append(p)
    before = tri_count_raw(kept)
    cell = 0.0
    total = build_hulls(kept, cell)
    # pieces entirely inside another hull add nothing to the surface
    contained = 0
    for p in kept:
        if p.kind != 'convex' or not p.faces:
            continue
        for q in kept:
            if q is p or q.kind != 'convex' or not q.planes or getattr(q, 'contained', False):
                continue
            if all(dot(n, v) - d < 0.01 for v in p.hpts for n, d in q.planes):
                p.contained = True
                contained += 1
                break
    kept = [p for p in kept if not getattr(p, 'contained', False)]
    total = sum(len(p.faces or []) if p.kind == 'convex' else len(p.tris) for p in kept)
    # over budget: coarsen the piece with the most faces (its own clustering cell, capped at a quarter of its size)
    for p in kept:
        mn, mx = p.bbox()
        p.ext = max(1e-3, max(mx[k] - mn[k] for k in range(3)))
        p.cell, p.cap = 0.0, min(0.25 * p.ext, MAX_CELL)
    while total > budget:
        cands = [p for p in kept if p.kind == 'convex' and p.faces and len(p.faces) > 8 and p.cell < p.cap]
        if not cands:
            break
        p = max(cands, key=lambda q: len(q.faces) / q.ext)  # densest first: wheels and small parts before the body
        p.cell = min(p.cap, 0.02 if p.cell == 0 else p.cell * 1.4)
        old_n = len(p.faces)
        f, hp = convex_hull(cluster(p.pts, p.cell))
        if f and len(f) < old_n:
            p.faces, p.hpts, p.planes = f, hp, hull_planes(f, hp)
            total += len(f) - old_n
        if p.cell >= p.cap:
            p.cell = p.cap
    cell = max([p.cell for p in kept] + [0.0])
    return kept, before, total, cell, dropped_env, dropped_small, contained


def triangles_of(kept):
    out = []
    for p in kept:
        if p.kind == 'convex':
            for f in p.faces or []:
                out.append((p.hpts[f[0]], p.hpts[f[1]], p.hpts[f[2]]))
        else:
            out.extend(p.tris)
    return out


# ---- rails ----
def find_rails(kept, zmin, zmax, rail_min, log):
    cands = []
    hulls = [p for p in kept if p.kind == 'convex' and p.faces]
    for p in hulls:
        P = p.hpts
        fn = {}
        edge_faces = {}
        for fi, f in enumerate(p.faces):
            fn[fi] = norm(cross(sub(P[f[1]], P[f[0]]), sub(P[f[2]], P[f[0]])))
            for e in ((f[0], f[1]), (f[1], f[2]), (f[2], f[0])):
                edge_faces.setdefault((min(e), max(e)), []).append(fi)
        for (i, j), fs in edge_faces.items():
            if len(fs) != 2:
                continue
            n1, n2 = fn[fs[0]], fn[fs[1]]
            top, side = (n1, n2) if n1[2] >= n2[2] else (n2, n1)
            if top[2] < 0.6 or side[2] >= 0.6:
                continue
            if math.degrees(math.acos(max(-1.0, min(1.0, dot(n1, n2))))) < 25.0:
                continue
            a, b = P[i], P[j]
            d = sub(b, a)
            L = length(d)
            plan = math.hypot(d[0], d[1])
            if L < 0.1 or plan < 1e-6 or abs(d[2]) / plan > 0.2:
                continue
            if min(a[2], b[2]) - zmin < max(0.25, 0.4 * (zmax - zmin)):
                continue  # low steps (a jersey barrier's foot, sills) are not lips
            out_dir = norm((side[0], side[1], 0.0))
            ok = True
            for t in (0.15, 0.5, 0.85):
                m = add(a, mul(d, t))
                probes = [add(m, (0.0, 0.0, 0.04)), add(add(m, mul(out_dir, 0.04)), (0.0, 0.0, 0.01)),
                          add(m, (0.0, 0.0, 0.25))]
                for q in hulls:
                    if any(inside(q.planes, s, 0.005) for s in probes):
                        ok = False
                        break
                if not ok:
                    break
            if ok:
                cands.append([a, b])
    # merge collinear edges that touch or overlap (directions within 8 deg, ends within 3 cm of the other's line)
    def lateral(p, a, u):
        w = sub(p, a)
        return length(sub(w, mul(u, dot(w, u))))

    merged = True
    while merged:
        merged = False
        for x in range(len(cands)):
            A = cands[x]
            u = norm(sub(A[1], A[0]))
            for y in range(x + 1, len(cands)):
                B = cands[y]
                v = norm(sub(B[1], B[0]))
                if abs(dot(u, v)) < math.cos(math.radians(8)):
                    continue
                if lateral(B[0], A[0], u) > 0.03 or lateral(B[1], A[0], u) > 0.03:
                    continue
                ta = sorted((0.0, dot(sub(A[1], A[0]), u)))
                tb = sorted((dot(sub(B[0], A[0]), u), dot(sub(B[1], A[0]), u)))
                if tb[0] > ta[1] + 0.03 or tb[1] < ta[0] - 0.03:
                    continue
                pts = [A[0], A[1], B[0], B[1]]
                pts.sort(key=lambda p: dot(sub(p, A[0]), u))
                cands[x] = [pts[0], pts[-1]]
                del cands[y]
                merged = True
                break
            if merged:
                break
    rails = [c for c in cands if length(sub(c[1], c[0])) >= rail_min]
    rails.sort(key=lambda c: -length(sub(c[1], c[0])))
    return rails[:16]


def ridge_rail(tris, zmin, zmax, rail_min):
    """A long narrow top (divider, barrier, kerb block): one rail along the long axis at the top's centre line, from
    the up-facing triangles within 4 cm of the top. None when the top is wider than 0.5 m or shorter than rail_min."""
    top = []
    for t in tris:
        n = norm(cross(sub(t[1], t[0]), sub(t[2], t[0])))
        if n[2] >= 0.9 and min(v[2] for v in t) >= zmax - 0.04:
            top.extend(t)
    if len(top) < 3 or zmax - zmin < 0.2:
        return None
    xs, ys = [v[0] for v in top], [v[1] for v in top]
    ex, ey = max(xs) - min(xs), max(ys) - min(ys)
    long_x = ex >= ey
    L, W = (ex, ey) if long_x else (ey, ex)
    if L < rail_min or W > 0.5 or L < 3 * W:
        return None
    z = sum(v[2] for v in top) / len(top)
    if long_x:
        c = (min(ys) + max(ys)) * 0.5
        return [(min(xs), c, z), (max(xs), c, z)], W
    c = (min(xs) + max(xs)) * 0.5
    return [(c, min(ys), z), (c, max(ys), z)], W


# ---- svwc ----
def write_svwc(path, tris, material):
    recs = []
    for t in tris:
        flat = [c for v in t for c in v]
        if not all(math.isfinite(c) for c in flat):
            continue
        recs.append(struct.pack('<9f4B', *flat, material, 0, 0, 0))
    with open(path, 'wb') as f:
        f.write(b'SVWC')
        f.write(struct.pack('<IfII', 2, 4096.0, 1, len(recs)))
        f.write(struct.pack('<iiII', 0, 0, 0, len(recs)))
        f.write(b''.join(recs))
    return len(recs)


def material_for(name, cls):
    n = name.lower()
    if cls == 'vehicle':
        return 55  # metal
    if 'cone' in n or 'plastic' in n or 'water' in n:
        return 84  # plastic
    if 'concrete' in n or 'jersey' in n or 'cement' in n:
        return 1   # smooth mineral
    if 'wood' in n or 'sawhorse' in n:
        return 53  # wood
    if n.startswith('prefab_am_bridge_'):  # a drawbridge leaf is road, not metal (one material per model)
        return 4   # smooth asphalt
    return 55


# ---- archive index ----
def vicerpf(*args):
    return subprocess.run([VICERPF] + list(args), cwd=ROOT, capture_output=True, text=True, check=True).stdout


def fragment_index(log):
    os.makedirs(AN, exist_ok=True)
    cache = os.path.join(AN, 'zft_entries.txt')
    if not os.path.exists(cache):
        log('listing every .zft (vicerpf find) ...')
        with open(cache, 'w') as f:
            f.write(vicerpf('find', GAME, '*.zft'))
    idx = {}
    for line in open(cache):
        p = line.strip()
        if not p.endswith('.zft'):
            continue
        arch, name = p.rsplit('/', 1)
        idx.setdefault(name64(name[:-4]), (name[:-4], arch))
    return idx


def extract(arch, name):
    dst = os.path.join(EXTRACT, *arch.split('/'), name + '.zft')
    if not os.path.exists(dst):
        vicerpf('extract', os.path.join(GAME, *arch.split('/')), '-o', EXTRACT, '-p', name + '.zft')
    return dst


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--out', default=DEFAULT_OUT)
    ap.add_argument('--wanted', default=None)
    ap.add_argument('--vehicles', action='store_true', help='every base vehicle fragment')
    ap.add_argument('--no-props', action='store_true', help='skip the default roadside prop set')
    ap.add_argument('--names', default='', help='comma-separated model names')
    ap.add_argument('--budget', type=int, default=700)
    ap.add_argument('--rail-min', type=float, default=0.6)
    ap.add_argument('--force', action='store_true', help='rewrite templates that exist')
    ap.add_argument('--marked-only', action='store_true',
                    help='only the models marked in game (marked.tsv); no wanted.txt / prop set / vehicles')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    logf = open(os.path.join(a.out, 'gen.log'), 'w', encoding='utf-8')

    def log(s):
        print(s)
        logf.write(s + '\n')
        logf.flush()

    log('gen_skate_entity_bounds %s -> %s (budget %d triangles, rails >= %.2f m)'
        % (time.strftime('%Y-%m-%d %H:%M:%S'), a.out, a.budget, a.rail_min))
    idx = fragment_index(log)
    log('%d fragment names indexed' % len(idx))
    want = {}  # key64 -> class
    # 2026-12-09 dynobj: models marked solid in game (vise-skate Review page) are props, exact shapes wanted
    marked = {}
    mpath = os.path.join(a.out, 'marked.tsv')
    if os.path.exists(mpath):
        for line in open(mpath, encoding='utf-8', errors='replace'):
            f = line.rstrip('\n').split('\t')
            if f and f[0] and not f[0].startswith('#'):
                try:
                    marked[int(f[0], 16)] = f[1] if len(f) > 1 else ''
                except ValueError:
                    pass
        log('%d models marked solid in %s' % (len(marked), mpath))
    wanted = a.wanted or os.path.join(a.out, 'wanted.txt')
    if os.path.exists(wanted) and not a.marked_only:
        for line in open(wanted):
            f = line.split()
            if f and not f[0].startswith('#'):
                try:
                    want[int(f[0], 16)] = f[1] if len(f) > 1 else ''
                except ValueError:
                    pass
        log('%d models from %s' % (len(want), wanted))
    for k, (name, arch) in ({} if a.marked_only else idx).items():
        base = arch.rsplit('/', 1)[-1]
        if a.vehicles and base.startswith('vehicles_') and '_' not in name:
            want.setdefault(k, 'vehicle')
        if not a.no_props and (base in PROP_ARCHIVES or any(w in name.lower() for w in PROP_WORDS)) \
                and '/vehicles/' not in arch and not name.endswith(('_hi', '_mid', '_lod')):
            if want.get(k, 'object') in ('', 'object'):  # 2026-12-09: a prop-set model the plugin listed as 'object' is a prop
                want[k] = 'prop'
    for n in filter(None, a.names.split(',')):
        want.setdefault(name64(n.strip()), '')
    for k in marked:
        want[k] = 'prop'
    rows = []
    old = {}
    stale = False  # templates of an older decoder: rebuilt, not kept
    ipath = os.path.join(a.out, 'index.tsv')
    if os.path.exists(ipath):
        for n, line in enumerate(open(ipath)):
            if n == 0 and DECODER not in line:
                stale = True
                log('%s is from an older decoder (no %r in its header): every template is rebuilt' % (ipath, DECODER))
            if line.startswith('#'):
                continue
            f = line.rstrip('\n').split('\t')
            if len(f) > 3:
                old[int(f[0], 16)] = line.rstrip('\n')
    lows = {}
    ok = missing = failed = skipped = 0
    for ki, key in enumerate(sorted(want)):
        P.progress(ki, len(want), 'models %d / %d' % (ki, len(want)))
        if key not in idx:
            missing += 1
            log('%016X: no fragment named by this key (a ped, a drawable-only prop, or not a .zft)' % key)
            continue
        name, arch = idx[key]
        cls = want[key] or ('vehicle' if '/vehicles/' in arch else 'prop')
        out_svwc = os.path.join(a.out, '%016X.svwc' % key)
        old_cls = old[key].split('\t')[3] if key in old else ''
        if key in old and os.path.exists(out_svwc) and not a.force and not stale and old_cls == cls:  # dynobj: a class change rebuilds
            rows.append(old[key])
            skipped += 1
            continue
        t0 = time.perf_counter()
        try:
            path = extract(arch, name)
            b = open(path, 'rb').read()
            root = find_root(b)
            if root is None:
                failed += 1
                log('%016X %s: no decodable bound composite in %s' % (key, name, arch))
                continue
            pieces, counts = [], {}
            walk(b, root, None, pieces, counts)
            kept, before, after, cell, env, small, contained = make_template(pieces, a.budget, log)
            tris = triangles_of(kept)
            if not tris:
                failed += 1
                log('%016X %s: bound decoded but no triangles' % (key, name))
                continue
            lo = [min(v[k] for t in tris for v in t) for k in range(3)]
            hi = [max(v[k] for t in tris for v in t) for k in range(3)]
            rails = find_rails(kept, lo[2], hi[2], a.rail_min, log)
            if cls == 'prop':
                rr = ridge_rail(tris, lo[2], hi[2], a.rail_min)
                if rr:
                    # the top's own edges (a few cm either side of the ridge) would make parallel twin rails
                    ridge, width = rr
                    u = norm(sub(ridge[1], ridge[0]))
                    def near_ridge(c):
                        v = norm(sub(c[1], c[0]))
                        w = sub(mul(add(c[0], c[1]), 0.5), ridge[0])
                        return abs(dot(u, v)) > 0.98 and length(sub(w, mul(u, dot(w, u)))) < max(0.12, width)
                    rails = [ridge] + [c for c in rails if not near_ridge(c)]
            mat = material_for(name, cls)
            n = write_svwc(out_svwc, tris, mat)
            with open(os.path.join(a.out, '%016X.rails' % key), 'w') as f:
                f.write('# %s model-space grind lips: ax ay az bx by bz\n' % name)
                for r in rails:
                    f.write('%.4f %.4f %.4f %.4f %.4f %.4f\n' % (*r[0], *r[1]))
            ms = (time.perf_counter() - t0) * 1000.0
            types = ','.join('%d:%d' % kv for kv in sorted(counts.items()))
            log('%016X %-24s %-7s %4d pieces (types %s; kept %d, %d envelope, %d tiny, %d inside others) | %5d -> %4d '
                'tris (cluster %.3f m) | %2d rails | bbox (%.2f %.2f %.2f) (%.2f %.2f %.2f) | mat %d | %.0f ms'
                % (key, name, cls, len(pieces), types, len(kept), env, small, contained, before, n, cell, len(rails),
                   *lo, *hi, mat, ms))
            lows.setdefault(key & 0xFFFFFFFF, []).append(name)
            rows.append('\t'.join(['%016X' % key, '%08x' % (key & 0xFFFFFFFF), name, cls, str(before), str(n),
                                   str(len(kept)), str(len(rails))] + ['%.4f' % v for v in lo + hi] + [arch]))
            ok += 1
        except (ValueError, struct.error, subprocess.CalledProcessError, OSError, IndexError) as ex:
            failed += 1
            log('%016X %s: FAILED %s' % (key, name, ex))
    done = {int(r.split('\t', 1)[0], 16) for r in rows}
    rows += [line for k, line in old.items() if k not in want and k not in done]  # dynobj: --marked-only keeps the rest
    with open(ipath, 'w') as f:
        f.write('# key64\tlow32\tname\tclass\ttris_before\ttris\tpieces\trails\tlo.x\tlo.y\tlo.z\thi.x\thi.y\thi.z\tarchive\t%s\n' % DECODER)
        for r in sorted(rows):
            f.write(r + '\n')
    # 2026-12-09 dynobj: model names for the plugin's aim cursor / logs
    with open(os.path.join(a.out, 'names.tsv'), 'w', encoding='utf-8') as f:
        f.write('# key64\tname (gen_skate_entity_bounds.py: wanted + marked + prop set)\n')
        for k in sorted(set(want) | set(marked)):
            if k in idx:
                f.write('%016X\t%s\n' % (k, idx[k][0]))
    for low, names in lows.items():
        if len(names) > 1:
            log('WARNING: low32 %08x shared by %s (the runtime keys templates by the low 32 bits)' % (low, names))
    log('done: %d written, %d kept from the last run, %d failed, %d keys without a fragment; index %s'
        % (ok, skipped, failed, missing, ipath))


if __name__ == '__main__':
    main()
