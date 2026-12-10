#!/usr/bin/env python3
"""gen_skateboard_zdr.py -- build vise-skate's board model from GTA VI's shop skateboard rack prop.

GTA VI 1.0.2.1 has no skateboard model. `mint_skateboards_dsp_01a` (levels.rpf/levels/americas/props/commercial/
am_shop_fixings.rpf) is a wall rack of five decks standing side by side, decks only. This script rewrites that
drawable IN PLACE (same size, same layout, same vertex and triangle counts) so it shows ONE deck at the model origin
with two trucks and four wheels made from the vertices and triangle slots of the other four decks. Everything it
does not reuse becomes degenerate triangles. The result is a loose RSC8 resource for vise-vfs (`mods/stream/`) named
`mint_counter_deli_04a.zdr` (2026-12-10 board-archetype): it replaces the drawable of that deli counter, a prop
archetype of the same am_shop_fixings archetype file that no map section places (vicerpf refs: only its _metadata
and an audio table name it; same flags, LOD distance 60, no archetype txd), so the drawable is never resident before
vise-vfs binds. Under the rack's own name 24 map sections streamed the stock rack first (`skipped_loaded`). The bytes
are the same as before; the resource's debug name string still reads mint_skateboards_dsp_01a.#dr.

Usage (from tools/gen; pure stdlib for the build, Pillow + numpy only for --render):
  python -I gen_skateboard_zdr.py                       # extract with vicerpf, build, verify, write the .zdr
  <SK8V python> gen_skateboard_zdr.py --render          # also render the result (PNG next to the old renders)
  python -I gen_skateboard_zdr.py --analyse             # print the parsed source and stop

Format knowledge used (code/brain/world/skate/PORT.md "Board", code/brain/world/notes/skateboard.md):
  * Loose stream file = 16-byte RSC8 header + virtual block + physical block, stored (not compressed).
    Header: 'RSC8', word4 = 0x1F00 | (vflags & 0xF) << 4 | (pflags & 0xF)  (compressor 0x1F = stored; low byte =
    resource "version" byte, exactly what fiPackfile synthesises for an archived resource at 0x1428CED60),
    vflags, pflags = the entry's resource-location words from the archive TOC (0x7A5B, 0xD841 for this prop).
    [static: fiDeviceLocal 0x1428C6A60 reads the 16-byte header; RawStreamer 0x142A899F0 entry size =
    (vflags & 0x7FFFFFF0) + (pflags & ~0xF); 0x1400F6360 compressed = ((word4 >> 8) + 1) & 0x1F != 0].
  * Drawable: +0x20 sphere (centre, radius), +0x30/+0x40 AABB, +0x50 four LOD list pointers, +0x70 LOD distances.
    LOD list { models ptr, u16 count }; model +0x08 geometries, +0x10 u16 count, +0x18 AABB array (record 0 =
    union, record i+1 = geometry i; record = min xyz, min x, max xyz, max x), +0x20 u16 shader per geometry.
  * Geometry +0x08 vertex buffer (+0x18 data, +0x40 declaration: 52 u32 stream offsets, u8 sizes +0xD0, u8 formats
    +0x104); +0x40 meshlet descriptor -> buffer (+0x18 data). Vertex data header: +0x60 three f32 offsets, +0x6C
    axis order, +0x70 three f32 scales. Positions u64: A = bits 8..31, B = bits 32..47 << 8 | bits 0..7,
    C = bits 48..63, value = field * scale + offset; order 1: model (x, y, z) = (B, C, A) (checked: decoded
    min/max equal the stored AABB records exactly). Normal (stream 4, fmt 0x29): octahedral, x bits 0..9,
    y bits 10..19, bit 31 set (SixNG drawable.rs). UV0 (stream 28): 2 x s16, 8192 = 1.0. Colour stream 24 RGBA8.
  * Meshlets: { u16 count, u16 0x8000, u32 triangles, u32 refs }, 16-byte descriptors { u16 a, u16 b,
    u16 first ref, u16 first tri, u32 c, u16 d, u16 e }, triangles u32 (three 7-bit local indices, meshlet
    number from bit 21), refs u16. b looks like an fp16 bounding radius; a, c, d, e hold the rest of the culling
    data (centre, cone) [guess]. Meshlets that get NEW geometry take the culling words of the widest cone-free
    meshlet of the same LOD (`donor descriptor`), so the new parts are never culled by a stale sphere or cone.
"""
from __future__ import annotations

import argparse
import math
import struct
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import skate_paths as P  # noqa: E402  (game dump, vicerpf, generated/ paths: setup.ps1)
ROOT = Path(P.WORKROOT)
GAME = Path(P.GAME)
ENTRY = "levels.rpf/levels/americas/props/commercial/am_shop_fixings.rpf/mint_skateboards_dsp_01a.zdr"
VICERPF = P.VICERPF
WORK = ROOT / "extracted" / "_analysis" / "skateboard_props"
OUT = Path(P.ZDR)

# The archive TOC's resource location for this entry (vicerpf toc of am_shop_fixings.rpf, row at +0x72B4:
# u32[0] = 0x7A5B, u32[1] = 0xD841, stored 0x72C << 4, offset 0xABA00 << 4, type 2, deflate 0).
VFLAGS, PFLAGS = 0x7A5B, 0xD841
VIRT = VFLAGS & 0x7FFFFFF0  # 31312
PHYS = PFLAGS & ~0xF        # 55360
ENTRY_DIGEST_SIZE = VIRT + PHYS

V0, P0 = 0x50000000, 0x60000000

