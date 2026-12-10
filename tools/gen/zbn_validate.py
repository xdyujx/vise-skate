"""Validate the decoded ss_24 static collision (zbn.py) against what the game reported in game (2026-12-08).

Reference data (all in-game, GTA's own collision answered through LOS shape tests or the Skate runtime):
  A. Skater positions on the ground: `[skate] skating: tick N state 'PhysicsGround'|'BipedGround' skater (x, y, z)`
     in save-backups/logs/*/vise.log and bin/vise.log (skater z = the runtime's contact point).
  B. Bake cells (in-game LOS ground grids): bin/plugins/skate/bake/*.bin and bake/_cleared/*.bin (format SKBK v1/v2):
     up-facing triangle centroids.
  C. The host-world dump bin/plugins/skate/hostworld_*.bin (+ .kinds): up-facing triangles of the coarse heightfield
     (kind 0, GET_GROUND_Z grid) and the fine mesh (kind 1, LOS lattice).
  D. Rail verify lines `rails: verify <kind> [<src>] (ax, ay, az)->(bx, by, bz) ...: GTA collision on the top line at
     h/3 centre samples ... (mean dz ...)`: where the LOS centre probes hit (or not) vs the decoded tops.

For each reference point: dz = reference z - the nearest decoded up-facing surface z at that (x, y) (vertical line
through every triangle, primitives tessellated), for the mover set (ss_24_*.zbn) and the hi@ set separately.

Run: python -I tools/gen/zbn_validate.py [--out extracted/_analysis/skatepark/bounds/validate.log]
"""
import argparse
import glob
import math
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import zbn  # noqa: E402

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import skate_paths as P  # noqa: E402  (game dump, vicerpf, generated/ paths: setup.ps1)
ROOT = P.WORKROOT  # extraction caches live under generated/work
RAW = os.path.join(ROOT, 'extracted', '_analysis', 'skatepark', 'bounds', 'raw', 'levels.rpf', 'levels', 'americas',
                   'map', 'environment', 'island_01', 'city', 'suburbs_south', 'ss_merged.rpf')
BIN = P.BIN
PARK = (-1030.0, 40.0, -930.0, 180.0)


class Grid:
    def __init__(self, tris, cell=1.0):
        self.cell = cell
        self.g = {}
        for t in tris:
            a, b, c = t[0], t[1], t[2]
            n = zbn._cross(zbn._sub(b, a), zbn._sub(c, a))
            L = math.sqrt(zbn._dot(n, n))
            if L < 1e-12 or abs(n[2]) / L < 0.05:
                continue
            x0, x1 = min(a[0], b[0], c[0]), max(a[0], b[0], c[0])
            y0, y1 = min(a[1], b[1], c[1]), max(a[1], b[1], c[1])
            rec = (a, b, c, n[2] / L)
            for i in range(int(math.floor(x0 / cell)), int(math.floor(x1 / cell)) + 1):
                for j in range(int(math.floor(y0 / cell)), int(math.floor(y1 / cell)) + 1):
                    self.g.setdefault((i, j), []).append(rec)

    def zs(self, x, y, up_only=True):
        out = []
        for a, b, c, nz in self.g.get((int(math.floor(x / self.cell)), int(math.floor(y / self.cell))), ()):
            if up_only and nz < 0.05:
                continue
            det = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
            if abs(det) < 1e-12:
                continue
            l1 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / det
            l2 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / det
            l3 = 1 - l1 - l2
            if min(l1, l2, l3) < -1e-5:
                continue
            out.append(l1 * a[2] + l2 * b[2] + l3 * c[2])
        return out

    def nearest(self, x, y, z):
        zs = self.zs(x, y)
        return min(zs, key=lambda q: abs(q - z)) if zs else None


def stats(name, dzs, lines):
    if not dzs:
        lines.append('%-46s n=0' % name)
        return
    a = sorted(abs(d) for d in dzs)
    n = len(a)

    def pct(p):
        return a[min(n - 1, int(p * n))]
    mean = sum(dzs) / n
    lines.append('%-46s n=%6d  mean %+.4f  |dz| median %.4f  p90 %.4f  p99 %.4f  max %.3f  within 2 cm %5.1f %%  '
                 '5 cm %5.1f %%' % (name, n, mean, pct(0.5), pct(0.9), pct(0.99), a[-1],
                                    100.0 * sum(1 for d in a if d <= 0.02) / n, 100.0 * sum(1 for d in a if d <= 0.05) / n))


def read_bake(path):
    b = open(path, 'rb').read()
    magic, fmt = struct.unpack_from('<II', b, 0)
    if magic != 0x4B424B53:
        return []
    ntris, nl = struct.unpack_from('<II', b, 48)
    o = 56
    tris = [struct.unpack_from('<9f', b, o + 40 * i) for i in range(ntris)]
    o += 41 * ntris
    for _ in range(nl if fmt >= 2 else 0):
        x0, y0, x1, y1, cs = struct.unpack_from('<5f', b, o)
        cw, ch, lnt = struct.unpack_from("<iiI", b, o + 36)
        o += 52 + cw * ch
        tris += [struct.unpack_from('<9f', b, o + 40 * i) for i in range(lnt)]
        o += 41 * lnt
    return tris


