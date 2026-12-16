"""Map-wide grind rails for vise-skate from GTA VI's static collision and prop placements (2026-12-09).

Rails only (scope 2026-12-09): handrails, railings, guard rails, fence top rails. Lips (curbs, ledges, wall and
divider tops) and High-detail mesh cells around rails are later steps. Method, thresholds and results:
code/brain/world/notes/2026-12-09-map-rails-prebake.md and PORT.md section 36.

Two sources, combined:
  (a) geom  - every static-bounds file (.zbn) under levels/americas/map (environment + terrain, mover and hi@ sets):
              capsule / cylinder primitives (r <= 0.10 m) and thin boxes (horizontal <= 0.20 m, vertical <= 0.60 m)
              that are long, horizontal or gently sloped (rise <= 0.75 x run), whose top sits 0.30-1.30 m above the
              local ground (highest triangle / box face below it, from the same container) with nothing within
              0.46 m above (the runtime's burial rule). Sampled every 0.25 m; good runs >= 0.25 m kept as pieces.
  (b) name  - placements (ymap entity records, every *_metadata.rpf under levels/americas/map) of prop archetypes whose
              names are rail-like (railing, handrail, guardrail, fence_rail, fencetech_rail, crowd barrier_metal, ...):
              their embedded bound (.zft / .zdr) gives template rails in prop space (same primitive rules; convex
              pieces read as their bbox), placed with the conjugated ymap quaternion and scale (as
              gen_skate_park_rails.py, checked on the park benches).
  Merge: duplicates (mover vs hi@, geom vs name) within 4 cm and 10 deg dropped (a geom rail that matches a name rail
  becomes source 3 = both), collinear pieces joined (ends within 0.12 m, 10 deg, 4 cm offset), a lower bar with
  another rail 0.03-0.46 m straight above it dropped, rails under 0.5 m dropped.

Output (per 64 m cell, the bake grid: cx = floor(x / 64)):
  <out>/<cx>_<cy>.bin   'SKRL' v1: header 16 bytes (magic, u32 version 1, i32 cx, i32 cy) + u32 count + u32 0,
                        then count records: u8 kind (1 tube, 2 prop), u8 source (1 geom, 2 name, 3 both), u8 npts,
                        u8 prim (0 capsule, 1 cylinder, 2 box, 3 convex), f32 half width, u64 archetype name64 (0 for
                        geom), npts x 3 f32 top-line points (world metres).
  <analysis>/map_rails.json (every rail), map_rails_summary.json, map_rails.log, validation report.
  Game-derived: written into the user's install only (--out), never into the repo.

Run (whole map, ~minutes, cached per container in extracted/_analysis/maprails/cache/):
  python -I tools/gen/gen_skate_map_rails.py --jobs 24
  python -I tools/gen/gen_skate_map_rails.py --out "<VISE folder>\\plugins\\skate\\rails\\prebake"
Options: --only <substring of a container path> (test runs), --region x0 y0 x1 y1 (cells written), --refresh.
"""
import argparse
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from array import array
from concurrent.futures import ProcessPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import zbn  # noqa: E402

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import skate_paths as P  # noqa: E402  (game dump, vicerpf, generated/ paths: setup.ps1)
ROOT = P.WORKROOT  # extraction caches live under generated/work
VICERPF = P.VICERPF
GAME = P.GAME
AN = os.path.join(ROOT, 'extracted', '_analysis', 'maprails')
CACHE = os.path.join(AN, 'cache')
TMP = os.path.join(AN, 'tmp')
PARK_HPP = os.path.join(P.INCLUDE, 'park_rails_data.hpp')
CACHE_VER = 8  # 8: files, containers and grid neighbours in a fixed order (vise-skate-gen map-rails writes the same cells)

# ---- classification thresholds ----
TUBE_R_MAX = 0.10        # capsule / cylinder radius
BOX_W_MAX = 0.20         # thin box: horizontal cross dimension
BOX_H_MAX = 0.60         # thin box: vertical cross dimension (W-beam guard rail ~0.3)
SLOPE_MAX = 0.75         # rise / run (stair handrails ~0.6)
H_MIN, H_MAX = 0.15, 1.30  # rail top above the local ground (0.15: the park's low round bars stand 0.19-0.22 m up)
BOX_H_MIN_TOP = 0.30     # thin boxes need a top at least this high (lower ones are curb / step trim)
BURY = 0.46              # runtime burial: nothing within 18 in above the top
BURY_SIDE = 0.10         # ... on the centre line and 4 in to either side
CAP_OUT = 0.13           # 2026-12-13: a burying surface ending within this of the rail's side is a cap the plugin's
                         # clearance (0.11 m beyond each strip edge) cuts away in game: the rail is kept
LIP_DROP = 0.076         # runtime lip: 3 in drop beside the edge
SIDE_OFF = 0.06          # side probe distance beyond the half width
OPEN_MIN = 1             # open sides needed offline (the in-game verify still asks for both: rails_require_open)
STEP = 0.25              # sample spacing along a candidate
PIECE_MIN = 0.25         # kept run before joining
PRIM_MIN = 0.06          # shortest primitive read (curved rails are chains of short capsules)
CHAIN_GAP, CHAIN_DEG = 0.08, 35.0  # pieces whose ends meet turn into one polyline below the runtime's 35 deg split
RAIL_MIN = 0.50          # final
JOIN_GAP, JOIN_DEG, JOIN_OFF = 0.12, 10.0, 0.04
DUP_D, DUP_DEG = 0.04, 10.0
LOWER_DZ = (0.03, 0.46)
CELL = 64.0

NAME_RE = re.compile(r'(railing|handrail|guardrail|guard_rail|fence_rail|fencerail|fence_rails|fencetech_rail|'
                     r'_rail_stand_|fence_barrier_metal|barrier_metal_0|crash_barrier)')
# 2026-12-10 (user): movers (plugin ini dyn_mover_patterns default: bridge decks / barriers move, so their rails
# would stay at the map pose) are never prebaked; the plugin follows them live. Same rule in maprails.rs.
NAME_SKIP = re.compile(r'(batch|slod|_lod|_frame$|towel|clothing|coat_rail|shelving|_track_|sign|signal|sleeper|'
                       r'railcar|trailer|_rope|_planks|ladder|_post(_nc)?$|bracket|_cover_|'
                       r'prefab_am_bridge_|_bascule|barrier_bridge|drawbridge)')


def log(*a):
    s = ' '.join(str(x) for x in a)
    print(s, flush=True)
    with open(os.path.join(AN, 'map_rails.log'), 'a', encoding='utf-8') as f:
        f.write(s + '\n')


def run(args):
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True)


def safe(p):
    return re.sub(r'[^A-Za-z0-9_.-]+', '_', p)[-150:]


# ======================================================================================================
# fast .zbn walk (layout: zbn.py / 2026-12-08-zbn-bounds-format.md)
# ======================================================================================================
def _u16(b, o):
    return struct.unpack_from('<H', b, o)[0]


def _u32(b, o):
    return struct.unpack_from('<I', b, o)[0]


def _ptr(b, o):
    p = struct.unpack_from('<Q', b, o)[0]
    if p == 0:
        return None
    if not zbn.BASE <= p < zbn.BASE + len(b):
        raise ValueError('pointer')
    return p - zbn.BASE