# Board layout in model space (metres). Model axes as the rack stores them: x = across the deck, y = deck up
# (the grip side; the rack shows the bottom graphics towards -y), z = along the deck. Dimensions follow Skate 3's
# own board (code/Skate 3/skate-data/assets/private/skater.glb, bind pose: deck bottom 0.082 above the ground at
# the centre, wheel centres 0.0327 high at x +-0.0975, z +-0.243, wheels ~0.064 across, trucks at z +-0.259).
WHEEL_R = 0.030
WHEEL_W = 0.030
WHEEL_X = 0.0975
WHEEL_Z = 0.243
WHEEL_DROP = 0.082 - 0.0327   # deck bottom -> wheel centre
TRUCK_Z = 0.250
BASE_H, BASE_HX, BASE_HZ = 0.012, 0.030, 0.040       # baseplate: height, half x, half z
HANGER_HY, HANGER_HZ = 0.011, 0.014                  # hanger (with axle) half height, half z
POST_HX, POST_HZ = 0.016, 0.014                      # kingpin/post half sizes

# Texture atlas points (UV, 1.0 = one texture) for the new parts, on shader 2's atlas (grip + deck graphics):
# found by sampling the atlas (see --render, which colours each triangle by its UV). Set below after checking.
UV_WHEEL = (0.322, 0.110)   # white area of the second deck graphic, above its truck holes
UV_TRUCK = (0.120, 0.500)   # middle of the black grip tape


# ---------------------------------------------------------------------------------------------------------------
# reading
# ---------------------------------------------------------------------------------------------------------------

class Buf:
    def __init__(self, data: bytes, virt: int):
        self.d = bytearray(data)
        self.virt = virt

    def u8(self, o): return self.d[o]
    def u16(self, o): return struct.unpack_from("<H", self.d, o)[0]
    def u32(self, o): return struct.unpack_from("<I", self.d, o)[0]
    def u64(self, o): return struct.unpack_from("<Q", self.d, o)[0]
    def f32(self, o): return struct.unpack_from("<f", self.d, o)[0]

    def w16(self, o, v): self._chk(o, 2); struct.pack_into("<H", self.d, o, v)
    def w32(self, o, v): self._chk(o, 4); struct.pack_into("<I", self.d, o, v)
    def w64(self, o, v): self._chk(o, 8); struct.pack_into("<Q", self.d, o, v)
    def wf32(self, o, v): self._chk(o, 4); struct.pack_into("<f", self.d, o, v)

    def _chk(self, o, n):
        if not (0 <= o and o + n <= len(self.d)):
            raise ValueError(f"write at 0x{o:x}+{n} outside the resource ({len(self.d)} bytes)")

    def v(self, o):
        p = self.u64(o)
        if not (V0 <= p < V0 + self.virt):
            raise ValueError(f"pointer at 0x{o:x} = 0x{p:x} is not a virtual-block pointer")
        return p - V0

    def p(self, o):
        p = self.u64(o)
        if not (P0 <= p < P0 + len(self.d) - self.virt):
            raise ValueError(f"pointer at 0x{o:x} = 0x{p:x} is not a physical-block pointer")
        return self.virt + p - P0


def octa_decode(w):
    x = (w & 1023) / 1023 * 2 - 1
    y = ((w >> 10) & 1023) / 1023 * 2 - 1
    z = 1 - abs(x) - abs(y)
    t = max(-z, 0.0)
    x += -t if x >= 0 else t
    y += -t if y >= 0 else t
    n = math.sqrt(x * x + y * y + z * z) or 1.0
    return (x / n, y / n, z / n)


def octa_encode(n):
    x, y, z = n
    s = abs(x) + abs(y) + abs(z)
    x, y, z = x / s, y / s, z / s
    if z < 0:
        x, y = (1 - abs(y)) * (1 if x >= 0 else -1), (1 - abs(x)) * (1 if y >= 0 else -1)
    q = lambda c: max(0, min(1023, int(round((c + 1) / 2 * 1023))))
    return q(x) | q(y) << 10 | 1 << 31


def fp16(u):
    return struct.unpack("<e", struct.pack("<H", u))[0]


