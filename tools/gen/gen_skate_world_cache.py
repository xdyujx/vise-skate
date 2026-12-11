"""Static-world collision cache for vise-skate from GTA VI's map collision (.zbn), offline (2026-12-09).

The GTA V skate mod (SK8V) ships an offline world cache (its `world-cache` tool: YBN -> SVWC tiles) so the skater
collides with the game's own triangles. This is the GTA VI counterpart for vise-skate: every static map bound
(levels/americas/map: environment + terrain containers), decoded with zbn.py's layout, the children a ped collides
with only, clipped into the bake grid's 64 m cells, quantised to millimetres and written as one compact tile per cell.
The plugin (world_cache.cpp, PORT.md section 44) streams the tiles near the player on a worker thread and pushes them
as exact triangles instead of the probe-sampled heightfield. Method, format and validation:
code/brain/world/skate/notes/2026-12-09-world-cache.md.

What goes in [static]:
  - files: the MOVER set of each map block (`<block>_<n>_<k>.zbn`, terrain `n01_w02_<k>.zbn`, terrain
    `*_placement_instances_<k>.zbn`). Left out: `hi@` (vehicle / high-detail set: thin rails and props, LOS probes do not
    hit it), `low_poly_collisions` (distance LOD copies), `*_water*` (water surfaces), map-state variants (IPL states,
    e.g. `ss_24_ss_24_druglab_intact_0`, `*_raid_bridge_collapse_destroyed_*`: their state in game is unknown) and
    hash-named files.
  - children by composite flags (u64 type, u64 include; GTA V CodeWalker numbering, which matches GTA VI's low bits):
    kept when the include flags have PED (1 << 9), minus FOLIAGE (type 1 << 19, peds walk through) and MAP_STAIRS
    (type 1 << 30: the smooth slopes peds walk on over steps; the skater needs the steps). Vehicle-only (type 0x20,
    include 0x2000040), cover-only (0x10), camera-only and river children have no PED bit and are left out.
  - triangles as stored (outward / up winding); box primitives as 12 triangles; capsules / cylinders / spheres as
    6-sided prisms with polygon caps (posts, bollards); materials kept as the raw u64 ids in a per-tile table (no SK8V surface mapping
    yet: the plugin sends material 0, as the park prebake does).
Clean-up per cell: exact repeats (same three corners to the millimetre, same winding) and degenerate triangles dropped;
coplanar regions merged (gen_skate_park_prebake.simplify, per material) unless --no-simplify.
Props: placed props with their own collision (ymap placements of `levels/americas/props` archetypes, from
gen_skate_object_rails.py's placement index) are NOT in the map bounds. Their footprints (bound bbox, rotated, + 0.25 m)
are written as a 1 m mask per tile; the plugin leaves those squares to live sampling.

Tile file (one per 64 m cell, <out>/tiles/<cx>_<cy>.skwc, cx = floor(x / 64)), little-endian, packed:
  header (64 bytes): char magic[4] "SKWC"; u32 version 1; u32 image size 0x0B06D000; u32 timestamp 1794606036;
                     i32 cx, cy; u32 nverts, ntris, nmat; u32 flags (bit 0: 32-bit index codes); i32 zmin_mm, zmax_mm;
                     u32 prop squares; u32 compression (0 none, 4 XPRESS_HUFF, 5 LZMS: the Windows Compression API in
                     buffer mode, cabinet.dll); u32 payload size raw; u32 payload size stored
  payload (compressed as a whole):
    nmat x u64       material ids (GTA VI raw)
    nverts x u16     x deltas, then nverts x u16 y deltas (mod 65536), then nverts x i32 z deltas: each vertex minus the
                     previous one (the first from 0); x, y in mm from the cell's south-west corner (0..64000), z in mm
    ntris x 3 x u16  index codes (u32 with flag bit 0): 0 = the next new vertex (vertices are numbered in first use),
                     c > 0 = vertex (next new - c); winding as in the game (counter-clockwise seen from outside)
    ntris x u8       material index (255 = past the table)
    512 bytes        prop mask: 64 x 64 bits, square (ix, iy) at byte (iy * 64 + ix) >> 3, bit ix & 7
Triangles wholly below --zcut (default -5 m: the sea bed) are left out; a cell left with nothing gets no file.
<out>/index.tsv: one line per tile (cx cy ntris nverts bytes zmin zmax props); <out>/gen.log; <out>/summary.json.
Game-derived: the output goes to generated/data/worldcache/ (or --out) and the user's install, never into a repo.

Run (python 3.12, stdlib only, from the workspace root):
  python -I tools/gen/gen_skate_world_cache.py --jobs 24                 whole map (stages: props, geom, tiles)
  python -I tools/gen/gen_skate_world_cache.py --only ss_merged --region -1100 0 -900 200
  python -I tools/gen/gen_skate_world_cache.py --validate               compare with the user's in-game bakes
Work files: extracted/_analysis/worldcache/ (parts per container and cell, props bbox cache, tmp extraction).
"""
import argparse
import glob
import json
import math
import os
import re
import shutil
import sqlite3
import struct
import subprocess
import sys
import time
import zlib
from array import array
from concurrent.futures import ProcessPoolExecutor, as_completed

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import zbn  # noqa: E402

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import skate_paths as P  # noqa: E402  (game dump, vicerpf, generated/ paths: setup.ps1)
ROOT = P.WORKROOT  # extraction caches live under generated/work
VICERPF = P.VICERPF
GAME = P.GAME
AN = os.path.join(ROOT, 'extracted', '_analysis', 'worldcache')
PARTS = os.path.join(AN, 'parts')
TMP = os.path.join(AN, 'tmp')
OUT_DEF = os.path.join(P.DATA, 'worldcache')
PLACEMENTS = os.path.join(ROOT, 'extracted', '_analysis', 'objrails', 'placements.sqlite')
NAMES = os.path.join(ROOT, 'extracted', '_analysis', 'objrails', 'names.tsv')
VISE_BIN = P.BIN
PARTS_VER = 2

CELL_MM = 64000
IMAGE_SIZE, TIMESTAMP = 0x0B06D000, 1794606036
PED, FOLIAGE, STAIRS = 1 << 9, 1 << 19, 1 << 30
PRISM_SIDES = 6
PROP_PAD = 0.25

FILE_BLOCK = re.compile(r'^[a-z]+[0-9]*(?:_[a-z]+[0-9]*)?_[0-9]+[a-z]?_[0-9]+\.zbn$')
FILE_TERRAIN = re.compile(r'^[ns][0-9]+_[ew][0-9]+_(?:[0-9]+|placement_instances_[0-9]+)\.zbn$')
CONT_SKIP = re.compile(r'low_poly_collisions|/water/|_water')


def log(*a):
    s = ' '.join(str(x) for x in a)
    print(s, flush=True)
    with open(os.path.join(AN, 'gen.log'), 'a', encoding='utf-8') as f:
        f.write(s + '\n')


def run(args):
    return subprocess.run(args, cwd=ROOT, capture_output=True, text=True)


def safe(p):
    return re.sub(r'[^A-Za-z0-9_.-]+', '_', p)[-150:]


def file_class(name):
    n = name.lower()
    if n.startswith('hi@') or n.startswith('ma@'):
        return 'hi'
    if 'low_poly' in n or '_water' in n:
        return 'skip'
    if FILE_BLOCK.match(n) or FILE_TERRAIN.match(n):
        return 'base'
    if re.match(r'^[0-9a-f]{16}\.zbn$', n):
        return 'hashed'
    return 'state'


