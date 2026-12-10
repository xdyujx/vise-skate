"""GTA VI (Xbox Series 1.0.2.1) static collision bounds (.zbn) decoder (2026-12-08).

Reads the decoded resource that `vicerpf extract` writes for a `.zbn` entry (virtual block only: the entries' `virtual`
size equals their size, no physical block; pointers are 0x5000_0000 + offset) and turns the bound tree into world-space
triangles plus primitive shapes (box / capsule / cylinder / sphere, tessellated).

Format [static, 27 ss_24 files, every field below checked on all of them; detail and hex in
code/brain/world/notes/2026-12-08-zbn-bounds-format.md]
  phBound header (0x70, as GTA V's except the vtable word, which is 0 on disk):
    +0x00 u64 vtable (0)   +0x08 u64 page map ptr (root only)   +0x10 u8 type, u8 flags, u16 part index
    +0x14 f32 radius around centroid    +0x20 vec3 bbox max, f32 margin    +0x30 vec3 bbox min, u32 ref count (1)
    +0x40 vec3 centroid, u32 mat0       +0x50 vec3 cg, u32 mat1            +0x60 vec4 volume distribution
  Types (GTA VI numbering, NOT GTA V's 8 / 10): 6 = composite, 5 = BVH geometry (the only two in the ss_24 .zbn);
    in prop fragments also 3 = box (0x70, the box is the header bbox, placed by the composite matrix) and
    4 = geometry without BVH (0x130, same fields as 5 up to +0x130; convex pieces), 1 = capsule, 13 = cylinder,
    0 = sphere, 2 / 9 / 14 = other round shapes (approximated; see ROUND in _walk).
  Composite (0xB0): +0x70 ptr child pointer array, +0x78 ptr current matrices, +0x80 ptr last matrices (= current),
    +0x88 ptr type/include flags (16 bytes a child: u64 type flags, u64 include flags), +0x90 0, +0x98 u16 max,
    +0x9A u16 count, +0x9C u16 (5), +0xA0 ptr (one file: child BVH, unused here). Matrix = 4 x vec4 columns
    (x axis, y axis, z axis, translation); all identity in ss_24: static map bounds are stored in world space.
  BVH geometry (0x150): +0x84 u32 = vertex count (GTA V's num_convex_hull_vertices slot), +0x88 ptr polygons,
    +0x90 vec3 unquantize factor, +0xA0 vec3 bbox centre, +0xB0 ptr vertices (3 x i16 each),
    +0xD0 u32 vertex count, +0xD4 u32 polygon count, +0xF0 ptr material ids (u64 each), +0x118 ptr per-polygon
    material index (u8), +0x120 u8 material count, +0x130 ptr BVH (nodes i16 min/max + u16 data + u8 count, 16 B).
    Vertex = i16 * unquantize + centre (unquantize * 32767 = half the bbox extent, checked).
  Polygon (16 bytes), primitive type = byte 3 (GTA V kept it in the low bits of the area float):
    0 triangle: u8[3] (unknown per-edge codes), 0, u16 v0 v1 v2 (bit 15 = flag, index = & 0x7FFF), u16 n0 n1 n2
      (neighbour polygons, 0xFFFF = none)
    1 sphere: not seen here; read as u16 centre at +0, f32 radius at +4 (assumed by analogy)
    2 capsule / 4 cylinder: u16 end0 at +0, f32 radius at +4, u16 end1 at +8, rest 0xFFFF
    3 box: u16 v0..v3 at +4 (four mutually non-adjacent corners; the other four are their reflections through the
      centre)

Usage
  python -I tools/gen/zbn.py <file.zbn|folder> [...] [--obj out.obj] [--png out.png] [--box x0 y0 x1 y1]
         [--only hi|lo] [--stats]
  As a module: load(path) -> list of Part; triangles(parts, box=None) -> list of (a, b, c, info).
"""
import argparse
import glob
import math
import os
import struct
import sys
import zlib