class Geometry:
    """One geometry: its vertex streams (decoded) and meshlets, with the byte offsets to write them back."""

    def __init__(self, b: Buf, lod: int, model: int, index: int, g: int, shader: int):
        self.lod, self.model, self.index, self.shader = lod, model, index, shader
        vb = b.v(g + 8)
        self.vb = vb
        self.vd = b.p(vb + 0x18)
        self.vbytes = b.u32(vb + 8) * b.u16(vb + 0xC)
        decl = b.v(vb + 0x40)
        self.streams = {s: (b.u32(decl + 4 * s), b.u8(decl + 0xD0 + s), b.u8(decl + 0x104 + s))
                        for s in range(52) if b.u8(decl + 0xD0 + s)}
        if set(self.streams) != {0, 4, 24, 28}:
            raise ValueError(f"LOD{lod} geometry {index}: streams {sorted(self.streams)} (expected 0, 4, 24, 28)")
        if self.streams[0][1:] != (8, 0x10) or self.streams[4][1:] != (4, 0x29) or \
                self.streams[24][1:] != (4, 0x1C) or self.streams[28][1:] != (4, 0x26):
            raise ValueError(f"LOD{lod} geometry {index}: stream formats {self.streams}")
        offs = [self.streams[s][0] for s in (0, 4, 24, 28)]
        self.nv = (offs[1] - offs[0]) // 8
        if offs != [0x80, 0x80 + 8 * self.nv, 0x80 + 12 * self.nv, 0x80 + 16 * self.nv] or \
                0x80 + 20 * self.nv > self.vbytes:
            raise ValueError(f"LOD{lod} geometry {index}: stream layout {offs} for {self.nv} vertices")
        self.order = b.u32(self.vd + 0x6C)
        if self.order != 1:
            raise ValueError(f"LOD{lod} geometry {index}: axis order {self.order} (only 1 handled)")
        self.off = [b.f32(self.vd + 0x60 + 4 * k) for k in range(3)]
        self.scl = [b.f32(self.vd + 0x70 + 4 * k) for k in range(3)]
        self.pos, self.nrm, self.col, self.uv, self.nword = [], [], [], [], []
        for i in range(self.nv):
            q = b.u64(self.vd + 0x80 + 8 * i)
            f = (q >> 8) & 0xFFFFFF, ((q >> 32) & 0xFFFF) << 8 | (q & 0xFF), q >> 48
            a, bb, c = (f[k] * self.scl[k] + self.off[k] for k in range(3))
            self.pos.append([bb, c, a])  # order 1: (A, B, C) = (z, x, y)
            w = b.u32(self.vd + offs[1] + 4 * i)
            self.nword.append(w)
            self.nrm.append(octa_decode(w))
            self.col.append(b.u32(self.vd + offs[2] + 4 * i))
            u, vv = struct.unpack_from("<hh", b.d, self.vd + offs[3] + 4 * i)
            self.uv.append((u / 8192, vv / 8192))
        # meshlets
        mo = b.v(g + 0x40)
        self.mo = mo
        mb = b.v(mo)
        self.md = md = b.p(mb + 0x18)
        self.mbytes = b.u32(mb + 8) * b.u16(mb + 0xC)
        self.mcount, self.mflag, self.ntri, self.nref = b.u16(md), b.u16(md + 2), b.u32(md + 4), b.u32(md + 8)
        if b.u16(mo + 8) != self.mcount or b.u16(mo + 0xA) != self.ntri or (b.u32(mo + 0xC) >> 8) & 0xFFFF != self.nref:
            raise ValueError(f"LOD{lod} geometry {index}: meshlet descriptor counts disagree with the buffer")
        self.tri_at = md + 12 + 16 * self.mcount
        self.ref_at = self.tri_at + 4 * self.ntri
        if self.ref_at + 2 * self.nref > md + self.mbytes:
            raise ValueError(f"LOD{lod} geometry {index}: meshlet data past its buffer")
        self.meshlets = []
        last = (0, 0)
        for k in range(self.mcount):
            o = md + 12 + 16 * k
            fr, ft = b.u16(o + 4), b.u16(o + 6)
            while fr < last[0]: fr += 1 << 16
            while ft < last[1]: ft += 1 << 16
            last = (fr, ft)
            self.meshlets.append({"desc": o, "fr": fr, "ft": ft})
        for k, m in enumerate(self.meshlets):
            m["fr2"] = self.meshlets[k + 1]["fr"] if k + 1 < self.mcount else self.nref
            m["ft2"] = self.meshlets[k + 1]["ft"] if k + 1 < self.mcount else self.ntri
            m["refs"] = [b.u16(self.ref_at + 2 * r) for r in range(m["fr"], m["fr2"])]
            m["tris"] = []
            for t in range(m["ft"], m["ft2"]):
                w = b.u32(self.tri_at + 4 * t)
                loc = (w & 127, (w >> 7) & 127, (w >> 14) & 127)
                if (w >> 21) != k or max(loc) >= len(m["refs"]):
                    raise ValueError(f"LOD{lod} geometry {index} meshlet {k}: bad triangle word 0x{w:08x}")
                m["tris"].append(loc)
            if any(r >= self.nv for r in m["refs"]):
                raise ValueError(f"LOD{lod} geometry {index} meshlet {k}: vertex reference past {self.nv}")


def parse(b: Buf):
    geoms = []
    for lod in range(4):
        lp = b.u64(0x50 + 8 * lod)
        if lp == 0:
            continue
        L = b.v(0x50 + 8 * lod)
        ml, mn = b.v(L), b.u16(L + 8)
        for mi in range(mn):
            m = b.v(ml + 8 * mi)
            ga, gn = b.v(m + 8), b.u16(m + 0x10)
            sm = b.v(m + 0x20)
            for gi in range(gn):
                g = Geometry(b, lod, m, gi, b.v(ga + 8 * gi), b.u16(sm + 2 * gi))
                g.model_bounds = b.v(m + 0x18)
                g.model_geoms = gn
                geoms.append(g)
    return geoms


# ---------------------------------------------------------------------------------------------------------------
# decks and shapes
# ---------------------------------------------------------------------------------------------------------------

def deck_ranges(geoms):
    """x ranges of the five decks, from LOD0's grip geometry (gaps of more than 3 cm between vertex x values)."""
    g = next(g for g in geoms if g.lod == 0 and g.shader == 2)
    xs = sorted(p[0] for p in g.pos)
    out, lo, prev = [], xs[0], xs[0]
    for x in xs[1:]:
        if x - prev > 0.03:
            out.append((lo, prev))
            lo = x
        prev = x
    out.append((lo, prev))
    if len(out) != 5:
        raise ValueError(f"expected 5 decks on the rack, found {len(out)}: {out}")
    return out


class Shape:
    def __init__(self, name):
        self.name, self.v, self.t = name, [], []

    def add(self, p, n, uv):
        self.v.append((tuple(p), tuple(n), uv))
        return len(self.v) - 1


def _norm(v):
    l = math.sqrt(sum(c * c for c in v)) or 1.0
    return tuple(c / l for c in v)


def box(name, lo, hi, uv, flat=True):
    """Axis-aligned box, counter-clockwise seen from outside (the rack's own winding, checked on LOD0)."""
    s = Shape(name)
    corners = [((lo[0], hi[0])[i & 1], (lo[1], hi[1])[(i >> 1) & 1], (lo[2], hi[2])[(i >> 2) & 1]) for i in range(8)]
    faces = [  # (corner ids counter-clockwise from outside, outward normal)
        ((0, 2, 6, 4), (-1, 0, 0)), ((1, 5, 7, 3), (1, 0, 0)),
        ((0, 4, 5, 1), (0, -1, 0)), ((2, 3, 7, 6), (0, 1, 0)),
        ((0, 1, 3, 2), (0, 0, -1)), ((4, 6, 7, 5), (0, 0, 1)),
    ]
    if flat:
        for ids, n in faces:
            q = [s.add(corners[i], n, uv) for i in ids]
            s.t += [(q[0], q[1], q[2]), (q[0], q[2], q[3])]
    else:
        mid = [(lo[k] + hi[k]) / 2 for k in range(3)]
        idx = [s.add(cp, _norm([cp[k] - mid[k] for k in range(3)]), uv) for cp in corners]
        for ids, _ in faces:
            q = [idx[i] for i in ids]
            s.t += [(q[0], q[1], q[2]), (q[0], q[2], q[3])]
    return s


