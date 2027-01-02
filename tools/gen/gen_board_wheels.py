"""Rebuild just the wheels of the locally generated Skate board with VISE's mesh writer."""

import argparse
import math
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_skateboard_zdr import (Buf, PHYS, VIRT, UV_TRUCK, UV_WHEEL, WHEEL_R, WHEEL_W, WHEEL_X, WHEEL_Z,
                                octa_encode, parse)

# The game's prop_am_excon_oversizedtire_01a (board.cpp) measures 3.644 x
# 1.404 x 3.644 m. Scale that width/diameter ratio down to the 60 mm roller
# for the tread; the shoulders flare out to fill the existing 30 mm axle seat.
TREAD_HALF_MM = WHEEL_R * 1000 * 1.404 / 3.644
# Warm, worn urethane on the board's existing shader-2 atlas. The sample
# stays off-white through the first four mips; use exact packed UV units.
UV_URETHANE = (3674 / 8192, 2364 / 8192)


def wheel(mesh, center, side, segments, detail):
    """Revolve millimetre profiles about the truck axle. Positive depth faces out."""
    cx, cy, cz = center
    first = len(mesh.pos)

    def band(uv, profile, count=segments):
        # Each cross-section point gives the depth, radius and normal's angle
        # from the tread normal toward the outward axle. Separate bands keep
        # different atlas samples from interpolating through the deck art.
        last = None
        for depth, radius, tilt in profile:
            nx, nr = math.sin(math.radians(tilt)), math.cos(math.radians(tilt))
            ring = []
            for k in range(count):
                a = math.tau * k / count
                y, z = math.cos(a), math.sin(a)
                p = (cx + side * depth / 1000, cy + radius * y / 1000, cz + radius * z / 1000)
                ring.append(mesh.vert(p, (side * nx, nr * y, nr * z), uv))
            if last is not None:
                for k in range(count):
                    j = (k + 1) % count
                    mesh.quad(last[k], last[j], ring[j], ring[k])
            last = ring
        return last

    def cap(uv, depth, radius, face, count=segments):
        rim = band(uv, [(depth, radius, 90 * face)], count)
        middle = mesh.vert((cx + side * depth / 1000, cy, cz), (side * face, 0, 0), uv)
        for k in range(count):
            mesh.tri(middle, rim[k], rim[(k + 1) % count])

    # Rounded shoulders, narrow contact grooves and a recessed outer sidewall.
    tread = [(-15, 25, -90), (-14, 28, -49), (-TREAD_HALF_MM, 29.6, -15), (-8, 30, 0)]
    if detail == 0:
        for x in (-5, 5):
            tread.extend([(x - .6, 30, 0), (x - .25, 29.45, 0), (x + .25, 29.45, 0), (x + .6, 30, 0)])
    tread.extend([(8, 30, 0), (TREAD_HALF_MM, 29.6, 15), (14, 28, 49), (15, 25, 90)])
    if detail >= 2:
        tread = [tread[i] for i in (0, 3, 4, 7)]
    band(UV_URETHANE, tread)
    cap(UV_URETHANE, -15, 25, -1)
    if detail == 0:
        band(UV_WHEEL, [(15, 25, 90), (15, 23.5, 90)])
        band(UV_URETHANE, [(15, 23.5, 90), (15, 22.3, 90)])
        band(UV_WHEEL, [(15, 22.3, 90), (15, 18, 90), (14.5, 16, 118),
                        (12, 13, 132), (10.5, 12, 160), (9, 12, 180)])
        cap(UV_TRUCK, 9, 12, 1)
        band(UV_WHEEL, [(9, 11.1, 0), (9.6, 10.7, 90), (9.6, 10, 90), (9, 9.7, 180)])
        band(UV_WHEEL, [(9, 7.1, 0), (10, 6.9, 90), (10, 6, 90), (9, 6, 180)])
        # Hexagonal axle nut, chamfer and dark threaded center.
        for k in range(6):
            a = math.tau * (k + .5) / 6
            normal = (0, math.cos(a), math.sin(a))
            face = []
            for depth, i in ((9, k), (9, k + 1), (13.7, k + 1), (13.7, k)):
                theta = math.tau * i / 6
                p = (cx + side * depth / 1000, cy + .0064 * math.cos(theta), cz + .0064 * math.sin(theta))
                face.append(mesh.vert(p, normal, UV_WHEEL))
            mesh.quad(*face)
        band(UV_WHEEL, [(13.7, 6.4, 25), (14.4, 5.7, 90), (14.4, 3.7, 90)], 6)
        cap(UV_TRUCK, 14.4, 3.7, 1, 6)
    else:
        band(UV_WHEEL, [(15, 25, 90), (14.6, 16, 110), (10, 11, 140)])
        cap(UV_TRUCK, 10, 11, 1)
    for p in mesh.pos[first:]:
        if abs(p[0] - cx) > WHEEL_W / 2 + 1e-7 or math.hypot(p[1] - cy, p[2] - cz) > WHEEL_R + 1e-7:
            raise ValueError("Wheel extends outside the original contact envelope")