BASE = 0x50000000
T_COMPOSITE, T_BVH = 6, 5
P_TRI, P_SPHERE, P_CAPSULE, P_BOX, P_CYLINDER = 0, 1, 2, 3, 4
PRIM_NAMES = {0: 'tri', 1: 'sphere', 2: 'capsule', 3: 'box', 4: 'cylinder'}


class Part:
    """One BVH geometry child, in world space."""

    def __init__(self):
        self.file = ''
        self.index = 0
        self.type_flags = 0
        self.include_flags = 0
        self.verts = []      # world xyz
        self.polys = []      # (prim, data dict)
        self.materials = []  # u64 ids
        self.poly_mat = []   # per polygon index into materials
        self.bbox = None


def _u16(b, o):
    return struct.unpack_from('<H', b, o)[0]


def _u32(b, o):
    return struct.unpack_from('<I', b, o)[0]


def _u64(b, o):
    return struct.unpack_from('<Q', b, o)[0]


def _ptr(b, o):
    p = _u64(b, o)
    if p == 0:
        return None
    if not BASE <= p < BASE + len(b):
        raise ValueError('pointer %#x at %#x outside the virtual block' % (p, o))
    return p - BASE


def _vec(b, o, n=3):
    return struct.unpack_from('<%df' % n, b, o)


def _geometry(b, o, mat, part):
    nv, np_ = _u32(b, o + 0xD0), _u32(b, o + 0xD4)
    if _u32(b, o + 0x84) != nv:
        raise ValueError('vertex count mismatch at %#x' % o)
    uq, ctr = _vec(b, o + 0x90), _vec(b, o + 0xA0)
    vp, pp = _ptr(b, o + 0xB0), _ptr(b, o + 0x88)
    for i in range(nv):
        q = struct.unpack_from('<3h', b, vp + 6 * i)
        p = [q[k] * uq[k] + ctr[k] for k in range(3)]
        part.verts.append(_xf(mat, p))
    nm = b[o + 0x120]
    mp, ip = _ptr(b, o + 0xF0), _ptr(b, o + 0x118)
    part.materials = [_u64(b, mp + 8 * k) for k in range(nm)] if mp is not None else []
    part.poly_mat = list(b[ip:ip + np_]) if ip is not None else [0] * np_
    for k in range(np_):
        q = pp + 16 * k
        t = b[q + 3]
        if t == P_TRI:
            v = struct.unpack_from('<3H', b, q + 4)
            n = struct.unpack_from('<3H', b, q + 10)
            part.polys.append((t, {'v': [x & 0x7FFF for x in v], 'flags': [x >> 15 for x in v], 'n': n,
                                   'edge': bytes(b[q:q + 3])}))
        elif t in (P_CAPSULE, P_CYLINDER):
            part.polys.append((t, {'v': [_u16(b, q), _u16(b, q + 8)], 'r': struct.unpack_from('<f', b, q + 4)[0]}))
        elif t == P_SPHERE:
            part.polys.append((t, {'v': [_u16(b, q)], 'r': struct.unpack_from('<f', b, q + 4)[0]}))
        elif t == P_BOX:
            part.polys.append((t, {'v': list(struct.unpack_from('<4H', b, q + 4))}))
        else:
            raise ValueError('unknown primitive %d at %#x' % (t, q))
        for x in part.polys[-1][1]['v']:
            if x >= nv:
                raise ValueError('vertex index %d >= %d at %#x' % (x, nv, q))
    part.bbox = (_vec(b, o + 0x30), _vec(b, o + 0x20))


def _xf(m, p):
    if m is None:
        return tuple(p)
    return tuple(m[0][k] * p[0] + m[1][k] * p[1] + m[2][k] * p[2] + m[3][k] for k in range(3))


def _mul(a, b):
    """a after b (both 4 columns of 3)."""
    if a is None:
        return b
    if b is None:
        return a
    cols = [_xf(a, b[i]) for i in range(3)]
    cols = [tuple(cols[i][k] - a[3][k] for k in range(3)) for i in range(3)]
    return cols + [_xf(a, b[3])]