def wheel(name, centre, r, w, sides, uv, split=True):
    """Prism along x (the axle), `sides`-gon in the y-z plane."""
    s = Shape(name)
    cx, cy, cz = centre
    xs = (cx - w / 2, cx + w / 2)
    ring = [(math.cos(2 * math.pi * k / sides), math.sin(2 * math.pi * k / sides)) for k in range(sides)]
    if split:
        side = [[s.add((x, cy + r * a, cz + r * bb), (0, a, bb), uv) for (a, bb) in ring] for x in xs]
        for k in range(sides):
            k2 = (k + 1) % sides
            # outward = radial; seen from outside, going +x then round in +angle is clockwise -> order below
            s.t += [(side[0][k], side[0][k2], side[1][k2]), (side[0][k], side[1][k2], side[1][k])]
        for e, x in enumerate(xs):
            n = (-1 if e == 0 else 1, 0, 0)
            c = s.add((x, cy, cz), n, uv)
            rim = [s.add((x, cy + r * a, cz + r * bb), n, uv) for (a, bb) in ring]
            for k in range(sides):
                k2 = (k + 1) % sides
                s.t.append((c, rim[k2], rim[k]) if e == 0 else (c, rim[k], rim[k2]))
    else:
        side = [[s.add((x, cy + r * a, cz + r * bb), _norm(((-0.5 if e == 0 else 0.5), a, bb)), uv)
                 for (a, bb) in ring] for e, x in enumerate(xs)]
        for k in range(sides):
            k2 = (k + 1) % sides
            s.t += [(side[0][k], side[0][k2], side[1][k2]), (side[0][k], side[1][k2], side[1][k])]
        for e in (0, 1):
            for k in range(1, sides - 1):
                a, bb, c = side[e][0], side[e][k], side[e][k + 1]
                s.t.append((a, c, bb) if e == 0 else (a, bb, c))
    return s


def fix_winding(s: Shape):
    """Make every triangle counter-clockwise against its vertices' average normal (the rack's convention)."""
    for i, (a, b_, c) in enumerate(s.t):
        P = [s.v[j][0] for j in (a, b_, c)]
        e1 = [P[1][k] - P[0][k] for k in range(3)]
        e2 = [P[2][k] - P[0][k] for k in range(3)]
        cr = (e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0])
        n = [sum(s.v[j][1][k] for j in (a, b_, c)) for k in range(3)]
        if sum(cr[k] * n[k] for k in range(3)) < 0:
            s.t[i] = (a, c, b_)
    return s


def board_shapes(level: str, C, bottom_y):
    """Trucks and wheels around deck centre C (x, z) under the deck bottom `bottom_y` (model space).
    level: 'full' (LOD0/1: flat-shaded boxes, 8-sided wheels with caps), 'coarse' (LOD2: shared-vertex boxes,
    6-sided wheels), 'minimal' (LOD3: one box per axle with its wheels, one baseplate box per truck)."""
    cx, cz = C[0], C[2]
    wy = bottom_y - WHEEL_DROP
    shapes = []
    for end, sz in (("front", 1), ("back", -1)):
        tz = cz + sz * TRUCK_Z
        wz = cz + sz * WHEEL_Z
        base = ((cx - BASE_HX, bottom_y - BASE_H, tz - BASE_HZ), (cx + BASE_HX, bottom_y, tz + BASE_HZ))
        if level == "minimal":
            shapes.append(box(f"axle+wheels {end}", (cx - WHEEL_X - WHEEL_W / 2, wy - WHEEL_R, wz - WHEEL_R),
                              (cx + WHEEL_X + WHEEL_W / 2, wy + WHEEL_R, wz + WHEEL_R), UV_WHEEL, flat=False))
            shapes.append(box(f"baseplate {end}", *base, UV_TRUCK, flat=False))
            continue
        flat = level == "full"
        for side, sx in (("left", -1), ("right", 1)):
            shapes.append(wheel(f"wheel {end} {side}", (cx + sx * WHEEL_X, wy, wz), WHEEL_R, WHEEL_W,
                                8 if flat else 6, UV_WHEEL, split=flat))
        hx = WHEEL_X - WHEEL_W / 2
        shapes.append(box(f"hanger {end}", (cx - hx, wy - HANGER_HY, wz - HANGER_HZ),
                          (cx + hx, wy + HANGER_HY, wz + HANGER_HZ), UV_TRUCK, flat))
        shapes.append(box(f"baseplate {end}", *base, UV_TRUCK, flat))
        if flat:
            shapes.append(box(f"post {end}", (cx - POST_HX, wy + HANGER_HY, (wz + tz) / 2 - POST_HZ),
                              (cx + POST_HX, bottom_y - BASE_H, (wz + tz) / 2 + POST_HZ), UV_TRUCK, flat))
    return [fix_winding(s) for s in shapes]


LEVELS = {0: "full", 1: "coarse", 2: "coarse", 3: "minimal"}


# ---------------------------------------------------------------------------------------------------------------
# rewrite
# ---------------------------------------------------------------------------------------------------------------