def triangles(g):
    return [tuple(m["refs"][i] for i in t) for m in g.meshlets for t in m["tris"] if len(set(t)) == 3]


def build_mesh(g, mesh, origin):
    # The original generator samples one constant white UV for wheel vertices.
    old = {i for i, uv in enumerate(g.uv) if math.dist(uv, UV_WHEEL) < 0.0001}
    keep = [t for t in triangles(g) if not old.intersection(t)]
    if len(old) != (136, 48, 48, 16)[g.lod] or len(keep) != (220, 123, 83, 41)[g.lod]:
        raise ValueError(f"LOD{g.lod}: expected an unmodified generated Skate board")
    indices = sorted({i for t in keep for i in t})
    remap = {i: mesh.vert(g.pos[i], g.nrm[i], g.uv[i]) for i in indices}
    mesh.tris = [tuple(remap[i] for i in t) for t in keep]
    x, y, z = origin
    for end in (-1, 1):
        for side in (-1, 1):
            center = (x + side * WHEEL_X, y, z + end * WHEEL_Z)
            wheel(mesh, center, side, (36, 20, 12, 8)[g.lod], g.lod)
    # The stock far LOD combined the axle and both wheels into a single box.
    if g.lod == 3:
        from mesh import box
        for end in (-1, 1):
            wz = z + end * WHEEL_Z
            mesh.extend(box((x - .083, y - .011, wz - .014), (x + .083, y + .011, wz + .014), UV_TRUCK))
    return indices


def vertex_data(b, g, mesh, indices):
    """Keep axis order 1 and the original packed deck vertices, including tangents."""
    count = len(mesh.pos)
    vb = bytearray(128 + 20 * count)
    vb[:128] = b.d[g.vd:g.vd + 128]
    offsets = {0: 128, 4: 128 + 8 * count, 24: 128 + 12 * count, 28: 128 + 16 * count}
    new_offsets = {g.streams[s][0]: o for s, o in offsets.items()}
    for at in range(0, 92, 4):
        word = b.u32(g.vd + at)
        if word:
            struct.pack_into("<I", vb, at, new_offsets[word >> 7] << 7 | (word & 127))
    for i, old in enumerate(indices):
        for slot, dest in offsets.items():
            offset, width, _ = g.streams[slot]
            start = g.vd + offset + old * width
            vb[dest + i * width:dest + (i + 1) * width] = b.d[start:start + width]
    for i in range(len(indices), count):
        p = mesh.pos[i]
        values = [round((p[axis] - g.off[k]) / g.scl[k]) for k, axis in enumerate((2, 0, 1))]
        a, x, y = values
        if not (0 <= a < 2**24 and 0 <= x < 2**24 and 0 <= y < 2**16):
            raise ValueError(f"Wheel vertex out of bounds: {p}")
        packed = (a << 8) | ((x >> 8) << 32) | (x & 255) | (y << 48)
        struct.pack_into("<Q", vb, offsets[0] + 8 * i, packed)
        struct.pack_into("<I", vb, offsets[4] + 4 * i, octa_encode(mesh.nrm[i]))
        struct.pack_into("<I", vb, offsets[24] + 4 * i, 0xFFFFFFFF)
        struct.pack_into("<2h", vb, offsets[28] + 4 * i, *(round(v * 8192) for v in mesh.uv[i]))
    return vb, offsets