def up_centroids(tris, minnz=0.9):
    out = []
    for t in tris:
        a, b, c = t[0:3], t[3:6], t[6:9]
        n = zbn._cross(zbn._sub(b, a), zbn._sub(c, a))
        L = math.sqrt(zbn._dot(n, n))
        if L < 1e-9 or abs(n[2]) / L < minnz:
            continue
        m = ((a[0] + b[0] + c[0]) / 3, (a[1] + b[1] + c[1]) / 3, (a[2] + b[2] + c[2]) / 3)
        if PARK[0] <= m[0] <= PARK[2] and PARK[1] <= m[1] <= PARK[3]:
            out.append(m)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', default=os.path.join(ROOT, 'extracted', '_analysis', 'skatepark', 'bounds', 'validate.log'))
    a = ap.parse_args()
    lo, hi = [], []
    for f in sorted(glob.glob(os.path.join(RAW, '*.zbn'))):
        (hi if os.path.basename(f).startswith('hi@') else lo).extend(zbn.load(f))
    box = (PARK[0] - 2, PARK[1] - 2, PARK[2] + 2, PARK[3] + 2)
    tl, th = zbn.triangles(lo, box), zbn.triangles(hi, box)
    gl, gh, ga = Grid(tl), Grid(th), Grid(tl + th)
    lines = ['zbn_validate: %d mover (ss_24_*) and %d hi@ triangles in the park box %s' % (len(tl), len(th), PARK)]

    # A. skater ground ticks
    logs = sorted(glob.glob(os.path.join(ROOT, 'save-backups', 'logs', '*', 'vise.log')))
    live = os.path.join(BIN, 'vise.log')
    if os.path.exists(live):
        logs.append(live)
    rx = re.compile(r"skating: tick \d+ state '(PhysicsGround|BipedGround)' skater \(([-\d.]+), ([-\d.]+), ([-\d.]+)\)")
    pts = []
    for f in logs:
        for line in open(f, encoding='utf-8', errors='replace'):
            m = rx.search(line)
            if m:
                x, y, z = float(m.group(2)), float(m.group(3)), float(m.group(4))
                if PARK[0] <= x <= PARK[2] and PARK[1] <= y <= PARK[3]:
                    pts.append((m.group(1), x, y, z))
    for st in ('PhysicsGround', 'BipedGround'):
        for name, g in (('mover', gl), ('hi@', gh), ('both', ga)):
            d, miss = [], 0
            for s, x, y, z in pts:
                if s != st:
                    continue
                q = g.nearest(x, y, z)
                if q is None:
                    miss += 1
                else:
                    d.append(z - q)
            stats('A skater %s vs %s (%d no surface)' % (st, name, miss), d, lines)

    # B. bake cells
    bakes = sorted(glob.glob(os.path.join(BIN, 'plugins', 'skate', 'bake', '*.bin')) +
                   glob.glob(os.path.join(BIN, 'plugins', 'skate', 'bake', '_cleared', '*.bin')))
    for f in bakes:
        c = up_centroids(read_bake(f))
        for name, g in (('mover', gl), ('both', ga)):
            d = [p[2] - q for p in c for q in [g.nearest(*p)] if q is not None]
            stats('B bake %s vs %s' % (os.path.basename(f), name), d, lines)

    # C. host world dumps
    for f in sorted(glob.glob(os.path.join(BIN, 'plugins', 'skate', 'hostworld_*.bin'))):
        raw = open(f, 'rb').read()
        kinds = open(f + '.kinds', 'rb').read() if os.path.exists(f + '.kinds') else b''
        n = len(raw) // 40
        by = {}
        for i in range(n):
            k = kinds[i] if i < len(kinds) else 255
            by.setdefault(k, []).append(struct.unpack_from('<9f', raw, 40 * i))
        for k, tris in sorted(by.items()):
            c = up_centroids(tris)
            d = [p[2] - q for p in c for q in [gl.nearest(*p)] if q is not None]
            stats('C %s kind %d vs mover' % (os.path.basename(f), k), d, lines)

    # D. rail verify lines
    rv = re.compile(r'rails: verify (\w+(?: \w+)?) \[([^\]]+)\] \(([-\d.]+), ([-\d.]+), ([-\d.]+)\)->\(([-\d.]+), '
                    r'([-\d.]+), ([-\d.]+)\).*?top line at (\d)/3 centre samples within 5 cm -> (ALIGNED|NOT aligned)'
                    r'.*?\(mean dz ([-+\d.]+) m\)')
    seen = {}
    for f in logs:
        for line in open(f, encoding='utf-8', errors='replace'):
            m = rv.search(line)
            if m:
                key = (m.group(2), m.group(3), m.group(4))
                seen[key] = m
    res = {'ALIGNED': {'mover': [], 'hi@': [], 'none': 0}, 'NOT aligned': {'mover': [], 'hi@': [], 'none': 0}}
    for m in seen.values():
        A = tuple(float(m.group(i)) for i in (3, 4, 5))
        B = tuple(float(m.group(i)) for i in (6, 7, 8))
        st = m.group(10)
        for frac in (0.25, 0.5, 0.75):
            p = tuple(A[i] + (B[i] - A[i]) * frac for i in range(3))
            best = {}
            for name, g in (('mover', gl), ('hi@', gh)):
                q = g.nearest(p[0], p[1], p[2])
                if q is not None and abs(q - p[2]) < 0.30:
                    best[name] = q - p[2]
            if not best:
                res[st]['none'] += 1
            for name, v in best.items():
                res[st][name].append(v)
    for st, r in res.items():
        lines.append('D rail verify %s: %d rails' % (st, sum(1 for m in seen.values() if m.group(10) == st)))
        for name in ('mover', 'hi@'):
            stats('  decoded top - table top (%s, within 30 cm)' % name, r[name], lines)
        lines.append('  samples with no decoded top within 30 cm: %d' % r['none'])
    txt = '\n'.join(lines)
    print(txt)
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    open(a.out, 'w').write(txt + '\n')


if __name__ == '__main__':
    main()