def keep_child(tf, inc):
    if tf == 0 and inc == 0:
        return True
    return bool(inc & PED) and not tf & FOLIAGE and not tf & STAIRS


# ======================================================================================================
# decode (layout: zbn.py / code/brain/world/notes/2026-12-08-zbn-bounds-format.md)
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


def _xf(m, p):
    if m is None:
        return p
    return (m[0][0] * p[0] + m[1][0] * p[1] + m[2][0] * p[2] + m[3][0],
            m[0][1] * p[0] + m[1][1] * p[1] + m[2][1] * p[2] + m[3][1],
            m[0][2] * p[0] + m[1][2] * p[1] + m[2][2] * p[2] + m[3][2])


def _mm(p):
    return (int(round(p[0] * 1000.0)), int(round(p[1] * 1000.0)), int(round(p[2] * 1000.0)))


def prism_tris(p0, p1, r, sides=PRISM_SIDES):
    """Capsule / cylinder / sphere stand-in: a `sides`-gon prism from p0 to p1 (radius r), caps as polygon fans,
    wound outward (2 * sides + 2 * (sides - 2) triangles)."""
    ax = zbn._sub(p1, p0)
    if math.sqrt(zbn._dot(ax, ax)) < 1e-6:
        ax = (0.0, 0.0, 1.0)
    w = zbn._norm(ax)
    u = zbn._norm(zbn._cross(w, (0.0, 0.0, 1.0) if abs(w[2]) < 0.9 else (1.0, 0.0, 0.0)))
    v = zbn._cross(w, u)
    ring = [zbn._add(zbn._mulv(u, math.cos(2 * math.pi * i / sides) * r), zbn._mulv(v, math.sin(2 * math.pi * i / sides) * r))
            for i in range(sides)]
    A = [zbn._add(p0, q) for q in ring]
    B = [zbn._add(p1, q) for q in ring]
    mid = zbn._mulv(zbn._add(p0, p1), 0.5)
    tris = []

    def out(t):
        n = zbn._cross(zbn._sub(t[1], t[0]), zbn._sub(t[2], t[0]))
        m = zbn._mulv(zbn._add(zbn._add(t[0], t[1]), t[2]), 1.0 / 3)
        tris.append(t if zbn._dot(n, zbn._sub(m, mid)) >= 0 else (t[0], t[2], t[1]))
    for i in range(sides):
        j = (i + 1) % sides
        out((A[i], A[j], B[j]))
        out((A[i], B[j], B[i]))
    for i in range(1, sides - 1):
        out((A[0], A[i], A[i + 1]))
        out((B[0], B[i], B[i + 1]))
    return tris