def generate(board, sdk, out):
    sys.path.insert(0, str(sdk / "scripts/stream-prop"))
    import drawable_write as writer
    import rsc8
    import zdr
    from mesh import Mesh

    data = board.read_bytes()
    if board.resolve() == out.resolve() or len(data) != 16 + VIRT + PHYS or data[:4] != b"RSC8":
        raise ValueError("Use the original loose Skate board and a separate staging output")
    flags = struct.unpack_from("<II", data, 8)
    b = Buf(data[16:], VIRT)
    r = zdr.Resource(data[16:], VIRT)
    drawable = zdr.Drawable(r)
    geoms = parse(b)
    grip = [g for g in geoms if g.shader == 2]
    origin = ((drawable.bmin[0] + drawable.bmax[0]) / 2, drawable.bmin[1] + WHEEL_R,
              (drawable.bmin[2] + drawable.bmax[2]) / 2)
    expected = {}
    for g in grip:
        target = drawable.lods[g.lod][0].geometries[g.index]
        mesh = Mesh()
        indices = build_mesh(g, mesh, origin)
        vb, offsets = vertex_data(b, g, mesh, indices)
        ib, clusters, tris, refs = writer.index_buffer(mesh)
        # Append only the modified grip buffers. Existing pointers and all
        # other materials, underside artwork and collision data stay intact.
        for at, block in ((target.vb_at, vb), (target.ib_at, ib)):
            r.gfx.extend(bytes(-len(r.gfx) % 256))
            struct.pack_into("<Q", r.sys, at + 24, zdr.GFX + len(r.gfx))
            struct.pack_into("<I", r.sys, at + 8, len(block) // 4)
            r.gfx.extend(block)
        for slot, offset in offsets.items():
            struct.pack_into("<I", r.sys, target.format + slot * 4, offset)
        struct.pack_into("<I", r.sys, target.format + 0x138, len(mesh.pos) << 10 | (target.flags & 1023))
        struct.pack_into("<II", r.sys, target.desc + 8, clusters | tris << 16, refs << 8)
        struct.pack_into("<Q", r.sys, target.at + 48, writer.fnv64(vb + ib) & ~255)
        expected[g.lod] = mesh, indices
        print(f"LOD{g.lod}: {len(mesh.pos)} vertices, {tris} triangles, {clusters} clusters")
    result = rsc8.resource(r.sys, r.gfx, *flags)
    rebuilt = parse(Buf(result[16:], VIRT))
    if len(rebuilt) != len(geoms) or len(expected) != 4:
        raise ValueError("Unexpected LOD structure")
    for src, dest in zip(geoms, rebuilt):
        if src.shader != 2:
            if src.pos != dest.pos or triangles(src) != triangles(dest):
                raise ValueError("Unexpected edit outside grip geometry")
            continue
        mesh, indices = expected[src.lod]
        if triangles(dest) != mesh.tris or len(dest.pos) != len(mesh.pos):
            raise ValueError("Wheel index buffer verification failed")
        if max(map(math.dist, dest.pos, mesh.pos)) > 0.000002:
            raise ValueError("Wheel position error above two micrometres")
        for name in ("pos", "nword", "uv", "col"):
            if [getattr(src, name)[i] for i in indices] != getattr(dest, name)[:len(indices)]:
                raise ValueError(f"Original board data changed: {name}")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(result)
    print(f"Verified {len(result)} bytes: {out}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("board", "sdk", "out"):
        parser.add_argument("--" + arg, type=Path, required=True)
    generate(**vars(parser.parse_args()))