def _walk(b, o, mat, flags, out, name):
    t = b[o + 0x10]
    if t == T_COMPOSITE:
        arr, mats, fl = _ptr(b, o + 0x70), _ptr(b, o + 0x78), _ptr(b, o + 0x88)
        n = _u16(b, o + 0x9A)
        for i in range(n):
            c = _ptr(b, arr + 8 * i)
            if c is None:
                continue
            m = None
            if mats is not None:
                v = struct.unpack_from('<16f', b, mats + 0x40 * i)
                m = [v[0:3], v[4:7], v[8:11], v[12:15]]
                if all(abs(m[i2][k] - (1.0 if i2 == k else 0.0)) < 1e-7 for i2 in range(4) for k in range(3)):
                    m = None
            f = (_u64(b, fl + 16 * i), _u64(b, fl + 16 * i + 8)) if fl is not None else (0, 0)
            _walk(b, c, _mul(mat, m), f, out, '%s/%d' % (name, i))
    elif t in (T_BVH, T_GEOM):
        p = Part()
        p.index = len(out)
        p.type_flags, p.include_flags = flags
        _geometry(b, o, mat, p)
        out.append(p)
    elif t == T_BOX:
        # phBoundBox (0x70): the box is the header's bbox (local), placed by the composite matrix [static: the
        # prop_am_bench_22a fragment's 16 children, boxes centred on their origin]
        mn, mx = _vec(b, o + 0x30), _vec(b, o + 0x20)
        p = Part()
        p.index = len(out)
        p.type_flags, p.include_flags = flags
        loc = [(mn[0], mn[1], mn[2]), (mx[0], mx[1], mn[2]), (mx[0], mn[1], mx[2]), (mn[0], mx[1], mx[2])]
        p.verts = [_xf(mat, q) for q in loc]
        p.polys = [(P_BOX, {'v': [0, 1, 2, 3]})]
        p.poly_mat = [0]
        p.materials = [_u32(b, o + 0x4C)]
        corners = [_xf(mat, (x, y, z)) for x in (mn[0], mx[0]) for y in (mn[1], mx[1]) for z in (mn[2], mx[2])]
        p.bbox = (tuple(min(c[k] for c in corners) for k in range(3)), tuple(max(c[k] for c in corners) for k in range(3)))
        out.append(p)
    elif t in ROUND:
        # Round primitives, centred on their origin, axis = local y, placed by the composite matrix [static, prop
        # fragments: streetlight / busstop]: 1 capsule (radius = x half extent = margin, ends at y +-(y half - r)),
        # 13 cylinder (radius x half, ends y +-y half), 0 sphere. 2 / 9 / 14 [guess: tapered capsule / disc / tapered
        # cylinder; extra floats at +0x70] are approximated as cylinders of the bbox.
        mn, mx = _vec(b, o + 0x30), _vec(b, o + 0x20)
        cx, cy, cz = [(mn[k] + mx[k]) * 0.5 for k in range(3)]
        r, hy = (mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5
        p = Part()
        p.index = len(out)
        p.type_flags, p.include_flags = flags
        if t == 0:
            p.verts = [_xf(mat, (cx, cy, cz))]
            p.polys = [(P_SPHERE, {'v': [0], 'r': r})]
        else:
            h = max(0.0, hy - r) if t == 1 else hy
            p.verts = [_xf(mat, (cx, cy - h, cz)), _xf(mat, (cx, cy + h, cz))]
            p.polys = [(P_CAPSULE if t == 1 else P_CYLINDER, {'v': [0, 1], 'r': r})]
        ROUND[t] += 1
        p.poly_mat = [0]
        p.materials = [_u32(b, o + 0x4C)]
        corners = [_xf(mat, (x, y, z)) for x in (mn[0], mx[0]) for y in (mn[1], mx[1]) for z in (mn[2], mx[2])]
        p.bbox = (tuple(min(c[k] for c in corners) for k in range(3)), tuple(max(c[k] for c in corners) for k in range(3)))
        out.append(p)
    else:
        raise ValueError('bound type %d at %#x not decoded' % (t, o))


T_BOX, T_GEOM = 3, 4
ROUND = {0: 0, 1: 0, 2: 0, 9: 0, 13: 0, 14: 0}  # counts of round primitives read


def load(path):
    b = open(path, 'rb').read()
    out = []
    _walk(b, 0, None, (0, 0), out, '')
    for p in out:
        p.file = os.path.basename(path)
    return out


def find_embedded(b, virt):
    """Offsets of phBound composites embedded in a drawable / fragment resource (virtual block `virt` bytes): type 6
    at +0x10, a sane child count, every child pointer valid and every child a known type. Children of another found
    composite are not roots."""
    roots = []
    for o in range(0, max(0, virt - 0xB0), 16):
        if b[o + 0x10] != T_COMPOSITE or b[o + 0x12:o + 0x14] != b'\0\0':
            continue
        try:
            n, mx = _u16(b, o + 0x9A), _u16(b, o + 0x98)
            if not 0 < n <= mx <= 4096:
                continue
            arr = _ptr(b, o + 0x70)
            if arr is None or arr + 8 * n > virt:
                continue
            kids = [_ptr(b, arr + 8 * i) for i in range(n)]
            if any(k is not None and (k >= virt or b[k + 0x10] not in (T_BOX, T_GEOM, T_BVH, T_COMPOSITE) + tuple(ROUND)) for k in kids):
                continue
            bmn, bmx = _vec(b, o + 0x30), _vec(b, o + 0x20)
            if not all(abs(v) < 1e5 for v in bmn + bmx) or any(bmx[k] < bmn[k] for k in range(3)):
                continue
            roots.append(o)
        except (ValueError, struct.error):
            continue
    return roots


def load_embedded(path, virt=None):
    """Bound parts of a .zft / .zdr (archetype local space). Returns (parts, root offsets)."""
    b = open(path, 'rb').read()
    virt = len(b) if virt is None else virt
    roots = find_embedded(b, virt)
    out = []
    if roots:
        _walk(b, roots[0], None, (0, 0), out, '')
    for p in out:
        p.file = os.path.basename(path)
    return out, roots


def quat_matrix(q, pos, scale=(1.0, 1.0, 1.0)):
    """4 columns (x axis, y axis, z axis, translation) of a world-from-local rotation quaternion (x, y, z, w)."""
    x, y, z, w = q
    cols = [(1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w)),
            (2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w)),
            (2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y))]
    cols = [tuple(c * scale[i] for c in cols[i]) for i in range(3)]
    return cols + [tuple(pos)]