class Geo:
    """One geometry child (type 5 / 4): primitives decoded now, triangles on demand."""
    __slots__ = ('b', 'o', 'mat', 'flags', 'bbox', 'nv', 'np', 'uq', 'ctr', 'vp', 'pp', '_v')

    def __init__(self, b, o, mat, flags):
        self.b, self.o, self.mat, self.flags = b, o, mat, flags
        self.nv, self.np = _u32(b, o + 0xD0), _u32(b, o + 0xD4)
        self.uq, self.ctr = struct.unpack_from('<3f', b, o + 0x90), struct.unpack_from('<3f', b, o + 0xA0)
        self.vp, self.pp = _ptr(b, o + 0xB0), _ptr(b, o + 0x88)
        mn, mx = struct.unpack_from('<3f', b, o + 0x30), struct.unpack_from('<3f', b, o + 0x20)
        cs = [zbn._xf(mat, (x, y, z)) for x in (mn[0], mx[0]) for y in (mn[1], mx[1]) for z in (mn[2], mx[2])]
        self.bbox = (tuple(min(c[k] for c in cs) for k in range(3)), tuple(max(c[k] for c in cs) for k in range(3)))
        self._v = None

    def vert(self, i):
        q = struct.unpack_from('<3h', self.b, self.vp + 6 * i)
        return zbn._xf(self.mat, [q[k] * self.uq[k] + self.ctr[k] for k in range(3)])

    def verts(self):
        if self._v is None:
            a = array('h')
            a.frombytes(self.b[self.vp:self.vp + 6 * self.nv])
            ux, uy, uz = self.uq
            cx, cy, cz = self.ctr
            xs = [x * ux + cx for x in a[0::3]]
            ys = [y * uy + cy for y in a[1::3]]
            zs = [z * uz + cz for z in a[2::3]]
            if self.mat is not None:
                self._v = [zbn._xf(self.mat, p) for p in zip(xs, ys, zs)]
            else:
                self._v = list(zip(xs, ys, zs))
        return self._v

    def types(self):
        return self.b[self.pp + 3:self.pp + 16 * self.np:16]

    def prims(self):
        """(kind, data) for capsule / cylinder / box polygons."""
        out = []
        t = self.types()
        for k in range(self.np):
            tk = t[k]
            if tk == 0:
                continue
            q = self.pp + 16 * k
            if tk in (2, 4):
                a, c = _u16(self.b, q), _u16(self.b, q + 8)
                r = struct.unpack_from('<f', self.b, q + 4)[0]
                out.append(('capsule' if tk == 2 else 'cylinder', (self.vert(a), self.vert(c), r)))
            elif tk == 3:
                vs = struct.unpack_from('<4H', self.b, q + 4)
                out.append(('box', [self.vert(v) for v in vs]))
        return out

    def tris(self):
        """Index triples of the triangle polygons."""
        a = array('H')
        a.frombytes(self.b[self.pp:self.pp + 16 * self.np])
        out = []
        for k in range(self.np):
            j = 8 * k
            if (a[j + 1] >> 8) == 0:
                out.append((a[j + 2] & 0x7FFF, a[j + 3] & 0x7FFF, a[j + 4] & 0x7FFF))
        return out


def walk(b, o, mat, flags, geos, prims):
    t = b[o + 0x10]
    if t == zbn.T_COMPOSITE:
        arr, mats, fl = _ptr(b, o + 0x70), _ptr(b, o + 0x78), _ptr(b, o + 0x88)
        for i in range(_u16(b, o + 0x9A)):
            c = _ptr(b, arr + 8 * i)
            if c is None:
                continue
            m = None
            if mats is not None:
                v = struct.unpack_from('<16f', b, mats + 0x40 * i)
                m = [v[0:3], v[4:7], v[8:11], v[12:15]]
                if all(abs(m[i2][k] - (1.0 if i2 == k else 0.0)) < 1e-7 for i2 in range(4) for k in range(3)):
                    m = None
            f = struct.unpack_from('<Q', b, fl + 16 * i)[0] if fl is not None else 0
            walk(b, c, zbn._mul(mat, m), f, geos, prims)
    elif t in (zbn.T_BVH, zbn.T_GEOM):
        geos.append(Geo(b, o, mat, flags))
    elif t == zbn.T_BOX:
        mn, mx = struct.unpack_from('<3f', b, o + 0x30), struct.unpack_from('<3f', b, o + 0x20)
        loc = [(mn[0], mn[1], mn[2]), (mx[0], mx[1], mn[2]), (mx[0], mn[1], mx[2]), (mn[0], mx[1], mx[2])]
        prims.append(('box', [zbn._xf(mat, q) for q in loc], flags))
    elif t in (1, 13, 2, 9, 14):
        mn, mx = struct.unpack_from('<3f', b, o + 0x30), struct.unpack_from('<3f', b, o + 0x20)
        cx, cy, cz = [(mn[k] + mx[k]) * 0.5 for k in range(3)]
        r, hy = (mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5
        h = max(0.0, hy - r) if t == 1 else hy
        prims.append(('capsule' if t == 1 else 'cylinder',
                      (zbn._xf(mat, (cx, cy - h, cz)), zbn._xf(mat, (cx, cy + h, cz)), r), flags))


def load_file(path):
    b = open(path, 'rb').read()
    geos, prims = [], []
    walk(b, 0, None, 0, geos, prims)
    return geos, prims


# ======================================================================================================
# candidate lines from primitives
# ======================================================================================================
def sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def length(a):
    return math.sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2])


def box_line(v):
    """Thin box -> (top line a, b, half width) or None. v = 4 stored corners (mutually non-adjacent)."""
    a, r, c = zbn.box_corners(v)
    e = [sub(r[k], a[0]) for k in (1, 2, 3)]  # the three edges at corner a0
    L = [length(x) for x in e]
    if min(L) < 1e-4:
        return None
    i = max(range(3), key=lambda k: L[k])
    rest = [k for k in range(3) if k != i]
    up = max(rest, key=lambda k: abs(e[k][2]) / L[k])
    side = [k for k in rest if k != up][0]
    if abs(e[up][2]) / L[up] < 0.8:  # rolled box: not a rail profile we trust
        return None
    if L[side] > BOX_W_MAX or L[up] > BOX_H_MAX or L[i] < PRIM_MIN:
        return None
    u = tuple(x / L[i] for x in e[i])
    hu = tuple(x * 0.5 * (1 if e[up][2] > 0 else -1) for x in e[up])
    top_c = (c[0] + hu[0], c[1] + hu[1], c[2] + hu[2])
    p0 = tuple(top_c[k] - u[k] * L[i] * 0.5 for k in range(3))
    p1 = tuple(top_c[k] + u[k] * L[i] * 0.5 for k in range(3))
    return p0, p1, L[side] * 0.5, L[up]


def prim_line(kind, d):
    """(a, b, half width, depth below the top, prim id) or None."""
    if kind in ('capsule', 'cylinder'):
        p0, p1, r = d
        if not (0.004 <= r <= TUBE_R_MAX):
            return None
        a = (p0[0], p0[1], p0[2] + r)
        b = (p1[0], p1[1], p1[2] + r)
        return a, b, r, 2 * r, 0 if kind == 'capsule' else 1
    res = box_line(d)
    if res is None:
        return None
    a, b, hw, h = res
    return a, b, hw, h, 2


def shape_ok(a, b, min_len=PRIM_MIN):
    run_ = math.hypot(b[0] - a[0], b[1] - a[1])
    return run_ >= min_len and abs(b[2] - a[2]) <= SLOPE_MAX * run_


