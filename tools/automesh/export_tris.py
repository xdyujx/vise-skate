"""2026-12-09 automesh: export decoded static-collision triangles of a region for the offline edge-pass harness.

Reads .zbn files (GTA VI static bounds) with tools/gen/zbn.py and writes a flat triangle file the C++ harness
(edges_harness.cpp) loads:
    char magic[4] = "TRIS"; u32 count; count x (9 x f32: a, b, c world xyz)
Only the MOVER set by default (ss_24_*.zbn, not hi@): it is what in-game LOS / GET_GROUND_Z probes hit (validated
2026-12-08, zbn_validate.py). Downward faces of tessellated primitives are kept (the harness casts vertical rays and
takes the first hit, any facing).

Usage (Python 3.12, stdlib only, run with -I):
  python -I export_tris.py --box x0 y0 x1 y1 [--zmax Z] [--hi] --out region.tris <file.zbn | folder> ...
  python -I export_tris.py --container <rpf path under game/> --pattern "*dn_11_*.zbn" --box ... --out ...
     (extracts with vicerpf into generated/work/automesh/raw/ first; needs VISE_SKATE_GAME / VISE_SKATE_VICERPF as
     setup.ps1 sets them; the game dump stays read-only)
"""
import argparse
import glob
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'gen'))
import zbn  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('paths', nargs='*')
    ap.add_argument('--box', nargs=4, type=float, required=True)
    ap.add_argument('--zmax', type=float, default=1e9)
    ap.add_argument('--zmin', type=float, default=-1e9)
    ap.add_argument('--hi', action='store_true', help='also the hi@ sets')
    ap.add_argument('--container')
    ap.add_argument('--pattern', default='*.zbn')
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    files = []
    if a.container:
        import skate_paths as P  # game dump + vicerpf from the environment (tools/gen/skate_paths.py)
        dst = os.path.join(P.WORKROOT, 'automesh', 'raw', a.container.replace('/', '_').replace(chr(92), '_'))
        if not glob.glob(os.path.join(dst, '**', '*.zbn'), recursive=True):
            os.makedirs(dst, exist_ok=True)
            subprocess.run([P.VICERPF, 'extract', P.game(a.container), '-p', a.pattern, '-o', dst], check=True)
        files += glob.glob(os.path.join(dst, '**', '*.zbn'), recursive=True)
    for p in a.paths:
        files += sorted(glob.glob(os.path.join(p, '*.zbn'))) if os.path.isdir(p) else [p]
    if not a.hi:
        files = [f for f in files if not os.path.basename(f).startswith('hi@')]
    box = a.box
    tris = []
    for f in files:
        try:
            parts = zbn.load(f)
        except Exception as e:  # noqa: BLE001
            print('skip', os.path.basename(f), e)
            continue
        for t in zbn.triangles(parts, box=box):
            v = t[:3]
            zlo = min(p[2] for p in v)
            if zlo > a.zmax or max(p[2] for p in v) < a.zmin:
                continue
            tris.append(v)
    with open(a.out, 'wb') as fo:
        fo.write(b'TRIS' + struct.pack('<I', len(tris)))
        for v in tris:
            fo.write(struct.pack('<9f', *v[0], *v[1], *v[2]))
    print('%d files, %d triangles in box %s -> %s' % (len(files), len(tris), box, a.out))


if __name__ == '__main__':
    main()