def place(parts, m):
    """Copies of `parts` moved by matrix m (4 columns)."""
    out = []
    for p in parts:
        q = Part()
        q.__dict__.update(p.__dict__)
        q.verts = [_xf(m, v) for v in p.verts]
        corners = [_xf(m, (x, y, z)) for x in (p.bbox[0][0], p.bbox[1][0]) for y in (p.bbox[0][1], p.bbox[1][1])
                   for z in (p.bbox[0][2], p.bbox[1][2])]
        q.bbox = (tuple(min(c[k] for c in corners) for k in range(3)), tuple(max(c[k] for c in corners) for k in range(3)))
        out.append(q)
    return out


# ---- tessellation ----
def _sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def _add(a, b):
    return (a[0] + b[0], a[1] + b[1], a[2] + b[2])


def _mulv(a, s):
    return (a[0] * s, a[1] * s, a[2] * s)


def _cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def _dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def _norm(a):
    L = math.sqrt(_dot(a, a))
    return (a[0] / L, a[1] / L, a[2] / L) if L > 1e-12 else (0.0, 0.0, 1.0)


def box_corners(v):
    """Eight corners from the four stored ones (mutually non-adjacent): c_i' = 2 * centre - c_i."""
    c = _mulv(_add(_add(v[0], v[1]), _add(v[2], v[3])), 0.25)
    r = [_sub(_mulv(c, 2), x) for x in v]
    return v, r, c