def walk(b, o, mat, flags, out, st):
    """Appends (A, B, C, material id) world triangles (floats) of the kept children of the bound at o."""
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
            f = struct.unpack_from('<QQ', b, fl + 16 * i) if fl is not None else (0, 0)
            walk(b, c, zbn._mul(mat, m), f, out, st)
        return
    keep = keep_child(*flags)
    if t in (zbn.T_BVH, zbn.T_GEOM):
        nv, np_ = _u32(b, o + 0xD0), _u32(b, o + 0xD4)
        if not keep:
            st['child_dropped'] += 1
            st['tris_dropped'] += np_
            k = '%#x/%#x' % flags
            st['dropped_by_flags'][k] = st['dropped_by_flags'].get(k, 0) + np_
            return
        st['child_kept'] += 1
        uq, ctr = struct.unpack_from('<3f', b, o + 0x90), struct.unpack_from('<3f', b, o + 0xA0)
        vp, pp = _ptr(b, o + 0xB0), _ptr(b, o + 0x88)
        a = array('h')
        a.frombytes(b[vp:vp + 6 * nv])
        ux, uy, uz = uq
        cx, cy, cz = ctr
        V = [(a[3 * i] * ux + cx, a[3 * i + 1] * uy + cy, a[3 * i + 2] * uz + cz) for i in range(nv)]
        if mat is not None:
            V = [_xf(mat, p) for p in V]
        nm = b[o + 0x120]
        mp, ip = _ptr(b, o + 0xF0), _ptr(b, o + 0x118)
        mids = [struct.unpack_from('<Q', b, mp + 8 * k)[0] for k in range(nm)] if mp is not None else []
        pm = b[ip:ip + np_] if ip is not None else bytes(np_)
        P = array('H')
        P.frombytes(b[pp:pp + 16 * np_])
        for k in range(np_):
            j = 8 * k
            typ = P[j + 1] >> 8
            mi = pm[k] if k < len(pm) else 0
            mid = mids[mi] if mi < len(mids) else 0
            if typ == zbn.P_TRI:
                i0, i1, i2 = P[j + 2] & 0x7FFF, P[j + 3] & 0x7FFF, P[j + 4] & 0x7FFF
                if i0 >= nv or i1 >= nv or i2 >= nv:
                    st['bad_index'] += 1
                    continue
                out.append((V[i0], V[i1], V[i2], mid))
                st['tris'] += 1
            elif typ in (zbn.P_CAPSULE, zbn.P_CYLINDER):
                e0, e1 = P[j], P[j + 4]
                r = struct.unpack_from('<f', b, pp + 16 * k + 4)[0]
                if e0 < nv and e1 < nv and 0.0 < r < 50.0:
                    for A, B, C in prism_tris(V[e0], V[e1], r):
                        out.append((A, B, C, mid))
                    st['tubes'] += 1
            elif typ == zbn.P_BOX:
                vs = P[j + 2:j + 6]
                if all(x < nv for x in vs):
                    for A, B, C in zbn.box_tris([V[x] for x in vs]):
                        out.append((A, B, C, mid))
                    st['boxes'] += 1
            elif typ == zbn.P_SPHERE:
                e0 = P[j]
                r = struct.unpack_from('<f', b, pp + 16 * k + 4)[0]
                if e0 < nv and 0.0 < r < 50.0:
                    c = V[e0]
                    for A, B, C in prism_tris((c[0], c[1], c[2] - r * 0.7), (c[0], c[1], c[2] + r * 0.7), r):
                        out.append((A, B, C, mid))
                    st['spheres'] += 1
        return
    if not keep:
        st['child_dropped'] += 1
        return
    mn, mx = struct.unpack_from('<3f', b, o + 0x30), struct.unpack_from('<3f', b, o + 0x20)
    mid = _u32(b, o + 0x4C)
    if t == zbn.T_BOX:
        loc = [(mn[0], mn[1], mn[2]), (mx[0], mx[1], mn[2]), (mx[0], mn[1], mx[2]), (mn[0], mx[1], mx[2])]
        for A, B, C in zbn.box_tris([_xf(mat, q) for q in loc]):
            out.append((A, B, C, mid))
        st['boxes'] += 1
    elif t in (0, 1, 2, 9, 13, 14):
        cx, cy, cz = [(mn[k] + mx[k]) * 0.5 for k in range(3)]
        r, hy = (mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5
        h = max(0.0, hy - r) if t == 1 else hy * (0.7 if t == 0 else 1.0)
        for A, B, C in prism_tris(_xf(mat, (cx, cy - h, cz)), _xf(mat, (cx, cy + h, cz)), r):
            out.append((A, B, C, mid))
        st['tubes'] += 1
    else:
        st['unknown_type'] += 1


# ======================================================================================================
# clipping into 64 m cells (millimetres)
# ======================================================================================================
def _clip(poly, axis, val, keep_ge):
    out = []
    n = len(poly)
    for i in range(n):
        p, q = poly[i], poly[(i + 1) % n]
        pin = p[axis] >= val if keep_ge else p[axis] <= val
        qin = q[axis] >= val if keep_ge else q[axis] <= val
        if pin:
            out.append(p)
        if pin != qin:
            t = (val - p[axis]) / (q[axis] - p[axis])
            out.append(tuple(p[k] + (q[k] - p[k]) * t if k != axis else float(val) for k in range(3)))
    return out


def split_cells(A, B, C):
    """[(cx, cy, (a, b, c) in integer mm)] of one triangle (float metres) clipped to the 64 m cells it covers."""
    a, b, c = _mm(A), _mm(B), _mm(C)
    x0, x1 = min(a[0], b[0], c[0]), max(a[0], b[0], c[0])
    y0, y1 = min(a[1], b[1], c[1]), max(a[1], b[1], c[1])
    cx0, cx1, cy0, cy1 = x0 // CELL_MM, x1 // CELL_MM, y0 // CELL_MM, y1 // CELL_MM
    # a vertex exactly on a cell's east / north border belongs to the cell below it
    if x1 % CELL_MM == 0 and cx1 > cx0:
        cx1 -= 1
    if y1 % CELL_MM == 0 and cy1 > cy0:
        cy1 -= 1
    if cx0 == cx1 and cy0 == cy1:
        return [(cx0, cy0, (a, b, c))]
    out = []
    base = [tuple(float(v) for v in p) for p in (a, b, c)]
    for cx in range(cx0, cx1 + 1):
        px = _clip(_clip(base, 0, cx * CELL_MM, True), 0, (cx + 1) * CELL_MM, False)
        if len(px) < 3:
            continue
        for cy in range(cy0, cy1 + 1):
            poly = _clip(_clip(px, 1, cy * CELL_MM, True), 1, (cy + 1) * CELL_MM, False)
            if len(poly) < 3:
                continue
            q = [(int(round(p[0])), int(round(p[1])), int(round(p[2]))) for p in poly]
            for i in range(1, len(q) - 1):
                out.append((cx, cy, (q[0], q[i], q[i + 1])))
    return out


# ======================================================================================================
# stage geom: one container (worker) -> parts/<cell>/<container>.bin
# ======================================================================================================
def do_container(rpf, region, refresh=False):
    tag = safe(rpf)
    done_p = os.path.join(PARTS, '_done', tag + '.json')
    if not refresh and os.path.exists(done_p):
        try:
            d = json.load(open(done_p, encoding='utf-8'))
            if d.get('ver') == PARTS_VER and d.get('region') == region:
                return d
        except ValueError:
            pass
    t0 = time.time()
    tmp = os.path.join(TMP, tag)
    shutil.rmtree(tmp, ignore_errors=True)
    run([VICERPF, 'extract', P.GAME + '/' + rpf, '-p', '*.zbn', '-o', tmp])
    files = []
    for dp, _, fs in os.walk(tmp):
        files += [os.path.join(dp, f) for f in fs if f.endswith('.zbn')]
    st = dict(files=len(files), bytes=0, base_files=0, skipped_files={}, errors=0, child_kept=0, child_dropped=0,
              tris=0, tris_dropped=0, boxes=0, tubes=0, spheres=0, bad_index=0, unknown_type=0, dropped_by_flags={},
              out_tris=0, split=0, cells=0, state_files=[])
    cells = {}
    for f in sorted(files):
        name = os.path.basename(f)
        cls = file_class(name)
        if cls != 'base':
            st['skipped_files'][cls] = st['skipped_files'].get(cls, 0) + 1
            if cls == 'state' and len(st['state_files']) < 400:
                st['state_files'].append(name)
            continue
        st['base_files'] += 1
        try:
            b = open(f, 'rb').read()
            st['bytes'] += len(b)
            tris = []
            walk(b, 0, None, (0, 0), tris, st)
        except (ValueError, struct.error, IndexError):
            st['errors'] += 1
            continue
        for A, B, C, mid in tris:
            pieces = split_cells(A, B, C)
            if len(pieces) > 1:
                st['split'] += 1
            for cx, cy, t in pieces:
                if region and not (region[0] <= cx <= region[2] and region[1] <= cy <= region[3]):
                    continue
                lst = cells.get((cx, cy))
                if lst is None:
                    lst = cells[(cx, cy)] = (array('i'), [])
                lst[0].extend(t[0] + t[1] + t[2])
                lst[1].append(mid)
                st['out_tris'] += 1
    for (cx, cy), (ints, mids) in cells.items():
        d = os.path.join(PARTS, '%d_%d' % (cx, cy))
        os.makedirs(d, exist_ok=True)
        q = array('Q', mids)
        raw = struct.pack('<II', len(mids), 0) + ints.tobytes() + q.tobytes()
        with open(os.path.join(d, tag + '.bin'), 'wb') as fo:
            fo.write(zlib.compress(raw, 1))
    st['cells'] = len(cells)
    st['secs'] = round(time.time() - t0, 2)
    shutil.rmtree(tmp, ignore_errors=True)
    res = dict(ver=PARTS_VER, rpf=rpf, region=region, stats=st, cells=sorted('%d_%d' % k for k in cells))
    os.makedirs(os.path.dirname(done_p), exist_ok=True)
    json.dump(res, open(done_p, 'w', encoding='utf-8'))
    return res


def cell_tris_in(cell):
    """Triangles in a cell's parts (header n of each part, read from the first zlib block only)."""
    d = os.path.join(PARTS, '%d_%d' % cell)
    tot = 0
    for f in os.listdir(d) if os.path.isdir(d) else ():
        with open(os.path.join(d, f), 'rb') as fh:
            head = zlib.decompressobj().decompress(fh.read(4096), 4)
        if len(head) >= 4:
            tot += struct.unpack_from('<I', head, 0)[0]
    return tot


def count_cells(cells):
    return [(c, cell_tris_in(c)) for c in cells]


def read_part(path):
    raw = zlib.decompress(open(path, 'rb').read())
    n = struct.unpack_from('<I', raw, 0)[0]
    ints = array('i')
    ints.frombytes(raw[8:8 + 36 * n])
    mids = array('Q')
    mids.frombytes(raw[8 + 36 * n:8 + 44 * n])
    return ints, mids


# ======================================================================================================
# stage props: footprints of placed props with their own collision
# ======================================================================================================
def prop_bbox_container(rpf, keys_hex):
    """Worker: (key -> local bbox [mn, mx]) of the embedded bounds of the given archetypes in one props container."""
    tmp = os.path.join(TMP, 'props_' + safe(rpf))
    shutil.rmtree(tmp, ignore_errors=True)
    out = {}
    names = keys_hex
    by_name = {nm.lower(): kk for kk, nm in names}
    if len(names) <= 8:  # a few names: one extraction each (vicerpf takes one pattern)
        for _, nm in names:
            run([VICERPF, 'extract', P.GAME + '/' + rpf, '-p', nm, '-o', tmp])
    else:
        for ext in sorted({nm.rsplit('.', 1)[-1] for _, nm in names}):
            run([VICERPF, 'extract', P.GAME + '/' + rpf, '-p', '*.' + ext, '-o', tmp])
    for dp, _, fs in os.walk(tmp):
        for f in fs:
            p = os.path.join(dp, f)
            k = by_name.get(f.lower())
            if k is None:
                continue
            try:
                b = open(p, 'rb').read()
                roots = zbn.find_embedded(b, len(b))
            except (ValueError, struct.error, IndexError):
                roots = []
            if not roots:
                out[k] = None
                continue
            o = roots[0]
            mn, mx = struct.unpack_from('<3f', b, o + 0x30), struct.unpack_from('<3f', b, o + 0x20)
            out[k] = [list(mn), list(mx)]
    for k, nm in names:
        out.setdefault(k, None)
    shutil.rmtree(tmp, ignore_errors=True)
    return out


def props_stage(jobs, refresh=False):
    """{key hex: [mn, mx] or None} for every archetype placed by the map (prop index)."""
    cache = os.path.join(AN, 'props_bbox.json')
    if not refresh and os.path.exists(cache):
        return json.load(open(cache, encoding='utf-8'))
    if not os.path.exists(PLACEMENTS) or not os.path.exists(NAMES):
        log('props: %s or %s missing (run gen_skate_object_rails.py index): prop footprints left out' % (PLACEMENTS, NAMES))
        return {}
    con = sqlite3.connect(PLACEMENTS)
    keys = [r[0] for r in con.execute('SELECT DISTINCT n64 FROM p')]
    con.close()
    names = {}
    for line in open(NAMES, encoding='utf-8'):
        k, p = line.rstrip('\n').split('\t')
        names[k.upper().replace('0X', '0x')] = p
    by_rpf = {}
    missing = 0
    for k in keys:
        p = names.get(k)
        if p is None:
            missing += 1
            continue
        rpf, fn = p.rsplit('/', 1)
        by_rpf.setdefault(rpf, []).append((k, fn))
    log('props: %d placed archetypes in %d containers (%d without a name)' % (len(keys), len(by_rpf), missing))
    res = {}
    t0 = time.time()
    with ProcessPoolExecutor(jobs) as ex:
        futs = [ex.submit(prop_bbox_container, r, v) for r, v in by_rpf.items()]
        for i, f in enumerate(as_completed(futs)):
            res.update(f.result())
            P.progress(i + 1, len(futs), 'props: containers %d / %d' % (i + 1, len(futs)), 55, 62)
            if (i + 1) % 50 == 0:
                log('  props: %d / %d containers (%.0f s)' % (i + 1, len(futs), time.time() - t0))
    n_b = sum(1 for v in res.values() if v)
    log('props: %d archetypes with an embedded bound, %d without (%.0f s)' % (n_b, len(res) - n_b, time.time() - t0))
    json.dump(res, open(cache, 'w', encoding='utf-8'))
    return res


def prop_masks(bboxes, region):
    """{(cx, cy): bytearray(512)} of 1 m squares under placed props with an embedded bound."""
    masks = {}
    if not bboxes or not os.path.exists(PLACEMENTS):
        return masks, 0
    con = sqlite3.connect(PLACEMENTS)
    q = 'SELECT n64, x, y, z, qx, qy, qz, qw, sxy, sz FROM p'
    args = ()
    if region:
        q += ' WHERE cx BETWEEN ? AND ? AND cy BETWEEN ? AND ?'
        args = (region[0] - 1, region[2] + 1, region[1] - 1, region[3] + 1)
    n = 0
    for k, x, y, z, qx, qy, qz, qw, sxy, sz in con.execute(q, args):
        bb = bboxes.get(k)
        if not bb:
            continue
        mn, mx = bb
        if max(mx[0] - mn[0], mx[1] - mn[1]) > 40.0:  # a whole-block bound is no footprint
            continue
        # ymap rotation is conjugated (as GTA V; COLLISION.md / gen_skate_park_rails.py)
        m = zbn.quat_matrix((-qx, -qy, -qz, qw), (x, y, z), (sxy, sxy, sz))
        pts = [_xf(m, (cx_, cy_, cz_)) for cx_ in (mn[0], mx[0]) for cy_ in (mn[1], mx[1]) for cz_ in (mn[2], mx[2])]
        X0 = min(p[0] for p in pts) - PROP_PAD
        X1 = max(p[0] for p in pts) + PROP_PAD
        Y0 = min(p[1] for p in pts) - PROP_PAD
        Y1 = max(p[1] for p in pts) + PROP_PAD
        n += 1
        for gx in range(int(math.floor(X0)), int(math.floor(X1)) + 1):
            for gy in range(int(math.floor(Y0)), int(math.floor(Y1)) + 1):
                cx, cy = gx // 64, gy // 64
                ix, iy = gx - cx * 64, gy - cy * 64
                mk = masks.get((cx, cy))
                if mk is None:
                    mk = masks[(cx, cy)] = bytearray(512)
                mk[(iy * 64 + ix) >> 3] |= 1 << (ix & 7)
    con.close()
    return masks, n


# ======================================================================================================
# compression: the Windows Compression API (cabinet.dll) in buffer mode, as the plugin reads it (Cabinet.lib)
# ======================================================================================================
COMPRESS = {'none': 0, 'xpress': 4, 'lzms': 5}  # COMPRESS_ALGORITHM_XPRESS_HUFF = 4, COMPRESS_ALGORITHM_LZMS = 5
_cab = None


def compress_buf(data, algo):
    """Windows Compression API, buffer mode. The input is copied into a ctypes buffer (an immutable bytes object or a
    bytearray passed straight through c_void_p is not a safe pointer), the output is sized by a first Compress call
    with no output buffer (it returns the needed size, ERROR_INSUFFICIENT_BUFFER)."""
    global _cab
    import ctypes
    if _cab is None:
        _cab = ctypes.WinDLL('cabinet.dll', use_last_error=True)
        _cab.CreateCompressor.argtypes = [ctypes.c_uint32, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
        _cab.CreateCompressor.restype = ctypes.c_int
        _cab.Compress.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t,
                                  ctypes.POINTER(ctypes.c_size_t)]
        _cab.Compress.restype = ctypes.c_int
        _cab.CloseCompressor.argtypes = [ctypes.c_void_p]
        _cab.CloseCompressor.restype = ctypes.c_int
    src_bytes = bytes(data)
    src = ctypes.create_string_buffer(src_bytes, len(src_bytes))
    h = ctypes.c_void_p()
    if not _cab.CreateCompressor(algo, None, ctypes.byref(h)):
        raise OSError('CreateCompressor(%d) failed: %d' % (algo, ctypes.get_last_error()))
    try:
        need = ctypes.c_size_t(0)
        _cab.Compress(h, src, len(src_bytes), None, 0, ctypes.byref(need))  # sizes the output (returns FALSE)
        if need.value == 0:
            raise OSError('Compress size query failed: %d' % ctypes.get_last_error())
        out = ctypes.create_string_buffer(need.value)
        n = ctypes.c_size_t(0)
        if not _cab.Compress(h, src, len(src_bytes), out, need.value, ctypes.byref(n)):
            raise OSError('Compress failed: %d' % ctypes.get_last_error())
        return out.raw[:n.value]
    finally:
        _cab.CloseCompressor(h)


# ======================================================================================================
# stage tiles: merge the parts of one cell, clean, encode
# ======================================================================================================
def tri_normal_mm(t):
    ax, ay, az = t[3] - t[0], t[4] - t[1], t[5] - t[2]
    bx, by, bz = t[6] - t[0], t[7] - t[1], t[8] - t[2]
    return (ay * bz - az * by, az * bx - ax * bz, ax * by - ay * bx)


def simplify_cell(tris, mids):
    """Coplanar merge per material (gen_skate_park_prebake.simplify on metres); returns new (tris, mids)."""
    import gen_skate_park_prebake as pb
    groups = {}
    for t, m in zip(tris, mids):
        groups.setdefault(m, []).append(((t[0] / 1000.0, t[1] / 1000.0, t[2] / 1000.0),
                                         (t[3] / 1000.0, t[4] / 1000.0, t[5] / 1000.0),
                                         (t[6] / 1000.0, t[7] / 1000.0, t[8] / 1000.0)))
    out_t, out_m = [], []
    for m, lst in groups.items():
        try:
            res, _, _ = pb.simplify(lst)
        except (RecursionError, ZeroDivisionError, KeyError, StopIteration):
            res = lst
        for a, b, c in res:
            out_t.append(_mm(a) + _mm(b) + _mm(c))
            out_m.append(m)
    return out_t, out_m


def build_tile(cell, out_dir, mask, simplify, compress='lzms', zcut=-5.0):
    cx, cy = cell
    d = os.path.join(PARTS, '%d_%d' % (cx, cy))
    tris, mids = [], []
    nparts = 0
    for p in sorted(glob.glob(os.path.join(d, '*.bin'))):
        ints, ms = read_part(p)
        nparts += 1
        for i in range(len(ms)):
            tris.append(tuple(ints[9 * i:9 * i + 9]))
            mids.append(ms[i])
    n_in = len(tris)
    # repeats (same corners to the mm, same winding) and degenerates
    seen = set()
    T, M = [], []
    degen = rep = 0
    for t, m in zip(tris, mids):
        v = (t[0:3], t[3:6], t[6:9])
        if v[0] == v[1] or v[1] == v[2] or v[0] == v[2]:
            degen += 1
            continue
        n = tri_normal_mm(t)
        if n[0] * n[0] + n[1] * n[1] + n[2] * n[2] < 4.0:  # (2 * area)^2 under 4 mm^4: no area
            degen += 1
            continue
        k = min(range(3), key=lambda i: v[i])
        key = v[k] + v[(k + 1) % 3] + v[(k + 2) % 3]
        if key in seen:
            rep += 1
            continue
        seen.add(key)
        T.append(t)
        M.append(m)
    n_clean = len(T)
    under = 0
    if zcut is not None:
        zc = int(round(zcut * 1000.0))
        keep = [max(t[2], t[5], t[8]) >= zc for t in T]
        under = len(T) - sum(keep)
        T = [t for t, k in zip(T, keep) if k]
        M = [m for m, k in zip(M, keep) if k]
    if simplify and T:
        T, M = simplify_cell(T, M)
    # encode
    ox, oy = cx * CELL_MM, cy * CELL_MM
    vid, verts = {}, []
    idx = array('I')
    for t in T:
        for k in range(3):
            p = (min(max(t[3 * k] - ox, 0), CELL_MM), min(max(t[3 * k + 1] - oy, 0), CELL_MM), t[3 * k + 2])
            i = vid.get(p)
            if i is None:
                i = vid[p] = len(verts)
                verts.append(p)
            idx.append(i)
    mats = {}
    for m in M:
        mats[m] = mats.get(m, 0) + 1
    mat_list = [m for m, _ in sorted(mats.items(), key=lambda kv: -kv[1])][:255]
    mat_ix = {m: i for i, m in enumerate(mat_list)}
    zmin = min((p[2] for p in verts), default=0)
    zmax = max((p[2] for p in verts), default=0)
    props = sum(bin(x).count('1') for x in mask) if mask else 0
    # vertices as deltas from the previous one (x, y wrap at 16 bits), indices as "high-water" codes: 0 = the next new
    # vertex, c > 0 = the vertex c below the next new one (first use order makes both small: compresses 2.4-2.9x)
    dx, dy, dz = array('H'), array('H'), array('i')
    lx = ly = lz = 0
    for x, y, z in verts:
        dx.append((x - lx) & 0xFFFF)
        dy.append((y - ly) & 0xFFFF)
        dz.append(z - lz)
        lx, ly, lz = x, y, z
    codes = array('I')
    hw = 0
    for i in idx:
        if i == hw:
            codes.append(0)
            hw += 1
        else:
            codes.append(hw - i)
    wide = max(codes, default=0) > 0xFFFF
    payload = bytearray(array('Q', mat_list).tobytes())
    payload += dx.tobytes() + dy.tobytes() + dz.tobytes()
    payload += (codes if wide else array('H', codes)).tobytes()
    payload += bytes(mat_ix.get(m, 255) for m in M)
    payload += bytes(mask) if mask else bytes(512)
    algo = COMPRESS.get(compress, 0)
    stored = compress_buf(bytes(payload), algo) if algo else bytes(payload)
    if len(stored) >= len(payload):
        algo, stored = 0, bytes(payload)
    hdr = struct.pack('<4sIIIiiIIIIiiIIII', b'SKWC', 1, IMAGE_SIZE, TIMESTAMP, cx, cy, len(verts), len(T),
                      len(mat_list), 1 if wide else 0, zmin, zmax, props, algo, len(payload), len(stored))
    assert len(hdr) == 64
    body = hdr + stored
    path = os.path.join(out_dir, 'tiles', '%d_%d.skwc' % (cx, cy))
    tmp = path + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(body)
    os.replace(tmp, path)
    return dict(cell='%d_%d' % (cx, cy), parts=nparts, tris_in=n_in, degenerate=degen, repeats=rep, clean=n_clean,
                underwater=under,
                tris=len(T), verts=len(verts), bytes=len(body), raw=len(payload) + 64, zmin=zmin, zmax=zmax, props=props,
                mats=len(mats))


_fault_file = None


def build_tiles_batch(cells, out_dir, masks, simplify, compress, zcut):
    """Builds tiles; each result is also kept in <out>/_stats/<cell>.json so a re-run (or --resume) skips done cells.
    A native fault in a worker is dumped by faulthandler to <out>/_stats/fault_<pid>.txt (the cell is in _current)."""
    global _fault_file
    import faulthandler
    sd = os.path.join(out_dir, '_stats')
    os.makedirs(sd, exist_ok=True)
    if _fault_file is None:
        _fault_file = open(os.path.join(sd, 'fault_%d.txt' % os.getpid()), 'w')
        faulthandler.enable(_fault_file)
    out = []
    for c in cells:
        sp = os.path.join(sd, '%d_%d.json' % c)
        if os.path.exists(sp):
            with open(sp, encoding='utf-8') as f:
                out.append(json.load(f))
            continue
        with open(os.path.join(sd, '_current_%d' % os.getpid()), 'w') as f:
            f.write('%d_%d' % c)
        r = build_tile(c, out_dir, masks.get(c), simplify, compress, zcut)
        if r['tris'] == 0:  # nothing left (all under water): no file
            os.remove(os.path.join(out_dir, 'tiles', '%d_%d.skwc' % c))
            r['bytes'] = 0
            r['removed'] = 1
        with open(sp + '.tmp', 'w', encoding='utf-8') as f:
            json.dump(r, f)
        os.replace(sp + '.tmp', sp)
        out.append(r)
    return out


# ======================================================================================================
# reader + validation (--check, --validate)
# ======================================================================================================
def decompress_buf(data, algo, raw_size):
    import ctypes
    cab = ctypes.WinDLL('cabinet.dll')
    cab.CreateDecompressor.argtypes = [ctypes.c_uint32, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)]
    cab.Decompress.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t,
                               ctypes.POINTER(ctypes.c_size_t)]
    cab.CloseDecompressor.argtypes = [ctypes.c_void_p]
    h = ctypes.c_void_p()
    if not cab.CreateDecompressor(algo, None, ctypes.byref(h)):
        raise OSError('CreateDecompressor')
    src = ctypes.create_string_buffer(bytes(data), len(data))
    out = ctypes.create_string_buffer(raw_size)
    n = ctypes.c_size_t()
    ok = cab.Decompress(h, src, len(data), out, raw_size, ctypes.byref(n))
    cab.CloseDecompressor(h)
    if not ok or n.value != raw_size:
        raise OSError('Decompress')
    return out.raw