def plan(geoms, log):
    """Decide, per geometry, which triangles stay (the kept deck), which donor slots get which shape, and the
    new vertex data. Returns the kept-deck centre C and the deck-bottom height."""
    decks = deck_ranges(geoms)
    keep = 2  # the middle deck
    klo, khi = decks[keep][0] - 0.01, decks[keep][1] + 0.01
    g0 = next(g for g in geoms if g.lod == 0 and g.shader == 2)
    kz = [p[2] for p in g0.pos if klo <= p[0] <= khi]
    ky = [p[1] for p in g0.pos if klo <= p[0] <= khi]
    mid_z = (min(kz) + max(kz)) / 2
    bottom_y = min(p[1] for g in geoms if g.lod == 0 for p in g.pos if klo <= p[0] <= khi and abs(p[2] - mid_z) < 0.32)
    grip_y = max(p[1] for i, p in enumerate(g0.pos)
                 if klo <= p[0] <= khi and abs(p[2] - mid_z) < 0.32 and g0.nrm[i][1] > 0.9)
    C = ((decks[keep][0] + decks[keep][1]) / 2, (bottom_y + grip_y) / 2, (min(kz) + max(kz)) / 2)
    log(f"decks (x ranges): {[(round(a, 4), round(b_, 4)) for a, b_ in decks]}; keeping deck {keep}")
    log(f"kept deck: x {decks[keep][0]:.4f}..{decks[keep][1]:.4f}, y {min(ky):.4f}..{max(ky):.4f}, "
        f"z {min(kz):.4f}..{max(kz):.4f}; bottom {bottom_y:.4f}, grip at centre {grip_y:.4f}")
    log(f"model origin for the host (deck centre, mid thickness): C = ({C[0]:.4f}, {C[1]:.4f}, {C[2]:.4f})")

    for g in geoms:
        g.kept_v = {i for i, p in enumerate(g.pos) if klo <= p[0] <= khi}
        g.new_pos = [list(p) for p in g.pos]
        g.new_nrm = list(g.nword)
        g.new_uv = list(g.uv)
        g.assigned = set()
        g.placed = []
        for k, m in enumerate(g.meshlets):
            m["new_tris"] = []
            m["donor_slots"] = []
            for si, t in enumerate(m["tris"]):
                vs = [m["refs"][l] for l in t]
                kept = [v in g.kept_v for v in vs]
                if all(kept):
                    m["new_tris"].append(t)
                elif not any(kept):
                    m["new_tris"].append(None)
                    m["donor_slots"].append(si)
                else:
                    raise ValueError(f"LOD{g.lod} g{g.index} meshlet {k}: triangle mixes kept and other decks")
            m["new_geometry"] = False

    for lod in sorted({g.lod for g in geoms}):
        g = next(g for g in geoms if g.lod == lod and g.shader == 2)
        shapes = board_shapes(LEVELS[lod], C, bottom_y)
        for s in shapes:
            ok = False
            for k, m in enumerate(g.meshlets):
                free_local = [l for l, v in enumerate(m["refs"]) if v not in g.kept_v and v not in g.assigned]
                free_local = list(dict.fromkeys(free_local))  # keep order, drop repeats
                seen, uniq = set(), []
                for l in free_local:
                    if m["refs"][l] not in seen:
                        seen.add(m["refs"][l])
                        uniq.append(l)
                free_slots = [si for si in m["donor_slots"] if m["new_tris"][si] is None]
                if len(uniq) < len(s.v) or len(free_slots) < len(s.t):
                    continue
                loc = uniq[:len(s.v)]
                for (p, n, uv), l in zip(s.v, loc):
                    v = m["refs"][l]
                    g.assigned.add(v)
                    g.new_pos[v] = list(p)
                    g.new_nrm[v] = octa_encode(n)
                    g.new_uv[v] = uv
                for (a, b_, c), si in zip(s.t, free_slots):
                    m["new_tris"][si] = (loc[a], loc[b_], loc[c])
                m["new_geometry"] = True
                g.placed.append((s.name, k, len(s.v), len(s.t)))
                ok = True
                break
            if not ok:
                log(f"LOD{lod}: no meshlet has room for {s.name} ({len(s.v)} vertices, {len(s.t)} triangles)")
        donors_v = g.nv - len(g.kept_v)
        donors_t = sum(len(m["donor_slots"]) for m in g.meshlets)
        used_t = sum(t for *_, t in g.placed)
        log(f"LOD{lod} grip geometry: {len(g.placed)}/{len(shapes)} parts placed, {len(g.assigned)}/{donors_v} "
            f"donor vertices and {used_t}/{donors_t} donor triangle slots used")
    # park every donor vertex that got nothing at the deck centre (inside the quantisation range, out of sight)
    for g in geoms:
        for v in range(g.nv):
            if v not in g.kept_v and v not in g.assigned and g.shader == 2:
                g.new_pos[v] = list(C)
    return C, bottom_y


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def write_geometry(b: Buf, g: Geometry, log):
    # positions: quantisation per axis (A = z 24 bit, B = x 24 bit, C = y 16 bit)
    axes = (2, 0, 1)
    bits = (24, 24, 16)
    off, scl = list(g.off), list(g.scl)
    changed = False
    for k, (ax, nb) in enumerate(zip(axes, bits)):
        vals = [p[ax] for p in g.new_pos]
        lo, hi = min(vals), max(vals)
        top = off[k] + scl[k] * ((1 << nb) - 1)
        if lo < off[k] - 1e-7 or hi > top + 1e-7:
            off[k] = f32(lo)
            scl[k] = f32((hi - lo) / ((1 << nb) - 1) * (1 + 1e-6)) or f32(1e-7)
            changed = True
    if changed:
        log(f"LOD{g.lod} g{g.index}: position range rewritten: offsets {[round(x, 5) for x in off]} "
            f"scales {[f'{x:.4g}' for x in scl]} (was {[round(x, 5) for x in g.off]} {[f'{x:.4g}' for x in g.scl]})")
        for k in range(3):
            b.wf32(g.vd + 0x60 + 4 * k, off[k])
            b.wf32(g.vd + 0x70 + 4 * k, scl[k])
    worst = 0.0
    for i, p in enumerate(g.new_pos):
        f = []
        for k, (ax, nb) in enumerate(zip(axes, bits)):
            q = int(round((p[ax] - off[k]) / scl[k]))
            if not (0 <= q < (1 << nb)):
                raise ValueError(f"LOD{g.lod} g{g.index} vertex {i}: axis {ax} value {p[ax]} out of range")
            worst = max(worst, abs(q * scl[k] + off[k] - p[ax]))
            f.append(q)
        A, B, Cc = f
        word = (A << 8) | ((B >> 8) << 32) | (B & 0xFF) | (Cc << 48)
        b.w64(g.vd + 0x80 + 8 * i, word)
        b.w32(g.vd + 0x80 + 8 * g.nv + 4 * i, g.new_nrm[i])
        u = [int(round(c * 8192)) for c in g.new_uv[i]]
        if not all(-32768 <= c <= 32767 for c in u):
            raise ValueError(f"LOD{g.lod} g{g.index} vertex {i}: UV {g.new_uv[i]} out of range")
        struct.pack_into("<hh", b.d, g.vd + 0x80 + 16 * g.nv + 4 * i, *u)
    if worst > 2e-5:
        raise ValueError(f"LOD{g.lod} g{g.index}: quantisation error {worst}")
    # triangles
    for k, m in enumerate(g.meshlets):
        for j, t in enumerate(m["new_tris"]):
            if t is None:
                t = (0, 0, 0)  # degenerate: nothing is drawn
            if max(t) >= len(m["refs"]):
                raise ValueError(f"LOD{g.lod} g{g.index} meshlet {k}: local index past its {len(m['refs'])} refs")
            b.w32(g.tri_at + 4 * (m["ft"] + j), t[0] | t[1] << 7 | t[2] << 14 | k << 21)
    return worst