def box_tris(v):
    a, r, c = box_corners(v)
    tris = []
    # faces: each face holds two stored corners and two reflected ones; corner a_i is adjacent to r_j (j != i)
    for i in range(4):
        for j in range(i + 1, 4):
            # face through a_i, a_j and the two r_k with k not in {i, j}
            ks = [k for k in range(4) if k not in (i, j)]
            quad = [a[i], r[ks[0]], a[j], r[ks[1]]]
            tris += _quad(quad, c)
    return tris


def _quad(q, centre):
    t1, t2 = (q[0], q[1], q[2]), (q[0], q[2], q[3])
    out = []
    for t in (t1, t2):
        n = _cross(_sub(t[1], t[0]), _sub(t[2], t[0]))
        m = _mulv(_add(_add(t[0], t[1]), t[2]), 1.0 / 3)
        out.append(t if _dot(n, _sub(m, centre)) >= 0 else (t[0], t[2], t[1]))
    return out


def tube_tris(p0, p1, r, caps, seg=8):
    """Capsule (caps='sphere') or cylinder (caps='flat') between p0 and p1, outward winding."""
    ax = _sub(p1, p0)
    if math.sqrt(_dot(ax, ax)) < 1e-6:
        ax = (0.0, 0.0, 1.0)
    w = _norm(ax)
    u = _norm(_cross(w, (0.0, 0.0, 1.0) if abs(w[2]) < 0.9 else (1.0, 0.0, 0.0)))
    v = _cross(w, u)
    ring = [_add(_mulv(u, math.cos(2 * math.pi * i / seg) * r), _mulv(v, math.sin(2 * math.pi * i / seg) * r))
            for i in range(seg)]
    tris = []

    def out(t, c):
        n = _cross(_sub(t[1], t[0]), _sub(t[2], t[0]))
        m = _mulv(_add(_add(t[0], t[1]), t[2]), 1.0 / 3)
        tris.append(t if _dot(n, _sub(m, c)) >= 0 else (t[0], t[2], t[1]))

    mid = _mulv(_add(p0, p1), 0.5)
    for i in range(seg):
        a0, a1 = _add(p0, ring[i]), _add(p0, ring[(i + 1) % seg])
        b0, b1 = _add(p1, ring[i]), _add(p1, ring[(i + 1) % seg])
        # outward from the axis point nearest the side, not the mid point (long tubes)
        out((a0, a1, b1), _add(p0, _mulv(_sub(p1, p0), 0.5)))
        out((a0, b1, b0), _add(p0, _mulv(_sub(p1, p0), 0.5)))
    if caps == 'flat':
        for i in range(seg):
            out((p0, _add(p0, ring[i]), _add(p0, ring[(i + 1) % seg])), mid)
            out((p1, _add(p1, ring[i]), _add(p1, ring[(i + 1) % seg])), mid)
    else:
        for end, sgn in ((p0, -1), (p1, 1)):
            rings = [ring]
            for k in (1, 2):
                a = k * math.pi / 6
                rings.append([_add(_mulv(x, math.cos(a)), _mulv(w, sgn * r * math.sin(a))) for x in ring])
            tip = _add(end, _mulv(w, sgn * r))
            for k in range(2):
                for i in range(seg):
                    q0, q1 = _add(end, rings[k][i]), _add(end, rings[k][(i + 1) % seg])
                    s0, s1 = _add(end, rings[k + 1][i]), _add(end, rings[k + 1][(i + 1) % seg])
                    out((q0, q1, s1), end)
                    out((q0, s1, s0), end)
            for i in range(seg):
                out((_add(end, rings[2][i]), _add(end, rings[2][(i + 1) % seg]), tip), end)
    return tris