def read_tile(path):
    """(cx, cy, tris [(ax, ay, az, bx, ..., cz) metres], material index list, materials, prop mask bytes)."""
    b = open(path, 'rb').read()
    (magic, ver, _, _, cx, cy, nv, nt, nm, fl, _, _, _, algo, raw, stored) = struct.unpack_from('<4sIIIiiIIIIiiIIII', b, 0)
    assert magic == b'SKWC' and ver == 1 and stored == len(b) - 64
    pay = decompress_buf(b[64:], algo, raw) if algo else b[64:]
    o = 0
    mats = array('Q')
    mats.frombytes(pay[o:o + 8 * nm])
    o += 8 * nm
    dx, dy, dz = array('H'), array('H'), array('i')
    dx.frombytes(pay[o:o + 2 * nv])
    dy.frombytes(pay[o + 2 * nv:o + 4 * nv])
    dz.frombytes(pay[o + 4 * nv:o + 8 * nv])
    o += 8 * nv
    V = []
    x = y = z = 0
    for i in range(nv):
        x, y, z = (x + dx[i]) & 0xFFFF, (y + dy[i]) & 0xFFFF, z + dz[i]
        V.append((cx * 64.0 + x / 1000.0, cy * 64.0 + y / 1000.0, z / 1000.0))
    codes = array('I' if fl & 1 else 'H')
    codes.frombytes(pay[o:o + (12 if fl & 1 else 6) * nt])
    o += (12 if fl & 1 else 6) * nt
    tris, hw = [], 0
    ids = []
    for c in codes:
        if c == 0:
            ids.append(hw)
            hw += 1
        else:
            ids.append(hw - c)
    for k in range(nt):
        a, b_, c = V[ids[3 * k]], V[ids[3 * k + 1]], V[ids[3 * k + 2]]
        tris.append(a + b_ + c)
    mi = list(pay[o:o + nt])
    o += nt
    return cx, cy, tris, mi, list(mats), pay[o:o + 512]