def used_aabb(g: Geometry):
    pts = []
    for m in g.meshlets:
        for t in m["new_tris"]:
            if t is not None and len({m["refs"][l] for l in t}) == 3:
                pts += [g.new_pos[m["refs"][l]] for l in t]
    if not pts:
        return None
    return [min(p[k] for p in pts) for k in range(3)], [max(p[k] for p in pts) for k in range(3)]


def write_record(b: Buf, at: int, box_):
    lo, hi = box_
    for k in range(3):
        b.wf32(at + 4 * k, lo[k])
        b.wf32(at + 16 + 4 * k, hi[k])
    b.wf32(at + 12, lo[0])  # the stored records repeat x in w
    b.wf32(at + 28, hi[0])


def union(boxes):
    boxes = [x for x in boxes if x]
    return [min(x[0][k] for x in boxes) for k in range(3)], [max(x[1][k] for x in boxes) for k in range(3)]


def rewrite(data: bytes, log):
    b = Buf(data, VIRT)
    geoms = parse(b)
    C, bottom_y = plan(geoms, log)
    for g in geoms:
        write_geometry(b, g, log)
    # Meshlet culling words for meshlets that got new parts. Descriptor word a = (refs - 1) | (triangles - 1) << 7
    # (checked on every meshlet of this drawable), so it stays; b (fp16 radius), c, d, e (centre and cone, [guess])
    # are copied from the cone-free meshlet that holds most of the kept deck: its sphere already encloses the deck,
    # and the trucks and wheels sit under the deck, inside that sphere (checked below with the vertex box centre).
    for lod in sorted({g.lod for g in geoms}):
        g = next(g for g in geoms if g.lod == lod and g.shader == 2)
        def kept_tris(m):
            return sum(1 for t in m["new_tris"] if t is not None and all(m["refs"][l] in g.kept_v for l in t))
        cand = [m for m in g.meshlets if b.u16(m["desc"] + 14) == 0 and kept_tris(m)]
        src = max(cand, key=kept_tris)
        sk = g.meshlets.index(src)
        sp = [g.pos[r] for r in src["refs"]]
        sc = [(min(p[i] for p in sp) + max(p[i] for p in sp)) / 2 for i in range(3)]
        need = 0.0
        for m in g.meshlets:
            if m["new_geometry"] or m is src:
                for t in m["new_tris"]:
                    if t is not None:
                        need = max(need, max(math.dist(g.new_pos[m["refs"][l]], sc) for l in t))
        rad = fp16(b.u16(src["desc"] + 2))
        if need > rad:
            raise ValueError(f"LOD{lod}: new parts reach {need:.3f} from meshlet {sk}'s centre, its radius is {rad:.3f}")
        words = bytes(b.d[src["desc"] + 2:src["desc"] + 4]) + bytes(b.d[src["desc"] + 8:src["desc"] + 16])
        for m in g.meshlets:
            if m["new_geometry"] and m is not src:
                b.d[m["desc"] + 2:m["desc"] + 4] = words[:2]
                b.d[m["desc"] + 8:m["desc"] + 16] = words[2:]
        log(f"LOD{lod}: meshlets with new parts {[k for k, m in enumerate(g.meshlets) if m['new_geometry']]} take the "
            f"culling words of meshlet {sk} (radius {rad:.3f}; farthest new vertex {need:.3f} from its box centre)")
    # bounds: per geometry, per model (record 0 = union), drawable header (LOD0)
    lod_union = {}
    for g in geoms:
        box_ = used_aabb(g)
        if box_ is None:  # nothing left to draw (the other decks' bottom graphics): a point box at the deck centre
            box_ = (list(C), list(C))
            log(f"LOD{g.lod} g{g.index} (shader {g.shader}): no triangles left, box set to the deck centre")
        g.box = box_
        write_record(b, g.model_bounds + 32 * (g.index + 1), box_)
    for lod in sorted({g.lod for g in geoms}):
        gs = [g for g in geoms if g.lod == lod]
        u = union([g.box for g in gs])
        write_record(b, gs[0].model_bounds, u)
        lod_union[lod] = u
    lo, hi = union(list(lod_union.values()))
    centre = [(lo[k] + hi[k]) / 2 for k in range(3)]
    radius = math.sqrt(sum((hi[k] - lo[k]) ** 2 for k in range(3))) / 2
    for k in range(3):
        b.wf32(0x20 + 4 * k, centre[k])
        b.wf32(0x30 + 4 * k, lo[k])
        b.wf32(0x40 + 4 * k, hi[k])
    b.wf32(0x2C, radius)
    log(f"drawable bounds: min {[round(x, 4) for x in lo]} max {[round(x, 4) for x in hi]} "
        f"sphere ({', '.join(f'{x:.4f}' for x in centre)}) r {radius:.4f}")
    return bytes(b.d), C, bottom_y