def sphere_tris(c, r, seg=8):
    return tube_tris(c, c, r, 'sphere', seg)


def triangles(parts, box=None, seg=8):
    """World triangles: list of (a, b, c, info) with info = (prim, part, poly index, material id)."""
    res = []
    for p in parts:
        if box is not None:
            mn, mx = p.bbox
            if mx[0] < box[0] or mn[0] > box[2] or mx[1] < box[1] or mn[1] > box[3]:
                continue
        V = p.verts
        for k, (t, d) in enumerate(p.polys):
            mid = p.materials[p.poly_mat[k]] if p.poly_mat[k] < len(p.materials) else 0
            info = (t, p, k, mid)
            if t == P_TRI:
                tl = [(V[d['v'][0]], V[d['v'][1]], V[d['v'][2]])]
            elif t == P_BOX:
                tl = box_tris([V[i] for i in d['v']])
            elif t == P_CAPSULE:
                tl = tube_tris(V[d['v'][0]], V[d['v'][1]], d['r'], 'sphere', seg)
            elif t == P_CYLINDER:
                tl = tube_tris(V[d['v'][0]], V[d['v'][1]], d['r'], 'flat', seg)
            else:
                tl = sphere_tris(V[d['v'][0]], d['r'], seg)
            for a, b_, c in tl:
                if box is not None:
                    if max(a[0], b_[0], c[0]) < box[0] or min(a[0], b_[0], c[0]) > box[2] or \
                            max(a[1], b_[1], c[1]) < box[1] or min(a[1], b_[1], c[1]) > box[3]:
                        continue
                res.append((a, b_, c, info))
    return res


# ---- outputs ----
def write_obj(path, tris):
    with open(path, 'w') as f:
        f.write('# zbn.py world triangles (game coordinates: z up)\n')
        groups = {}
        for t in tris:
            groups.setdefault(PRIM_NAMES[t[3][0]], []).append(t)
        n = 1
        for g, tl in groups.items():
            f.write('g %s\n' % g)
            for a, b, c, _ in tl:
                for p in (a, b, c):
                    f.write('v %.4f %.4f %.4f\n' % p)
                f.write('f %d %d %d\n' % (n, n + 1, n + 2))
                n += 3


def write_png(path, w, h, rgb):
    raw = b''.join(b'\x00' + bytes(rgb[y * w * 3:(y + 1) * w * 3]) for y in range(h))

    def chunk(t, d):
        c = struct.pack('>I', len(d)) + t + d
        return c + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


def _ramp(t):
    t = max(0.0, min(1.0, t))
    stops = [(0.0, (20, 30, 140)), (0.25, (0, 150, 220)), (0.5, (40, 200, 80)), (0.75, (240, 220, 40)),
             (1.0, (230, 40, 30))]
    for (t0, c0), (t1, c1) in zip(stops, stops[1:]):
        if t <= t1:
            f = (t - t0) / (t1 - t0)
            return tuple(int(c0[i] + (c1[i] - c0[i]) * f) for i in range(3))
    return stops[-1][1]