class Surf:
    """Walkable (unit normal z >= nz) triangles of tiles, for height queries at any (x, y)."""
    C = 0.5

    def __init__(self, nz=0.5):
        self.nz = nz
        self.cells = {}

    def add(self, t):
        ax, ay, az, bx, by, bz, cx, cy, cz = t
        ux, uy, uz, vx, vy, vz = bx - ax, by - ay, bz - az, cx - ax, cy - ay, cz - az
        nx, ny, nzz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
        nl = math.sqrt(nx * nx + ny * ny + nzz * nzz)
        if nl < 1e-12 or nzz < self.nz * nl:
            return
        det = ux * vy - uy * vx
        if abs(det) < 1e-12:
            return
        k = 1.0 / self.C
        for gx in range(int(math.floor(min(ax, bx, cx) * k)), int(math.floor(max(ax, bx, cx) * k)) + 1):
            for gy in range(int(math.floor(min(ay, by, cy) * k)), int(math.floor(max(ay, by, cy) * k)) + 1):
                self.cells.setdefault((gx, gy), []).append((ax, ay, az, ux, uy, uz, vx, vy, vz, det))

    def zs(self, x, y):
        out = []
        for ax, ay, az, ux, uy, uz, vx, vy, vz, det in self.cells.get((int(math.floor(x / self.C)), int(math.floor(y / self.C))), ()):
            px, py = x - ax, y - ay
            s_ = (px * vy - py * vx) / det
            r_ = (ux * py - uy * px) / det
            if s_ >= -1e-6 and r_ >= -1e-6 and s_ + r_ <= 1.000001:
                out.append(az + s_ * uz + r_ * vz)
        return out