# ======================================================================================================
# ground / burial index (per container)
# ======================================================================================================
class Ground:
    """Vertical-ray index over triangles (0.5 m cells). Near-vertical faces (|n.z| < 0.02 |n|) are left out: a vertical
    ray grazes them, and tessellated posts / walls filled the cells with them."""
    C = 0.5

    def __init__(self):
        self.cells = {}

    def add(self, a, b, c):
        det = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])  # 2 x signed plan area
        n = zbn._cross(sub(b, a), sub(c, a))
        nl = math.sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2])
        if nl < 1e-12 or abs(n[2]) < 0.02 * nl or abs(det) < 1e-10:
            return
        k = 1.0 / self.C
        x0, x1 = int(math.floor(min(a[0], b[0], c[0]) * k)), int(math.floor(max(a[0], b[0], c[0]) * k))
        y0, y1 = int(math.floor(min(a[1], b[1], c[1]) * k)), int(math.floor(max(a[1], b[1], c[1]) * k))
        if (x1 - x0 + 1) * (y1 - y0 + 1) > 16384:
            return
        # barycentric weights as affine functions: l1 = p1x * x + p1y * y + p1c, l2 likewise; z on the plane
        inv = 1.0 / det
        p1 = ((b[1] - c[1]) * inv, (c[0] - b[0]) * inv)
        p2 = ((c[1] - a[1]) * inv, (a[0] - c[0]) * inv)
        t = (p1[0], p1[1], -(p1[0] * c[0] + p1[1] * c[1]), p2[0], p2[1], -(p2[0] * c[0] + p2[1] * c[1]),
             a[2] - c[2], b[2] - c[2], c[2])
        cells = self.cells
        for x in range(x0, x1 + 1):
            for y in range(y0, y1 + 1):
                lst = cells.get((x, y))
                if lst is None:
                    cells[(x, y)] = [t]
                else:
                    lst.append(t)

    def zs(self, x, y):
        out = []
        lst = self.cells.get((int(math.floor(x / self.C)), int(math.floor(y / self.C))))
        if not lst:
            return out
        for ax, ay, ac, bx, by, bc, za, zb, zc in lst:
            l1 = ax * x + ay * y + ac
            if l1 < -1e-6:
                continue
            l2 = bx * x + by * y + bc
            if l2 < -1e-6 or l1 + l2 > 1.000001:
                continue
            out.append(zc + l1 * za + l2 * zb)
        return out