def rsc8(body: bytes) -> bytes:
    if len(body) != VIRT + PHYS:
        raise ValueError(f"body is {len(body)} bytes, the flags say {VIRT + PHYS}")
    word4 = 0x1F00 | (VFLAGS & 0xF) << 4 | (PFLAGS & 0xF)
    return struct.pack("<4sIII", b"RSC8", word4, VFLAGS, PFLAGS) + body


# ---------------------------------------------------------------------------------------------------------------
# verification
# ---------------------------------------------------------------------------------------------------------------

def verify(src: bytes, out: bytes, C, log):
    """Re-parse the result with the same reader and check what the game will read."""
    a, b = Buf(src, VIRT), Buf(out, VIRT)
    ga, gb = parse(a), parse(b)
    if len(ga) != len(gb):
        raise ValueError("geometry count changed")
    # every byte outside vertex data, triangle words, meshlet culling words and bounds is unchanged
    allowed = bytearray(len(src))
    def allow(o, n):
        allowed[o:o + n] = b"\x01" * n
    allow(0x20, 0x30)
    for g in gb:
        allow(g.vd + 0x60, 0x20)
        allow(g.vd + 0x80, 20 * g.nv)
        allow(g.tri_at, 4 * g.ntri)
        for m in g.meshlets:
            allow(m["desc"] + 2, 2)
            allow(m["desc"] + 8, 8)
        allow(g.model_bounds, 32 * (g.model_geoms + 1))
    diff = [i for i in range(len(src)) if src[i] != out[i] and not allowed[i]]
    if diff:
        raise ValueError(f"{len(diff)} bytes changed outside the edited fields, first at 0x{diff[0]:x}")
    drawn = {}
    for g0, g1 in zip(ga, gb):
        if (g0.lod, g0.index, g0.nv, g0.ntri, g0.mcount) != (g1.lod, g1.index, g1.nv, g1.ntri, g1.mcount):
            raise ValueError("geometry layout changed")
        for k, m in enumerate(g1.meshlets):
            w = b.u16(m["desc"])
            if w != (len(m["refs"]) - 1) | (len(m["tris"]) - 1) << 7:
                raise ValueError(f"LOD{g1.lod} g{g1.index} meshlet {k}: count word 0x{w:04x} disagrees")
        # the kept deck is bit-for-bit where it was
        lo, hi = None, None
        n = 0
        for m0, m1 in zip(g0.meshlets, g1.meshlets):
            for t0, t1 in zip(m0["tris"], m1["tris"]):
                v1 = [m1["refs"][l] for l in t1]
                if len(set(v1)) < 3:
                    continue
                n += 1
                for v in v1:
                    p = g1.pos[v]
                    lo = p if lo is None else [min(lo[i], p[i]) for i in range(3)]
                    hi = p if hi is None else [max(hi[i], p[i]) for i in range(3)]
        rec = [b.f32(g1.model_bounds + 32 * (g1.index + 1) + 4 * i) for i in (0, 1, 2, 4, 5, 6)]
        if lo is None:
            lo, hi = list(C), list(C)
        if any(abs(x - y) > 1e-4 for x, y in zip(rec, list(lo) + list(hi))):
            raise ValueError(f"LOD{g1.lod} g{g1.index}: stored box {rec} does not hold the drawn triangles {lo} {hi}")
        drawn.setdefault(g1.lod, []).append(n)
    for g0, g1 in zip(ga, gb):
        kept = [i for i, p in enumerate(g0.pos) if abs(p[0] - C[0]) < 0.15]
        err = max((math.dist(g0.pos[i], g1.pos[i]) for i in kept), default=0.0)
        if err > 2e-5:
            raise ValueError(f"LOD{g0.lod} g{g0.index}: kept deck moved by {err}")
        if any(g0.nword[i] != g1.nword[i] for i in kept):
            raise ValueError(f"LOD{g0.lod} g{g0.index}: kept deck normals changed")
    log(f"verify: re-parsed OK; only the edited fields differ; kept deck unchanged; drawn triangles per LOD "
        f"{ {k: sum(v) for k, v in drawn.items()} }")
    return gb