def read_skbk(path):
    """User / prebake bake cell (SKBK v1 / v2, world_bake.cpp): list of (tris, source) with tris as 9-float tuples."""
    b = open(path, 'rb').read()
    magic, fmt, _, _, _, cx, cy, mask, nt, nl = struct.unpack_from('<IIII16siiQII', b, 0)
    o = 56
    out = []
    base = [struct.unpack_from('<9f', b, o + 40 * i) for i in range(nt)]
    o += 41 * nt
    out.append((base, 'base'))
    for _ in range(nl if fmt >= 2 else 0):
        x0, y0, x1, y1, step, det, tm, model, cw, ch, lt, _ = struct.unpack_from('<5fB3xIQiiII', b, o)
        o += 52 + cw * ch
        lay = [struct.unpack_from('<9f', b, o + 40 * i) for i in range(lt)]
        o += 41 * lt
        out.append((lay, 'layer %s' % ('Low', 'Medium', 'High')[det]))
    return cx, cy, out


def pct(v, q):
    v = sorted(v)
    return v[min(len(v) - 1, int(len(v) * q))] if v else float('nan')


def validate(out_dir):
    tiles_dir = os.path.join(out_dir, 'tiles')
    surf_cache = {}

    def surf_for(cx, cy):
        if (cx, cy) not in surf_cache:
            s_ = Surf()
            p = os.path.join(tiles_dir, '%d_%d.skwc' % (cx, cy))
            if os.path.exists(p):
                for t in read_tile(p)[2]:
                    s_.add(t)
            surf_cache[(cx, cy)] = s_
        return surf_cache[(cx, cy)]

    def compare(points, title):
        """points: (x, y, z) reference ground. dz = reference - nearest cache walkable surface within 1.5 m."""
        d, miss = [], 0
        for x, y, z in points:
            zs = surf_for(int(math.floor(x / 64)), int(math.floor(y / 64))).zs(x, y)
            best = min(zs, key=lambda q: abs(q - z), default=None)
            if best is None or abs(best - z) > 1.5:
                miss += 1
                continue
            d.append(z - best)
        ad = [abs(v) for v in d]
        n = len(ad)
        if not n:
            log('validate %s: %d points, no cache surface near any' % (title, len(points)))
            return
        log('validate %s: %d points, %d matched (%.1f %% have no cache surface within 1.5 m); |dz| median %.1f mm, '
            'p90 %.1f mm, p99 %.1f mm; within 2 cm %.1f %%, within 5 cm %.1f %%; mean dz %+.1f mm' % (
                title, len(points), n, 100.0 * miss / max(1, len(points)), pct(ad, 0.5) * 1000, pct(ad, 0.9) * 1000,
                pct(ad, 0.99) * 1000, 100.0 * sum(1 for v in ad if v <= 0.02) / n, 100.0 * sum(1 for v in ad if v <= 0.05) / n,
                1000 * sum(d) / n))

    def up_points(tris, step=1):
        pts = []
        for t in tris[::step]:
            ax, ay, az, bx, by, bz, cx, cy, cz = t
            ux, uy, uz, vx, vy, vz = bx - ax, by - ay, bz - az, cx - ax, cy - ay, cz - az
            nx, ny, nzz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
            nl = math.sqrt(nx * nx + ny * ny + nzz * nzz)
            if nl > 1e-9 and nzz >= 0.9 * nl:
                pts.append(((ax + bx + cx) / 3, (ay + by + cy) / 3, (az + bz + cz) / 3))
        return pts
    bake_dir = os.path.join(VISE_BIN, 'plugins', 'skate', 'bake')
    for f in sorted(glob.glob(os.path.join(bake_dir, '*.bin'))):
        cx, cy, parts = read_skbk(f)
        for tris, src in parts:
            if tris:
                compare(up_points(tris, max(1, len(tris) // 6000)), 'user bake %d_%d %s (%d triangles, LOS-sampled in game)'
                        % (cx, cy, src, len(tris)))
    for f in sorted(glob.glob(os.path.join(bake_dir, 'prebake', '*.bin'))):
        cx, cy, parts = read_skbk(f)
        for tris, src in parts:
            if tris:
                compare(up_points(tris, max(1, len(tris) // 6000)), 'park prebake %d_%d (%d triangles, same .zbn source + props)'
                        % (cx, cy, len(tris)))
    hw = os.path.join(VISE_BIN, 'plugins', 'skate', 'hostworld_1.bin')
    if os.path.exists(hw) and os.path.exists(hw + '.kinds'):
        b = open(hw, 'rb').read()
        k = open(hw + '.kinds', 'rb').read()
        fine = []
        for i in range(len(b) // 40):
            if i < len(k) and k[i] == 1:
                t = struct.unpack_from('<9f', b, 40 * i)
                fine += [(t[0], t[1], t[2]), (t[3], t[4], t[5]), (t[6], t[7], t[8])]
        compare(sorted(set(fine)), 'host world dump hostworld_1 fine lattice vertices (kind 1, LOS probes in game)')
    # the fine sampler's "reference ground z ... (ped ground probe)" lines in vise.log: GET_GROUND_Z at the player
    vl = os.path.join(VISE_BIN, 'vise.log')
    if os.path.exists(vl):
        rx = re.compile(r'= \((-?[\d.]+), (-?[\d.]+)\), reference ground z (-?[\d.]+) \(ped ground probe\)')
        pts = set()
        for line in open(vl, encoding='utf-8', errors='replace'):
            m = rx.search(line)
            if m:
                pts.add(tuple(float(m.group(i)) for i in (1, 2, 3)))
        compare(sorted(pts), 'vise.log fine-pass reference grounds (ped ground probe in game, 2 cm log rounding)')
        near = [q for q in pts if math.hypot(q[0] + 420.0, q[1] + 15.0) <= 40.0]
        compare(sorted(near), 'vise.log reference grounds within 40 m of the curb at (-420, -15, 2)')
    # the curb itself: cache surfaces on a 0.25 m transect grid around (-420, -15), heights listed per 1 m
    s_ = surf_for(int(math.floor(-420 / 64)), int(math.floor(-15 / 64)))
    levels = {}
    for ix in range(-24, 25):
        for iy in range(-24, 25):
            x, y = -420.0 + ix * 0.25, -15.0 + iy * 0.25
            for z in s_.zs(x, y):
                if -1.0 <= z <= 6.0:
                    levels[round(z, 2)] = levels.get(round(z, 2), 0) + 1
    top = sorted(levels.items(), key=lambda kv: -kv[1])[:8]
    log('validate curb (-420, -15) +-6 m: walkable cache levels (z: samples) %s' % ', '.join('%.2f: %d' % kv for kv in top))


def check(out_dir, exe, n=200, largest=20):
    """Decodes n tiles (the `largest` biggest files + a random sample) here and with the plugin's parser
    (world_cache_test.exe); triangle counts and vertex sums must agree."""
    import random
    fs = sorted(glob.glob(os.path.join(out_dir, 'tiles', '*.skwc')))
    big = sorted(fs, key=os.path.getsize, reverse=True)[:largest]
    rest = [f for f in fs if f not in set(big)]
    random.seed(7)
    fs = big + random.sample(rest, max(0, min(n - len(big), len(rest))))
    got_lines = []
    for i in range(0, len(fs), 50):
        got_lines += run([exe] + fs[i:i + 50]).stdout.splitlines()

    class R:
        stdout = chr(10).join(got_lines)
    r = R()
    got = {}
    for line in r.stdout.splitlines():
        m = re.match(r'tile (-?\d+_-?\d+) tris (\d+) sum (-?[\d.]+)', line)
        if m:
            got[m.group(1)] = (int(m.group(2)), float(m.group(3)))
    bad = 0
    for f in fs:
        cx, cy, tris, _, _, _ = read_tile(f)
        s_ = sum(sum(t) for t in tris)
        g_ = got.get('%d_%d' % (cx, cy))
        if g_ is None or g_[0] != len(tris) or abs(g_[1] - s_) > max(1.0, 1e-6 * abs(s_)):
            bad += 1
            log('check %d_%d: python %d tris sum %.1f, plugin parser %s' % (cx, cy, len(tris), s_, g_))
    log('check: %d tiles decoded by both readers, %d differ' % (len(fs), bad))


# ======================================================================================================
# main
# ======================================================================================================
def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 4) - 1))
    ap.add_argument('--only', default='', help='comma-separated substrings of the .zbn containers to process')
    ap.add_argument('--region', type=float, nargs=4, default=None, metavar=('X0', 'Y0', 'X1', 'Y1'),
                    help='world rectangle (metres): only cells meeting it are written')
    ap.add_argument('--out', default=OUT_DEF)
    ap.add_argument('--refresh', action='store_true', help='decode the containers again (ignore parts)')
    ap.add_argument('--refresh-props', action='store_true')
    ap.add_argument('--no-props', action='store_true')
    ap.add_argument('--no-simplify', action='store_true')
    ap.add_argument('--compress', choices=sorted(COMPRESS), default='lzms')
    ap.add_argument('--zcut', type=float, default=-5.0,
                    help='triangles wholly below this height (m) are left out (sea bed); --zcut -1000 keeps all')
    ap.add_argument('--tiles-only', action='store_true', help='skip the geom stage (parts already written)')
    ap.add_argument('--big', type=int, default=200000, help='cells with more triangles in are built one at a time')
    ap.add_argument('--validate', action='store_true', help='compare the tiles in --out with the in-game bakes / dump')
    ap.add_argument('--check', default='', metavar='EXE', help='compare the decode with world_cache_test.exe')
    args = ap.parse_args()
    if args.validate or args.check:
        os.makedirs(AN, exist_ok=True)
        if args.check:
            check(args.out, args.check)
        if args.validate:
            validate(args.out)
        return
    os.makedirs(AN, exist_ok=True)
    os.makedirs(os.path.join(args.out, 'tiles'), exist_ok=True)
    open(os.path.join(AN, 'gen.log'), 'w').close()
    t0 = time.time()
    region = None
    if args.region:
        x0, y0, x1, y1 = args.region
        region = [int(math.floor(min(x0, x1) / 64)), int(math.floor(min(y0, y1) / 64)),
                  int(math.floor(max(x0, x1) / 64)), int(math.floor(max(y0, y1) / 64))]
    r = run([VICERPF, 'find', GAME, '*.zbn'])
    allz = [x.strip() for x in r.stdout.splitlines() if x.strip()]
    conts = {}
    for p in allz:
        c = p.rsplit('/', 1)[0]
        conts[c] = conts.get(c, 0) + 1
    only = [s for s in args.only.split(',') if s]
    todo = sorted(c for c in conts if '/map/' in c and not CONT_SKIP.search(c) and (not only or any(s in c for s in only)))
    skipped = sorted(c for c in conts if '/map/' in c and CONT_SKIP.search(c))
    log('gen_skate_world_cache: %d .zbn in %d containers; %d map containers to decode, %d left out (%s)%s' % (
        len(allz), len(conts), len(todo), len(skipped), ', '.join(s.rsplit('/', 1)[-1] for s in skipped[:6]) +
        (' ...' if len(skipped) > 6 else ''), '; cells %s' % region if region else ''))
    tot = {}
    cells = set()
    if not args.tiles_only:
        if args.refresh or region is None:
            pass
        with ProcessPoolExecutor(args.jobs) as ex:
            futs = {ex.submit(do_container, c, region, args.refresh): c for c in todo}
            for i, f in enumerate(as_completed(futs)):
                try:
                    d = f.result()
                except Exception as e:  # noqa: BLE001 - one bad container must not stop the run
                    log('  container %s FAILED: %r' % (futs[f], e))
                    continue
                for k, v in d['stats'].items():
                    if isinstance(v, (int, float)):
                        tot[k] = tot.get(k, 0) + v
                    elif isinstance(v, dict):
                        dd = tot.setdefault(k, {})
                        for kk, vv in v.items():
                            dd[kk] = dd.get(kk, 0) + vv
                cells.update(tuple(int(v) for v in c.split('_')) for c in d['cells'])
                P.progress(i + 1, len(futs), 'geometry: containers %d / %d' % (i + 1, len(futs)), 0, 55)
                if (i + 1) % 25 == 0 or i + 1 == len(futs):
                    log('  geom: %d / %d containers, %d triangles out, %d cells (%.0f s)' % (
                        i + 1, len(futs), tot.get('out_tris', 0), len(cells), time.time() - t0))
        log('geom: %s' % json.dumps({k: v for k, v in tot.items() if k != 'dropped_by_flags'}))
        top = sorted(tot.get('dropped_by_flags', {}).items(), key=lambda kv: -kv[1])[:12]
        log('geom: polygons dropped by child flags (type/include): %s' % ', '.join('%s %d' % kv for kv in top))
    else:
        for d in os.listdir(PARTS):
            if re.match(r'^-?\d+_-?\d+$', d):
                cells.add(tuple(int(v) for v in d.split('_')))
    if region:
        cells = {c for c in cells if region[0] <= c[0] <= region[2] and region[1] <= c[1] <= region[3]}
    masks, nprops = ({}, 0)
    if not args.no_props:
        bb = props_stage(args.jobs, args.refresh_props)
        masks, nprops = prop_masks(bb, region)
        log('props: %d placements with a bound footprint, masks in %d cells' % (nprops, len(masks)))
    cl = sorted(cells)
    log('tiles: %d cells, %d jobs, simplify %s' % (len(cl), args.jobs, 'off' if args.no_simplify else 'on'))
    res = []
    # cells with more than --big triangles in are built one process at a time afterwards (memory: a 400k-triangle
    # cell holds ~1 GB of Python tuples while it is cleaned, merged and encoded)
    with ProcessPoolExecutor(args.jobs) as ex:
        counts = {}
        for part in ex.map(count_cells, [cl[i::args.jobs * 4] for i in range(args.jobs * 4)]):
            counts.update(dict(part))
    big = sorted((c for c in cl if counts.get(c, 0) > args.big), key=lambda c: -counts[c])
    small = [c for c in cl if counts.get(c, 0) <= args.big]
    log('tiles: %d cells over %d triangles in (largest %s: %d) built one at a time after the rest' % (
        len(big), args.big, '%d_%d' % big[0] if big else '-', counts[big[0]] if big else 0))
    batches = [small[i::max(1, args.jobs * 4)] for i in range(max(1, args.jobs * 4))]
    with ProcessPoolExecutor(args.jobs) as ex:
        futs = [ex.submit(build_tiles_batch, b, args.out, {c: masks[c] for c in b if c in masks},
                          not args.no_simplify, args.compress, args.zcut) for b in batches if b]
        for i, f in enumerate(as_completed(futs)):
            res += f.result()
            P.progress(i + 1, len(futs), 'tiles: batches %d / %d' % (i + 1, len(futs)), 62, 95)
            if (i + 1) % 10 == 0:
                log('  tiles: %d / %d batches, %d tiles (%.0f s)' % (i + 1, len(futs), len(res), time.time() - t0))
    with ProcessPoolExecutor(1) as ex:  # a fresh single worker: one big cell in memory at a time
        for i, c in enumerate(big):
            res += ex.submit(build_tiles_batch, [c], args.out, {c: masks[c]} if c in masks else {},
                             not args.no_simplify, args.compress, args.zcut).result()
            P.progress(i + 1, len(big), 'tiles: big cells %d / %d' % (i + 1, len(big)), 95, 100)
            if (i + 1) % 10 == 0 or i + 1 == len(big):
                log('  tiles: big cells %d / %d (%.0f s)' % (i + 1, len(big), time.time() - t0))
    res.sort(key=lambda d: tuple(int(v) for v in d['cell'].split('_')))
    with open(os.path.join(args.out, 'index.tsv'), 'w', encoding='utf-8') as f:
        f.write('# cx\tcy\ttris\tverts\tbytes\tzmin_mm\tzmax_mm\tprop_squares\tparts\ttris_in\trepeats\n')
        for d in res:
            if d.get('removed'):
                continue
            cx, cy = d['cell'].split('_')
            f.write('%s\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\n' % (cx, cy, d['tris'], d['verts'], d['bytes'], d['zmin'],
                                                                     d['zmax'], d['props'], d['parts'], d['tris_in'],
                                                                     d['repeats']))
    S = lambda k: sum(d[k] for d in res)  # noqa: E731
    tr = sorted(d['tris'] for d in res if not d.get('removed')) or [0]
    res = [d for d in res if not d.get('removed')] + [d for d in res if d.get('removed')]
    summ = dict(tiles=sum(1 for d in res if not d.get('removed')), empty_tiles=sum(1 for d in res if d.get('removed')),
                underwater=S('underwater'), raw=S('raw'), tris_in=S('tris_in'), degenerate=S('degenerate'), repeats=S('repeats'),
                clean=S('clean'), tris=S('tris'), verts=S('verts'), bytes=S('bytes'), props=nprops,
                tris_per_tile_median=tr[len(tr) // 2], tris_per_tile_p95=tr[int(len(tr) * 0.95)], tris_per_tile_max=tr[-1],
                geom=tot, secs=round(time.time() - t0, 1), region=region, only=args.only,
                simplify=not args.no_simplify, compress=args.compress, zcut=args.zcut)
    json.dump(summ, open(os.path.join(args.out, 'summary.json'), 'w', encoding='utf-8'), indent=1)
    log('tiles: %d tiles (+%d left empty), %d triangles in, %d degenerate, %d repeats, %d clean, %d under z %.1f -> %d '
        'triangles, %d verts, %.1f MB on disk (%.1f MB raw, %s); per tile median %d, p95 %d, max %d; %.0f s' % (
            summ['tiles'], summ['empty_tiles'], summ['tris_in'], summ['degenerate'], summ['repeats'], summ['clean'],
            summ['underwater'], args.zcut, summ['tris'], summ['verts'], summ['bytes'] / 1e6, summ['raw'] / 1e6,
            args.compress, summ['tris_per_tile_median'], summ['tris_per_tile_p95'], summ['tris_per_tile_max'],
            time.time() - t0))
    shutil.copy(os.path.join(AN, 'gen.log'), os.path.join(args.out, 'gen.log'))


if __name__ == '__main__':
    main()