def heightmap(tris, box, res=0.1):
    """Top-down max z of up-facing triangles (normal z > 0.05) per pixel; returns (w, h, zs)."""
    x0, y0, x1, y1 = box
    w, h = int(math.ceil((x1 - x0) / res)), int(math.ceil((y1 - y0) / res))
    zs = [None] * (w * h)
    for a, b, c, _ in tris:
        n = _cross(_sub(b, a), _sub(c, a))
        if abs(n[2]) < 1e-9:
            continue
        xs, ys = (a[0], b[0], c[0]), (a[1], b[1], c[1])
        i0, i1 = max(0, int((min(xs) - x0) / res)), min(w - 1, int((max(xs) - x0) / res))
        j0, j1 = max(0, int((min(ys) - y0) / res)), min(h - 1, int((max(ys) - y0) / res))
        if i0 > i1 or j0 > j1:
            continue
        det = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
        if abs(det) < 1e-12:
            continue
        for j in range(j0, j1 + 1):
            py = y0 + (j + 0.5) * res
            for i in range(i0, i1 + 1):
                px = x0 + (i + 0.5) * res
                l1 = ((b[1] - c[1]) * (px - c[0]) + (c[0] - b[0]) * (py - c[1])) / det
                l2 = ((c[1] - a[1]) * (px - c[0]) + (a[0] - c[0]) * (py - c[1])) / det
                l3 = 1 - l1 - l2
                if l1 < -1e-6 or l2 < -1e-6 or l3 < -1e-6:
                    continue
                z = l1 * a[2] + l2 * b[2] + l3 * c[2]
                k = j * w + i
                if zs[k] is None or z > zs[k]:
                    zs[k] = z
    return w, h, zs


def write_height_png(path, tris, box, res=0.1, zr=None):
    w, h, zs = heightmap(tris, box, res)
    vals = [z for z in zs if z is not None]
    lo, hi = zr if zr else (min(vals), max(vals))
    rgb = bytearray(w * h * 3)
    for j in range(h):
        for i in range(w):
            z = zs[j * w + i]
            col = (0, 0, 0) if z is None else _ramp((z - lo) / max(hi - lo, 1e-3))
            # shade by local slope (hill shading from the x neighbour) so edges read
            if z is not None and i > 0 and zs[j * w + i - 1] is not None:
                d = z - zs[j * w + i - 1]
                s = max(0.55, min(1.25, 1.0 + d * 4))
                col = tuple(min(255, int(x * s)) for x in col)
            k = ((h - 1 - j) * w + i) * 3  # north up
            rgb[k:k + 3] = bytes(col)
    write_png(path, w, h, rgb)
    return lo, hi


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('inputs', nargs='+')
    ap.add_argument('--obj')
    ap.add_argument('--png')
    ap.add_argument('--res', type=float, default=0.1)
    ap.add_argument('--box', nargs=4, type=float)
    ap.add_argument('--only', choices=['hi', 'lo'])
    ap.add_argument('--stats', action='store_true')
    a = ap.parse_args()
    files = []
    for i in a.inputs:
        files += sorted(glob.glob(os.path.join(i, '*.zbn'))) if os.path.isdir(i) else [i]
    if a.only == 'hi':
        files = [f for f in files if os.path.basename(f).startswith('hi@')]
    elif a.only == 'lo':
        files = [f for f in files if not os.path.basename(f).startswith('hi@')]
    parts = []
    for f in files:
        ps = load(f)
        parts += ps
        if a.stats:
            for p in ps:
                cnt = {}
                for t, _ in p.polys:
                    cnt[PRIM_NAMES[t]] = cnt.get(PRIM_NAMES[t], 0) + 1
                print('%s child %d: %d verts, %s, type flags %#x include %#x, materials %s, bbox %s' % (
                    p.file, p.index, len(p.verts), cnt, p.type_flags, p.include_flags,
                    ','.join('%#x' % m for m in p.materials),
                    tuple(round(x, 2) for x in p.bbox[0] + p.bbox[1])))
    box = tuple(a.box) if a.box else None
    tris = triangles(parts, box)
    print('%d files, %d parts, %d triangles' % (len(files), len(parts), len(tris)))
    if a.obj:
        write_obj(a.obj, tris)
        print('wrote', a.obj)
    if a.png:
        if box is None:
            xs = [p[0] for t in tris for p in t[:3]]
            ys = [p[1] for t in tris for p in t[:3]]
            box = (min(xs), min(ys), max(xs), max(ys))
        lo, hi = write_height_png(a.png, tris, box, a.res)
        print('wrote %s (z %.2f..%.2f)' % (a.png, lo, hi))


if __name__ == '__main__':
    sys.exit(main())