def judge(c, ground):
    """Samples along candidate c (dict a, b, hw, depth): ok runs as (a, b) pieces; stats."""
    a, b = c['a'], c['b']
    L = length(sub(b, a))
    n = max(2, int(L / STEP) + 1)
    run_ = math.hypot(b[0] - a[0], b[1] - a[1])
    ux, uy = ((b[0] - a[0]) / run_, (b[1] - a[1]) / run_) if run_ > 1e-6 else (1.0, 0.0)
    nx, ny = -uy, ux
    side = c['hw'] + SIDE_OFF
    depth = c['depth']

    def sample(f):
        p = (a[0] + (b[0] - a[0]) * f, a[1] + (b[1] - a[1]) * f, a[2] + (b[2] - a[2]) * f)
        zs = ground.zs(p[0], p[1])
        bottom = p[2] - depth - 0.01
        g = None
        for z in zs:
            if z < bottom and (g is None or z > g):
                g = z
        h = p[2] - g if g is not None else None
        if h is None or not H_MIN <= h <= H_MAX:
            return False, h
        # burial as the runtime tests it: the centre line and 4 in (10 cm) to either side, 18 in up
        lo, hi = p[2] + 0.02, p[2] + BURY
        buried = any(lo < z < hi for z in zs)
        for s_ in (-BURY_SIDE, BURY_SIDE):
            if buried:
                break
            buried = any(lo < z < hi for z in ground.zs(p[0] + nx * s_, p[1] + ny * s_))
        if buried:
            # a cap the clearance removes: nothing just past the clearance volume on either side
            for s_ in (-(c['hw'] + CAP_OUT), c['hw'] + CAP_OUT):
                if any(lo < z < hi for z in ground.zs(p[0] + nx * s_, p[1] + ny * s_)):
                    return False, h
        # open sides: nothing from the lip drop (7.6 cm under the top) up to the burial height just beside the rail
        lo = p[2] - LIP_DROP
        opened = 0
        for s_ in (-side, side):
            if not any(lo < z < hi for z in ground.zs(p[0] + nx * s_, p[1] + ny * s_)):
                opened += 1
        return opened >= OPEN_MIN, h

    # cheap pre-check: most candidates (planks, sills, trim) fail everywhere
    if n > 4 and not any(sample(f)[0] for f in (0.1, 0.5, 0.9)):
        return [], []
    oks, hs = [], []
    for i in range(n):
        ok, h = sample((i + 0.5) / n)
        oks.append(ok)
        hs.append(h)
    pieces, i = [], 0
    while i < n:
        if not oks[i]:
            i += 1
            continue
        j = i
        while j + 1 < n and oks[j + 1]:
            j += 1
        f0, f1 = i / n, (j + 1) / n
        if (f1 - f0) * L >= min(PIECE_MIN, L * 0.99):
            pa = tuple(a[k] + (b[k] - a[k]) * f0 for k in range(3))
            pb = tuple(a[k] + (b[k] - a[k]) * f1 for k in range(3))
            hh = sorted(h for h in hs[i:j + 1] if h is not None)
            pieces.append((pa, pb, hh[len(hh) // 2]))
        i = j + 1
    return pieces, hs


# ======================================================================================================
# stage A: one zbn container (worker)
# ======================================================================================================
def do_container(rpf, refresh=False):
    out_p = os.path.join(CACHE, 'geom', safe(rpf) + '.json')
    if not refresh and os.path.exists(out_p):
        try:
            d = json.load(open(out_p, encoding='utf-8'))
            if d.get('ver') == CACHE_VER:
                return d
        except ValueError:
            pass
    t0 = time.time()
    tmp = os.path.join(TMP, safe(rpf))
    shutil.rmtree(tmp, ignore_errors=True)
    r = run([VICERPF, 'extract', P.GAME + '/' + rpf, '-p', '*.zbn', '-o', tmp])
    files = []
    for dp, _, fs in os.walk(tmp):
        files += [os.path.join(dp, f) for f in fs if f.endswith('.zbn')]
    files.sort()
    stats = dict(files=len(files), bytes=0, geos=0, polys=0, tris=0, capsules=0, cylinders=0, boxes=0, lines=0,
                 shape_ok=0, pieces=0, ground_tris=0, errors=0, bbox=None)
    loaded = []
    lines = []
    for f in files:
        stats['bytes'] += os.path.getsize(f)
        try:
            geos, prims = load_file(f)
        except (ValueError, struct.error, IndexError):
            stats['errors'] += 1
            continue
        hi = os.path.basename(f).startswith('hi@')
        for g in geos:
            stats['geos'] += 1
            stats['polys'] += g.np
            t = g.types()
            nt = t.count(0)
            stats['tris'] += nt
            if nt != g.np:
                for kind, d in g.prims():
                    prims.append((kind, d, g.flags))
            bb = stats['bbox']
            stats['bbox'] = g.bbox if bb is None else (tuple(min(bb[0][k], g.bbox[0][k]) for k in range(3)),
                                                       tuple(max(bb[1][k], g.bbox[1][k]) for k in range(3)))
        for kind, d, fl in prims:
            stats['capsules' if kind == 'capsule' else 'cylinders' if kind == 'cylinder' else 'boxes'] += 1
            pl = prim_line(kind, d)
            if pl is None:
                continue
            stats['lines'] += 1
            a, b, hw, depth, pid = pl
            if not shape_ok(a, b):
                continue
            stats['shape_ok'] += 1
            lines.append(dict(a=a, b=b, hw=hw, depth=depth, prim=pid, flags=fl, hi=hi, file=os.path.basename(f)))
        loaded.append((f, geos, prims))
    stats['t_load'] = round(time.time() - t0, 2)
    # identical lines (the mover and hi@ sets often both hold a bar): one is judged
    uniq = {}
    for c in lines:
        k = tuple(round(v, 2) for v in c['a'] + c['b'])
        if k not in uniq or c['hi']:
            uniq[k] = c
    stats['unique'] = len(uniq)
    lines = list(uniq.values())
    res = dict(ver=CACHE_VER, rpf=rpf, stats=stats, rails=[])
    if lines:
        # ground index: triangles and non-rail boxes whose bbox meets a candidate's (4 m keys)
        keys = set()
        for c in lines:
            for x in range(int(math.floor((min(c['a'][0], c['b'][0]) - 0.5) / 4)), int(math.floor((max(c['a'][0], c['b'][0]) + 0.5) / 4)) + 1):
                for y in range(int(math.floor((min(c['a'][1], c['b'][1]) - 0.5) / 4)), int(math.floor((max(c['a'][1], c['b'][1]) + 0.5) / 4)) + 1):
                    keys.add((x, y))

        def meets(lo, hi_):
            for x in range(int(math.floor(lo[0] / 4)), int(math.floor(hi_[0] / 4)) + 1):
                for y in range(int(math.floor(lo[1] / 4)), int(math.floor(hi_[1] / 4)) + 1):
                    if (x, y) in keys:
                        return True
            return False
        gr = Ground()
        for f, geos, prims in loaded:
            for g in geos:
                if not meets(g.bbox[0], g.bbox[1]):
                    continue
                V = g.verts()
                for i0, i1, i2 in g.tris():
                    A, B, C = V[i0], V[i1], V[i2]
                    lo = (min(A[0], B[0], C[0]), min(A[1], B[1], C[1]))
                    hi_ = (max(A[0], B[0], C[0]), max(A[1], B[1], C[1]))
                    if meets(lo, hi_):
                        gr.add(A, B, C)
                        stats['ground_tris'] += 1
            for kind, d, fl in prims:
                pl = prim_line(kind, d)
                if pl is not None and shape_ok(pl[0], pl[1]):
                    continue  # a rail candidate itself (stacked bars: the merge's lower-bar rule)
                if kind == 'box':
                    tl = zbn.box_tris(d)
                else:  # posts, pickets, thick pipes: coarse tubes (burial / side closure)
                    tl = zbn.tube_tris(d[0], d[1], d[2], 'flat', 4)
                for A, B, C in tl:
                    if meets((min(A[0], B[0], C[0]), min(A[1], B[1], C[1])), (max(A[0], B[0], C[0]), max(A[1], B[1], C[1]))):
                        gr.add(A, B, C)
        stats['t_ground'] = round(time.time() - t0 - stats['t_load'], 2)
        for c in lines:
            pieces, _ = judge(c, gr)
            for pa, pb, h in pieces:
                res['rails'].append(dict(a=[round(v, 4) for v in pa], b=[round(v, 4) for v in pb], hw=round(c['hw'], 4),
                                         prim=c['prim'], h=round(h, 3), hi=c['hi'], flags=c['flags'], file=c['file']))
                stats['pieces'] += 1
    stats['secs'] = round(time.time() - t0, 2)
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(os.path.dirname(out_p), exist_ok=True)
    json.dump(res, open(out_p, 'w', encoding='utf-8'))
    return res


# ======================================================================================================
# stage B: prop templates + placements (name source)
# ======================================================================================================
def name64s(names):
    out = {}
    for i in range(0, len(names), 200):
        r = run([VICERPF, '--json', 'hash'] + names[i:i + 200])
        for line in r.stdout.splitlines():
            j = json.loads(line)
            out[j['text']] = int(j['name64'], 16)
    return out


def template_rails(path):
    """Rails of one prop's embedded bound, in prop space: (list of (a, b, hw, prim), base z, info)."""
    try:
        parts, roots = zbn.load_embedded(path)
    except (ValueError, struct.error, IndexError) as e:
        return None, 0.0, 'decode error %s' % e
    if not parts:
        return None, 0.0, 'no embedded bound'
    zmin = min(p.bbox[0][2] for p in parts)
    rails = []
    for p in parts:
        V = p.verts
        got = False
        for t, d in p.polys:
            if t in (zbn.P_CAPSULE, zbn.P_CYLINDER):
                pl = prim_line('capsule' if t == zbn.P_CAPSULE else 'cylinder', (V[d['v'][0]], V[d['v'][1]], d['r']))
            elif t == zbn.P_BOX:
                pl = prim_line('box', [V[i] for i in d['v']])
            else:
                continue
            if pl and shape_ok(pl[0], pl[1]):
                rails.append((pl[0], pl[1], pl[2], pl[4]))
                got = True
        if not got and any(t == zbn.P_TRI for t, _ in p.polys):
            # convex piece: its local bbox as a box (prop parts are authored axis aligned)
            mn, mx = p.bbox
            dx, dy, dz = mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]
            if dz <= BOX_H_MAX and min(dx, dy) <= BOX_W_MAX and max(dx, dy) >= PIECE_MIN:
                cx, cy = (mn[0] + mx[0]) * 0.5, (mn[1] + mx[1]) * 0.5
                if dx >= dy:
                    a, b = (mn[0], cy, mx[2]), (mx[0], cy, mx[2])
                else:
                    a, b = (cx, mn[1], mx[2]), (cx, mx[1], mx[2])
                rails.append((a, b, min(dx, dy) * 0.5, 3))
    keep = []
    for a, b, hw, pid in rails:
        h = min(a[2], b[2]) - zmin
        if H_MIN - 0.05 <= h <= H_MAX + 0.2:
            keep.append((a, b, hw, pid))
    # lower bars: another template rail 0.03-0.46 above, parallel and over it
    out = []
    for i, (a, b, hw, pid) in enumerate(keep):
        mid = tuple((a[k] + b[k]) * 0.5 for k in range(3))
        lower = False
        for j, (a2, b2, _, _) in enumerate(keep):
            if i == j:
                continue
            d, z2 = plan_dist(mid, a2, b2)
            if d < 0.15 and LOWER_DZ[0] < z2 - mid[2] < LOWER_DZ[1]:
                lower = True
                break
        if not lower:
            out.append(dict(a=a, b=b, hw=hw, prim=pid))
    return out, zmin, '%d parts, %d raw, %d kept' % (len(parts), len(rails), len(out))


def qconj(q):
    return (-q[0], -q[1], -q[2], q[3])


def qrot(q, v):
    x, y, z, w = q
    cx, cy, cz = y * v[2] - z * v[1], z * v[0] - x * v[2], x * v[1] - y * v[0]
    ccx, ccy, ccz = y * cz - z * cy, z * cx - x * cz, x * cy - y * cx
    return (v[0] + 2 * (w * cx + ccx), v[1] + 2 * (w * cy + ccy), v[2] + 2 * (w * cz + ccz))


def do_meta(rpf, keys_hex, refresh=False):
    """Entity records of the selected archetypes in one *_metadata.rpf (worker)."""
    out_p = os.path.join(CACHE, 'meta', safe(rpf) + '.json')
    if not refresh and os.path.exists(out_p):
        try:
            d = json.load(open(out_p, encoding='utf-8'))
            if d.get('ver') == CACHE_VER and d.get('keys') == len(keys_hex):
                return d
        except ValueError:
            pass
    keys = [int(h, 16) for h in keys_hex]
    pat = re.compile(b'|'.join(re.escape(struct.pack('<Q', k)) for k in keys))
    tmp = os.path.join(TMP, safe(rpf))
    shutil.rmtree(tmp, ignore_errors=True)
    run([VICERPF, 'extract', P.GAME + '/' + rpf, '-o', tmp])
    ents, nfiles, nbytes = [], 0, 0
    for p in sorted(os.path.join(dp, f) for dp, _, fs in os.walk(tmp) for f in fs):  # path order: same records each run
        f = os.path.basename(p)
        d = open(p, 'rb').read()
        nfiles += 1
        nbytes += len(d)
        for m in pat.finditer(d):
            R = m.start()
            if R < 0x10 or R + 0x3C > len(d) or R % 8:
                continue
            q = struct.unpack_from('<4f', d, R - 0x10)
            if not all(math.isfinite(c) for c in q) or abs(sum(c * c for c in q) - 1) > 1e-3:
                continue
            pos = struct.unpack_from('<3f', d, R + 0x18)
            if not all(math.isfinite(c) and abs(c) < 30000 for c in pos):
                continue
            sxy, sz = struct.unpack_from('<2f', d, R + 0x34)
            if not (0.05 < sxy < 20 and 0.05 < sz < 20):
                continue
            ents.append(dict(n64='0x%016X' % struct.unpack_from('<Q', d, R)[0], pos=pos, quat=q, scale=(sxy, sz),
                             ymap=f))
    shutil.rmtree(tmp, ignore_errors=True)
    res = dict(ver=CACHE_VER, keys=len(keys_hex), rpf=rpf, files=nfiles, bytes=nbytes, ents=ents)
    os.makedirs(os.path.dirname(out_p), exist_ok=True)
    json.dump(res, open(out_p, 'w', encoding='utf-8'))
    return res


def prop_stage(args, jobs):
    t0 = time.time()
    lst = os.path.join(CACHE, 'props_list.txt')
    if args.refresh or not os.path.exists(lst):
        r1 = run([VICERPF, 'find', GAME, '*.zft'])
        r2 = run([VICERPF, 'find', GAME, '*.zdr'])
        with open(lst, 'w', encoding='utf-8') as f:
            for line in (r1.stdout + r2.stdout).splitlines():
                if 'levels/americas/props/' in line and 'core_bvh4' not in line:
                    f.write(line.strip() + '\n')
    paths = {}
    for line in open(lst, encoding='utf-8'):
        line = line.strip()
        name, ext = os.path.splitext(line.rsplit('/', 1)[-1])
        if NAME_RE.search(name) and not NAME_SKIP.search(name):
            if name not in paths or ext == '.zft':
                paths[name] = line
    log('name source: %d prop archetypes match the rail name rule (of %d prop drawables / fragments)' %
        (len(paths), sum(1 for _ in open(lst, encoding='utf-8'))))
    tdir = os.path.join(CACHE, 'props')
    os.makedirs(tdir, exist_ok=True)
    templates = {}
    tcache_p = os.path.join(CACHE, 'templates.json')
    tcache = {}
    if os.path.exists(tcache_p) and not args.refresh:
        tcache = json.load(open(tcache_p, encoding='utf-8'))
    for name, p in sorted(paths.items()):
        if name in tcache and tcache[name].get('ver') == CACHE_VER:
            templates[name] = tcache[name]
            continue
        local = os.path.join(tdir, *p.split('/'))
        if not os.path.exists(local):
            run([VICERPF, 'extract', P.GAME + '/' + p.rsplit('/', 1)[0], '-p', p.rsplit('/', 1)[1], '-o', tdir])
        if not os.path.exists(local):
            templates[name] = dict(ver=CACHE_VER, rails=[], info='extract failed', path=p)
            continue
        rails, zmin, info = template_rails(local)
        templates[name] = dict(ver=CACHE_VER, rails=rails or [], zmin=zmin, info=info, path=p)
    json.dump(templates, open(tcache_p, 'w', encoding='utf-8'), indent=0)
    with_r = {n: t for n, t in templates.items() if t['rails']}
    log('templates: %d archetypes decoded, %d with rails (%d template rails)' %
        (len(templates), len(with_r), sum(len(t['rails']) for t in with_r.values())))
    for n in sorted(with_r):
        log('  template %-44s %2d rails  (%s)' % (n, len(with_r[n]['rails']), with_r[n]['info']))
    if not with_r:
        return [], {}
    h = name64s(sorted(with_r))
    keys_hex = sorted('0x%016X' % h[n] for n in with_r)
    by_key = {'0x%016X' % h[n]: n for n in with_r}
    r = run([VICERPF, 'find', GAME, '*_metadata.rpf'])
    metas = sorted(x.strip() for x in r.stdout.splitlines() if 'levels/americas/map/' in x)
    if args.only_meta:
        metas = [m for m in metas if args.only_meta in m]
    log('placements: scanning %d *_metadata.rpf containers for %d archetypes' % (len(metas), len(keys_hex)))
    ents, nfiles, nbytes = [], 0, 0
    with ProcessPoolExecutor(jobs) as ex:
        futs = [ex.submit(do_meta, m, keys_hex, args.refresh) for m in metas]
        for k, f in enumerate(futs):  # container order: the dedupe below keeps the same record every run
            d = f.result()
            ents += d['ents']
            nfiles += d['files']
            nbytes += d['bytes']
    # one entity can appear in several ymaps (lod copies / variants): dedupe by model + position
    seen = {}
    for e in ents:
        k = (e['n64'], round(e['pos'][0], 2), round(e['pos'][1], 2), round(e['pos'][2], 2))
        seen.setdefault(k, e)
    ents = list(seen.values())
    log('placements: %d metadata files (%.1f GB) -> %d placements of rail-named props' % (nfiles, nbytes / 1e9, len(ents)))
    rails = []
    per = {}
    for e in ents:
        n = by_key.get(e['n64'])
        if not n:
            continue
        per[n] = per.get(n, 0) + 1
        q = qconj(e['quat'])
        s = (e['scale'][0], e['scale'][0], e['scale'][1])
        for tr in with_r[n]['rails']:
            pts = []
            for v in (tr['a'], tr['b']):
                w = qrot(q, (v[0] * s[0], v[1] * s[1], v[2] * s[2]))
                pts.append(tuple(w[c] + e['pos'][c] for c in range(3)))
            if not shape_ok(pts[0], pts[1]):
                continue
            rails.append(dict(a=list(pts[0]), b=list(pts[1]), hw=tr['hw'] * s[0], prim=tr['prim'], kind=2, src=2,
                              arch=e['n64'], name=n))
    for n in sorted(per, key=lambda x: -per[x])[:25]:
        log('  placed %-44s x%d' % (n, per[n]))
    log('prop stage: %d world prop rails, %.0f s' % (len(rails), time.time() - t0))
    return rails, per


# ======================================================================================================
# merge
# ======================================================================================================
def plan_dist(p, a, b):
    """Plan distance from p to segment ab and the segment's z there."""
    dx, dy = b[0] - a[0], b[1] - a[1]
    L2 = dx * dx + dy * dy
    t = 0.0 if L2 < 1e-12 else max(0.0, min(1.0, ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / L2))
    return math.hypot(p[0] - a[0] - dx * t, p[1] - a[1] - dy * t), a[2] + (b[2] - a[2]) * t


def direction(r):
    d = sub(r['b'], r['a'])
    L = length(d)
    return tuple(x / L for x in d) if L > 1e-9 else (1.0, 0.0, 0.0)


def seg3_dist(p, a, b):
    ab = sub(b, a)
    L2 = ab[0] ** 2 + ab[1] ** 2 + ab[2] ** 2
    t = 0.0 if L2 < 1e-12 else max(0.0, min(1.0, ((p[0] - a[0]) * ab[0] + (p[1] - a[1]) * ab[1] + (p[2] - a[2]) * ab[2]) / L2))
    q = (a[0] + ab[0] * t, a[1] + ab[1] * t, a[2] + ab[2] * t)
    return length(sub(p, q))


class Grid:
    def __init__(self, cell=2.0):
        self.c, self.m = cell, {}

    def add(self, i, r):
        for k in self.keys(r, 0.2):
            self.m.setdefault(k, []).append(i)

    def keys(self, r, pad):
        c = self.c
        x0, x1 = min(r['a'][0], r['b'][0]) - pad, max(r['a'][0], r['b'][0]) + pad
        y0, y1 = min(r['a'][1], r['b'][1]) - pad, max(r['a'][1], r['b'][1]) + pad
        return [(x, y) for x in range(int(math.floor(x0 / c)), int(math.floor(x1 / c)) + 1)
                for y in range(int(math.floor(y0 / c)), int(math.floor(y1 / c)) + 1)]

    def near(self, r, pad):
        s = set()
        for k in self.keys(r, pad):
            s.update(self.m.get(k, ()))
        return s


def parallel(r1, r2, deg):
    d1, d2 = direction(r1), direction(r2)
    return abs(sum(d1[k] * d2[k] for k in range(3))) >= math.cos(math.radians(deg))


def covered(r, by):
    """r lies on `by` (both ends and the middle within DUP_D in 3D) and is parallel."""
    if not parallel(r, by, DUP_DEG):
        return False
    mid = tuple((r['a'][k] + r['b'][k]) * 0.5 for k in range(3))
    return all(seg3_dist(p, by['a'], by['b']) <= DUP_D + max(r['hw'], by['hw']) * 0.5 for p in (r['a'], r['b'], mid))


def merge(rails):
    log('merge: %d input pieces' % len(rails))
    # tops 0.15..0.30 m up are kept for tubes only (the park's low round bars); a thin box that low is curb / step trim
    n0 = len(rails)
    rails = [r for r in rails if not (r.get('prim') == 2 and r.get('h') is not None and r['h'] < BOX_H_MIN_TOP)]
    log('merge: %d thin boxes with a top under %.2f m dropped (curb / step trim) -> %d' % (n0 - len(rails), BOX_H_MIN_TOP, len(rails)))
    # 1. duplicates: longest first; a piece lying on a kept one is dropped (its source folded in)
    rails.sort(key=lambda r: -length(sub(r['b'], r['a'])))
    g = Grid()
    kept = []
    dup = 0
    for r in rails:
        hit = None
        for j in sorted(g.near(r, 0.1)):
            if covered(r, kept[j]):
                hit = kept[j]
                break
        if hit is not None:
            hit['src'] |= r['src']
            if r['src'] & 2 and not hit.get('arch'):
                hit['arch'], hit['name'] = r.get('arch'), r.get('name')
            dup += 1
            continue
        g.add(len(kept), r)
        kept.append(r)
    log('merge: %d duplicates dropped (mover vs hi@, geom vs name, overlapping pieces) -> %d' % (dup, len(kept)))
    # 2. join collinear pieces: one pass; a grown rail is re-queried until nothing more joins
    joins = 0
    g = Grid()
    for i, r in enumerate(kept):
        g.add(i, r)
    alive = [True] * len(kept)
    for i in range(len(kept)):
        if not alive[i]:
            continue
        grown = True
        while grown:
            grown = False
            r = kept[i]
            for j in sorted(g.near(r, JOIN_GAP)):
                if j == i or not alive[j]:
                    continue
                s = kept[j]
                if r['kind'] != s['kind'] or not parallel(r, s, JOIN_DEG):
                    continue
                if min(length(sub(pa, pb)) for pa in (r['a'], r['b']) for pb in (s['a'], s['b'])) > JOIN_GAP:
                    continue
                ends = [r['a'], r['b'], s['a'], s['b']]
                far = max(((p, q) for p in ends for q in ends), key=lambda pq: length(sub(pq[0], pq[1])))
                nr = dict(r, a=list(far[0]), b=list(far[1]))
                if any(seg3_dist(p, nr['a'], nr['b']) > JOIN_OFF for p in ends):
                    continue
                nr['hw'] = max(r['hw'], s['hw'])
                nr['src'] = r['src'] | s['src']
                nr['pieces'] = r.get('pieces', 1) + s.get('pieces', 1)
                if not nr.get('arch') and s.get('arch'):
                    nr['arch'], nr['name'] = s['arch'], s.get('name')
                kept[i] = nr
                alive[j] = False
                g.add(i, nr)
                joins += 1
                grown = True
                break
    kept = [r for k, r in enumerate(kept) if alive[k]]
    log('merge: %d joins -> %d rails' % (joins, len(kept)))
    # 3. lower bars
    g = Grid()
    for i, r in enumerate(kept):
        g.add(i, r)
    lower = set()
    for i, r in enumerate(kept):
        L = length(sub(r['b'], r['a']))
        n = max(2, int(L / 0.25))
        under = 0
        near = [kept[j] for j in g.near(r, 0.2) if j != i]
        for k in range(n):
            f = (k + 0.5) / n
            p = tuple(r['a'][c] + (r['b'][c] - r['a'][c]) * f for c in range(3))
            for s in near:
                d, z = plan_dist(p, s['a'], s['b'])
                if d < 0.15 and LOWER_DZ[0] < z - p[2] < LOWER_DZ[1]:
                    under += 1
                    break
        if under * 2 >= n:
            lower.add(i)
    kept = [r for k, r in enumerate(kept) if k not in lower]
    log('merge: %d lower bars dropped (another rail 3-46 cm straight above over half the length)' % len(lower))
    kept = chain(kept)
    short = sum(1 for r in kept if rail_len(r) < RAIL_MIN)
    kept = [r for r in kept if rail_len(r) >= RAIL_MIN]
    log('merge: %d rails under %.1f m dropped -> %d rails' % (short, RAIL_MIN, len(kept)))
    return kept


# ======================================================================================================
# output
# ======================================================================================================
def pts_of(r):
    return r.get('pts') or [r['a'], r['b']]


def rail_len(r):
    p = pts_of(r)
    return sum(length(sub(p[i + 1], p[i])) for i in range(len(p) - 1))


def chain(rails):
    """Pieces whose ends meet (CHAIN_GAP) and turn less than CHAIN_DEG become polylines (curved handrails made of
    short capsules, bends). Each end links to its best partner only when that is mutual."""
    g = Grid()
    for i, r in enumerate(rails):
        g.add(i, r)
    cosmax = math.cos(math.radians(CHAIN_DEG))

    def end_dir(r, e):  # unit direction leaving the rail through end e (0 = a, 1 = b)
        d = direction(r)
        return d if e == 1 else (-d[0], -d[1], -d[2])
    best = {}
    for i, r in enumerate(rails):
        for e, p in ((0, r['a']), (1, r['b'])):
            cand = None
            for j in sorted(g.near(r, CHAIN_GAP)):
                if j == i or rails[j]['kind'] != r['kind']:
                    continue
                s_ = rails[j]
                for f, q in ((0, s_['a']), (1, s_['b'])):
                    dd = length(sub(p, q))
                    if dd > CHAIN_GAP:
                        continue
                    d1, d2 = end_dir(r, e), end_dir(s_, f)
                    if -(d1[0] * d2[0] + d1[1] * d2[1] + d1[2] * d2[2]) < cosmax:  # continuing, not folding back
                        continue
                    if cand is None or dd < cand[0]:
                        cand = (dd, j, f)
            if cand:
                best[(i, e)] = (cand[1], cand[2])
    link = {k: v for k, v in best.items() if best.get(v) == k}
    seen, out, chained = set(), [], 0
    for i in range(len(rails)):
        if i in seen:
            continue
        # walk to one end of the chain
        start, e = i, 0
        steps = 0
        while (start, e) in link and steps < 100000:
            j, f = link[(start, e)]
            if j == i:
                break
            start, e = j, 1 - f
            steps += 1
        # walk forward from (start, leaving through 1 - e)
        pts, members, cur, ent = [], [], start, e
        while True:
            if cur in seen:
                break
            seen.add(cur)
            members.append(cur)
            r = rails[cur]
            seq = [r['a'], r['b']] if ent == 0 else [r['b'], r['a']]
            if pts and length(sub(pts[-1], seq[0])) <= CHAIN_GAP:
                pts[-1] = [(pts[-1][k] + seq[0][k]) * 0.5 for k in range(3)]
                pts.append(list(seq[1]))
            else:
                pts += [list(seq[0]), list(seq[1])]
            nxt = link.get((cur, 1 - ent))
            if not nxt:
                break
            cur, ent = nxt
        if len(members) == 1:
            out.append(rails[members[0]])
            continue
        base = dict(rails[members[0]])
        base['pts'] = pts
        base['a'], base['b'] = pts[0], pts[-1]
        base['hw'] = max(rails[m]['hw'] for m in members)
        base['src'] = 0
        for m in members:
            base['src'] |= rails[m]['src']
        base['pieces'] = sum(rails[m].get('pieces', 1) for m in members)
        chained += len(members)
        out.append(base)
    log('merge: %d pieces chained into %d polylines (ends within %.0f cm, turns under %.0f deg)' % (
        chained, sum(1 for r in out if r.get('pts')), CHAIN_GAP * 100, CHAIN_DEG))
    return out


def cell_of(r):
    mx, my = (r['a'][0] + r['b'][0]) * 0.5, (r['a'][1] + r['b'][1]) * 0.5
    return int(math.floor(mx / CELL)), int(math.floor(my / CELL))


def write_cells(rails, out_dir, region=None):
    os.makedirs(out_dir, exist_ok=True)
    for f in os.listdir(out_dir):
        if f.endswith('.bin'):
            os.remove(os.path.join(out_dir, f))
    cells = {}
    for r in rails:
        if region and not (region[0] <= r['a'][0] <= region[2] and region[1] <= r['a'][1] <= region[3]):
            continue
        cells.setdefault(cell_of(r), []).append(r)
    total = 0
    for (cx, cy), lst in sorted(cells.items()):
        b = bytearray(struct.pack('<4sIiiII', b'SKRL', 1, cx, cy, len(lst), 0))
        for r in lst:
            arch = int(r['arch'], 16) if r.get('arch') else 0
            P = pts_of(r)[:255]
            b += struct.pack('<BBBBfQ', r['kind'], r['src'], len(P), r['prim'], r['hw'], arch)
            for q in P:
                b += struct.pack('<3f', *q)
        with open(os.path.join(out_dir, '%d_%d.bin' % (cx, cy)), 'wb') as f:
            f.write(b)
        total += len(b)
    return len(cells), total


# ======================================================================================================
# validation
# ======================================================================================================
def park_table():
    rails = []
    rx = re.compile(r'\{(-?[\d.]+)f, (-?[\d.]+)f, (-?[\d.]+)f, (-?[\d.]+)f, (-?[\d.]+)f, (-?[\d.]+)f, ([\d.]+)f, "([^"]*)", (\d)\}')
    in_park = False
    for line in open(PARK_HPP, encoding='utf-8'):
        if 'kParkRails[]' in line:
            in_park = True
        elif in_park and line.startswith('};'):
            break
        m = rx.search(line) if in_park else None
        if m:
            v = [float(m.group(i)) for i in range(1, 8)]
            rails.append(dict(a=v[0:3], b=v[3:6], hw=v[6] / 2, src=m.group(8), kind=int(m.group(9))))
    return rails


def overlap(t, rails, tol=0.10):
    """Fraction of table rail t covered by output rails within tol (3D, top line)."""
    L = length(sub(t['b'], t['a']))
    n = max(2, int(L / 0.1))
    hit, best = 0, None
    for k in range(n):
        f = (k + 0.5) / n
        p = tuple(t['a'][c] + (t['b'][c] - t['a'][c]) * f for c in range(3))
        for r in rails:
            P = pts_of(r)
            d = min(seg3_dist(p, P[k], P[k + 1]) for k in range(len(P) - 1))
            if d <= tol:
                hit += 1
                best = d if best is None else min(best, d)
                break
    return hit / n, best


def validate(rails, park_box=(-1017.0, 47.0, -943.0, 170.0)):
    tab = park_table()
    inside = [r for r in rails if park_box[0] <= r['a'][0] <= park_box[2] and park_box[1] <= r['a'][1] <= park_box[3]]
    lines = ['# Map rails vs the park table (park_rails_data.hpp), box x %.0f..%.0f y %.0f..%.0f' % (
        park_box[0], park_box[2], park_box[1], park_box[3]), '']
    lines.append('generated rails in the park box: %d (%.0f m)' % (len(inside), sum(rail_len(r) for r in inside)))
    res = {}
    for kind, lab in ((1, 'tube'), (2, 'static prop'), (0, 'lip pair (out of scope: lips)')):
        sub_t = [t for t in tab if t['kind'] == kind]
        m = p = miss = 0
        for t in sub_t:
            f, _ = overlap(t, inside)
            if f >= 0.6:
                m += 1
            elif f > 0.1:
                p += 1
            else:
                miss += 1
        res[lab] = (len(sub_t), m, p, miss)
        lines.append('table %-32s %3d: matched %3d (>= 60%% covered within 10 cm), partial %3d, missed %3d' % (lab, len(sub_t), m, p, miss))
    fam = {}
    for t in tab:
        if t['kind'] != 1:
            continue
        k = ('snake-run ridge (01 p68)' if 'p68' in t['src'] else 'perimeter edge (01 p8/p15/p76)' if t['src'].startswith('01 ')
             else 'structure rail (_a.._f, _railsa/b)')
        f, _ = overlap(t, inside)
        v = fam.setdefault(k, [0, 0, []])
        v[0] += 1
        if f >= 0.6:
            v[1] += 1
        else:
            v[2].append(t['src'])
    for k, v in fam.items():
        lines.append('  table tubes, %-34s %3d: matched %3d; missed: %s' % (k, v[0], v[1], ', '.join(v[2]) if len(v[2]) < 12 else '%d' % len(v[2])))
    extras = []
    for r in inside:
        t2 = dict(a=r['a'], b=r['b'])
        f, _ = overlap(t2, tab)
        if f < 0.3:
            extras.append(r)
    lines.append('extras (generated, < 30%% on any table rail): %d' % len(extras))
    for r in sorted(extras, key=lambda r: -rail_len(r))[:25]:
        lines.append('  (%.2f, %.2f, %.2f)->(%.2f, %.2f, %.2f) %.2f m hw %.3f prim %d src %d h %s %s' % (
            *r['a'], *r['b'], rail_len(r), r['hw'], r['prim'], r['src'], r.get('h'), r.get('name') or r.get('file', '')))
    return lines, res, extras


def area_report(rails, box, title):
    inside = [r for r in rails if box[0] <= r['a'][0] <= box[2] and box[1] <= r['a'][1] <= box[3]]
    lines = ['', '# %s: box x %.0f..%.0f y %.0f..%.0f' % (title, box[0], box[2], box[1], box[3])]
    by = {}
    for r in inside:
        k = ('prop ' + (r.get('name') or '?')) if r['kind'] == 2 else ('tube r<=5cm' if r['prim'] in (0, 1) and r['hw'] <= 0.05
                                                                       else 'tube/bar' if r['prim'] in (0, 1) else 'thin box')
        by.setdefault(k, []).append(r)
    lines.append('rails: %d, %.0f m' % (len(inside), sum(rail_len(r) for r in inside)))
    for k in sorted(by, key=lambda k: -len(by[k])):
        lines.append('  %-50s %4d  %.0f m' % (k, len(by[k]), sum(rail_len(r) for r in by[k])))
    lines.append('longest (visit these):')
    for r in sorted(inside, key=lambda r: -rail_len(r))[:15]:
        lines.append('  (%.1f, %.1f, %.2f)->(%.1f, %.1f, %.2f) %.1f m, top %.2f m above ground, hw %.3f, %s' % (
            *r['a'], *r['b'], rail_len(r), r.get('h') or -1, r['hw'],
            ('prop ' + r.get('name', '')) if r['kind'] == 2 else ('tube' if r['prim'] in (0, 1) else 'box') + (' +name' if r['src'] == 3 else '')))
    return lines


# ======================================================================================================
def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 4) - 1))
    ap.add_argument('--only', default='', help='substring of the zbn containers to process (test runs)')
    ap.add_argument('--only-meta', dest='only_meta', default='', help='substring of the metadata containers')
    ap.add_argument('--no-props', action='store_true')
    ap.add_argument('--refresh', action='store_true')
    ap.add_argument('--out', default=os.path.join(AN, 'prebake'), help='cell folder (plugins\\skate\\rails\\prebake)')
    ap.add_argument('--region', type=float, nargs=4, default=None)
    args = ap.parse_args()
    os.makedirs(AN, exist_ok=True)
    os.makedirs(CACHE, exist_ok=True)
    open(os.path.join(AN, 'map_rails.log'), 'w').close()
    t0 = time.time()
    r = run([VICERPF, 'find', GAME, '*.zbn'])
    allz = [x.strip() for x in r.stdout.splitlines() if x.strip()]
    conts = {}
    for p in allz:
        conts.setdefault(p.rsplit('/', 1)[0], 0)
        conts[p.rsplit('/', 1)[0]] += 1
    groups = {}
    for c, n in conts.items():
        g = 'map/environment' if '/map/environment/' in c else 'map/terrain' if '/map/terrain/' in c else \
            'interiors' if '/interiors/' in c else 'pack (missions)'
        groups.setdefault(g, [0, 0])
        groups[g][0] += 1
        groups[g][1] += n
    log('inventory: %d .zbn entries in %d containers: %s' % (len(allz), len(conts), ', '.join(
        '%s %d files / %d containers' % (g, v[1], v[0]) for g, v in sorted(groups.items()))))
    todo = sorted(c for c in conts if '/map/' in c and (not args.only or args.only in c))
    log('geom stage: %d containers (map environment + terrain%s), %d jobs' % (len(todo), ', only ' + args.only if args.only else '', args.jobs))
    pieces = []
    tot = {}
    done = 0
    with ProcessPoolExecutor(args.jobs) as ex:
        futs = {ex.submit(do_container, c, args.refresh): c for c in todo}
        for f in futs:  # container order (merge sorts by length; equal lengths keep this order)
            d = f.result()
            done += 1
            P.progress(done, len(todo), 'geometry: containers %d / %d' % (done, len(todo)), 0, 80)
            for k, v in d['stats'].items():
                if isinstance(v, (int, float)):
                    tot[k] = tot.get(k, 0) + v
            for p in d['rails']:
                p.update(kind=1, src=1, rpf=d['rpf'])
                pieces.append(p)
            if done % 50 == 0 or done == len(todo):
                log('  %d/%d containers, %d pieces, %.0f s' % (done, len(todo), len(pieces), time.time() - t0))
    log('geom stage: %s' % ', '.join('%s %s' % (k, round(v, 1) if isinstance(v, float) else v) for k, v in sorted(tot.items())))
    prop_rails, per = ([], {}) if args.no_props else prop_stage(args, args.jobs)
    rails = merge(pieces + prop_rails)
    for r in rails:
        r['len'] = round(rail_len(r), 3)
    n_cells, nbytes = write_cells(rails, args.out, args.region)
    json.dump(rails, open(os.path.join(AN, 'map_rails.json'), 'w', encoding='utf-8'))
    by_src = {}
    for r in rails:
        k = ('geom', 'name', 'both')[r['src'] - 1] + '/' + ('tube', 'prop')[r['kind'] - 1]
        by_src[k] = by_src.get(k, 0) + 1
    log('output: %d rails (%.0f km) in %d cells, %.2f MB -> %s; by source %s' % (
        len(rails), sum(r['len'] for r in rails) / 1000, n_cells, nbytes / 1e6, args.out, by_src))
    rep, res, _ = validate(rails)
    rep += area_report(rails, (-1100.0, 40.0, -900.0, 230.0), 'Around the skate park (-970, 130), 200 x 190 m')
    # the busiest 256 m square (4 x 4 cells) outside the park block: a street sample
    dens = {}
    for r in rails:
        cx, cy = cell_of(r)
        dens[(cx // 4, cy // 4)] = dens.get((cx // 4, cy // 4), 0) + 1
    for (bx, by), n in sorted(dens.items(), key=lambda kv: -kv[1])[:3]:
        box = (bx * 256.0, by * 256.0, bx * 256.0 + 256, by * 256.0 + 256)
        rep += area_report(rails, box, 'Dense 256 m square (%d rails)' % n)
    with open(os.path.join(AN, 'map_rails_validation.txt'), 'w', encoding='utf-8') as f:
        f.write('\n'.join(rep) + '\n')
    for line in rep:
        log(line)
    json.dump(dict(inventory=dict(zbn=len(allz), containers=len(conts), groups=groups), geom=tot,
                   props=dict(placed=per), rails=len(rails), cells=n_cells, bytes=nbytes, by_src=by_src,
                   park=res, secs=round(time.time() - t0)),
              open(os.path.join(AN, 'map_rails_summary.json'), 'w', encoding='utf-8'), indent=1)
    log('done in %.0f s' % (time.time() - t0))


if __name__ == '__main__':
    main()
