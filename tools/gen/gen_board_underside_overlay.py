#!/usr/bin/env python3
"""Export only the edited skateboard's underside as a thin, separately textured OBJ.

Reads the user's locally generated mint_skateboards_dsp_01a.zdr; never ships game
geometry or textures. The OBJ keeps the board's model-space origin so a second
object at the board's transform follows its concave underside without z-fighting.

Run with VISE_SKATE_GAME set as for the other generators:
  python tools/gen/gen_board_underside_overlay.py --board path/to/board.zdr --out overlay.obj
"""

from __future__ import annotations

import argparse
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_skateboard_zdr import Buf, PHYS, VIRT, parse


def export(board: Path, out: Path, offset_u: float, offset_v: float, scale: float) -> tuple[int, int]:
    if not (0.1 <= scale <= 8):
        raise ValueError("scale must be between 0.1 and 8")
    data = board.read_bytes()
    if data[:4] != b"RSC8" or len(data) < 16 + VIRT + PHYS:
        raise ValueError("expected the loose, edited 1.0.2.1 skateboard RSC8 file")
    # The optional wheel upgrade appends graphics buffers after the original body.
    system, graphics = struct.unpack_from("<II", data, 8)
    if system & 0x7FFFFFF0 != VIRT or len(data) != 16 + VIRT + (graphics & ~15):
        raise ValueError("expected the loose, edited 1.0.2.1 skateboard RSC8 file")
    geom = next((g for g in parse(Buf(data[16:], VIRT)) if g.lod == 0 and g.shader == 1), None)
    if geom is None:
        raise ValueError("no LOD0 underside (shader 1) on this skateboard")

    triangles = []
    for mesh in geom.meshlets:
        for tri in mesh["tris"]:
            vertices = tuple(mesh["refs"][i] for i in tri)
            if len(set(vertices)) == 3:
                triangles.append(vertices)
    used = sorted({i for tri in triangles for i in tri})
    if len(used) < 12 or len(triangles) < 12 or any(geom.nrm[i][1] > -0.7 for i in used):
        raise ValueError("underside geometry differs from the expected outward-facing deck")
    xs = [geom.pos[i][0] for i in used]
    zs = [geom.pos[i][2] for i in used]
    center_x, center_z = (min(xs) + max(xs)) / 2, (min(zs) + max(zs)) / 2
    width = max(xs) - min(xs)
    length = max(zs) - min(zs)
    if not (0.18 < width < 0.27 and 0.7 < length < 1.1):
        raise ValueError(f"unexpected underside size: {width:.3f} x {length:.3f} m")

    # Cover the underside with the full image (a deck-shaped image should be
    # roughly 1:4). Positive scale zooms out/tiles; offsets pan the artwork.
    index = {old: new for new, old in enumerate(used, start=1)}
    lines = ["# Generated from the user's own edited skateboard. No stock asset is redistributed.",
             "o skateboard_underside_graphic", "usemtl graphic"]
    for i in used:
        x, y, z = geom.pos[i]
        lines.append(f"v {x:.8f} {y - 0.0015:.8f} {z:.8f}")
    for i in used:
        x, _, z = geom.pos[i]
        u = 0.5 + offset_u + (x - center_x) * scale / width
        v = 0.5 + offset_v + (z - center_z) * scale / length
        lines.append(f"vt {u:.8f} {v:.8f}")
    for i in used:
        nx, ny, nz = geom.nrm[i]
        lines.append(f"vn {nx:.8f} {ny:.8f} {nz:.8f}")
    for tri in triangles:
        a, b, c = (index[i] for i in tri)
        lines.append(f"f {a}/{a}/{a} {b}/{b}/{b} {c}/{c}/{c}")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text("\n".join(lines) + "\n", encoding="ascii")
    return len(used), len(triangles)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--board", type=Path, required=True, help="installed loose skateboard .zdr")
    parser.add_argument("--out", type=Path, required=True, help="output OBJ (not the game directory)")
    parser.add_argument("--offset-u", type=float, default=0)
    parser.add_argument("--offset-v", type=float, default=0)
    parser.add_argument("--scale", type=float, default=1, help="UV scale; larger crops/tiles more of the image")
    args = parser.parse_args()
    vertices, faces = export(args.board, args.out, args.offset_u, args.offset_v, args.scale)
    print(f"wrote {args.out}: {vertices} vertices, {faces} underside triangles")