def render(geoms, png: Path, tex_dir: Path, log):
    """Software render of LOD0..3 (orthographic views; each pixel is the texture colour at the triangle's UV
    with simple lighting) with Pillow + numpy (code/SK8V/python has both)."""
    import numpy as np
    from PIL import Image
    texs = {}
    for f in sorted(tex_dir.glob("shader*_*.png")):
        texs[int(f.name[6])] = np.asarray(Image.open(f).convert("RGB"), dtype=np.float32) / 255
    W = H = 360
    views = [("side", (0, 1, 2), (2, 1)), ("top", (0, 1, 2), (0, 2)), ("front", (0, 1, 2), (0, 1)),
             ("3/4", None, None)]
    light = np.array([0.4, 0.8, 0.45]); light /= np.linalg.norm(light)
    tiles = []
    for lod in sorted({g.lod for g in geoms}):
        row = []
        for name, _, axes in views:
            img = np.full((H, W, 3), 0.18, np.float32)
            zb = np.full((H, W), -1e9, np.float32)
            for g in [g for g in geoms if g.lod == lod]:
                P = np.array(g.pos, np.float32)
                N = np.array(g.nrm, np.float32)
                if axes is None:
                    ry, rx = math.radians(35), math.radians(-25)
                    Ry = np.array([[math.cos(ry), 0, math.sin(ry)], [0, 1, 0], [-math.sin(ry), 0, math.cos(ry)]])
                    Rx = np.array([[1, 0, 0], [0, math.cos(rx), -math.sin(rx)], [0, math.sin(rx), math.cos(rx)]])
                    R = (Rx @ Ry).astype(np.float32)
                    Q = P @ R.T
                    NQ = N @ R.T
                    sx, sy, depth = Q[:, 0], Q[:, 1], Q[:, 2]
                else:
                    sx, sy = P[:, axes[0]], P[:, axes[1]]
                    depth = P[:, 3 - axes[0] - axes[1]] * (1 if name != "top" else 1)
                    if name == "side":
                        depth = -P[:, 0]
                    NQ = N
                scale = W / 1.15
                px = W / 2 + sx * scale
                py = H / 2 - sy * scale
                tex = texs.get(g.shader)
                for m in g.meshlets:
                    for t in m["tris"]:
                        v = [m["refs"][l] for l in t]
                        if len(set(v)) < 3:
                            continue
                        xs, ys = px[v], py[v]
                        x0, x1 = int(max(0, xs.min())), int(min(W - 1, xs.max() + 1))
                        y0, y1 = int(max(0, ys.min())), int(min(H - 1, ys.max() + 1))
                        if x0 > x1 or y0 > y1:
                            continue
                        den = (ys[1] - ys[2]) * (xs[0] - xs[2]) + (xs[2] - xs[1]) * (ys[0] - ys[2])
                        if abs(den) < 1e-9:
                            continue
                        gx, gy = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
                        l0 = ((ys[1] - ys[2]) * (gx - xs[2]) + (xs[2] - xs[1]) * (gy - ys[2])) / den
                        l1 = ((ys[2] - ys[0]) * (gx - xs[2]) + (xs[0] - xs[2]) * (gy - ys[2])) / den
                        l2 = 1 - l0 - l1
                        inside = (l0 >= -1e-4) & (l1 >= -1e-4) & (l2 >= -1e-4)
                        if not inside.any():
                            continue
                        z = l0 * depth[v[0]] + l1 * depth[v[1]] + l2 * depth[v[2]]
                        sub = zb[y0:y1 + 1, x0:x1 + 1]
                        upd = inside & (z > sub)
                        if not upd.any():
                            continue
                        uv = np.array([g.uv[i] for i in v], np.float32)
                        u = l0 * uv[0, 0] + l1 * uv[1, 0] + l2 * uv[2, 0]
                        vv = l0 * uv[0, 1] + l1 * uv[1, 1] + l2 * uv[2, 1]
                        if tex is not None:
                            th, tw = tex.shape[:2]
                            col = tex[(np.mod(vv, 1) * (th - 1)).astype(int), (np.mod(u, 1) * (tw - 1)).astype(int)]
                        else:
                            col = np.full(u.shape + (3,), 0.7, np.float32)
                        n = l0[..., None] * NQ[v[0]] + l1[..., None] * NQ[v[1]] + l2[..., None] * NQ[v[2]]
                        n /= np.linalg.norm(n, axis=-1, keepdims=True) + 1e-9
                        shade = 0.35 + 0.65 * np.abs(n @ light)
                        col = col * shade[..., None]
                        sub[upd] = z[upd]
                        img[y0:y1 + 1, x0:x1 + 1][upd] = col[upd]
            row.append(img)
        tiles.append(np.concatenate(row, axis=1))
    out = (np.concatenate(tiles, axis=0) * 255).clip(0, 255).astype(np.uint8)
    Image.fromarray(out).save(png)
    log(f"render: {png} (rows LOD0..3; columns side, top, front, 3/4)")


# ---------------------------------------------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--src", type=Path, default=WORK / "raw" / "mint_skateboards_dsp_01a.zdr",
                    help="the decoded archive entry (extracted with vicerpf cat when missing)")
    ap.add_argument("--out", type=Path, default=OUT)
    ap.add_argument("--analyse", action="store_true")
    ap.add_argument("--render", action="store_true", help="also write a PNG (needs numpy + Pillow)")
    ap.add_argument("--png", type=Path, default=WORK / "skateboard_board_render.png")
    args = ap.parse_args()
    log = lambda s: print(s, flush=True)
    if not args.src.exists():
        args.src.parent.mkdir(parents=True, exist_ok=True)
        data = subprocess.run([str(VICERPF), "cat", str(GAME / ENTRY)], check=True, capture_output=True).stdout
        args.src.write_bytes(data)
    src = args.src.read_bytes()
    if len(src) == ENTRY_DIGEST_SIZE + 16 and src[:16] == bytes(16):
        src = src[16:]  # archive form: 16 zero lead bytes
    if len(src) != ENTRY_DIGEST_SIZE:
        sys.exit(f"{args.src}: {len(src)} bytes, expected {ENTRY_DIGEST_SIZE} (a different build or entry?)")
    if args.analyse:
        for g in parse(Buf(src, VIRT)):
            log(f"LOD{g.lod} geometry {g.index}: shader {g.shader}, {g.nv} vertices, {g.ntri} triangles, "
                f"{g.mcount} meshlets, offsets {g.off} scales {g.scl}")
        return
    body, C, bottom_y = rewrite(src, log)
    geoms = verify(src, body, C, log)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_bytes(rsc8(body))
    log(f"wrote {args.out} ({len(body) + 16} bytes: RSC8 header + {VIRT} virtual + {PHYS} physical)")
    log(f"host offsets: deck centre in model space ({C[0]:.4f}, {C[1]:.4f}, {C[2]:.4f}); deck bottom y {bottom_y:.4f}")
    if args.render:
        render(geoms, args.png, WORK / "tex", log)


if __name__ == "__main__":
    main()
